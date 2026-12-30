#include <cmath>
#include <cstdint>
#include <cstring>
#include "olearia_applet.hpp"

namespace
{

constexpr float kTwoPi = 6.28318530717958647692f;

// 1-octave minor pentatonic + minor scale offsets in semitones
constexpr uint8_t kMinorPent[5] = {0, 3, 5, 7, 10};

struct SeqState
{
    uint16_t turing_reg;
    uint8_t  step;
    uint8_t  _pad;
};

const OleariaHostApi* g_host      = nullptr;
float                 g_sr        = 48000.0f;
SeqState              g_state     = {0xACE1u, 0u, 0u};
uint32_t              g_rng       = 0x9E3779B9u;
float                 g_ping_env  = 0.0f;
float                 g_sub_env   = 0.0f;
float                 g_ping_ph   = 0.0f;
float                 g_sub_ph    = 0.0f;
float                 g_cv_pitch  = 0.2f;
float                 g_cv_accent = 0.0f;
uint8_t               g_gate_cnt  = 0u;
uint8_t               g_last_steps = 16u;
uint8_t               g_last_fills = 6u;
uint32_t              g_last_mask  = 0u;
bool                  g_invert     = false;

uint32_t NextRng()
{
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

/** Bjorklund-equivalent Euclidean hit test for step i in [0..steps-1]. */
bool IsEuclidHit(uint8_t i, uint8_t steps, uint8_t fills)
{
    if(steps == 0u || fills == 0u)
        return false;
    if(fills >= steps)
        return true;
    return ((static_cast<uint32_t>(i) * fills) % steps) < fills;
}

uint32_t ComputeEuclidMask(uint8_t steps, uint8_t fills)
{
    uint32_t m = 0u;
    for(uint8_t i = 0; i < steps && i < 16u; i++)
    {
        if(IsEuclidHit(i, steps, fills))
            m |= (1u << i);
    }
    return m;
}

bool AppletInit(const OleariaHostApi* host)
{
    g_host       = host;
    g_sr         = (host && host->sample_rate > 0.0f) ? host->sample_rate : 48000.0f;
    g_state      = {0xACE1u, 0u, 0u};
    g_ping_env   = 0.0f;
    g_sub_env    = 0.0f;
    g_ping_ph    = 0.0f;
    g_sub_ph     = 0.0f;
    g_cv_pitch   = 0.2f;
    g_cv_accent  = 0.0f;
    g_gate_cnt   = 0u;
    g_invert     = false;
    return true;
}

size_t AppletSaveState(void* dst, size_t max_bytes)
{
    if(!dst || max_bytes < sizeof(SeqState))
        return 0u;
    std::memcpy(dst, &g_state, sizeof(SeqState));
    return sizeof(SeqState);
}

bool AppletLoadState(const void* src, size_t bytes)
{
    if(!src || bytes < sizeof(SeqState))
        return false;
    std::memcpy(&g_state, src, sizeof(SeqState));
    if(g_state.step >= 16u)
        g_state.step = 0u;
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    const uint8_t steps = static_cast<uint8_t>(
        1.0f + olearia_sdk::Clamp01(frame->ctrl[0]) * 15.0f + 0.5f);
    const uint8_t fills = static_cast<uint8_t>(
        olearia_sdk::Clamp01(frame->ctrl[1]) * static_cast<float>(steps) + 0.5f);
    const float mutate_prob = olearia_sdk::Clamp01(frame->ctrl[2]);
    const float spread      = olearia_sdk::Clamp01(frame->ctrl[3]);

    g_last_steps = steps;
    g_last_fills = fills;
    g_last_mask  = ComputeEuclidMask(steps, fills);

    if(frame->clock.reset_trig != 0u || frame->gate_trig[1] != 0u)
    {
        g_state.step = 0u;
    }

    const bool tick = (frame->clock.tick_16th != 0u) || (frame->gate_trig[0] != 0u);
    if(tick)
    {
        // Advance Turing shift register with optional mutation
        uint16_t reg = g_state.turing_reg;
        uint16_t bit = reg & 1u;
        const float r = static_cast<float>(NextRng() & 0xFFFFu) / 65535.0f;
        if(r < mutate_prob)
            bit ^= 1u;
        reg = static_cast<uint16_t>((reg >> 1u) | (bit << 15u));
        g_state.turing_reg = reg;

        const bool hit = ((g_last_mask >> g_state.step) & 1u) != 0u;
        const bool fire = g_invert ? !hit : hit;
        if(fire)
        {
            const uint8_t note_idx = static_cast<uint8_t>((reg & 0x0Fu) % 5u);
            const uint8_t oct      = static_cast<uint8_t>(((reg >> 4u) & 0x03u) * spread);
            const float   semis    = static_cast<float>(kMinorPent[note_idx] + oct * 12u);
            g_cv_pitch             = olearia_sdk::Clamp01(semis / 60.0f); // 5V span
            g_cv_accent            = 0.35f + 0.65f * (static_cast<float>((reg >> 8u) & 0xFFu) / 255.0f);
            g_gate_cnt             = 12u; // ~4 ms trigger
            g_ping_env             = g_cv_accent;
        }
        if((g_state.step % 4u) == 0u)
        {
            g_sub_env = 0.7f;
        }

        g_state.step = static_cast<uint8_t>((g_state.step + 1u) % steps);
    }

    const float ping_hz = 110.0f * powf(2.0f, g_cv_pitch * 3.0f);
    const float sub_hz  = 55.0f;
    const float p_inc   = ping_hz / g_sr;
    const float s_inc   = sub_hz / g_sr;
    const float p_dec   = 0.99935f;
    const float s_dec   = 0.99965f;

    const size_t n = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    for(size_t i = 0; i < n; i++)
    {
        g_ping_ph += p_inc;
        if(g_ping_ph >= 1.0f)
            g_ping_ph -= 1.0f;
        g_sub_ph += s_inc;
        if(g_sub_ph >= 1.0f)
            g_sub_ph -= 1.0f;

        const float ping = sinf(kTwoPi * g_ping_ph) * g_ping_env * 0.45f;
        const float sub  = sinf(kTwoPi * g_sub_ph) * g_sub_env * 0.35f;
        g_ping_env *= p_dec;
        g_sub_env  *= s_dec;

        // OUT 1-2: melodic ping + sub, OUT 3: dry ping, OUT 4: sub clock pulse
        frame->out[0][i] = ping + sub + frame->in[0][i] * 0.2f;
        frame->out[1][i] = ping + sub + frame->in[1][i] * 0.2f;
        frame->out[2][i] = ping;
        frame->out[3][i] = sub;
    }

    frame->cv_out[0] = g_cv_pitch;
    frame->cv_out[1] = g_ping_env;
    if(g_gate_cnt > 0u)
    {
        frame->gate_out = 1u;
        g_gate_cnt--;
    }
    else
    {
        frame->gate_out = 0u;
    }
}

void AppletDraw(const OleariaHostApi* host)
{
    if(!host || !host->oled_clear)
        return;
    host->oled_clear();

    // Draw compact 16-step Euclidean ring
    const int cx = 34;
    const int cy = 36;
    const int r  = 21;
    for(uint8_t i = 0; i < g_last_steps && i < 16u; i++)
    {
        const float ang = kTwoPi * (static_cast<float>(i) / static_cast<float>(g_last_steps)) - (kTwoPi * 0.25f);
        const int   px  = cx + static_cast<int>(cosf(ang) * static_cast<float>(r));
        const int   py  = cy + static_cast<int>(sinf(ang) * static_cast<float>(r));
        const bool  hit = ((g_last_mask >> i) & 1u) != 0u;
        const bool  cur = (i == g_state.step);
        const int   sz  = cur ? 5 : (hit ? 4 : 2);
        host->oled_rect(px - sz / 2, py - sz / 2, sz, sz, true, hit || cur);
    }

    if(host->oled_text)
    {
        host->oled_text(70, 18, "TURING", OLEARIA_FONT_SMALL, true);
        host->oled_text(70, 30, g_invert ? "INV:ON" : "INV:OFF", OLEARIA_FONT_SMALL, true);
        host->oled_text(70, 42, "CLK->CV", OLEARIA_FONT_SMALL, true);
    }
}

void AppletEncoder(int16_t delta, bool button_pressed)
{
    if(button_pressed)
        g_invert = !g_invert;
    if(delta != 0)
        g_state.turing_reg ^= static_cast<uint16_t>(NextRng() & 0xFFFFu);
}

void AppletDeinit(void) {}

constexpr OleariaAppletMeta kMeta
    = olearia_sdk::MetaBuilder("EuclidTur", "Olearia")
          .Param(0, "Steps", OLEARIA_CURVE_STEPPED, OLEARIA_UNIT_STEP, 1.0f, 16.0f, 1.0f, OLEARIA_CTRL_SMOOTH, 16)
          .Param(1, "Fills", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.375f)
          .Param(2, "Mutate", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.15f)
          .Param(3, "Spread", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.5f)
          .Jack(OLEARIA_JACK_IN1, "ThruL")
          .Jack(OLEARIA_JACK_IN2, "ThruR")
          .Jack(OLEARIA_JACK_OUT1, "MixL")
          .Jack(OLEARIA_JACK_OUT2, "MixR")
          .Jack(OLEARIA_JACK_OUT3, "Ping")
          .Jack(OLEARIA_JACK_OUT4, "Sub")
          .Jack(OLEARIA_JACK_GATE_IN1, "Clk")
          .Jack(OLEARIA_JACK_GATE_IN2, "Rst")
          .Jack(OLEARIA_JACK_CV_OUT1, "Pitch")
          .Jack(OLEARIA_JACK_CV_OUT2, "Env")
          .Jack(OLEARIA_JACK_GATE_OUT, "Trig")
          .Flags(OLEARIA_FLAG_ALLOW_HOST_BAR | OLEARIA_FLAG_OWNS_CV_OUT_1
                 | OLEARIA_FLAG_OWNS_CV_OUT_2 | OLEARIA_FLAG_OWNS_GATE_OUT)
          .Build();

} // namespace

OLEARIA_DEFINE_APPLET(kMeta,
                      AppletInit,
                      AppletProcess,
                      AppletDraw,
                      AppletEncoder,
                      AppletDeinit,
                      AppletSaveState,
                      AppletLoadState)
