#include <cmath>
#include <cstdint>
#include <cstring>
#include "olearia_applet.hpp"

namespace
{

constexpr float  kTwoPi      = 6.28318530718f;
constexpr int    kNumGrains  = 16;
constexpr int    kHannSize   = 256;
constexpr int    kMaxSlices  = 16;
constexpr size_t kApL1       = 1133u;
constexpr size_t kApL2       = 1747u;
constexpr size_t kApR1       = 1277u;
constexpr size_t kApR2       = 1907u;

// Musical harmonic speed ratios (-12, -7, -5, 0, +4, +7, +12, +19 st)
constexpr float kPitchRatios[8] = {
    0.500000f,
    0.667420f,
    0.749154f,
    1.000000f,
    1.259921f,
    1.498307f,
    2.000000f,
    2.996614f,
};

struct GrainVoice
{
    bool  active;
    float phase;
    float phase_inc;
    float start_delay;
    float grain_len;
    float rate; // signed playback speed (+forward, -reverse)
    float pan_l;
    float pan_r;
};

struct GrainSceneState
{
    uint32_t slice_heads[kMaxSlices];
    uint8_t  slice_count;
    uint8_t  slice_write;
    uint8_t  read_wet_bus; // 0 = dry ch[0..1], 1 = wet ch[2..3]
    uint8_t  reverse_mode; // 0 = forward, 1 = reverse, 2 = bi-directional cloud
};

const OleariaHostApi* g_host              = nullptr;
float                 g_sr                = 48000.0f;
float                 g_hann[kHannSize + 1];
GrainVoice            g_voices[kNumGrains];
GrainSceneState       g_scene             = {};
float                 g_spawn_accum       = 0.0f;
int                   g_next_voice        = 0;
float                 g_midi_transpose    = 1.0f;
float                 g_env               = 0.0f;
uint32_t              g_rng               = 0x2468ACE1u;
uint32_t              g_trig_pulse        = 0u;
uint8_t               g_last_patched_mask = 0u;

// Stereo Schroeder allpass smear buffers in SDRAM
float* g_ap_l1    = nullptr;
float* g_ap_l2    = nullptr;
float* g_ap_r1    = nullptr;
float* g_ap_r2    = nullptr;
size_t g_ap_idx[4] = {0u, 0u, 0u, 0u};

inline float NextRand01()
{
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return static_cast<float>(x & 0xFFFFu) / 65535.0f;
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

inline float LookupHann(float phase01)
{
    if(phase01 <= 0.0f || phase01 >= 1.0f)
        return 0.0f;
    const float pos = phase01 * static_cast<float>(kHannSize);
    const int   idx = static_cast<int>(pos);
    const float frc = pos - static_cast<float>(idx);
    return g_hann[idx] + frc * (g_hann[idx + 1] - g_hann[idx]);
}

inline float ProcessAllpass(float* buf, size_t len, size_t& idx, float x, float g)
{
    if(!buf)
        return x;
    const float d = buf[idx];
    const float v = x - g * d;
    buf[idx]      = v;
    idx++;
    if(idx >= len)
        idx = 0u;
    return d + g * v;
}

void RecordTransientSlice(const OleariaLivingTapeInfo& tape)
{
    if(tape.capacity_frames == 0u || tape.valid_frames == 0u)
        return;
    g_scene.slice_heads[g_scene.slice_write] = tape.write_head;
    g_scene.slice_write = static_cast<uint8_t>((g_scene.slice_write + 1u) % kMaxSlices);
    if(g_scene.slice_count < kMaxSlices)
        g_scene.slice_count++;
}

void SpawnGrain(const OleariaLivingTapeInfo& tape,
                float                        base_delay,
                float                        max_delay,
                float                        spray,
                float                        grain_samples,
                float                        base_speed)
{
    GrainVoice& v = g_voices[g_next_voice];
    g_next_voice  = (g_next_voice + 1) % kNumGrains;

    float start = base_delay;
    // Snap to captured transient slices with probability proportional to Spray
    if(g_scene.slice_count > 0u && NextRand01() < (0.25f + 0.55f * spray))
    {
        const uint8_t pick = static_cast<uint8_t>(NextRand01() * static_cast<float>(g_scene.slice_count))
                             % g_scene.slice_count;
        const uint32_t head = g_scene.slice_heads[pick];
        const uint32_t dist = (tape.write_head + tape.capacity_frames - head) % tape.capacity_frames;
        if(dist >= 128u && static_cast<float>(dist) <= max_delay)
            start = static_cast<float>(dist);
    }

    // Add organic spray jitter around chosen anchor
    const float jitter_span = (0.04f + 0.45f * spray * spray) * max_delay;
    start += (NextRand01() - 0.5f) * jitter_span;

    float dir = 1.0f;
    if(g_scene.reverse_mode == 1u)
        dir = -1.0f;
    else if(g_scene.reverse_mode == 2u && NextRand01() < 0.45f)
        dir = -1.0f;

    // Subtle octave shimmer on upper spray settings
    float octave_mult = 1.0f;
    if(spray > 0.65f && NextRand01() < (spray - 0.65f) * 0.6f)
        octave_mult = 2.0f;

    const float fine_detune = 1.0f + (NextRand01() - 0.5f) * (0.012f * spray);
    const float rate        = dir * base_speed * g_midi_transpose * octave_mult * fine_detune;

    // Keep grain read trajectory safely away from write head & end of valid history
    const float min_safe = (rate > 1.0f) ? (128.0f + (rate - 1.0f) * grain_samples) : 128.0f;
    if(start < min_safe)
        start = min_safe;
    if(start > max_delay)
        start = max_delay;

    // Constant-power stereo pan spread controlled by Spray
    const float pan   = 0.5f + (NextRand01() - 0.5f) * (0.25f + 0.75f * spray);
    const float angle = pan * 1.57079633f;

    v.active      = true;
    v.phase       = 0.0f;
    v.grain_len   = grain_samples;
    v.phase_inc   = 1.0f / grain_samples;
    v.start_delay = start;
    v.rate        = rate;
    v.pan_l       = cosf(angle);
    v.pan_r       = sinf(angle);
}

bool AppletInit(const OleariaHostApi* host)
{
    g_host = host;
    g_sr   = (host && host->sample_rate > 1000.0f) ? host->sample_rate : 48000.0f;

    for(int i = 0; i <= kHannSize; i++)
    {
        const float ph = static_cast<float>(i) / static_cast<float>(kHannSize);
        g_hann[i]      = 0.5f * (1.0f - cosf(kTwoPi * ph));
    }

    for(int g = 0; g < kNumGrains; g++)
        g_voices[g] = {false, 0.0f, 0.001f, 2400.0f, 2400.0f, 1.0f, 0.707f, 0.707f};

    std::memset(&g_scene, 0, sizeof(g_scene));
    g_spawn_accum       = 1.0f;
    g_next_voice        = 0;
    g_midi_transpose    = 1.0f;
    g_env               = 0.0f;
    g_trig_pulse        = 0u;
    g_last_patched_mask = 0u;

    g_ap_l1 = host ? static_cast<float*>(host->sdram_alloc(kApL1 * sizeof(float), 32)) : nullptr;
    g_ap_l2 = host ? static_cast<float*>(host->sdram_alloc(kApL2 * sizeof(float), 32)) : nullptr;
    g_ap_r1 = host ? static_cast<float*>(host->sdram_alloc(kApR1 * sizeof(float), 32)) : nullptr;
    g_ap_r2 = host ? static_cast<float*>(host->sdram_alloc(kApR2 * sizeof(float), 32)) : nullptr;
    for(int i = 0; i < 4; i++)
        g_ap_idx[i] = 0u;
    return true;
}

size_t AppletSaveState(void* dst, size_t max_bytes)
{
    if(!dst || max_bytes < sizeof(GrainSceneState))
        return 0u;
    std::memcpy(dst, &g_scene, sizeof(GrainSceneState));
    return sizeof(GrainSceneState);
}

bool AppletLoadState(const void* src, size_t bytes)
{
    if(!src || bytes < sizeof(GrainSceneState))
        return false;
    std::memcpy(&g_scene, src, sizeof(GrainSceneState));
    if(g_scene.slice_count > kMaxSlices)
        g_scene.slice_count = 0u;
    g_scene.slice_write %= kMaxSlices;
    g_scene.read_wet_bus = g_scene.read_wet_bus ? 1u : 0u;
    g_scene.reverse_mode %= 3u;
    return true;
}

void AppletProcess(OleariaAudioFrame* frame)
{
    const float pos_norm  = olearia_sdk::Clamp01(frame->ctrl[0]);
    const float spray     = olearia_sdk::Clamp01(frame->ctrl[1]);
    const float dens_norm = olearia_sdk::Clamp01(frame->ctrl[2]);
    const float pitch_n   = olearia_sdk::Clamp01(frame->ctrl[3]);

    g_last_patched_mask = frame->in_patched_mask;

    // Chromatic MIDI NoteOn transposition (C4 = 60 -> unity)
    for(uint32_t m = 0u; m < frame->midi_count; m++)
    {
        const OleariaMidiEvent& ev = frame->midi_events[m];
        if((ev.status & 0xF0u) == 0x90u && ev.data2 > 0u)
        {
            const float semis = static_cast<float>(static_cast<int>(ev.data1) - 60);
            g_midi_transpose  = powf(2.0f, semis / 12.0f);
        }
    }

    // Continuous morph across 8 harmonic pitch ratios
    const float p_scaled = pitch_n * 7.0f;
    const int   p_idx    = static_cast<int>(p_scaled);
    const int   p_next   = (p_idx < 7) ? (p_idx + 1) : 7;
    const float p_frac   = p_scaled - static_cast<float>(p_idx);
    const float speed    = olearia_sdk::Lerp(kPitchRatios[p_idx], kPitchRatios[p_next], p_frac);

    // Density knob controls both grain duration (320 ms .. 35 ms) and spawn rate (6 Hz .. 95 Hz)
    const float size_ms       = olearia_sdk::Lerp(320.0f, 38.0f, dens_norm * 0.85f);
    const float grain_samples = (size_ms * 0.001f * g_sr > 96.0f) ? (size_ms * 0.001f * g_sr) : 96.0f;
    const float spawn_hz      = olearia_sdk::ExpMap(dens_norm, 5.5f, 92.0f);
    const float spawn_inc     = spawn_hz / g_sr;

    // Estimated overlapping grains for constant-energy gain normalization
    const float overlap   = spawn_hz * (grain_samples / g_sr);
    const float voice_gain = 0.82f / sqrtf(overlap > 1.0f ? overlap : 1.0f);

    OleariaLivingTapeInfo tape{};
    const bool has_tape = g_host && g_host->get_living_tape && g_host->get_living_tape(&tape);

    const float max_pos_samples
        = (has_tape && tape.valid_frames > 512u)
              ? static_cast<float>(tape.valid_frames - 256u)
              : 256.0f;
    const float base_delay = olearia_sdk::Lerp(256.0f, max_pos_samples, pos_norm);

    // Use external IN 3 trigger when IN 3 is physically patched, else self-slice on IN 1
    const bool in3_patched = (frame->in_patched_mask & 0x04u) != 0u;
    const bool slice_trig  = (in3_patched ? (frame->in_trig[2] != 0u) : (frame->in_trig[0] != 0u))
                             || (frame->gate_trig[0] != 0u);

    if(has_tape && tape.valid_frames > 256u && slice_trig)
    {
        RecordTransientSlice(tape);
        SpawnGrain(tape, base_delay, max_pos_samples, spray, grain_samples, speed);
        g_trig_pulse = 10u;
    }

    const uint32_t ch_l   = (g_scene.read_wet_bus != 0u) ? 2u : 0u;
    const uint32_t ch_r   = (g_scene.read_wet_bus != 0u) ? 3u : 1u;
    const float    ap_g   = 0.25f + 0.30f * spray;
    const size_t   n      = (frame->size <= OLEARIA_MAX_BLOCK_SIZE) ? frame->size : OLEARIA_MAX_BLOCK_SIZE;
    float          blk_pk = 0.0f;

    for(size_t i = 0; i < n; i++)
    {
        float out_l = 0.0f;
        float out_r = 0.0f;

        if(has_tape && tape.valid_frames > 256u)
        {
            g_spawn_accum += spawn_inc;
            if(g_spawn_accum >= 1.0f)
            {
                g_spawn_accum -= 1.0f;
                SpawnGrain(tape, base_delay, max_pos_samples, spray, grain_samples, speed);
                if(g_next_voice == 1)
                    g_trig_pulse = 6u;
            }

            for(int g = 0; g < kNumGrains; g++)
            {
                GrainVoice& v = g_voices[g];
                if(!v.active)
                    continue;

                v.phase += v.phase_inc;
                if(v.phase >= 1.0f)
                {
                    v.active = false;
                    continue;
                }

                const float win = LookupHann(v.phase) * voice_gain;
                const float d   = v.start_delay + (1.0f - v.rate) * (v.phase * v.grain_len);
                const float sl  = olearia_sdk::ReadTapeInterpolated(tape, ch_l, d);
                const float sr  = olearia_sdk::ReadTapeInterpolated(tape, ch_r, d);
                const float m   = 0.5f * (sl + sr);
                const float s   = 0.5f * (sl - sr);
                out_l += (m * v.pan_l + s * 0.5f) * win;
                out_r += (m * v.pan_r - s * 0.5f) * win;
            }

            // Dual Schroeder allpass cloud diffuser
            out_l = ProcessAllpass(g_ap_l1, kApL1, g_ap_idx[0], out_l, ap_g);
            out_l = ProcessAllpass(g_ap_l2, kApL2, g_ap_idx[1], out_l, ap_g * 0.85f);
            out_r = ProcessAllpass(g_ap_r1, kApR1, g_ap_idx[2], out_r, ap_g);
            out_r = ProcessAllpass(g_ap_r2, kApR2, g_ap_idx[3], out_r, ap_g * 0.85f);
        }
        else
        {
            // Graceful dry passthrough while Living Tape fills initial 5 ms
            out_l = frame->in[0][i];
            out_r = frame->in[1][i];
        }

        out_l = SoftClip94(out_l);
        out_r = SoftClip94(out_r);

        frame->out[0][i] = out_l;
        frame->out[1][i] = out_r;
        frame->out[2][i] = SoftClip94(frame->in[0][i]);
        frame->out[3][i] = SoftClip94(frame->in[1][i]);

        const float a = 0.5f * (fabsf(out_l) + fabsf(out_r));
        if(a > blk_pk)
            blk_pk = a;
    }

    const float tgt = olearia_sdk::Clamp01(blk_pk);
    g_env += (tgt > g_env ? 0.22f : 0.025f) * (tgt - g_env);

    frame->cv_out[0] = g_env;
    frame->cv_out[1] = olearia_sdk::Clamp01(g_voices[0].phase);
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
    host->oled_text(2, 2, "TAPE GRAIN 16", OLEARIA_FONT_SMALL, false);
    host->oled_text(88, 2, g_scene.read_wet_bus ? "[WET]" : "[DRY]", OLEARIA_FONT_SMALL, false);

    // 30-second Living Tape spool window
    host->oled_rect(4, 16, 120, 22, true, false);

    OleariaLivingTapeInfo tape{};
    float                 max_frames = 1.0f;
    if(host->get_living_tape && host->get_living_tape(&tape) && tape.capacity_frames > 0u)
    {
        max_frames = static_cast<float>(tape.valid_frames > 256u ? tape.valid_frames : 256u);
        const int fill_w = static_cast<int>(
            (static_cast<float>(tape.valid_frames) / static_cast<float>(tape.capacity_frames)) * 116.0f);
        if(fill_w > 0)
            host->oled_rect(6, 18, fill_w, 3, true, true);

        // Draw captured transient slice ticks along bottom of spool
        for(uint8_t s = 0u; s < g_scene.slice_count; s++)
        {
            const uint32_t dist
                = (tape.write_head + tape.capacity_frames - g_scene.slice_heads[s]) % tape.capacity_frames;
            if(static_cast<float>(dist) <= max_frames)
            {
                const int sx = 6 + static_cast<int>((static_cast<float>(dist) / max_frames) * 114.0f);
                host->oled_line(sx, 34, sx, 37, true);
            }
        }
    }

    // Draw all active grain voices inside the spool window (height = Hann envelope)
    for(int g = 0; g < kNumGrains; g++)
    {
        const GrainVoice& v = g_voices[g];
        if(!v.active)
            continue;
        const float d    = v.start_delay + (1.0f - v.rate) * (v.phase * v.grain_len);
        const float norm = olearia_sdk::Clamp01(d / max_frames);
        const int   gx   = 6 + static_cast<int>(norm * 114.0f);
        const int   gh   = 2 + static_cast<int>(LookupHann(v.phase) * 10.0f);
        host->oled_line(gx, 33 - gh, gx, 33, true);
    }

    const char* dir_lbl = (g_scene.reverse_mode == 1u)   ? "REV"
                          : (g_scene.reverse_mode == 2u) ? "BI "
                                                         : "FWD";
    host->oled_text(4, 44, dir_lbl, OLEARIA_FONT_SMALL, true);
    host->oled_text(30,
                    44,
                    (g_last_patched_mask & 0x04u) ? "I3:EXT SLICE" : "I1:AUTO SLICE",
                    OLEARIA_FONT_SMALL,
                    true);

    host->oled_rect(4, 56, 120, 5, true, false);
    const int ew = static_cast<int>(olearia_sdk::Clamp01(g_env) * 118.0f);
    if(ew > 0)
        host->oled_rect(5, 57, ew, 3, true, true);
}

} // namespace

OLEARIA_DEFINE_APPLET(
    olearia_sdk::MetaBuilder("TapeGrain", "Olearia")
        .Param(0, "Pos", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.20f)
        .Param(1, "Spray", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.35f)
        .Param(2, "Dens", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_PCT, 0.0f, 100.0f, 0.45f)
        .Param(3, "Pitch", OLEARIA_CURVE_LINEAR, OLEARIA_UNIT_SEMI, -12.0f, 19.0f, 0.43f)
        .Jack(OLEARIA_JACK_IN1, "Tape L")
        .Jack(OLEARIA_JACK_IN2, "Tape R")
        .Jack(OLEARIA_JACK_IN3, "Slice")
        .Jack(OLEARIA_JACK_OUT1, "CloudL")
        .Jack(OLEARIA_JACK_OUT2, "CloudR")
        .Jack(OLEARIA_JACK_OUT3, "Dry L")
        .Jack(OLEARIA_JACK_OUT4, "Dry R")
        .Jack(OLEARIA_JACK_GATE_IN1, "Spawn")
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
