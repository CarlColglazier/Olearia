#include <cmath>
#include <cstdint>
#include <cstring>
#include "olearia_applet.hpp"

namespace
{

constexpr float kTwoPi = 6.28318530718f;

const OleariaHostApi* g_host       = nullptr;
float                 g_sr         = 48000.0f;
float                 g_phase[2]   = {0.0f, 0.5f};
float                 g_start[2]   = {2400.0f, 4800.0f};
float                 g_env        = 0.0f;
uint32_t              g_rng        = 0x2468ACE1u;
uint32_t              g_trig_pulse = 0u;

struct GrainState
{
    float position_norm;
    float density_norm;
    float size_norm;
    float pitch_norm;
};
GrainState g_saved = {0.2f, 0.5f, 0.35f, 0.5f};

float NextRand01()
{
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return static_cast<float>(x & 0xFFFFu) / 65535.0f;
}

bool AppletInit(const OleariaHostApi* host)
{
    g_host       = host;
    g_sr         = host ? host->sample_rate : 48000.0f;
    g_phase[0]   = 0.0f;
    g_phase[1]   = 0.5f;
    g_start[0]   = 2400.0f;
    g_start[1]   = 4800.0f;
    g_env        = 0.0f;
    g_trig_pulse = 0u;
    return true;
}

size_t AppletSaveState(void* dst, size_t max_bytes)
{
    if(!dst || max_bytes < sizeof(GrainState))
        return 0u;
    std::memcpy(dst, &g_saved, sizeof(GrainState));
    return sizeof(GrainState);
}

bool AppletLoadState(const void* src, size_t bytes)
{
    if(!src || bytes < sizeof(GrainState))
        return false;
    std::memcpy(&g_saved, src, sizeof(GrainState));
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    const float pos_norm  = olearia_sdk::Clamp01(frame->ctrl[0]);
    const float spray     = olearia_sdk::Clamp01(frame->ctrl[1]);
    const float size_ms   = olearia_sdk::Lerp(25.0f, 450.0f, olearia_sdk::Clamp01(frame->ctrl[2]));
    const float speed     = olearia_sdk::Lerp(0.5f, 2.0f, olearia_sdk::Clamp01(frame->ctrl[3]));

    g_saved = {pos_norm, spray, olearia_sdk::Clamp01(frame->ctrl[2]), olearia_sdk::Clamp01(frame->ctrl[3])};

    OleariaLivingTapeInfo tape{};
    const bool has_tape = g_host && g_host->get_living_tape && g_host->get_living_tape(&tape);

    const float max_pos_samples = (has_tape && tape.valid_frames > 256u)
                                      ? ((tape.valid_frames < (48000u * 6u))
                                             ? static_cast<float>(tape.valid_frames - 128u)
                                             : (48000.0f * 6.0f))
                                      : 200.0f;
    const float grain_samples = size_ms * 0.001f * g_sr;
    const float phase_inc     = 1.0f / (grain_samples > 64.0f ? grain_samples : 64.0f);
    const float base_delay    = olearia_sdk::Lerp(200.0f, max_pos_samples, pos_norm);

    // Self-slice on unpatched IN 3 transient, or drum-keyed when IN 3 is patched
    if(frame->in_trig[2] != 0u || frame->gate_trig[0] != 0u)
    {
        g_phase[0]   = 0.0f;
        g_start[0]   = base_delay + spray * (NextRand01() - 0.5f) * 24000.0f;
        g_trig_pulse = 10u;
    }

    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    float        block_pk = 0.0f;

    for(size_t i = 0; i < n; i++)
    {
        float out_l = 0.0f;
        float out_r = 0.0f;

        if(has_tape && tape.valid_frames > 16u)
        {
            for(int g = 0; g < 2; g++)
            {
                g_phase[g] += phase_inc;
                if(g_phase[g] >= 1.0f)
                {
                    g_phase[g] -= 1.0f;
                    g_start[g] = base_delay + spray * (NextRand01() - 0.5f) * 24000.0f;
                    if(g == 0)
                        g_trig_pulse = 6u;
                }
                const float win = 0.5f * (1.0f - cosf(kTwoPi * g_phase[g]));
                const float d   = g_start[g] + (1.0f - speed) * (g_phase[g] * grain_samples);
                const float sl  = olearia_sdk::ReadTapeInterpolated(tape, 0u, d);
                const float sr  = olearia_sdk::ReadTapeInterpolated(tape, 1u, d);
                out_l += sl * win * 0.65f;
                out_r += sr * win * 0.65f;
            }
        }
        else
        {
            // Graceful dry passthrough while Living Tape warms up
            out_l = frame->in[0][i];
            out_r = frame->in[1][i];
        }

        frame->out[0][i] = out_l;
        frame->out[1][i] = out_r;
        frame->out[2][i] = frame->in[0][i];
        frame->out[3][i] = frame->in[1][i];

        const float a = fabsf(out_l) + fabsf(out_r);
        if(a > block_pk)
            block_pk = a;
    }

    const float tgt = olearia_sdk::Clamp01(block_pk * 0.5f);
    g_env += (tgt > g_env ? 0.2f : 0.02f) * (tgt - g_env);

    frame->cv_out[0] = g_env;
    frame->cv_out[1] = g_phase[0];
    if(g_trig_pulse > 0u)
    {
        frame->gate_out = 1u;
        g_trig_pulse--;
    }
    else
    {
        frame->gate_out = 0u;
    }
}

void AppletDraw(const OleariaHostApi* host)
{
    host->oled_clear();
    host->oled_rect(0, 0, OLEARIA_OLED_WIDTH, 11, true, true);
    host->oled_text(2, 2, "TAPE GRAIN", OLEARIA_FONT_SMALL, false);

    // Tape spool bar frame
    host->oled_rect(6, 20, 116, 18, true, false);

    OleariaLivingTapeInfo tape{};
    if(host->get_living_tape && host->get_living_tape(&tape) && tape.capacity_frames > 0u)
    {
        const int fill_w = static_cast<int>(
            (static_cast<float>(tape.valid_frames) / static_cast<float>(tape.capacity_frames)) * 112.0f);
        if(fill_w > 0)
            host->oled_rect(8, 22, fill_w, 4, true, true);
    }

    // Two grain window cursors inside spool bar
    const int gx0 = 8 + static_cast<int>(olearia_sdk::Clamp01(g_phase[0]) * 110.0f);
    const int gx1 = 8 + static_cast<int>(olearia_sdk::Clamp01(g_phase[1]) * 110.0f);
    host->oled_line(gx0, 27, gx0, 36, true);
    host->oled_line(gx1, 29, gx1, 36, true);

    host->oled_text(6, 46, "I3:SLICE G1:TRIG", OLEARIA_FONT_SMALL, true);
    host->oled_rect(6, 56, 116, 4, true, false);
    const int ew = static_cast<int>(olearia_sdk::Clamp01(g_env) * 114.0f);
    if(ew > 0)
        host->oled_rect(7, 57, ew, 2, true, true);
}

} // namespace

OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("TapeGrain", "Olearia")
        .Param(0, "Pos", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.2f)
        .Param(1, "Spray", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.35f)
        .Param(2, "Size", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_MS, 25.0f, 450.0f, 0.35f)
        .Param(3, "Speed", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 50.0f, 200.0f, 0.33f)
        .Jack(OLEARIA_JACK_IN1, "Tape L")
        .Jack(OLEARIA_JACK_IN2, "Tape R")
        .Jack(OLEARIA_JACK_IN3, "Slice")
        .Jack(OLEARIA_JACK_OUT1, "GrainL")
        .Jack(OLEARIA_JACK_OUT2, "GrainR")
        .Jack(OLEARIA_JACK_OUT3, "Dry L")
        .Jack(OLEARIA_JACK_OUT4, "Dry R")
        .Jack(OLEARIA_JACK_GATE_IN1, "Trig")
        .Jack(OLEARIA_JACK_CV_OUT1, "Env")
        .Jack(OLEARIA_JACK_CV_OUT2, "Phase")
        .Jack(OLEARIA_JACK_GATE_OUT, "Grain")
        .Flags(OLEARIA_FLAG_USES_LIVING_TAPE | OLEARIA_FLAG_CASCADE_AWARE
               | OLEARIA_FLAG_OWNS_CV_OUT_1 | OLEARIA_FLAG_OWNS_CV_OUT_2
               | OLEARIA_FLAG_OWNS_GATE_OUT)
        .Build(),
    AppletInit,
    AppletProcess,
    AppletDraw,
    nullptr,
    nullptr,
    AppletSaveState,
    AppletLoadState)
