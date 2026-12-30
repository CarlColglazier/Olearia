#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "host/Crc32.hpp"

namespace olearia
{

/**
 * @brief Zero-heap, WebSerial-friendly framed binary protocol for USB-CDC.
 *
 * Frame layout (little-endian):
 *   [0]     'O' (0x4F)
 *   [1]     'U' (0x55)
 *   [2]     cmd (uint8_t)
 *   [3]     seq (uint8_t)
 *   [4..5]  len (uint16_t, 0..kMaxPayload)
 *   [6..6+len-1]  payload
 *   [6+len..9+len] crc32 (uint32_t, IEEE CRC-32 over bytes [2..6+len-1])
 *
 * Identical wire format works from Python (`tools/olearia_usb.py`) and
 * browser WebSerial (`navigator.serial` + `DataView`).
 */
namespace UsbProto
{
    static constexpr uint8_t  kMagic0     = 0x4Fu; // 'O'
    static constexpr uint8_t  kMagic1     = 0x55u; // 'U'
    static constexpr uint8_t  kVersion    = 1u;
    static constexpr size_t   kHeaderLen  = 6u;
    static constexpr size_t   kCrcLen     = 4u;
    static constexpr size_t   kMaxPayload = 512u;
    static constexpr size_t   kMaxFrame   = kHeaderLen + kMaxPayload + kCrcLen;

    enum Cmd : uint8_t
    {
        CMD_PING         = 0x01u,
        CMD_STATUS       = 0x02u,
        CMD_GET_CRASH    = 0x03u,
        CMD_GET_OLED     = 0x04u,
        CMD_INJECT_MIDI  = 0x05u,
        CMD_UPLOAD_BEGIN = 0x10u,
        CMD_UPLOAD_CHUNK = 0x11u,
        CMD_UPLOAD_END   = 0x12u,
        CMD_RUN_HOT      = 0x13u,
        RESP_OK          = 0x80u,
        RESP_ERR         = 0x81u,
    };

    enum Err : uint8_t
    {
        ERR_BAD_CMD   = 1u,
        ERR_BAD_STATE = 2u,
        ERR_TOO_LARGE = 3u,
        ERR_BAD_CRC   = 4u,
        ERR_BAD_LEN   = 5u,
    };

    struct Frame
    {
        uint8_t  cmd;
        uint8_t  seq;
        uint16_t len;
        uint8_t  payload[kMaxPayload];
    };

    /** Encode a frame into dst (must hold at least kHeaderLen + len + kCrcLen bytes). */
    inline size_t EncodeFrame(uint8_t        cmd,
                              uint8_t        seq,
                              const uint8_t* payload,
                              uint16_t       len,
                              uint8_t*       dst,
                              size_t         dst_cap)
    {
        if(len > kMaxPayload || dst_cap < (kHeaderLen + len + kCrcLen))
            return 0u;

        dst[0] = kMagic0;
        dst[1] = kMagic1;
        dst[2] = cmd;
        dst[3] = seq;
        dst[4] = static_cast<uint8_t>(len & 0xFFu);
        dst[5] = static_cast<uint8_t>((len >> 8u) & 0xFFu);
        if(len > 0u && payload)
            std::memcpy(dst + kHeaderLen, payload, len);

        const uint32_t crc = ComputeCrc32(dst + 2u, 4u + len);
        const size_t   off = kHeaderLen + len;
        dst[off + 0u]      = static_cast<uint8_t>(crc & 0xFFu);
        dst[off + 1u]      = static_cast<uint8_t>((crc >> 8u) & 0xFFu);
        dst[off + 2u]      = static_cast<uint8_t>((crc >> 16u) & 0xFFu);
        dst[off + 3u]      = static_cast<uint8_t>((crc >> 24u) & 0xFFu);
        return off + kCrcLen;
    }

    /** Byte-by-byte streaming frame decoder with zero heap allocation. */
    class FrameDecoder
    {
      public:
        FrameDecoder() { Reset(); }

        void Reset()
        {
            state_    = State::WAIT_M0;
            pos_      = 0u;
            len_      = 0u;
            bad_crc_  = 0u;
            bad_len_  = 0u;
        }

        uint32_t GetBadCrcCount() const { return bad_crc_; }
        uint32_t GetBadLenCount() const { return bad_len_; }

        /** Feed one byte; returns true when a valid CRC-verified frame is written to out. */
        bool FeedByte(uint8_t b, Frame& out)
        {
            switch(state_)
            {
                case State::WAIT_M0:
                    if(b == kMagic0)
                        state_ = State::WAIT_M1;
                    return false;

                case State::WAIT_M1:
                    if(b == kMagic1)
                    {
                        pos_   = 0u;
                        state_ = State::READ_HDR;
                    }
                    else if(b != kMagic0)
                    {
                        state_ = State::WAIT_M0;
                    }
                    return false;

                case State::READ_HDR:
                    buf_[pos_++] = b;
                    if(pos_ == 4u)
                    {
                        len_ = static_cast<uint16_t>(buf_[2])
                               | static_cast<uint16_t>(static_cast<uint16_t>(buf_[3]) << 8u);
                        if(len_ > kMaxPayload)
                        {
                            bad_len_++;
                            state_ = State::WAIT_M0;
                            return false;
                        }
                        state_ = State::READ_BODY_CRC;
                    }
                    return false;

                case State::READ_BODY_CRC:
                    buf_[pos_++] = b;
                    if(pos_ == static_cast<size_t>(4u + len_ + kCrcLen))
                    {
                        const size_t   crc_off  = 4u + len_;
                        const uint32_t expected = static_cast<uint32_t>(buf_[crc_off])
                                                  | (static_cast<uint32_t>(buf_[crc_off + 1u]) << 8u)
                                                  | (static_cast<uint32_t>(buf_[crc_off + 2u]) << 16u)
                                                  | (static_cast<uint32_t>(buf_[crc_off + 3u]) << 24u);
                        const uint32_t actual = ComputeCrc32(buf_, crc_off);
                        state_                = State::WAIT_M0;
                        if(actual != expected)
                        {
                            bad_crc_++;
                            return false;
                        }
                        out.cmd = buf_[0];
                        out.seq = buf_[1];
                        out.len = len_;
                        if(len_ > 0u)
                            std::memcpy(out.payload, buf_ + 4u, len_);
                        return true;
                    }
                    return false;
            }
            state_ = State::WAIT_M0;
            return false;
        }

      private:
        enum class State : uint8_t
        {
            WAIT_M0 = 0,
            WAIT_M1,
            READ_HDR,
            READ_BODY_CRC,
        };

        State    state_;
        size_t   pos_;
        uint16_t len_;
        uint32_t bad_crc_;
        uint32_t bad_len_;
        uint8_t  buf_[4u + kMaxPayload + kCrcLen];
    };

    /** Stateful chunked .olr upload receiver targeting the SDRAM Hot Bank buffer. */
    class HotUploadReceiver
    {
      public:
        HotUploadReceiver(uint8_t* dst, size_t cap)
        : dst_(dst), cap_(cap), active_(false), expected_size_(0u), expected_crc_(0u), received_(0u)
        {
        }

        uint8_t HandleCommand(const Frame& f)
        {
            if(f.cmd == CMD_UPLOAD_BEGIN)
            {
                if(f.len < 8u)
                    return ERR_BAD_LEN;
                const uint32_t sz = static_cast<uint32_t>(f.payload[0])
                                    | (static_cast<uint32_t>(f.payload[1]) << 8u)
                                    | (static_cast<uint32_t>(f.payload[2]) << 16u)
                                    | (static_cast<uint32_t>(f.payload[3]) << 24u);
                const uint32_t crc = static_cast<uint32_t>(f.payload[4])
                                     | (static_cast<uint32_t>(f.payload[5]) << 8u)
                                     | (static_cast<uint32_t>(f.payload[6]) << 16u)
                                     | (static_cast<uint32_t>(f.payload[7]) << 24u);
                if(!dst_ || sz == 0u || sz > cap_)
                    return ERR_TOO_LARGE;
                expected_size_ = sz;
                expected_crc_  = crc;
                received_      = 0u;
                active_        = true;
                return 0u;
            }
            if(f.cmd == CMD_UPLOAD_CHUNK)
            {
                if(!active_)
                    return ERR_BAD_STATE;
                if(f.len < 4u)
                    return ERR_BAD_LEN;
                const uint32_t off = static_cast<uint32_t>(f.payload[0])
                                     | (static_cast<uint32_t>(f.payload[1]) << 8u)
                                     | (static_cast<uint32_t>(f.payload[2]) << 16u)
                                     | (static_cast<uint32_t>(f.payload[3]) << 24u);
                const size_t data_len = static_cast<size_t>(f.len - 4u);
                if(off + data_len > expected_size_)
                    return ERR_TOO_LARGE;
                std::memcpy(dst_ + off, f.payload + 4u, data_len);
                if(off + data_len > received_)
                    received_ = off + data_len;
                return 0u;
            }
            if(f.cmd == CMD_UPLOAD_END)
            {
                if(!active_)
                    return ERR_BAD_STATE;
                active_ = false;
                if(received_ != expected_size_)
                    return ERR_BAD_LEN;
                const uint32_t actual = ComputeCrc32(dst_, expected_size_);
                if(actual != expected_crc_)
                    return ERR_BAD_CRC;
                return 0u;
            }
            return ERR_BAD_CMD;
        }

        bool   IsComplete() const { return !active_ && expected_size_ > 0u && received_ == expected_size_; }
        size_t GetUploadedSize() const { return received_; }

      private:
        uint8_t* dst_;
        size_t   cap_;
        bool     active_;
        uint32_t expected_size_;
        uint32_t expected_crc_;
        size_t   received_;
    };

} // namespace UsbProto
} // namespace olearia
