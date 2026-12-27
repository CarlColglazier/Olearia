#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include "olearia_sdk.h"

namespace olearia_sdk
{

inline float Clamp01(float x)
{
    if(x < 0.0f)
        return 0.0f;
    if(x > 1.0f)
        return 1.0f;
    return x;
}

inline float Lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

inline float ExpMap(float norm01, float min_val, float max_val)
{
    const float t = Clamp01(norm01);
    return min_val * powf(max_val / min_val, t);
}

inline float MapParamValue(const OleariaParamDesc& p, float norm01)
{
    const float t = Clamp01(norm01);
    switch(p.curve)
    {
        case OLEARIA_CURVE_EXP:
            if(p.min_val > 0.0f && p.max_val > 0.0f)
                return p.min_val * powf(p.max_val / p.min_val, t);
            return Lerp(p.min_val, p.max_val, t);
        case OLEARIA_CURVE_STEPPED:
        {
            const uint8_t steps = p.steps > 0u ? p.steps : 2u;
            int idx = static_cast<int>(t * static_cast<float>(steps));
            if(idx >= static_cast<int>(steps))
                idx = static_cast<int>(steps) - 1;
            if(idx < 0)
                idx = 0;
            return static_cast<float>(idx);
        }
        case OLEARIA_CURVE_BIPOLAR:
        case OLEARIA_CURVE_LINEAR:
        default:
            return Lerp(p.min_val, p.max_val, t);
    }
}

/**
 * @brief Linear-interpolated read backwards in time from the Host Living Tape.
 *        delay_samples = 1.0f reads the most recently written sample.
 */
inline float ReadTapeInterpolated(const OleariaLivingTapeInfo& tape,
                                  uint32_t                     ch,
                                  float                        delay_samples)
{
    if(!tape.channels || ch >= OLEARIA_LIVING_TAPE_CH || tape.capacity_frames == 0u
       || tape.valid_frames == 0u)
    {
        return 0.0f;
    }
    const float* buf = tape.channels[ch];
    if(!buf)
        return 0.0f;

    const float max_d = static_cast<float>(tape.valid_frames - 1u);
    if(delay_samples < 1.0f)
        delay_samples = 1.0f;
    if(delay_samples > max_d)
        delay_samples = max_d;

    const uint32_t d_int = static_cast<uint32_t>(delay_samples);
    const float    frac  = delay_samples - static_cast<float>(d_int);

    const uint32_t cap = tape.capacity_frames;
    const uint32_t i0  = (tape.write_head + cap - (d_int % cap)) % cap;
    const uint32_t i1  = (i0 == 0u) ? (cap - 1u) : (i0 - 1u);
    return buf[i0] + frac * (buf[i1] - buf[i0]);
}

/**
 * @brief Compile-time constexpr builder for OleariaAppletMeta.
 *
 * Prevents positional-argument errors and ensures all metadata is statically
 * initialized directly inside the .olearia_header section (zero runtime init).
 */
class MetaBuilder
{
  public:
    constexpr MetaBuilder(const char* name, const char* author)
    : meta_{}
    {
        CopyFixed(meta_.name, sizeof(meta_.name), name);
        CopyFixed(meta_.author, sizeof(meta_.author), author);
        for(size_t i = 0; i < OLEARIA_NUM_CTRLS; i++)
        {
            meta_.params[i].mode        = OLEARIA_CTRL_SMOOTH;
            meta_.params[i].curve       = OLEARIA_CURVE_LINEAR;
            meta_.params[i].unit        = OLEARIA_UNIT_PCT;
            meta_.params[i].steps       = 0u;
            meta_.params[i].min_val     = 0.0f;
            meta_.params[i].max_val     = 100.0f;
            meta_.params[i].default_val = 0.5f;
        }
    }

    constexpr MetaBuilder& Param(size_t      idx,
                                 const char* label,
                                 uint8_t     curve       = OLEARIA_CURVE_LINEAR,
                                 uint8_t     unit        = OLEARIA_UNIT_PCT,
                                 float       min_val     = 0.0f,
                                 float       max_val     = 100.0f,
                                 float       default_val = 0.5f,
                                 uint8_t     mode        = OLEARIA_CTRL_SMOOTH,
                                 uint8_t     steps       = 0u)
    {
        if(idx < OLEARIA_NUM_CTRLS)
        {
            CopyFixed(meta_.params[idx].name, sizeof(meta_.params[idx].name), label);
            meta_.params[idx].mode        = mode;
            meta_.params[idx].curve       = curve;
            meta_.params[idx].unit        = unit;
            meta_.params[idx].steps       = steps;
            meta_.params[idx].min_val     = min_val;
            meta_.params[idx].max_val     = max_val;
            meta_.params[idx].default_val = default_val;
            meta_.jack_mask |= OLEARIA_JACK_BIT(OLEARIA_JACK_CTRL1 + idx);
            CopyFixed(meta_.jack_labels[OLEARIA_JACK_CTRL1 + idx],
                      sizeof(meta_.jack_labels[0]),
                      label);
        }
        return *this;
    }

    constexpr MetaBuilder& Jack(uint32_t jack_idx, const char* label)
    {
        if(jack_idx < OLEARIA_NUM_JACKS)
        {
            meta_.jack_mask |= OLEARIA_JACK_BIT(jack_idx);
            CopyFixed(meta_.jack_labels[jack_idx], sizeof(meta_.jack_labels[0]), label);
        }
        return *this;
    }

    constexpr MetaBuilder& Flags(uint32_t flags)
    {
        meta_.applet_flags |= flags;
        return *this;
    }

    constexpr OleariaAppletMeta Build() const { return meta_; }

  private:
    static constexpr void CopyFixed(char* dst, size_t dst_len, const char* src)
    {
        if(!src || dst_len == 0u)
            return;
        size_t i = 0u;
        while(i + 1u < dst_len && src[i] != '\0')
        {
            dst[i] = src[i];
            i++;
        }
        while(i < dst_len)
        {
            dst[i] = '\0';
            i++;
        }
    }

    OleariaAppletMeta meta_;
};

} // namespace olearia_sdk

#if defined(OLEARIA_SIM_HOST)
/* Native desktop simulator mode: export a getter function instead of linker symbols */
#define OLEARIA_DEFINE_APPLET(META_EXPR, INIT_FN, PROC_FN, DRAW_FN, ENC_FN, DEINIT_FN, SAVE_FN, LOAD_FN) \
    static constexpr OleariaAppletMeta g_olearia_meta_val = (META_EXPR);                                 \
    static const OleariaAppletHeader   g_olearia_header   = {                                            \
        {                                                                                                \
            OLEARIA_MAGIC,                                                                               \
            OLEARIA_ABI_VERSION,                                                                         \
            (uint32_t)sizeof(OleariaAppletHeader),                                                       \
            0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u                                                   \
        },                                                                                               \
        g_olearia_meta_val,                                                                              \
        INIT_FN,                                                                                         \
        PROC_FN,                                                                                         \
        DRAW_FN,                                                                                         \
        ENC_FN,                                                                                          \
        DEINIT_FN,                                                                                       \
        SAVE_FN,                                                                                         \
        LOAD_FN                                                                                          \
    };                                                                                                   \
    extern "C" const OleariaAppletHeader* olearia_get_applet_header(void)                                \
    {                                                                                                    \
        return &g_olearia_header;                                                                        \
    }
#else
/* Bare-metal ARM .olr mode: embed header at byte 0 via .olearia_header section */
extern "C" {
extern uint8_t __olearia_code_base[];
extern uint8_t __olearia_code_end[];
extern uint8_t __olearia_data_load[];
extern uint8_t __olearia_data_start[];
extern uint8_t __olearia_data_end[];
extern uint8_t __olearia_bss_start[];
extern uint8_t __olearia_bss_end[];
extern uint8_t __olearia_init_array_start[];
extern uint8_t __olearia_init_array_end[];
}

#define OLEARIA_DEFINE_APPLET(META_EXPR, INIT_FN, PROC_FN, DRAW_FN, ENC_FN, DEINIT_FN, SAVE_FN, LOAD_FN) \
    static constexpr OleariaAppletMeta g_olearia_meta_val = (META_EXPR);                                 \
    extern "C" __attribute__((section(".olearia_header"), used))                                         \
    const OleariaAppletHeader g_olearia_header = {                                                       \
        {                                                                                                \
            OLEARIA_MAGIC,                                                                               \
            OLEARIA_ABI_VERSION,                                                                         \
            (uint32_t)sizeof(OleariaAppletHeader),                                                       \
            0u, /* patched by olearia_pack.py */                                                         \
            0u, /* patched by olearia_pack.py */                                                         \
            (uint32_t)(uintptr_t)__olearia_code_base,                                                    \
            (uint32_t)(uintptr_t)__olearia_code_end,  /* packer converts end -> size */                  \
            (uint32_t)(uintptr_t)__olearia_data_load, /* packer converts addr -> file offset */          \
            (uint32_t)(uintptr_t)__olearia_data_start,                                                   \
            (uint32_t)(uintptr_t)__olearia_data_end,                                                     \
            (uint32_t)(uintptr_t)__olearia_bss_start,                                                    \
            (uint32_t)(uintptr_t)__olearia_bss_end,                                                      \
            (uint32_t)(uintptr_t)__olearia_init_array_start,                                             \
            (uint32_t)(uintptr_t)__olearia_init_array_end                                                \
        },                                                                                               \
        g_olearia_meta_val,                                                                              \
        INIT_FN,                                                                                         \
        PROC_FN,                                                                                         \
        DRAW_FN,                                                                                         \
        ENC_FN,                                                                                          \
        DEINIT_FN,                                                                                       \
        SAVE_FN,                                                                                         \
        LOAD_FN                                                                                          \
    };
#endif

/* Shorthand compatibility wrapper for minimal applets */
#define OLEARIA_EXPORT_APPLET(NAME, AUTHOR, P0, P1, P2, P3, INIT_FN, PROC_FN, DRAW_FN, ENC_FN, DEINIT_FN) \
    OLEARIA_DEFINE_APPLET(                                                                                \
        olearia_sdk::MetaBuilder(NAME, AUTHOR)                                                            \
            .Param(0, P0)                                                                                 \
            .Param(1, P1)                                                                                 \
            .Param(2, P2)                                                                                 \
            .Param(3, P3)                                                                                 \
            .Build(),                                                                                     \
        INIT_FN,                                                                                          \
        PROC_FN,                                                                                          \
        DRAW_FN,                                                                                          \
        ENC_FN,                                                                                           \
        DEINIT_FN,                                                                                        \
        nullptr,                                                                                          \
        nullptr)
