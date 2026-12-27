#pragma once

#include <cstddef>
#include <cstdint>
#include "olearia_sdk.h"

namespace olearia_sdk
{

/**
 * @brief Header-only compatibility shim mapping common libDaisy DaisyPatch
 *        idioms onto OleariaAudioFrame / OleariaHostApi.
 *
 * Lets existing DaisyPatch sketches port into .olr applets with minimal
 * rewrites to their AudioCallback and control-reading logic.
 */
struct PatchCompat
{
    enum Ctrl
    {
        CTRL_1 = 0,
        CTRL_2 = 1,
        CTRL_3 = 2,
        CTRL_4 = 3,
    };

    enum GateIn
    {
        GATE_IN_1 = 0,
        GATE_IN_2 = 1,
    };

    struct ControlProxy
    {
        float value = 0.0f;
        void  Process() {}
        float Value() const { return value; }
        float GetRawFloat() const { return value; }
    };

    struct GateInProxy
    {
        bool state = false;
        bool trig  = false;
        bool State() const { return state; }
        bool Trig() const { return trig; }
    };

    struct GateOutProxy
    {
        uint8_t* target = nullptr;
        void     Write(bool on)
        {
            if(target)
                *target = on ? 1u : 0u;
        }
    };

    struct DacProxy
    {
        enum class Channel
        {
            ONE = 0,
            TWO = 1,
            BOTH,
        };

        float* cv = nullptr;

        void WriteValue(Channel ch, uint16_t raw12)
        {
            if(!cv)
                return;
            float norm = static_cast<float>(raw12) / 4095.0f;
            if(norm < 0.0f)
                norm = 0.0f;
            if(norm > 1.0f)
                norm = 1.0f;
            if(ch == Channel::ONE)
                cv[0] = norm;
            else if(ch == Channel::TWO)
                cv[1] = norm;
            else
            {
                cv[0] = norm;
                cv[1] = norm;
            }
        }
    };

    struct SeedProxy
    {
        DacProxy dac;
    };

    struct EncoderProxy
    {
        int32_t pending_inc = 0;
        bool    pending_btn = false;

        int32_t Increment()
        {
            const int32_t inc = pending_inc;
            pending_inc       = 0;
            return inc;
        }
        bool RisingEdge()
        {
            const bool b = pending_btn;
            pending_btn  = false;
            return b;
        }
    };

    ControlProxy controls[OLEARIA_NUM_CTRLS];
    GateInProxy  gate_input[OLEARIA_NUM_GATES_IN];
    GateOutProxy gate_output;
    SeedProxy    seed;
    EncoderProxy encoder;

    const OleariaHostApi* host        = nullptr;
    float                 sample_rate = 48000.0f;

    void Init(const OleariaHostApi* api)
    {
        host        = api;
        sample_rate = (api && api->sample_rate > 0.0f) ? api->sample_rate : 48000.0f;
    }

    /** Bind current audio block frame before running ported DSP code. */
    void BeginBlock(OleariaAudioFrame* frame)
    {
        if(!frame)
            return;
        for(size_t i = 0; i < OLEARIA_NUM_CTRLS; i++)
            controls[i].value = frame->ctrl[i];
        for(size_t i = 0; i < OLEARIA_NUM_GATES_IN; i++)
        {
            gate_input[i].state = frame->gate_in[i] != 0u;
            gate_input[i].trig  = frame->gate_trig[i] != 0u;
        }
        gate_output.target = &frame->gate_out;
        seed.dac.cv        = frame->cv_out;
    }

    /** Feed Olearia encoder callback events into the DaisyPatch encoder proxy. */
    void OnEncoder(int32_t delta, bool button_pressed)
    {
        encoder.pending_inc += delta;
        if(button_pressed)
            encoder.pending_btn = true;
    }

    void  ProcessAllControls() {}
    void  ProcessAnalogControls() {}
    void  ProcessDigitalControls() {}
    float GetKnobValue(Ctrl c) const { return controls[static_cast<size_t>(c)].value; }
    float AudioSampleRate() const { return sample_rate; }
};

} // namespace olearia_sdk
