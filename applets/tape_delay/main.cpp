#include <cmath>
#include <cstdint>
#include "olearia_applet.hpp"

namespace
{

// 16 seconds per stereo channel @ 48 kHz (768,000 samples * 4B * 2 = ~6.14 MiB SDRAM)
constexpr size_t kMaxDelaySamples = 48000u * 16u;
constexpr float  kTwoPi           = 6.28318530718f;

float*   g_buf_l       = nullptr;
float*   g_buf_r       = nullptr;
uint32_t g_write_idx   = 0u;
float    g_sr          = 48000.0f;
float    g_lp_l        = 0.0f;
float    g_lp_r        = 0.0f;
float    g_hp_in_l     = 0.0f;
float    g_hp_in_r     = 0.0f;
float    g_hp_out_l    = 0.0f;
float    g_hp_out_r    = 0.0f;
float    g_wow_ph      = 0.0f;
float    g_flut_ph     = 0.0f;
float    g_delay_sm    = 14400.0f;
float    g_ext_blend   = 0.0f; // smooth crossfade to external IN 3-4 analog insert
float    g_env_out     = 0.0f;
bool     g_midi_freeze = false;

/** Warm asymmetric tape saturation bounded smoothly inside (-1, +1). */
inline float TapeSat(float x)
{
    const float biased = x + 0.02f * x * x;
    return biased / (1.0f + 0.42f * fabsf(biased));
}

/** C1-continuous soft-clipper: exact unity below 0.60, strictly < 0.94 on (-inf, +inf). */
inline float SoftClip94(float x)
{
    const float ax = fabsf(x);
    if(ax <= 0.60f)
        return x;
    const float ex = ax - 0.60f;
    const float y  = 0.60f + 0.34f * (ex / (0.34f + ex));
    return x >= 0.0f ? y : -y;
}

inline float ReadInterp(const float* buf, uint32_t write_idx, float delay_samples)
{
    const float max_d = static_cast<float>(kMaxDelaySamples - 4u);
    if(delay_samples < 2.0f)
        delay_samples = 2.0f;
    if(delay_samples > max_d)
        delay_samples = max_d;

    const uint32_t d_int = static_cast<uint32_t>(delay_samples);
    const float    frac  = delay_samples - static_cast<float>(d_int);
    const uint32_t i0    = (write_idx + kMaxDelaySamples - d_int) % kMaxDelaySamples;
    const uint32_t i1    = (i0 == 0u) ? (kMaxDelaySamples - 1u) : (i0 - 1u);
    return buf[i0] + frac * (buf[i1] - buf[i0]);
}

bool AppletInit(const OleariaHostApi* host)
{
    g_sr    = (host && host->sample_rate > 1000.0f) ? host->sample_rate : 48000.0f;
    g_buf_l = static_cast<float*>(host->sdram_alloc(kMaxDelaySamples * sizeof(float), 32));
    g_buf_r = static_cast<float*>(host->sdram_alloc(kMaxDelaySamples * sizeof(float), 32));
    if(!g_buf_l || !g_buf_r)
        return false;

    g_write_idx   = 0u;
    g_lp_l        = 0.0f;
    g_lp_r        = 0.0f;
    g_hp_in_l     = 0.0f;
    g_hp_in_r     = 0.0f;
    g_hp_out_l    = 0.0f;
    g_hp_out_r    = 0.0f;
    g_wow_ph      = 0.0f;
    g_flut_ph     = 0.0f;
    g_delay_sm    = 14400.0f;
    g_ext_blend   = 0.0f;
    g_env_out     = 0.0f;
    g_midi_freeze = false;
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    if(!g_buf_l || !g_buf_r)
        return;

    // Optional MIDI CC 64 sustain freeze
    for(uint32_t m = 0u; m < frame->midi_count; m++)
    {
        const OleariaMidiEvent& ev = frame->midi_events[m];
        if((ev.status & 0xF0u) == 0xB0u && ev.data1 == 64u)
            g_midi_freeze = (ev.data2 >= 64u);
    }

    // Pure knob-per-function controls (no hidden encoder sub-modes)
    const float time_ms   = olearia_sdk::ExpMap(frame->ctrl[0], 18.0f, 8000.0f);
    const float fb_knob   = olearia_sdk::Clamp01(frame->ctrl[1]) * 0.96f;
    const float tone_norm = olearia_sdk::Clamp01(frame->ctrl[2]);
    const float mix       = olearia_sdk::Clamp01(frame->ctrl[3]);

    const bool frozen = (frame->gate_in[0] != 0u) || g_midi_freeze;

    float       target_d = time_ms * 0.001f * g_sr;
    const float max_d    = static_cast<float>(kMaxDelaySamples - 64u);
    if(target_d > max_d)
        target_d = max_d;

    // Tone controls both LPF head roll-off and wow/flutter character
    const float lp_coeff  = olearia_sdk::ExpMap(tone_norm, 0.04f, 0.88f);
    const float wow_depth = 8.0f + (1.0f - tone_norm) * 34.0f;
    const float wow_inc   = 0.55f / g_sr;
    const float flut_inc  = 5.80f / g_sr;

    // Cascade Jack-Sense: detect physical cables on IN 2 (stereo R) and IN 3-4 (analog feedback loop)
    const bool  in2_patched = (frame->in_patched_mask & 0x02u) != 0u;
    const bool  in3_patched = (frame->in_patched_mask & 0x04u) != 0u;
    const bool  in4_patched = (frame->in_patched_mask & 0x08u) != 0u;
    const float ext_target  = in3_patched ? 1.0f : 0.0f;

    const size_t n  = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    float        pk = 0.0f;

    for(size_t i = 0; i < n; i++)
    {
        // Smooth varispeed tape head slewing
        g_delay_sm += 0.0008f * (target_d - g_delay_sm);
        g_ext_blend += 0.004f * (ext_target - g_ext_blend);

        g_wow_ph += wow_inc;
        if(g_wow_ph >= 1.0f)
            g_wow_ph -= 1.0f;
        g_flut_ph += flut_inc;
        if(g_flut_ph >= 1.0f)
            g_flut_ph -= 1.0f;

        const float mod_l = sinf(kTwoPi * g_wow_ph) * wow_depth
                            + sinf(kTwoPi * g_flut_ph) * (wow_depth * 0.14f);
        const float mod_r = cosf(kTwoPi * g_wow_ph) * wow_depth
                            - sinf(kTwoPi * g_flut_ph) * (wow_depth * 0.14f);

        const float dl = ReadInterp(g_buf_l, g_write_idx, g_delay_sm + mod_l);
        const float dr = ReadInterp(g_buf_r, g_write_idx, g_delay_sm * 1.0025f + mod_r);

        // Tape tone: ~75 Hz head HPF (prevents mud/DC accumulation) + variable LPF
        constexpr float kHpR = 0.990f;
        g_hp_out_l           = dl - g_hp_in_l + kHpR * g_hp_out_l;
        g_hp_in_l            = dl;
        g_hp_out_r           = dr - g_hp_in_r + kHpR * g_hp_out_r;
        g_hp_in_r            = dr;

        g_lp_l += lp_coeff * (g_hp_out_l - g_lp_l);
        g_lp_r += lp_coeff * (g_hp_out_r - g_lp_r);

        const float in_l = frame->in[0][i];
        const float in_r = in2_patched ? frame->in[1][i] : in_l;

        // Cross-coupled ping-pong tank internally; auto-switches to IN 3-4 when patched
        const float ext_in_l = frame->in[2][i];
        const float ext_in_r = in4_patched ? frame->in[3][i] : ext_in_l;
        const float ret_l    = olearia_sdk::Lerp(g_lp_r, ext_in_r, g_ext_blend);
        const float ret_r    = olearia_sdk::Lerp(g_lp_l, ext_in_l, g_ext_blend);

        if(frozen)
        {
            g_buf_l[g_write_idx] = dl;
            g_buf_r[g_write_idx] = dr;
        }
        else
        {
            g_buf_l[g_write_idx] = TapeSat(in_l + ret_l * fb_knob);
            g_buf_r[g_write_idx] = TapeSat(in_r + ret_r * fb_knob);
        }

        g_write_idx++;
        if(g_write_idx >= kMaxDelaySamples)
            g_write_idx = 0u;

        const float out_l = SoftClip94(olearia_sdk::Lerp(in_l, g_lp_l, mix));
        const float out_r = SoftClip94(olearia_sdk::Lerp(in_r, g_lp_r, mix));

        frame->out[0][i] = out_l;
        frame->out[1][i] = out_r;
        // Permanent raw tape head send on OUT 3-4 for external Eurorack insert loops
        frame->out[2][i] = SoftClip94(g_lp_l);
        frame->out[3][i] = SoftClip94(g_lp_r);

        const float a = 0.5f * (fabsf(g_lp_l) + fabsf(g_lp_r));
        if(a > pk)
            pk = a;
    }

    const float tgt = olearia_sdk::Clamp01(pk);
    g_env_out += (tgt > g_env_out ? 0.25f : 0.03f) * (tgt - g_env_out);

    frame->cv_out[0] = g_env_out;
    frame->cv_out[1] = olearia_sdk::Clamp01(0.5f + 0.5f * sinf(kTwoPi * g_wow_ph));
    frame->gate_out  = frame->clock.tick_quarter;
}

} // namespace

// Uses default 4-bar Host HUD (draw = nullptr, on_encoder = nullptr) so Time/Fdbk/Tone/Mix
// show live ms/% readouts and the encoder stays 100% dedicated to menu navigation.
OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("TapeDelay", "Olearia")
        .Param(0, "Time", OLEARIA_CURVE_EXP, OLEARIA_UNIT_MS, 18.0f, 8000.0f, 0.35f)
        .Param(1, "Fdbk", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 96.0f, 0.48f)
        .Param(2, "Tone", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.62f)
        .Param(3, "Mix", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.45f)
        .Jack(OLEARIA_JACK_IN1, "In L")
        .Jack(OLEARIA_JACK_IN2, "In R")
        .Jack(OLEARIA_JACK_IN3, "FbRetL")
        .Jack(OLEARIA_JACK_IN4, "FbRetR")
        .Jack(OLEARIA_JACK_OUT1, "Out L")
        .Jack(OLEARIA_JACK_OUT2, "Out R")
        .Jack(OLEARIA_JACK_OUT3, "FbSndL")
        .Jack(OLEARIA_JACK_OUT4, "FbSndR")
        .Jack(OLEARIA_JACK_GATE_IN1, "Freeze")
        .Jack(OLEARIA_JACK_CV_OUT1, "Env")
        .Jack(OLEARIA_JACK_CV_OUT2, "Wow")
        .Jack(OLEARIA_JACK_GATE_OUT, "Clk")
        .Flags(OLEARIA_FLAG_CASCADE_AWARE | OLEARIA_FLAG_OWNS_CV_OUT_1
               | OLEARIA_FLAG_OWNS_CV_OUT_2 | OLEARIA_FLAG_OWNS_GATE_OUT)
        .Build(),
    AppletInit,
    AppletProcess,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr)
