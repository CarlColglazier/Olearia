#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "host/UsbProtocol.hpp"

namespace olearia
{

/**
 * @brief Hardware-agnostic USB-CDC command dispatcher wrapping UsbProtocol.
 *
 * Keeps framing, CRC-32 checks, status/crash reporting, live 128x64 OLED
 * framebuffer capture, synthetic MIDI bench injection, and chunked hot-upload
 * testable on desktop with zero HAL.
 */
class UsbService
{
  public:
    using TxFn         = void (*)(const uint8_t* data, size_t len, void* user);
    using MidiInjectFn = void (*)(uint8_t status, uint8_t d1, uint8_t d2, void* user);

    static constexpr size_t kOledFbBytes   = 1024u;
    static constexpr size_t kOledHalfBytes = 512u;

    struct StatusSnapshot
    {
        uint8_t cpu_pct;
        uint8_t active_index;
        uint8_t flags;           // bit0=sd_mounted, bit1=safe_mode, bit2=tape_frozen
        uint8_t in_patched_mask; // bit0..3=IN 1..4 detected physical cable / independent signal
    };

    struct CrashSnapshot
    {
        uint32_t cfsr;
        uint32_t hfsr;
        uint32_t mmfar;
        uint32_t bfar;
        uint32_t pc;
        uint32_t lr;
        uint32_t crash_count;
        char     applet_name[32];
    };

    UsbService(uint8_t* upload_buf, size_t upload_cap, TxFn tx_fn, void* tx_user = nullptr)
    : rx_(upload_buf, upload_cap),
      tx_fn_(tx_fn),
      tx_user_(tx_user),
      oled_fb_(nullptr),
      midi_fn_(nullptr),
      midi_user_(nullptr),
      run_hot_requested_(false),
      status_{0u, 0u, 0u, 0u},
      crash_{}
    {
    }

    void SetStatus(const StatusSnapshot& s) { status_ = s; }
    void SetCrash(const CrashSnapshot& c) { crash_ = c; }
    void SetOledFramebuffer(const uint8_t* fb_1024) { oled_fb_ = fb_1024; }
    void SetMidiHandler(MidiInjectFn fn, void* user = nullptr)
    {
        midi_fn_   = fn;
        midi_user_ = user;
    }

    /** Consume the pending RUN_HOT request flag in main(). */
    bool TakeRunHotRequest(size_t* out_size = nullptr)
    {
        if(!run_hot_requested_)
            return false;
        run_hot_requested_ = false;
        if(out_size)
            *out_size = rx_.GetUploadedSize();
        return true;
    }

    /** Feed incoming USB-CDC RX bytes from main() loop (never from audio ISR). */
    void FeedBytes(const uint8_t* data, size_t len)
    {
        if(!data)
            return;
        for(size_t i = 0; i < len; i++)
        {
            UsbProto::Frame f{};
            if(decoder_.FeedByte(data[i], f))
                DispatchFrame(f);
        }
    }

    uint32_t GetBadCrcCount() const { return decoder_.GetBadCrcCount(); }

  private:
    void SendFrame(uint8_t cmd, uint8_t seq, const uint8_t* payload, uint16_t len)
    {
        if(!tx_fn_)
            return;
        const size_t n = UsbProto::EncodeFrame(cmd, seq, payload, len, tx_buf_, sizeof(tx_buf_));
        if(n > 0u)
            tx_fn_(tx_buf_, n, tx_user_);
    }

    void SendOk(uint8_t seq, const uint8_t* payload = nullptr, uint16_t len = 0u)
    {
        SendFrame(UsbProto::RESP_OK, seq, payload, len);
    }

    void SendErr(uint8_t seq, uint8_t code)
    {
        SendFrame(UsbProto::RESP_ERR, seq, &code, 1u);
    }

    void DispatchFrame(const UsbProto::Frame& f)
    {
        switch(f.cmd)
        {
            case UsbProto::CMD_PING:
            {
                const uint8_t ver = UsbProto::kVersion;
                SendOk(f.seq, &ver, 1u);
                break;
            }
            case UsbProto::CMD_STATUS:
            {
                uint8_t p[4] = {status_.cpu_pct,
                                status_.active_index,
                                status_.flags,
                                status_.in_patched_mask};
                SendOk(f.seq, p, sizeof(p));
                break;
            }
            case UsbProto::CMD_GET_CRASH:
            {
                uint8_t p[60];
                std::memset(p, 0, sizeof(p));
                WriteU32(p + 0u, crash_.cfsr);
                WriteU32(p + 4u, crash_.hfsr);
                WriteU32(p + 8u, crash_.mmfar);
                WriteU32(p + 12u, crash_.bfar);
                WriteU32(p + 16u, crash_.pc);
                WriteU32(p + 20u, crash_.lr);
                WriteU32(p + 24u, crash_.crash_count);
                std::memcpy(p + 28u, crash_.applet_name, 32u);
                SendOk(f.seq, p, sizeof(p));
                break;
            }
            case UsbProto::CMD_GET_OLED:
            {
                if(!oled_fb_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len != 1u || f.payload[0] > 1u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                const size_t off = static_cast<size_t>(f.payload[0]) * kOledHalfBytes;
                SendOk(f.seq, oled_fb_ + off, static_cast<uint16_t>(kOledHalfBytes));
                break;
            }
            case UsbProto::CMD_INJECT_MIDI:
            {
                if(!midi_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len < 3u || (f.len % 3u) != 0u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                uint8_t count = 0u;
                for(uint16_t off = 0u; off < f.len; off += 3u)
                {
                    midi_fn_(f.payload[off], f.payload[off + 1u], f.payload[off + 2u], midi_user_);
                    count++;
                }
                SendOk(f.seq, &count, 1u);
                break;
            }
            case UsbProto::CMD_UPLOAD_BEGIN:
            case UsbProto::CMD_UPLOAD_CHUNK:
            case UsbProto::CMD_UPLOAD_END:
            {
                const uint8_t err = rx_.HandleCommand(f);
                if(err == 0u)
                    SendOk(f.seq);
                else
                    SendErr(f.seq, err);
                break;
            }
            case UsbProto::CMD_RUN_HOT:
            {
                if(!rx_.IsComplete())
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                run_hot_requested_ = true;
                SendOk(f.seq);
                break;
            }
            default:
                SendErr(f.seq, UsbProto::ERR_BAD_CMD);
                break;
        }
    }

    static void WriteU32(uint8_t* dst, uint32_t v)
    {
        dst[0] = static_cast<uint8_t>(v & 0xFFu);
        dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
        dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
        dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
    }

    UsbProto::FrameDecoder      decoder_;
    UsbProto::HotUploadReceiver rx_;
    TxFn                        tx_fn_;
    void*                       tx_user_;
    const uint8_t*              oled_fb_;
    MidiInjectFn                midi_fn_;
    void*                       midi_user_;
    bool                        run_hot_requested_;
    StatusSnapshot              status_;
    CrashSnapshot               crash_;
    uint8_t                     tx_buf_[UsbProto::kMaxFrame];
};

} // namespace olearia
