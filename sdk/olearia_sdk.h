#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OLEARIA_MAGIC              0x41524C4Fu /* 'O','L','R','A' little-endian */
#define OLEARIA_ABI_VERSION        1u
#define OLEARIA_APPLET_CODE_BASE   0x24040000u
#define OLEARIA_APPLET_CODE_MAX    (224u * 1024u)
#define OLEARIA_APPLET_DATA_BASE   0x30008000u
#define OLEARIA_APPLET_DATA_MAX    (256u * 1024u)

#define OLEARIA_OLED_WIDTH         128
#define OLEARIA_OLED_HEIGHT        64
#define OLEARIA_NUM_AUDIO_CH       4
#define OLEARIA_NUM_CTRLS          4
#define OLEARIA_NUM_GATES_IN       2
#define OLEARIA_NUM_CV_OUT         2
#define OLEARIA_NUM_JACKS          17
#define OLEARIA_MAX_BLOCK_SIZE     48

#define OLEARIA_LIVING_TAPE_CH     4u
#define OLEARIA_LIVING_TAPE_SECS   30u
#define OLEARIA_LIVING_TAPE_FRAMES (OLEARIA_LIVING_TAPE_SECS * 48000u)

/* Font sizes (passed as int/uint8_t — never C enum across ABI boundary) */
#define OLEARIA_FONT_SMALL         0
#define OLEARIA_FONT_MEDIUM        1
#define OLEARIA_FONT_LARGE         2

/* Per-channel CTRL 1..4 input conditioning modes (uint8_t) */
#define OLEARIA_CTRL_SMOOTH        0u /* Host LPF smoothing (pots/mix/decay) */
#define OLEARIA_CTRL_RAW_CV        1u /* Block-rate (3 kHz) unsmoothed ADC */
#define OLEARIA_CTRL_1VOCT         2u /* QSPI-calibrated 1V/oct (pot parked CCW) */

/* Parameter mapping curves (uint8_t) */
#define OLEARIA_CURVE_LINEAR       0u /* min + (max - min) * t */
#define OLEARIA_CURVE_EXP          1u /* min * (max / min)^t (min > 0) */
#define OLEARIA_CURVE_BIPOLAR      2u /* min + (max - min) * t, HUD centered */
#define OLEARIA_CURVE_STEPPED      3u /* discrete integer step [0..steps-1] */

/* HUD display units (uint8_t) */
#define OLEARIA_UNIT_NONE          0u
#define OLEARIA_UNIT_PCT           1u
#define OLEARIA_UNIT_HZ            2u
#define OLEARIA_UNIT_MS            3u
#define OLEARIA_UNIT_SEC           4u
#define OLEARIA_UNIT_DB            5u
#define OLEARIA_UNIT_SEMI          6u
#define OLEARIA_UNIT_STEP          7u

/* Living Tape capture channel routing modes (uint8_t) */
#define OLEARIA_TAPE_MODE_DRY_WET  0u /* ch[0..1]=dry IN1-2, ch[2..3]=wet OUT1-2 */
#define OLEARIA_TAPE_MODE_QUAD_IN  1u /* ch[0..3]=dry IN1-4 */
#define OLEARIA_TAPE_MODE_QUAD_OUT 2u /* ch[0..3]=wet OUT1-4 */

/* Applet capability & ownership flags (uint32_t) */
#define OLEARIA_FLAG_OWNS_CV_OUT_1      (1u << 0)
#define OLEARIA_FLAG_OWNS_CV_OUT_2      (1u << 1)
#define OLEARIA_FLAG_OWNS_GATE_OUT      (1u << 2)
#define OLEARIA_FLAG_USES_LIVING_TAPE   (1u << 3)
#define OLEARIA_FLAG_ALLOW_HOST_BAR     (1u << 4)
#define OLEARIA_FLAG_CASCADE_AWARE      (1u << 5)
#define OLEARIA_FLAG_DISABLE_GUARDRAILS (1u << 6)

/* Jack indices (0..16) and bitmasks for jack_mask / jack_labels[17][8] */
#define OLEARIA_JACK_IN1           0u
#define OLEARIA_JACK_IN2           1u
#define OLEARIA_JACK_IN3           2u
#define OLEARIA_JACK_IN4           3u
#define OLEARIA_JACK_OUT1          4u
#define OLEARIA_JACK_OUT2          5u
#define OLEARIA_JACK_OUT3          6u
#define OLEARIA_JACK_OUT4          7u
#define OLEARIA_JACK_CTRL1         8u
#define OLEARIA_JACK_CTRL2         9u
#define OLEARIA_JACK_CTRL3         10u
#define OLEARIA_JACK_CTRL4         11u
#define OLEARIA_JACK_GATE_IN1      12u
#define OLEARIA_JACK_GATE_IN2      13u
#define OLEARIA_JACK_CV_OUT1       14u
#define OLEARIA_JACK_CV_OUT2       15u
#define OLEARIA_JACK_GATE_OUT      16u
#define OLEARIA_JACK_BIT(idx)      (1u << (idx))

/**
 * @brief Self-describing parameter metadata for CTRL 1..4 (28 bytes, 4-byte aligned).
 */
typedef struct {
    char    name[12];
    uint8_t mode;        /* OLEARIA_CTRL_* */
    uint8_t curve;       /* OLEARIA_CURVE_* */
    uint8_t unit;        /* OLEARIA_UNIT_* */
    uint8_t steps;       /* Used when curve == OLEARIA_CURVE_STEPPED */
    float   min_val;
    float   max_val;
    float   default_val; /* Normalized 0..1 default */
} OleariaParamDesc;

/**
 * @brief Read-only descriptor for the Host's persistent 4-ch Living Tape ring buffer.
 */
typedef struct {
    const float* const* channels;        /* 4 planar read-only float buffers */
    uint32_t            capacity_frames; /* OLEARIA_LIVING_TAPE_FRAMES */
    uint32_t            valid_frames;    /* frames recorded since reset */
    uint32_t            write_head;      /* next sample index [0..capacity-1] */
    uint8_t             ch_mode;         /* OLEARIA_TAPE_MODE_* */
    uint8_t             frozen;          /* non-zero when paused */
    uint8_t             _pad[2];
} OleariaLivingTapeInfo;

/**
 * @brief Shared Host clock state (block-rate accuracy).
 */
typedef struct {
    float   bpm;
    float   phase;        /* 0..1 within current quarter note */
    uint8_t running;
    uint8_t tick_quarter;
    uint8_t tick_16th;
    uint8_t reset_trig;
} OleariaClock;

/**
 * @brief Unpacked 3-byte short MIDI message (SysEx excluded).
 */
typedef struct {
    uint8_t status;
    uint8_t data1;
    uint8_t data2;
    uint8_t _pad;
} OleariaMidiEvent;

/**
 * @brief Versioned cross-applet musical state blackboard (seqlock protected).
 */
typedef struct {
    uint32_t seq;
    uint32_t schema_version;
    float    root_hz;
    float    bpm;
    uint32_t scale_hash;
    uint8_t  valid;
    uint8_t  _pad[3];
} OleariaBlackboard;

/**
 * @brief Host services provided to every loaded applet via pure C ABI.
 */
typedef struct {
    uint32_t abi_version;
    float    sample_rate;
    uint32_t max_block_size;

    /* Per-applet 32 MiB SDRAM scratch bump allocator (32B aligned, reset per init) */
    void* (*sdram_alloc)(size_t bytes, size_t align);

    /* OLED 1-bit drawing primitives (valid to call inside draw() only) */
    void (*oled_clear)(void);
    void (*oled_pixel)(int x, int y, bool on);
    void (*oled_line)(int x1, int y1, int x2, int y2, bool on);
    void (*oled_rect)(int x, int y, int w, int h, bool on, bool fill);
    void (*oled_text)(int x, int y, const char* str, int font_size, bool on);

    /* Runtime telemetry */
    float    (*get_cpu_load)(void);
    uint32_t (*get_time_ms)(void);

    /* Persistent Living Tape (read-only to applets; MPU write-protected during process) */
    bool (*get_living_tape)(OleariaLivingTapeInfo* out_info);

    /* Main-loop-only SD asset reader (returns 0 if called from ISR or path invalid) */
    size_t (*load_file)(const char* path, void* dst, size_t max_bytes);

    /* Pitch conversion (calibrated normalized 0..1 -> Hz, C1=0V..C6=5V) */
    float (*voct_to_hz)(float norm01);

    /* Cross-applet blackboard (seqlock) */
    bool (*read_blackboard)(OleariaBlackboard* out_bb);
    void (*write_blackboard)(const OleariaBlackboard* bb);

    /* Reserved for v1.1+ extensions (load_wav_sdram, load_scale, quantize_norm_voct) */
    void* reserved[4];
} OleariaHostApi;

/**
 * @brief Per-block audio, CV, gate, telemetry, clock, and MIDI frame passed to process().
 */
typedef struct {
    const float* const*     in;                              /* in[0..3][0..size-1] */
    float* const*           out;                             /* out[0..3][0..size-1] (pre-zeroed) */
    size_t                  size;                            /* samples per ch (<= max_block_size) */

    float                   ctrl[OLEARIA_NUM_CTRLS];         /* 0..1 conditioned per param.mode */
    float                   ctrl_val[OLEARIA_NUM_CTRLS];     /* pre-mapped via param.curve/min/max */
    float                   in_env[OLEARIA_NUM_AUDIO_CH];    /* Host linear peak follower 0..1 */
    uint8_t                 in_trig[OLEARIA_NUM_AUDIO_CH];   /* Host rising transient trigger */
    uint8_t                 gate_in[OLEARIA_NUM_GATES_IN];   /* current high/low state */
    uint8_t                 gate_trig[OLEARIA_NUM_GATES_IN]; /* rising edge this block */

    OleariaClock            clock;
    const OleariaMidiEvent* midi_events;                     /* valid during process() only */
    uint32_t                midi_count;

    /* Outputs written by applet each block (plus Host cascade jack-sense mask) */
    float                   cv_out[OLEARIA_NUM_CV_OUT];      /* 0..1 -> 0..5V 12-bit DAC */
    uint8_t                 gate_out;                        /* non-zero -> 5V gate out */
    uint8_t                 in_patched_mask;                 /* bit 0=IN1 active; bits 1..3=IN2..4 un-normalled */
    uint8_t                 _pad[2];
} OleariaAudioFrame;

/**
 * @brief Fixed 56-byte wire prefix at byte 0 of every .olr file.
 *        Identical layout on 32-bit ARM and 64-bit desktop tools.
 *        crc32 covers all bytes starting at offset 20 (code_base onward).
 */
typedef struct {
    uint32_t magic;
    uint32_t abi_version;
    uint32_t header_size;
    uint32_t payload_size;
    uint32_t crc32;

    uint32_t code_base;
    uint32_t code_size;
    uint32_t data_load_offset;
    uint32_t data_start;
    uint32_t data_end;
    uint32_t bss_start;
    uint32_t bss_end;
    uint32_t init_array_start;
    uint32_t init_array_end;
} OleariaBinaryPrefix;

/**
 * @brief Fixed 304-byte applet metadata block (identical on 32-bit & 64-bit hosts).
 */
typedef struct {
    char             name[24];
    char             author[24];
    OleariaParamDesc params[OLEARIA_NUM_CTRLS];
    uint32_t         jack_mask;
    uint32_t         applet_flags;
    char             jack_labels[OLEARIA_NUM_JACKS][8];
} OleariaAppletMeta;

#define OLEARIA_NUM_CALLBACKS 7u

/**
 * @brief Binary header located at byte 0 of every .olr applet binary.
 *        On 32-bit Cortex-M7: 56 + 304 + 7*4 = 388 bytes.
 */
typedef struct {
    OleariaBinaryPrefix prefix;
    OleariaAppletMeta   meta;

    bool   (*init)(const OleariaHostApi* host);
    void   (*process)(OleariaAudioFrame* frame);
    void   (*draw)(const OleariaHostApi* host);            /* NULL => Host default HUD */
    void   (*on_encoder)(int16_t delta, bool clicked);     /* Optional */
    void   (*deinit)(void);                                /* Optional */
    size_t (*save_state)(void* dst, size_t max_bytes);     /* Optional scene snapshot */
    bool   (*load_state)(const void* src, size_t bytes);   /* Optional scene restore */
} OleariaAppletHeader;

/* Compile-time ABI layout assertions */
#if defined(__cplusplus)
static_assert(sizeof(OleariaParamDesc) == 28u, "OleariaParamDesc must be 28 bytes");
static_assert(sizeof(OleariaBinaryPrefix) == 56u, "OleariaBinaryPrefix must be 56 bytes");
static_assert(sizeof(OleariaAppletMeta) == 304u, "OleariaAppletMeta must be 304 bytes");
static_assert((sizeof(OleariaAppletHeader) % 4u) == 0u, "Header must be 4-byte aligned");
#if defined(__arm__)
static_assert(sizeof(OleariaAppletHeader) == 388u, "ARM32 OleariaAppletHeader must be 388 bytes");
#endif
#else
_Static_assert(sizeof(OleariaParamDesc) == 28u, "OleariaParamDesc must be 28 bytes");
_Static_assert(sizeof(OleariaBinaryPrefix) == 56u, "OleariaBinaryPrefix must be 56 bytes");
_Static_assert(sizeof(OleariaAppletMeta) == 304u, "OleariaAppletMeta must be 304 bytes");
_Static_assert((sizeof(OleariaAppletHeader) % 4u) == 0u, "Header must be 4-byte aligned");
#if defined(__arm__)
_Static_assert(sizeof(OleariaAppletHeader) == 388u, "ARM32 OleariaAppletHeader must be 388 bytes");
#endif
#endif

#ifdef __cplusplus
}
#endif
