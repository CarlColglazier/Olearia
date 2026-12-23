#pragma once

#include <cstddef>
#include "daisy_patch.h"

namespace olearia
{

static constexpr size_t kAudioBlockSize = 16;
static constexpr size_t kMaxBlockSize   = 48;

inline float Clamp01(float x)
{
    if(x < 0.0f)
        return 0.0f;
    if(x > 1.0f)
        return 1.0f;
    return x;
}

class Applet
{
  public:
    virtual ~Applet() = default;

    virtual const char* Name() const = 0;
    virtual void        Init(float sample_rate) = 0;
    virtual void        OnSelect() {}
    virtual void        ProcessAudio(daisy::DaisyPatch&               patch,
                                     daisy::AudioHandle::InputBuffer  in,
                                     daisy::AudioHandle::OutputBuffer out,
                                     size_t                           size)
        = 0;
};

} // namespace olearia
