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
    using UiInputFn    = void (*)(int16_t enc_turns, uint8_t btn_action, void* user);
    using SetIoFn      = void (*)(uint8_t        set_mask,
                             uint8_t        clear_mask,
                             const uint16_t ctrl_u16[4],
                             uint8_t        gate_cmd,
                             void*          user);
    using HostActionFn = bool (*)(uint8_t action, uint8_t arg, void* user);
    using ListAppletFn = bool (*)(uint8_t  index,
                                  uint8_t& out_total,
                                  uint8_t& out_flags,
                                  char     out_name[22],
                                  char     out_file[24],
                                  void*    user);
    using ReadTapeFn   = size_t (*)(uint32_t frames_ago,
                                  uint16_t frame_count,
                                  uint8_t* dst,
                                  size_t   dst_cap,
                                  void*    user);
    using StimulusFn   = void (*)(uint8_t mode,
                                uint8_t ch_mask,
                                float   freq_hz,
                                float   amp,
                                void*   user);
    using VoctCalFn    = size_t (*)(const uint8_t* req,
                                 uint16_t       req_len,
                                 uint8_t*       resp,
                                 size_t         resp_cap,
                                 bool&          out_ok,
                                 void*          user);
    using DrainMidiFn  = size_t (*)(uint8_t* dst, size_t dst_cap, void* user);
    using SaveSdFn     = bool (*)(const char* filename, const uint8_t* buf, size_t size, void* user);
    using DeleteSdFn   = bool (*)(const char* filename, void* user);

    static constexpr size_t kOledFbBytes     = 1024u;
    static constexpr size_t kOledHalfBytes   = 512u;
    static constexpr size_t kTelemetryBytes  = 134u;
    static constexpr size_t kAppletEntrySize = 48u;
    static constexpr size_t kMaxListEntries  = 10u;

    struct StatusSnapshot
    {
        uint8_t cpu_pct;
        uint8_t active_index;
        uint8_t flags;           // bit0=sd_mounted, bit1=safe_mode, bit2=tape_frozen
        uint8_t in_patched_mask; // bit0..3=IN 1..4 detected physical cable / independent signal
    };

    struct TelemetrySnapshot
    {
        uint16_t cpu_permille;
        uint16_t cpu_max_permille;
        uint8_t  active_index;
        uint8_t  applet_count;
        uint8_t  sys_flags; // bit0=sd, bit1=safe, bit2=tape_hold, bit3=jack_map, bit4=sleep, bit5=g2_adv
        uint8_t  jack_map_page;
        uint8_t  in_patched_mask;
        uint8_t  gate_bits; // bit0=g1, bit1=g2, bit2=go, bit4..7=ctrl_override_mask
        float    ctrl_raw[4];
        float    ctrl_norm[4];
        float    ctrl_mapped[4];
        float    in_env[4];
        float    out_peak[4];
        float    cv_out[2];
        float    bpm;
        uint32_t midi_rx_count;
        uint8_t  last_midi[3];
        uint8_t  clock_running;
        char     applet_name[24];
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
      ui_fn_(nullptr),
      ui_user_(nullptr),
      io_fn_(nullptr),
      io_user_(nullptr),
      act_fn_(nullptr),
      act_user_(nullptr),
      list_fn_(nullptr),
      list_user_(nullptr),
      tape_fn_(nullptr),
      tape_user_(nullptr),
      stim_fn_(nullptr),
      stim_user_(nullptr),
      vcal_fn_(nullptr),
      vcal_user_(nullptr),
      dmidi_fn_(nullptr),
      dmidi_user_(nullptr),
      save_sd_fn_(nullptr),
      save_sd_user_(nullptr),
      del_sd_fn_(nullptr),
      del_sd_user_(nullptr),
      run_hot_requested_(false),
      status_{0u, 0u, 0u, 0u},
      telemetry_{},
      crash_{}
    {
    }

    void SetStatus(const StatusSnapshot& s) { status_ = s; }
    void SetTelemetry(const TelemetrySnapshot& t) { telemetry_ = t; }
    void SetCrash(const CrashSnapshot& c) { crash_ = c; }
    void SetOledFramebuffer(const uint8_t* fb_1024) { oled_fb_ = fb_1024; }
    void SetMidiHandler(MidiInjectFn fn, void* user = nullptr)
    {
        midi_fn_   = fn;
        midi_user_ = user;
    }
    void SetUiInputHandler(UiInputFn fn, void* user = nullptr)
    {
        ui_fn_   = fn;
        ui_user_ = user;
    }
    void SetIoHandler(SetIoFn fn, void* user = nullptr)
    {
        io_fn_   = fn;
        io_user_ = user;
    }
    void SetHostActionHandler(HostActionFn fn, void* user = nullptr)
    {
        act_fn_   = fn;
        act_user_ = user;
    }
    void SetListAppletsHandler(ListAppletFn fn, void* user = nullptr)
    {
        list_fn_   = fn;
        list_user_ = user;
    }
    void SetReadTapeHandler(ReadTapeFn fn, void* user = nullptr)
    {
        tape_fn_   = fn;
        tape_user_ = user;
    }
    void SetStimulusHandler(StimulusFn fn, void* user = nullptr)
    {
        stim_fn_   = fn;
        stim_user_ = user;
    }
    void SetVoctCalHandler(VoctCalFn fn, void* user = nullptr)
    {
        vcal_fn_   = fn;
        vcal_user_ = user;
    }
    void SetDrainMidiHandler(DrainMidiFn fn, void* user = nullptr)
    {
        dmidi_fn_   = fn;
        dmidi_user_ = user;
    }
    void SetSdHandlers(SaveSdFn save_fn, DeleteSdFn del_fn, void* user = nullptr)
    {
        save_sd_fn_   = save_fn;
        save_sd_user_ = user;
        del_sd_fn_    = del_fn;
        del_sd_user_  = user;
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
            case UsbProto::CMD_UI_INPUT:
            {
                if(!ui_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len != 3u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                const uint16_t u_turns
                    = static_cast<uint16_t>(f.payload[0])
                      | static_cast<uint16_t>(static_cast<uint16_t>(f.payload[1]) << 8u);
                const int16_t turns      = static_cast<int16_t>(u_turns);
                const uint8_t btn_action = f.payload[2];
                ui_fn_(turns, btn_action, ui_user_);
                SendOk(f.seq);
                break;
            }
            case UsbProto::CMD_SET_IO:
            {
                if(!io_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len != 11u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                const uint8_t set_mask   = f.payload[0];
                const uint8_t clear_mask = f.payload[1];
                uint16_t      ctrl_u16[4];
                for(size_t i = 0; i < 4u; i++)
                {
                    const size_t off = 2u + i * 2u;
                    ctrl_u16[i]      = static_cast<uint16_t>(f.payload[off])
                                  | static_cast<uint16_t>(
                                      static_cast<uint16_t>(f.payload[off + 1u]) << 8u);
                }
                const uint8_t gate_cmd = f.payload[10];
                io_fn_(set_mask, clear_mask, ctrl_u16, gate_cmd, io_user_);
                SendOk(f.seq);
                break;
            }
            case UsbProto::CMD_HOST_ACTION:
            {
                if(!act_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len != 2u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                if(act_fn_(f.payload[0], f.payload[1], act_user_))
                    SendOk(f.seq);
                else
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                break;
            }
            case UsbProto::CMD_LIST_APPLETS:
            {
                if(!list_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len > 1u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                const uint8_t start_idx = (f.len == 1u) ? f.payload[0] : 0u;
                uint8_t       out[2u + kMaxListEntries * kAppletEntrySize];
                std::memset(out, 0, sizeof(out));

                uint8_t total    = 0u;
                uint8_t returned = 0u;
                for(size_t i = 0; i < kMaxListEntries; i++)
                {
                    const uint8_t idx    = static_cast<uint8_t>(start_idx + i);
                    uint8_t       eflags = 0u;
                    char          ename[22];
                    char          efile[24];
                    std::memset(ename, 0, sizeof(ename));
                    std::memset(efile, 0, sizeof(efile));
                    if(!list_fn_(idx, total, eflags, ename, efile, list_user_))
                        break;
                    const size_t off = 2u + returned * kAppletEntrySize;
                    out[off + 0u]    = idx;
                    out[off + 1u]    = eflags;
                    std::memcpy(out + off + 2u, ename, 21u);
                    out[off + 23u] = '\0';
                    std::memcpy(out + off + 24u, efile, 23u);
                    out[off + 47u] = '\0';
                    returned++;
                }
                out[0] = total;
                out[1] = returned;
                SendOk(f.seq, out, static_cast<uint16_t>(2u + returned * kAppletEntrySize));
                break;
            }
            case UsbProto::CMD_TELEMETRY:
            {
                uint8_t p[kTelemetryBytes];
                std::memset(p, 0, sizeof(p));
                WriteU16(p + 0u, telemetry_.cpu_permille);
                WriteU16(p + 2u, telemetry_.cpu_max_permille);
                p[4] = telemetry_.active_index;
                p[5] = telemetry_.applet_count;
                p[6] = telemetry_.sys_flags;
                p[7] = telemetry_.jack_map_page;
                p[8] = telemetry_.in_patched_mask;
                p[9] = telemetry_.gate_bits;

                size_t off = 10u;
                for(size_t i = 0; i < 4u; i++, off += 4u)
                    WriteF32(p + off, telemetry_.ctrl_raw[i]);
                for(size_t i = 0; i < 4u; i++, off += 4u)
                    WriteF32(p + off, telemetry_.ctrl_norm[i]);
                for(size_t i = 0; i < 4u; i++, off += 4u)
                    WriteF32(p + off, telemetry_.ctrl_mapped[i]);
                for(size_t i = 0; i < 4u; i++, off += 4u)
                    WriteF32(p + off, telemetry_.in_env[i]);
                for(size_t i = 0; i < 4u; i++, off += 4u)
                    WriteF32(p + off, telemetry_.out_peak[i]);
                for(size_t i = 0; i < 2u; i++, off += 4u)
                    WriteF32(p + off, telemetry_.cv_out[i]);
                WriteF32(p + off, telemetry_.bpm);
                off += 4u;

                WriteU32(p + off, telemetry_.midi_rx_count);
                off += 4u;
                p[off + 0u] = telemetry_.last_midi[0];
                p[off + 1u] = telemetry_.last_midi[1];
                p[off + 2u] = telemetry_.last_midi[2];
                p[off + 3u] = telemetry_.clock_running;
                off += 4u;
                std::memcpy(p + off, telemetry_.applet_name, 24u);
                p[off + 23u] = '\0';
                SendOk(f.seq, p, static_cast<uint16_t>(sizeof(p)));
                break;
            }
            case UsbProto::CMD_READ_TAPE:
            {
                if(!tape_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len != 6u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                const uint32_t frames_ago = ReadU32(f.payload + 0u);
                const uint16_t frame_cnt
                    = static_cast<uint16_t>(f.payload[4])
                      | static_cast<uint16_t>(static_cast<uint16_t>(f.payload[5]) << 8u);
                if(frame_cnt == 0u || frame_cnt > 64u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                uint8_t      pcm[UsbProto::kMaxPayload];
                const size_t bytes = tape_fn_(frames_ago, frame_cnt, pcm, sizeof(pcm), tape_user_);
                if(bytes == 0u || bytes > sizeof(pcm))
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                SendOk(f.seq, pcm, static_cast<uint16_t>(bytes));
                break;
            }
            case UsbProto::CMD_SET_STIMULUS:
            {
                if(!stim_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len != 10u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                stim_fn_(
                    f.payload[0], f.payload[1], ReadF32(f.payload + 2u), ReadF32(f.payload + 6u), stim_user_);
                SendOk(f.seq);
                break;
            }
            case UsbProto::CMD_VOCT_CAL:
            {
                if(!vcal_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(f.len < 1u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                uint8_t      resp[64];
                bool         ok    = false;
                const size_t rsize = vcal_fn_(f.payload, f.len, resp, sizeof(resp), ok, vcal_user_);
                if(!ok)
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                else
                    SendOk(f.seq, resp, static_cast<uint16_t>(rsize));
                break;
            }
            case UsbProto::CMD_DRAIN_MIDI:
            {
                if(!dmidi_fn_)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                uint8_t      out[UsbProto::kMaxPayload];
                const size_t n = dmidi_fn_(out, sizeof(out), dmidi_user_);
                SendOk(f.seq, out, static_cast<uint16_t>(n));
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
            case UsbProto::CMD_SAVE_SD:
            {
                if(!save_sd_fn_ || !rx_.IsComplete() || rx_.GetFilename()[0] == '\0')
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                    break;
                }
                if(save_sd_fn_(rx_.GetFilename(), rx_.GetBuffer(), rx_.GetUploadedSize(), save_sd_user_))
                    SendOk(f.seq);
                else
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                break;
            }
            case UsbProto::CMD_DELETE_SD:
            {
                if(!del_sd_fn_ || f.len == 0u || f.len >= 64u)
                {
                    SendErr(f.seq, UsbProto::ERR_BAD_LEN);
                    break;
                }
                char fname[64];
                std::memset(fname, 0, sizeof(fname));
                std::memcpy(fname, f.payload, f.len);
                if(del_sd_fn_(fname, del_sd_user_))
                    SendOk(f.seq);
                else
                    SendErr(f.seq, UsbProto::ERR_BAD_STATE);
                break;
            }
            default:
                SendErr(f.seq, UsbProto::ERR_BAD_CMD);
                break;
        }
    }

    static void WriteU16(uint8_t* dst, uint16_t v)
    {
        dst[0] = static_cast<uint8_t>(v & 0xFFu);
        dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    }

    static void WriteU32(uint8_t* dst, uint32_t v)
    {
        dst[0] = static_cast<uint8_t>(v & 0xFFu);
        dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
        dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
        dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
    }

    static uint32_t ReadU32(const uint8_t* src)
    {
        return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8u)
               | (static_cast<uint32_t>(src[2]) << 16u) | (static_cast<uint32_t>(src[3]) << 24u);
    }

    static void WriteF32(uint8_t* dst, float v)
    {
        uint32_t bits = 0u;
        std::memcpy(&bits, &v, sizeof(bits));
        WriteU32(dst, bits);
    }

    static float ReadF32(const uint8_t* src)
    {
        const uint32_t bits = ReadU32(src);
        float          v    = 0.0f;
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }

    UsbProto::FrameDecoder      decoder_;
    UsbProto::HotUploadReceiver rx_;
    TxFn                        tx_fn_;
    void*                       tx_user_;
    const uint8_t*              oled_fb_;
    MidiInjectFn                midi_fn_;
    void*                       midi_user_;
    UiInputFn                   ui_fn_;
    void*                       ui_user_;
    SetIoFn                     io_fn_;
    void*                       io_user_;
    HostActionFn                act_fn_;
    void*                       act_user_;
    ListAppletFn                list_fn_;
    void*                       list_user_;
    ReadTapeFn                  tape_fn_;
    void*                       tape_user_;
    StimulusFn                  stim_fn_;
    void*                       stim_user_;
    VoctCalFn                   vcal_fn_;
    void*                       vcal_user_;
    DrainMidiFn                 dmidi_fn_;
    void*                       dmidi_user_;
    SaveSdFn                    save_sd_fn_;
    void*                       save_sd_user_;
    DeleteSdFn                  del_sd_fn_;
    void*                       del_sd_user_;
    bool                        run_hot_requested_;
    StatusSnapshot              status_;
    TelemetrySnapshot           telemetry_;
    CrashSnapshot               crash_;
    uint8_t                     tx_buf_[UsbProto::kMaxFrame];
};

} // namespace olearia
