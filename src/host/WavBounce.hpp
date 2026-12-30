#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include "olearia_sdk.h"

namespace olearia
{

/**
 * @brief Zero-heap RIFF/WAVE 16-bit PCM encoder for retroactive 4-channel
 *        Living Tape export to MicroSD (0:/captures/take_NNN.wav).
 */
namespace WavBounce
{
    static constexpr size_t   kWavHeaderBytes = 44u;
    static constexpr uint16_t kChannels       = OLEARIA_LIVING_TAPE_CH; // 4
    static constexpr uint16_t kBitsPerSample  = 16u;
    static constexpr uint16_t kBytesPerSample = kBitsPerSample / 8u;
    static constexpr uint16_t kBlockAlign     = kChannels * kBytesPerSample; // 8 B/frame

    inline void WriteU16Le(uint8_t* dst, uint16_t v)
    {
        dst[0] = static_cast<uint8_t>(v & 0xFFu);
        dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    }

    inline void WriteU32Le(uint8_t* dst, uint32_t v)
    {
        dst[0] = static_cast<uint8_t>(v & 0xFFu);
        dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
        dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
        dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
    }

    /** Write 44-byte 4-channel 16-bit PCM RIFF/WAVE header into dst[0..43]. */
    inline size_t EncodeHeader(uint8_t* dst, uint32_t num_frames, uint32_t sample_rate_hz)
    {
        const uint32_t data_bytes = num_frames * static_cast<uint32_t>(kBlockAlign);
        const uint32_t byte_rate  = sample_rate_hz * static_cast<uint32_t>(kBlockAlign);

        dst[0] = 'R';
        dst[1] = 'I';
        dst[2] = 'F';
        dst[3] = 'F';
        WriteU32Le(dst + 4u, 36u + data_bytes);
        dst[8]  = 'W';
        dst[9]  = 'A';
        dst[10] = 'V';
        dst[11] = 'E';
        dst[12] = 'f';
        dst[13] = 'm';
        dst[14] = 't';
        dst[15] = ' ';
        WriteU32Le(dst + 16u, 16u);
        WriteU16Le(dst + 20u, 1u); // PCM
        WriteU16Le(dst + 22u, kChannels);
        WriteU32Le(dst + 24u, sample_rate_hz);
        WriteU32Le(dst + 28u, byte_rate);
        WriteU16Le(dst + 32u, kBlockAlign);
        WriteU16Le(dst + 34u, kBitsPerSample);
        dst[36] = 'd';
        dst[37] = 'a';
        dst[38] = 't';
        dst[39] = 'a';
        WriteU32Le(dst + 40u, data_bytes);
        return kWavHeaderBytes;
    }

    inline int16_t FloatToPcm16(float x)
    {
        if(!std::isfinite(x))
            return 0;
        if(x > 1.0f)
            x = 1.0f;
        if(x < -1.0f)
            x = -1.0f;
        const float scaled = x * 32767.0f;
        return static_cast<int16_t>(scaled >= 0.0f ? (scaled + 0.5f) : (scaled - 0.5f));
    }

    /**
     * @brief Encode a chronological slice [frame_offset .. frame_offset + chunk_frames)
     *        from the planar Living Tape ring buffer into interleaved 4-ch PCM16 bytes.
     *
     * @return Number of bytes written to dst (chunk_frames * 8).
     */
    inline size_t EncodeTapeChunkPcm16(const OleariaLivingTapeInfo& tape,
                                       uint32_t                     frame_offset,
                                       uint32_t                     chunk_frames,
                                       uint8_t*                     dst)
    {
        if(!dst || !tape.channels || tape.capacity_frames == 0u || tape.valid_frames == 0u)
            return 0u;

        const uint32_t cap   = tape.capacity_frames;
        const uint32_t valid = tape.valid_frames <= cap ? tape.valid_frames : cap;
        if(frame_offset >= valid)
            return 0u;
        if(frame_offset + chunk_frames > valid)
            chunk_frames = valid - frame_offset;

        const uint32_t oldest = (tape.write_head + cap - valid) % cap;
        uint32_t       idx    = (oldest + frame_offset) % cap;
        size_t         out    = 0u;

        for(uint32_t f = 0u; f < chunk_frames; f++)
        {
            for(uint32_t c = 0u; c < kChannels; c++)
            {
                const float   s   = tape.channels[c] ? tape.channels[c][idx] : 0.0f;
                const uint16_t u16 = static_cast<uint16_t>(FloatToPcm16(s));
                dst[out++]        = static_cast<uint8_t>(u16 & 0xFFu);
                dst[out++]        = static_cast<uint8_t>((u16 >> 8u) & 0xFFu);
            }
            idx++;
            if(idx >= cap)
                idx = 0u;
        }
        return out;
    }

} // namespace WavBounce
} // namespace olearia
