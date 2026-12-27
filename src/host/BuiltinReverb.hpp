#pragma once

#include <cstdint>
#include "olearia_sdk.h"
#include "host/ReverbCore.hpp"

namespace olearia
{

/**
 * @brief Built-in fallback Reverb applet sharing ReverbCore directly with reverb.olr.
 */
class BuiltinReverb
{
  public:
    static const OleariaAppletHeader* GetHeader()
    {
        static constexpr OleariaAppletMeta kMeta = olearia_dsp::ReverbCore::MakeMeta("Reverb");
        static const OleariaAppletHeader   header = {
            {
                OLEARIA_MAGIC,
                OLEARIA_ABI_VERSION,
                static_cast<uint32_t>(sizeof(OleariaAppletHeader)),
                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
            },
            kMeta,
            &Init,
            &Process,
            nullptr,
            nullptr,
            &Deinit,
            nullptr,
            nullptr
        };
        return &header;
    }

  private:
    static olearia_dsp::ReverbCore& Core()
    {
        static olearia_dsp::ReverbCore s;
        return s;
    }

    static bool Init(const OleariaHostApi* host) { return Core().Init(host); }
    static void Process(OleariaAudioFrame* frame) { Core().Process(frame); }
    static void Deinit() { Core().Deinit(); }
};

/**
 * @brief Zero-DSP Safe Passthrough fallback used if CrashGuard detects a boot loop.
 */
class SafePassthrough
{
  public:
    static const OleariaAppletHeader* GetHeader()
    {
        static constexpr OleariaAppletMeta kMeta
            = olearia_sdk::MetaBuilder("Safe Thru", "Olearia")
                  .Param(0, "Gain 1", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 1.0f)
                  .Param(1, "Gain 2", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 1.0f)
                  .Param(2, "Gain 3", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 1.0f)
                  .Param(3, "Gain 4", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 1.0f)
                  .Jack(OLEARIA_JACK_IN1, "In 1")
                  .Jack(OLEARIA_JACK_IN2, "In 2")
                  .Jack(OLEARIA_JACK_IN3, "In 3")
                  .Jack(OLEARIA_JACK_IN4, "In 4")
                  .Jack(OLEARIA_JACK_OUT1, "Out 1")
                  .Jack(OLEARIA_JACK_OUT2, "Out 2")
                  .Jack(OLEARIA_JACK_OUT3, "Out 3")
                  .Jack(OLEARIA_JACK_OUT4, "Out 4")
                  .Build();
        static const OleariaAppletHeader header = {
            {
                OLEARIA_MAGIC,
                OLEARIA_ABI_VERSION,
                static_cast<uint32_t>(sizeof(OleariaAppletHeader)),
                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
            },
            kMeta,
            &Init,
            &Process,
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            nullptr
        };
        return &header;
    }

  private:
    static bool Init(const OleariaHostApi*) { return true; }
    static void Process(OleariaAudioFrame* frame)
    {
        const size_t n = frame->size > OLEARIA_MAX_BLOCK_SIZE
                             ? OLEARIA_MAX_BLOCK_SIZE
                             : frame->size;
        for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
        {
            const float g = olearia_sdk::Clamp01(frame->ctrl[ch]);
            for(size_t i = 0; i < n; i++)
            {
                frame->out[ch][i] = frame->in[ch][i] * g;
            }
        }
    }
};

} // namespace olearia
