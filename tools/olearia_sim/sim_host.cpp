#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "olearia_applet.hpp"
#include "olearia_sdk.h"
#include "host/CascadeSense.hpp"

extern "C" const OleariaAppletHeader* olearia_get_applet_header(void);

namespace
{

constexpr float  kSampleRate      = 48000.0f;
constexpr size_t kDefaultBlock    = 16u;
constexpr size_t kArenaSize       = 32u * 1024u * 1024u;
constexpr size_t kArenaAlign      = 32u;
constexpr float  kTwoPi           = 6.2831853071795864769f;

// 32 MiB 32-byte-aligned scratch arena
std::vector<uint8_t> g_sdram_backing(kArenaSize + kArenaAlign, 0);
uint8_t*             g_sdram_base   = nullptr;
size_t               g_sdram_offset = 0;

// Persistent 4-ch 30s Living Tape @ 48 kHz (1,440,000 frames per channel)
std::vector<float> g_tape_ch[OLEARIA_LIVING_TAPE_CH];
const float*       g_tape_ptrs[OLEARIA_LIVING_TAPE_CH] = {nullptr, nullptr, nullptr, nullptr};
uint32_t           g_tape_valid_frames                   = 0u;
uint32_t           g_tape_write_head                     = 0u;
uint8_t            g_tape_ch_mode                        = OLEARIA_TAPE_MODE_DRY_WET;
uint8_t            g_tape_frozen                         = 0u;

// OLED 1-bit framebuffer
uint8_t g_oled[OLEARIA_OLED_HEIGHT][OLEARIA_OLED_WIDTH];

// Fractional ms clock & host state
double            g_sim_time_ms = 0.0;
OleariaBlackboard g_blackboard  = {0u, 1u, 261.6256f, 120.0f, 0u, 0u, {0, 0, 0}};

// Host signal telemetry state
float    g_in_env[OLEARIA_NUM_AUDIO_CH]         = {0.0f, 0.0f, 0.0f, 0.0f};
uint16_t g_in_trig_holdoff[OLEARIA_NUM_AUDIO_CH] = {0u, 0u, 0u, 0u};
bool     g_in_trig_armed[OLEARIA_NUM_AUDIO_CH]   = {true, true, true, true};
double   g_clock_phase                           = 0.0;
olearia::CascadeSense g_cascade_sense;

// Classic 5x7 ASCII bitmap font (0x20..0x7E, 5 columns per glyph, bit 0 = top row)
constexpr uint8_t kFont5x7[95][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, // ' ' 0x20
    {0x00, 0x00, 0x5F, 0x00, 0x00}, // '!' 0x21
    {0x00, 0x07, 0x00, 0x07, 0x00}, // '"' 0x22
    {0x14, 0x7F, 0x14, 0x7F, 0x14}, // '#' 0x23
    {0x24, 0x2A, 0x7F, 0x2A, 0x12}, // '$' 0x24
    {0x23, 0x13, 0x08, 0x64, 0x62}, // '%' 0x25
    {0x36, 0x49, 0x55, 0x22, 0x50}, // '&' 0x26
    {0x00, 0x05, 0x03, 0x00, 0x00}, // '\'' 0x27
    {0x00, 0x1C, 0x22, 0x41, 0x00}, // '(' 0x28
    {0x00, 0x41, 0x22, 0x1C, 0x00}, // ')' 0x29
    {0x14, 0x08, 0x3E, 0x08, 0x14}, // '*' 0x2A
    {0x08, 0x08, 0x3E, 0x08, 0x08}, // '+' 0x2B
    {0x00, 0x50, 0x30, 0x00, 0x00}, // ',' 0x2C
    {0x08, 0x08, 0x08, 0x08, 0x08}, // '-' 0x2D
    {0x00, 0x60, 0x60, 0x00, 0x00}, // '.' 0x2E
    {0x20, 0x10, 0x08, 0x04, 0x02}, // '/' 0x2F
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, // '0' 0x30
    {0x00, 0x42, 0x7F, 0x40, 0x00}, // '1' 0x31
    {0x42, 0x61, 0x51, 0x49, 0x46}, // '2' 0x32
    {0x21, 0x41, 0x45, 0x4B, 0x31}, // '3' 0x33
    {0x18, 0x14, 0x12, 0x7F, 0x10}, // '4' 0x34
    {0x27, 0x45, 0x45, 0x45, 0x39}, // '5' 0x35
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, // '6' 0x36
    {0x01, 0x71, 0x09, 0x05, 0x03}, // '7' 0x37
    {0x36, 0x49, 0x49, 0x49, 0x36}, // '8' 0x38
    {0x06, 0x49, 0x49, 0x29, 0x1E}, // '9' 0x39
    {0x00, 0x36, 0x36, 0x00, 0x00}, // ':' 0x3A
    {0x00, 0x56, 0x36, 0x00, 0x00}, // ';' 0x3B
    {0x08, 0x14, 0x22, 0x41, 0x00}, // '<' 0x3C
    {0x14, 0x14, 0x14, 0x14, 0x14}, // '=' 0x3D
    {0x00, 0x41, 0x22, 0x14, 0x08}, // '>' 0x3E
    {0x02, 0x01, 0x51, 0x09, 0x06}, // '?' 0x3F
    {0x32, 0x49, 0x79, 0x41, 0x3E}, // '@' 0x40
    {0x7E, 0x11, 0x11, 0x11, 0x7E}, // 'A' 0x41
    {0x7F, 0x49, 0x49, 0x49, 0x36}, // 'B' 0x42
    {0x3E, 0x41, 0x41, 0x41, 0x22}, // 'C' 0x43
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, // 'D' 0x44
    {0x7F, 0x49, 0x49, 0x49, 0x41}, // 'E' 0x45
    {0x7F, 0x09, 0x09, 0x09, 0x01}, // 'F' 0x46
    {0x3E, 0x41, 0x49, 0x49, 0x7A}, // 'G' 0x47
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, // 'H' 0x48
    {0x00, 0x41, 0x7F, 0x41, 0x00}, // 'I' 0x49
    {0x20, 0x40, 0x41, 0x3F, 0x01}, // 'J' 0x4A
    {0x7F, 0x08, 0x14, 0x22, 0x41}, // 'K' 0x4B
    {0x7F, 0x40, 0x40, 0x40, 0x40}, // 'L' 0x4C
    {0x7F, 0x02, 0x0C, 0x02, 0x7F}, // 'M' 0x4D
    {0x7F, 0x04, 0x08, 0x10, 0x7F}, // 'N' 0x4E
    {0x3E, 0x41, 0x41, 0x41, 0x3E}, // 'O' 0x4F
    {0x7F, 0x09, 0x09, 0x09, 0x06}, // 'P' 0x50
    {0x3E, 0x41, 0x51, 0x21, 0x5E}, // 'Q' 0x51
    {0x7F, 0x09, 0x19, 0x29, 0x46}, // 'R' 0x52
    {0x46, 0x49, 0x49, 0x49, 0x31}, // 'S' 0x53
    {0x01, 0x01, 0x7F, 0x01, 0x01}, // 'T' 0x54
    {0x3F, 0x40, 0x40, 0x40, 0x3F}, // 'U' 0x55
    {0x1F, 0x20, 0x40, 0x20, 0x1F}, // 'V' 0x56
    {0x3F, 0x40, 0x38, 0x40, 0x3F}, // 'W' 0x57
    {0x63, 0x14, 0x08, 0x14, 0x63}, // 'X' 0x58
    {0x07, 0x08, 0x70, 0x08, 0x07}, // 'Y' 0x59
    {0x61, 0x51, 0x49, 0x45, 0x43}, // 'Z' 0x5A
    {0x00, 0x7F, 0x41, 0x41, 0x00}, // '[' 0x5B
    {0x02, 0x04, 0x08, 0x10, 0x20}, // '\' 0x5C
    {0x00, 0x41, 0x41, 0x7F, 0x00}, // ']' 0x5D
    {0x04, 0x02, 0x01, 0x02, 0x04}, // '^' 0x5E
    {0x40, 0x40, 0x40, 0x40, 0x40}, // '_' 0x5F
    {0x00, 0x01, 0x02, 0x04, 0x00}, // '`' 0x60
    {0x20, 0x54, 0x54, 0x54, 0x78}, // 'a' 0x61
    {0x7F, 0x48, 0x44, 0x44, 0x38}, // 'b' 0x62
    {0x38, 0x44, 0x44, 0x44, 0x20}, // 'c' 0x63
    {0x38, 0x44, 0x44, 0x48, 0x7F}, // 'd' 0x64
    {0x38, 0x54, 0x54, 0x54, 0x18}, // 'e' 0x65
    {0x08, 0x7E, 0x09, 0x01, 0x02}, // 'f' 0x66
    {0x0C, 0x52, 0x52, 0x52, 0x3E}, // 'g' 0x67
    {0x7F, 0x08, 0x04, 0x04, 0x78}, // 'h' 0x68
    {0x00, 0x44, 0x7D, 0x40, 0x00}, // 'i' 0x69
    {0x20, 0x40, 0x44, 0x3D, 0x00}, // 'j' 0x6A
    {0x7F, 0x10, 0x28, 0x44, 0x00}, // 'k' 0x6B
    {0x00, 0x41, 0x7F, 0x40, 0x00}, // 'l' 0x6C
    {0x7C, 0x04, 0x18, 0x04, 0x78}, // 'm' 0x6D
    {0x7C, 0x08, 0x04, 0x04, 0x78}, // 'n' 0x6E
    {0x38, 0x44, 0x44, 0x44, 0x38}, // 'o' 0x6F
    {0x7C, 0x14, 0x14, 0x14, 0x08}, // 'p' 0x70
    {0x08, 0x14, 0x14, 0x18, 0x7C}, // 'q' 0x71
    {0x7C, 0x08, 0x04, 0x04, 0x08}, // 'r' 0x72
    {0x48, 0x54, 0x54, 0x54, 0x20}, // 's' 0x73
    {0x04, 0x3F, 0x44, 0x40, 0x20}, // 't' 0x74
    {0x3C, 0x40, 0x40, 0x20, 0x7C}, // 'u' 0x75
    {0x1C, 0x20, 0x40, 0x20, 0x1C}, // 'v' 0x76
    {0x3C, 0x40, 0x30, 0x40, 0x3C}, // 'w' 0x77
    {0x44, 0x28, 0x10, 0x28, 0x44}, // 'x' 0x78
    {0x0C, 0x50, 0x50, 0x50, 0x3C}, // 'y' 0x79
    {0x44, 0x64, 0x54, 0x4C, 0x44}, // 'z' 0x7A
    {0x00, 0x08, 0x36, 0x41, 0x00}, // '{' 0x7B
    {0x00, 0x00, 0x7F, 0x00, 0x00}, // '|' 0x7C
    {0x00, 0x41, 0x36, 0x08, 0x00}, // '}' 0x7D
    {0x08, 0x04, 0x08, 0x10, 0x08}, // '~' 0x7E
};

void InitSdramAndTape()
{
    const uintptr_t raw  = reinterpret_cast<uintptr_t>(g_sdram_backing.data());
    const uintptr_t mask = kArenaAlign - 1u;
    g_sdram_base         = reinterpret_cast<uint8_t*>((raw + mask) & ~mask);
    g_sdram_offset       = 0u;
    std::memset(g_sdram_base, 0, kArenaSize);

    for(uint32_t ch = 0; ch < OLEARIA_LIVING_TAPE_CH; ch++)
    {
        g_tape_ch[ch].assign(OLEARIA_LIVING_TAPE_FRAMES, 0.0f);
        g_tape_ptrs[ch] = g_tape_ch[ch].data();
    }
    g_tape_valid_frames = 0u;
    g_tape_write_head   = 0u;
    g_tape_ch_mode      = OLEARIA_TAPE_MODE_DRY_WET;
    g_tape_frozen       = 0u;
}

void ResetHostPerInit()
{
    g_sdram_offset = 0u;
    if(g_sdram_base)
        std::memset(g_sdram_base, 0, kArenaSize);

    for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
    {
        g_in_env[ch]          = 0.0f;
        g_in_trig_holdoff[ch] = 0u;
        g_in_trig_armed[ch]   = true;
    }
}

void* SimSdramAlloc(size_t bytes, size_t align)
{
    if(bytes == 0u || !g_sdram_base)
        return nullptr;

    if(align < kArenaAlign)
        align = kArenaAlign;
    if((align & (align - 1u)) != 0u)
    {
        size_t p = kArenaAlign;
        while(p < align && p < (1u << 20))
            p <<= 1u;
        align = p;
    }

    const size_t mask    = align - 1u;
    const size_t aligned = (g_sdram_offset + mask) & ~mask;
    if(aligned > kArenaSize || bytes > (kArenaSize - aligned))
        return nullptr;

    uint8_t* ptr = g_sdram_base + aligned;
    std::memset(ptr, 0, bytes);
    g_sdram_offset = aligned + bytes;
    return ptr;
}

void SimOledClear(void)
{
    std::memset(g_oled, 0, sizeof(g_oled));
}

void SimOledPixel(int x, int y, bool on)
{
    if(x < 0 || x >= OLEARIA_OLED_WIDTH || y < 0 || y >= OLEARIA_OLED_HEIGHT)
        return;
    g_oled[y][x] = on ? 1u : 0u;
}

void SimOledLine(int x1, int y1, int x2, int y2, bool on)
{
    int dx  = std::abs(x2 - x1);
    int sx  = x1 < x2 ? 1 : -1;
    int dy  = -std::abs(y2 - y1);
    int sy  = y1 < y2 ? 1 : -1;
    int err = dx + dy;
    while(true)
    {
        SimOledPixel(x1, y1, on);
        if(x1 == x2 && y1 == y2)
            break;
        const int e2 = 2 * err;
        if(e2 >= dy)
        {
            err += dy;
            x1 += sx;
        }
        if(e2 <= dx)
        {
            err += dx;
            y1 += sy;
        }
    }
}

void SimOledRect(int x, int y, int w, int h, bool on, bool fill)
{
    if(w <= 0 || h <= 0)
        return;
    for(int j = y; j < y + h; j++)
    {
        for(int i = x; i < x + w; i++)
        {
            if(fill || i == x || i == x + w - 1 || j == y || j == y + h - 1)
                SimOledPixel(i, j, on);
        }
    }
}

void SimOledText(int x, int y, const char* str, int font_size, bool on)
{
    if(!str)
        return;
    const int scale = (font_size == OLEARIA_FONT_LARGE) ? 2 : 1;
    int       cx    = x;
    for(const unsigned char* p = reinterpret_cast<const unsigned char*>(str); *p != '\0'; ++p)
    {
        unsigned char c = *p;
        if(c == '\n')
        {
            cx = x;
            y += 8 * scale;
            continue;
        }
        if(c < 0x20 || c > 0x7E)
            c = '?';
        const uint8_t* glyph = kFont5x7[c - 0x20];
        for(int col = 0; col < 5; col++)
        {
            const uint8_t bits = glyph[col];
            for(int row = 0; row < 7; row++)
            {
                if((bits >> row) & 0x01u)
                {
                    for(int sy = 0; sy < scale; sy++)
                    {
                        for(int sx = 0; sx < scale; sx++)
                            SimOledPixel(cx + col * scale + sx, y + row * scale + sy, on);
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

float SimGetCpuLoad(void)
{
    return 0.12f;
}

uint32_t SimGetTimeMs(void)
{
    return static_cast<uint32_t>(g_sim_time_ms);
}

bool SimGetLivingTape(OleariaLivingTapeInfo* out_info)
{
    if(!out_info)
        return false;
    out_info->channels        = g_tape_ptrs;
    out_info->capacity_frames = OLEARIA_LIVING_TAPE_FRAMES;
    out_info->valid_frames    = g_tape_valid_frames;
    out_info->write_head      = g_tape_write_head;
    out_info->ch_mode         = g_tape_ch_mode;
    out_info->frozen          = g_tape_frozen;
    out_info->_pad[0]         = 0u;
    out_info->_pad[1]         = 0u;
    return true;
}

void RecordLivingTapeBlock(const float* const* in, const float* const* out, size_t size)
{
    if(g_tape_frozen || size == 0u)
        return;

    const float* src[OLEARIA_LIVING_TAPE_CH];
    if(g_tape_ch_mode == OLEARIA_TAPE_MODE_QUAD_IN)
    {
        for(uint32_t ch = 0; ch < OLEARIA_LIVING_TAPE_CH; ch++)
            src[ch] = in[ch];
    }
    else if(g_tape_ch_mode == OLEARIA_TAPE_MODE_QUAD_OUT)
    {
        for(uint32_t ch = 0; ch < OLEARIA_LIVING_TAPE_CH; ch++)
            src[ch] = out[ch];
    }
    else
    {
        src[0] = in[0];
        src[1] = in[1];
        src[2] = out[0];
        src[3] = out[1];
    }

    uint32_t wh = g_tape_write_head;
    for(size_t i = 0; i < size; i++)
    {
        for(uint32_t ch = 0; ch < OLEARIA_LIVING_TAPE_CH; ch++)
            g_tape_ch[ch][wh] = src[ch][i];
        wh++;
        if(wh >= OLEARIA_LIVING_TAPE_FRAMES)
            wh = 0u;
    }
    g_tape_write_head = wh;
    if(g_tape_valid_frames < OLEARIA_LIVING_TAPE_FRAMES)
    {
        const uint64_t next_valid = static_cast<uint64_t>(g_tape_valid_frames) + size;
        g_tape_valid_frames       = (next_valid > OLEARIA_LIVING_TAPE_FRAMES)
                                        ? OLEARIA_LIVING_TAPE_FRAMES
                                        : static_cast<uint32_t>(next_valid);
    }
}

size_t SimLoadFile(const char* path, void* dst, size_t max_bytes)
{
    if(!path || !dst || max_bytes == 0u)
        return 0u;
    std::FILE* f = std::fopen(path, "rb");
    if(!f)
        return 0u;
    const size_t n = std::fread(dst, 1, max_bytes, f);
    std::fclose(f);
    return n;
}

float SimVoctToHz(float norm01)
{
    if(!std::isfinite(norm01))
        return 32.70319566f;
    // C1 = 32.70319566 Hz @ 0V .. C6 = 1046.5023 Hz @ 5V
    return 32.70319566f * std::pow(2.0f, norm01 * 5.0f);
}

bool SimReadBlackboard(OleariaBlackboard* out_bb)
{
    if(!out_bb)
        return false;
    *out_bb = g_blackboard;
    return g_blackboard.valid != 0u;
}

void SimWriteBlackboard(const OleariaBlackboard* bb)
{
    if(!bb)
        return;
    g_blackboard.seq += 2u;
    g_blackboard.schema_version = bb->schema_version;
    g_blackboard.root_hz        = bb->root_hz;
    g_blackboard.bpm            = bb->bpm;
    g_blackboard.scale_hash     = bb->scale_hash;
    g_blackboard.valid          = bb->valid;
}

void FormatParamValueSim(char* dst, size_t dst_len, const OleariaParamDesc& p, float val)
{
    switch(p.unit)
    {
        case OLEARIA_UNIT_PCT:
            std::snprintf(dst, dst_len, "%d%%", static_cast<int>(val + (val >= 0.0f ? 0.5f : -0.5f)));
            break;
        case OLEARIA_UNIT_HZ:
            if(val >= 1000.0f)
            {
                const int khz10 = static_cast<int>(val / 100.0f + 0.5f);
                std::snprintf(dst, dst_len, "%d.%dk", khz10 / 10, khz10 % 10);
            }
            else
            {
                std::snprintf(dst, dst_len, "%dHz", static_cast<int>(val + 0.5f));
            }
            break;
        case OLEARIA_UNIT_MS:
            std::snprintf(dst, dst_len, "%dms", static_cast<int>(val + 0.5f));
            break;
        case OLEARIA_UNIT_SEC:
        {
            const int s10 = static_cast<int>(val * 10.0f + 0.5f);
            std::snprintf(dst, dst_len, "%d.%ds", s10 / 10, s10 % 10);
            break;
        }
        case OLEARIA_UNIT_DB:
            std::snprintf(dst, dst_len, "%ddB", static_cast<int>(val + (val >= 0.0f ? 0.5f : -0.5f)));
            break;
        case OLEARIA_UNIT_SEMI:
            std::snprintf(dst, dst_len, "%dst", static_cast<int>(val + (val >= 0.0f ? 0.5f : -0.5f)));
            break;
        case OLEARIA_UNIT_STEP:
            std::snprintf(dst, dst_len, "#%d", static_cast<int>(val + 0.5f) + 1);
            break;
        default:
            std::snprintf(dst, dst_len, "%d", static_cast<int>(val * 100.0f + 0.5f));
            break;
    }
}

void DrawHostTopBar(const OleariaAppletHeader* hdr)
{
    SimOledRect(0, 0, OLEARIA_OLED_WIDTH, 11, true, true);
    SimOledText(2, 2, hdr->meta.name[0] ? hdr->meta.name : "Olearia", OLEARIA_FONT_SMALL, false);

    int cpu_pct = static_cast<int>(SimGetCpuLoad() * 100.0f + 0.5f);
    cpu_pct     = std::max(0, std::min(99, cpu_pct));
    char cpu_buf[8];
    std::snprintf(cpu_buf, sizeof(cpu_buf), "%d%%", cpu_pct);
    SimOledText(106, 2, cpu_buf, OLEARIA_FONT_SMALL, false);
}

void RenderDefaultHostHud(const OleariaAppletHeader* hdr,
                          const float                ctrl[OLEARIA_NUM_CTRLS],
                          bool                       gate0,
                          bool                       gate1,
                          bool                       gate_out)
{
    SimOledClear();
    DrawHostTopBar(hdr);

    for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
    {
        const int               y     = 14 + i * 10;
        const OleariaParamDesc& p     = hdr->meta.params[i];
        const char*             label = p.name[0] ? p.name : "Ctrl";

        SimOledText(2, y, label, OLEARIA_FONT_SMALL, true);
        SimOledRect(44, y + 1, 50, 7, true, false);
        const float v      = olearia_sdk::Clamp01(ctrl[i]);
        const int   fill_w = static_cast<int>(v * 48.0f);
        if(fill_w > 0)
            SimOledRect(45, y + 2, fill_w, 5, true, true);

        const float mapped = olearia_sdk::MapParamValue(p, v);
        char        val_buf[12];
        FormatParamValueSim(val_buf, sizeof(val_buf), p, mapped);
        SimOledText(96, y, val_buf, OLEARIA_FONT_SMALL, true);
    }

    SimOledLine(0, 54, 127, 54, true);
    SimOledText(2, 56, gate0 ? "G1*" : "G1 ", OLEARIA_FONT_SMALL, true);
    SimOledText(24, 56, gate1 ? "G2*" : "G2 ", OLEARIA_FONT_SMALL, true);
    SimOledText(46, 56, gate_out ? "GO*" : "GO ", OLEARIA_FONT_SMALL, true);
    SimOledText(68, 56, g_tape_frozen ? "TP:H" : "TP:R", OLEARIA_FONT_SMALL, true);
    SimOledText(98, 56, "[SIM]", OLEARIA_FONT_SMALL, true);
}

void PrintOledAscii()
{
    std::printf("+--------------------------------------------------------------------------------------------------------------------------------+\n");
    for(int y = 0; y < OLEARIA_OLED_HEIGHT; y += 2)
    {
        std::putchar('|');
        for(int x = 0; x < OLEARIA_OLED_WIDTH; x++)
        {
            const bool top = (g_oled[y][x] != 0u);
            const bool bot = (g_oled[y + 1][x] != 0u);
            char       ch  = ' ';
            if(top && bot)
                ch = '#';
            else if(top)
                ch = '^';
            else if(bot)
                ch = '.';
            std::putchar(ch);
        }
        std::printf("|\n");
    }
    std::printf("+--------------------------------------------------------------------------------------------------------------------------------+\n");
}

bool WriteOledPgm(const char* path)
{
    std::FILE* f = std::fopen(path, "wb");
    if(!f)
    {
        std::fprintf(stderr, "FAIL: cannot open PGM output '%s'\n", path);
        return false;
    }
    std::fprintf(f, "P5\n%d %d\n255\n", OLEARIA_OLED_WIDTH, OLEARIA_OLED_HEIGHT);
    uint8_t row[OLEARIA_OLED_WIDTH];
    for(int y = 0; y < OLEARIA_OLED_HEIGHT; y++)
    {
        for(int x = 0; x < OLEARIA_OLED_WIDTH; x++)
            row[x] = g_oled[y][x] ? 255u : 0u;
        if(std::fwrite(row, 1, OLEARIA_OLED_WIDTH, f) != OLEARIA_OLED_WIDTH)
        {
            std::fclose(f);
            std::fprintf(stderr, "FAIL: write error on PGM '%s'\n", path);
            return false;
        }
    }
    std::fclose(f);
    return true;
}

bool WriteStereoWav(const char* path, const std::vector<int16_t>& interleaved_pcm, uint32_t sample_rate)
{
    std::FILE* f = std::fopen(path, "wb");
    if(!f)
    {
        std::fprintf(stderr, "FAIL: cannot open WAV output '%s'\n", path);
        return false;
    }
    const uint32_t data_bytes = static_cast<uint32_t>(interleaved_pcm.size() * sizeof(int16_t));
    const uint32_t riff_size  = 36u + data_bytes;
    const uint16_t audio_fmt  = 1u;
    const uint16_t num_ch     = 2u;
    const uint32_t byte_rate  = sample_rate * num_ch * sizeof(int16_t);
    const uint16_t block_aln  = num_ch * sizeof(int16_t);
    const uint16_t bps        = 16u;
    const uint32_t fmt_size   = 16u;

    auto write_u16 = [&](uint16_t v) {
        const uint8_t b[2] = {static_cast<uint8_t>(v & 0xFFu), static_cast<uint8_t>((v >> 8) & 0xFFu)};
        std::fwrite(b, 1, 2, f);
    };
    auto write_u32 = [&](uint32_t v) {
        const uint8_t b[4] = {
            static_cast<uint8_t>(v & 0xFFu),
            static_cast<uint8_t>((v >> 8) & 0xFFu),
            static_cast<uint8_t>((v >> 16) & 0xFFu),
            static_cast<uint8_t>((v >> 24) & 0xFFu),
        };
        std::fwrite(b, 1, 4, f);
    };

    std::fwrite("RIFF", 1, 4, f);
    write_u32(riff_size);
    std::fwrite("WAVE", 1, 4, f);
    std::fwrite("fmt ", 1, 4, f);
    write_u32(fmt_size);
    write_u16(audio_fmt);
    write_u16(num_ch);
    write_u32(sample_rate);
    write_u32(byte_rate);
    write_u16(block_aln);
    write_u16(bps);
    std::fwrite("data", 1, 4, f);
    write_u32(data_bytes);

    for(size_t i = 0; i < interleaved_pcm.size(); i++)
        write_u16(static_cast<uint16_t>(interleaved_pcm[i]));

    const bool ok = (std::ferror(f) == 0);
    std::fclose(f);
    if(!ok)
        std::fprintf(stderr, "FAIL: write error on WAV '%s'\n", path);
    return ok;
}

struct BlockParams
{
    float                   ctrl[OLEARIA_NUM_CTRLS];
    uint8_t                 gate_in[OLEARIA_NUM_GATES_IN];
    uint8_t                 gate_trig[OLEARIA_NUM_GATES_IN];
    float                   bpm          = 120.0f;
    uint8_t                 clock_run    = 1u;
    uint8_t                 reset_trig   = 0u;
    const OleariaMidiEvent* midi_events  = nullptr;
    uint32_t                midi_count   = 0u;
};

struct BlockMetrics
{
    double energy_sum = 0.0;
    float  peak_abs   = 0.0f;
    bool   last_gate_out = false;
};

bool RunProcessBlock(const OleariaAppletHeader* hdr,
                     const char*                scenario_name,
                     int                        block_idx,
                     const float                in_buf[OLEARIA_NUM_AUDIO_CH][OLEARIA_MAX_BLOCK_SIZE],
                     float                      out_buf[OLEARIA_NUM_AUDIO_CH][OLEARIA_MAX_BLOCK_SIZE],
                     size_t                     block_size,
                     const BlockParams&         params,
                     BlockMetrics*              metrics)
{
    const float* in_ptrs[OLEARIA_NUM_AUDIO_CH]  = {in_buf[0], in_buf[1], in_buf[2], in_buf[3]};
    float*       out_ptrs[OLEARIA_NUM_AUDIO_CH] = {out_buf[0], out_buf[1], out_buf[2], out_buf[3]};

    // Pre-clear out[0..3] before every process() call
    for(int ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
        std::memset(out_buf[ch], 0, block_size * sizeof(float));

    OleariaAudioFrame frame;
    std::memset(&frame, 0, sizeof(frame));
    frame.in   = in_ptrs;
    frame.out  = out_ptrs;
    frame.size = block_size;

    for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
    {
        frame.ctrl[i]     = olearia_sdk::Clamp01(params.ctrl[i]);
        frame.ctrl_val[i] = olearia_sdk::MapParamValue(hdr->meta.params[i], frame.ctrl[i]);
    }

    for(size_t ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
    {
        float pk = 0.0f;
        for(size_t i = 0; i < block_size; i++)
        {
            const float x = in_buf[ch][i];
            if(std::isfinite(x))
            {
                const float a = std::fabs(x);
                if(a > pk)
                    pk = a;
            }
        }
        const float target = olearia_sdk::Clamp01(pk);
        const float coeff  = (target > g_in_env[ch]) ? 0.30f : 0.0066f;
        g_in_env[ch] += coeff * (target - g_in_env[ch]);
        frame.in_env[ch] = g_in_env[ch];

        uint8_t trig = 0u;
        if(g_in_trig_holdoff[ch] > 0u)
        {
            g_in_trig_holdoff[ch]--;
        }
        else if(g_in_trig_armed[ch] && target > 0.20f)
        {
            trig                  = 1u;
            g_in_trig_armed[ch]   = false;
            g_in_trig_holdoff[ch] = 30u;
        }
        else if(!g_in_trig_armed[ch] && target < 0.08f)
        {
            g_in_trig_armed[ch] = true;
        }
        frame.in_trig[ch] = trig;
    }

    for(int g = 0; g < OLEARIA_NUM_GATES_IN; g++)
    {
        frame.gate_in[g]   = params.gate_in[g];
        frame.gate_trig[g] = params.gate_trig[g];
    }

    // Advance shared clock phase accurately
    const double prev_phase = g_clock_phase;
    const double beats_per_sec = static_cast<double>(params.bpm) / 60.0;
    const double phase_delta   = params.clock_run
                                     ? (beats_per_sec * static_cast<double>(block_size) / static_cast<double>(kSampleRate))
                                     : 0.0;
    if(params.reset_trig)
        g_clock_phase = 0.0;

    frame.clock.bpm        = params.bpm;
    frame.clock.phase      = static_cast<float>(g_clock_phase);
    frame.clock.running    = params.clock_run;
    frame.clock.reset_trig = params.reset_trig;

    if(params.clock_run)
    {
        const double next_phase = g_clock_phase + phase_delta;
        frame.clock.tick_quarter = (std::floor(next_phase) > std::floor(prev_phase)) ? 1u : 0u;
        frame.clock.tick_16th    = (std::floor(next_phase * 4.0) > std::floor(prev_phase * 4.0)) ? 1u : 0u;
        g_clock_phase            = next_phase - std::floor(next_phase);
    }

    if(block_idx == 0)
        g_cascade_sense.Reset();

    frame.midi_events     = params.midi_events;
    frame.midi_count      = params.midi_count;
    frame.cv_out[0]       = 0.0f;
    frame.cv_out[1]       = 0.0f;
    frame.gate_out        = 0u;
    frame.in_patched_mask = g_cascade_sense.ProcessBlock(in_ptrs, block_size);

    hdr->process(&frame);

    for(int ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
    {
        for(size_t i = 0; i < block_size; i++)
        {
            const float y = out_buf[ch][i];
            if(!std::isfinite(y))
            {
                std::fprintf(stderr,
                             "FAIL: %s [%s] produced NaN/Inf at block %d ch %d sample %zu\n",
                             hdr->meta.name,
                             scenario_name,
                             block_idx,
                             ch,
                             i);
                return false;
            }
            const float a = std::fabs(y);
            if(a > 8.0f)
            {
                std::fprintf(stderr,
                             "FAIL: %s [%s] exploded (|y|=%.4f > 8.0) at block %d ch %d sample %zu\n",
                             hdr->meta.name,
                             scenario_name,
                             a,
                             block_idx,
                             ch,
                             i);
                return false;
            }
            if(metrics)
            {
                if(a > metrics->peak_abs)
                    metrics->peak_abs = a;
                metrics->energy_sum += static_cast<double>(y) * static_cast<double>(y);
            }
        }
    }

    for(int c = 0; c < OLEARIA_NUM_CV_OUT; c++)
    {
        const float cv = frame.cv_out[c];
        if(!std::isfinite(cv) || cv < -0.01f || cv > 1.01f)
        {
            std::fprintf(stderr,
                         "FAIL: %s [%s] cv_out[%d]=%f out of [-0.01, 1.01] at block %d\n",
                         hdr->meta.name,
                         scenario_name,
                         c,
                         cv,
                         block_idx);
            return false;
        }
    }

    if(metrics)
        metrics->last_gate_out = (frame.gate_out != 0u);

    RecordLivingTapeBlock(in_ptrs, out_ptrs, block_size);
    g_sim_time_ms += (1000.0 * static_cast<double>(block_size)) / static_cast<double>(kSampleRate);
    return true;
}

void DefaultParamsFromMeta(const OleariaAppletHeader* hdr, BlockParams& p)
{
    for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
        p.ctrl[i] = hdr->meta.params[i].default_val;
    p.gate_in[0]   = 0u;
    p.gate_in[1]   = 0u;
    p.gate_trig[0] = 0u;
    p.gate_trig[1] = 0u;
}

int CountLitOledPixels()
{
    int lit = 0;
    for(int y = 0; y < OLEARIA_OLED_HEIGHT; y++)
        for(int x = 0; x < OLEARIA_OLED_WIDTH; x++)
            lit += (g_oled[y][x] != 0u) ? 1 : 0;
    return lit;
}

bool RenderOledSnapshot(const OleariaAppletHeader* hdr,
                        const OleariaHostApi*      host,
                        const float                ctrl[OLEARIA_NUM_CTRLS],
                        bool                       gate0,
                        bool                       gate1,
                        bool                       gate_out,
                        int*                       out_lit_pixels)
{
    SimOledClear();
    if(hdr->draw)
    {
        hdr->draw(host);
        if(hdr->meta.applet_flags & OLEARIA_FLAG_ALLOW_HOST_BAR)
            DrawHostTopBar(hdr);
        const int lit = CountLitOledPixels();
        if(lit == 0)
        {
            std::fprintf(stderr, "FAIL: %s custom draw() drew 0 pixels\n", hdr->meta.name);
            return false;
        }
        if(out_lit_pixels)
            *out_lit_pixels = lit;
        return true;
    }

    RenderDefaultHostHud(hdr, ctrl, gate0, gate1, gate_out);
    if(out_lit_pixels)
        *out_lit_pixels = CountLitOledPixels();
    return true;
}

void PrintUsage(const char* prog)
{
    std::fprintf(stderr, "Usage: %s [--oled] [--pgm <path>] [--wav <path>]\n", prog);
}

} // namespace

int main(int argc, char** argv)
{
    bool        show_oled = false;
    const char* pgm_path  = nullptr;
    const char* wav_path  = nullptr;

    for(int i = 1; i < argc; i++)
    {
        if(std::strcmp(argv[i], "--oled") == 0)
        {
            show_oled = true;
        }
        else if(std::strcmp(argv[i], "--pgm") == 0)
        {
            if(i + 1 >= argc)
            {
                PrintUsage(argv[0]);
                return 1;
            }
            pgm_path = argv[++i];
        }
        else if(std::strcmp(argv[i], "--wav") == 0)
        {
            if(i + 1 >= argc)
            {
                PrintUsage(argv[0]);
                return 1;
            }
            wav_path = argv[++i];
        }
        else
        {
            std::fprintf(stderr, "Unknown option: %s\n", argv[i]);
            PrintUsage(argv[0]);
            return 1;
        }
    }

    const OleariaAppletHeader* hdr = olearia_get_applet_header();
    if(!hdr || hdr->prefix.magic != OLEARIA_MAGIC || hdr->prefix.abi_version != OLEARIA_ABI_VERSION
       || hdr->prefix.header_size != sizeof(OleariaAppletHeader))
    {
        std::fprintf(stderr, "FAIL: Invalid ABI v1 applet header\n");
        return 1;
    }
    if(!hdr->init || !hdr->process)
    {
        std::fprintf(stderr, "FAIL: %s missing required init/process callback\n", hdr->meta.name);
        return 1;
    }

    InitSdramAndTape();

    OleariaHostApi host;
    std::memset(&host, 0, sizeof(host));
    host.abi_version      = OLEARIA_ABI_VERSION;
    host.sample_rate      = kSampleRate;
    host.max_block_size   = OLEARIA_MAX_BLOCK_SIZE;
    host.sdram_alloc      = &SimSdramAlloc;
    host.oled_clear       = &SimOledClear;
    host.oled_pixel       = &SimOledPixel;
    host.oled_line        = &SimOledLine;
    host.oled_rect        = &SimOledRect;
    host.oled_text        = &SimOledText;
    host.get_cpu_load     = &SimGetCpuLoad;
    host.get_time_ms      = &SimGetTimeMs;
    host.get_living_tape  = &SimGetLivingTape;
    host.load_file        = &SimLoadFile;
    host.voct_to_hz       = &SimVoctToHz;
    host.read_blackboard  = &SimReadBlackboard;
    host.write_blackboard = &SimWriteBlackboard;

    ResetHostPerInit();
    if(!hdr->init(&host))
    {
        std::fprintf(stderr, "FAIL: %s init() returned false\n", hdr->meta.name);
        return 1;
    }
    const size_t initial_sdram_bytes = g_sdram_offset;

    float in_buf[OLEARIA_NUM_AUDIO_CH][OLEARIA_MAX_BLOCK_SIZE];
    float out_buf[OLEARIA_NUM_AUDIO_CH][OLEARIA_MAX_BLOCK_SIZE];

    // ---- Scenario 1: Silence & DC stability (100 blocks of 0.0f input) ----
    {
        BlockParams p;
        DefaultParamsFromMeta(hdr, p);
        std::memset(in_buf, 0, sizeof(in_buf));
        for(int b = 0; b < 100; b++)
        {
            if(!RunProcessBlock(hdr, "S1:Silence", b, in_buf, out_buf, kDefaultBlock, p, nullptr))
                return 1;
        }
    }

    // ---- Scenario 2: Stereo + cascade normaling (IN 1->2->3->4, 440 Hz, G1 pulse) ----
    double               s2_rms      = 0.0;
    float                s2_peak     = 0.0f;
    float                hud_ctrl[OLEARIA_NUM_CTRLS] = {0.5f, 0.6f, 0.5f, 0.4f};
    bool                 hud_gate_out = false;
    int                  oled_lit_px  = 0;
    std::vector<int16_t> wav_pcm;
    {
        constexpr int kS2Blocks = 600; // 200 ms @ 48 kHz
        if(wav_path)
            wav_pcm.reserve(static_cast<size_t>(kS2Blocks) * kDefaultBlock * 2u);

        BlockParams p;
        p.ctrl[0]    = 0.5f;
        p.ctrl[1]    = 0.6f;
        p.ctrl[2]    = 0.5f;
        p.ctrl[3]    = 0.4f;
        p.gate_in[1] = 0u;
        p.gate_trig[1] = 0u;

        BlockMetrics m;
        float        phase     = 0.0f;
        const float  phase_inc = kTwoPi * 440.0f / kSampleRate;

        for(int b = 0; b < kS2Blocks; b++)
        {
            for(size_t i = 0; i < kDefaultBlock; i++)
            {
                const float s = 0.4f * std::sin(phase);
                phase += phase_inc;
                if(phase > kTwoPi)
                    phase -= kTwoPi;
                in_buf[0][i] = s;
                in_buf[1][i] = s * 0.8f;
                // Daisy Patch cascade normaling IN 1 -> IN 2 -> IN 3 -> IN 4
                in_buf[2][i] = in_buf[1][i];
                in_buf[3][i] = in_buf[2][i];
            }
            p.gate_in[0]   = (b >= 300 && b < 450) ? 1u : 0u;
            p.gate_trig[0] = (b == 300) ? 1u : 0u;

            if(!RunProcessBlock(hdr, "S2:Cascade", b, in_buf, out_buf, kDefaultBlock, p, &m))
                return 1;

            if(wav_path)
            {
                for(size_t i = 0; i < kDefaultBlock; i++)
                {
                    auto to_i16 = [](float v) -> int16_t {
                        const float c = std::max(-1.0f, std::min(1.0f, v));
                        return static_cast<int16_t>(std::lrintf(c * 32767.0f));
                    };
                    wav_pcm.push_back(to_i16(out_buf[0][i]));
                    wav_pcm.push_back(to_i16(out_buf[1][i]));
                }
            }
        }

        s2_rms       = std::sqrt(m.energy_sum / (kS2Blocks * kDefaultBlock * OLEARIA_NUM_AUDIO_CH));
        s2_peak      = m.peak_abs;
        hud_gate_out = m.last_gate_out;
        if(s2_rms <= 1e-4)
        {
            std::fprintf(stderr,
                         "FAIL: %s [S2:Cascade] output was silent (rms=%.6f <= 1e-4)\n",
                         hdr->meta.name,
                         s2_rms);
            return 1;
        }

        // Capture OLED snapshot after active stereo + cascade scenario
        if(!RenderOledSnapshot(hdr, &host, hud_ctrl, false, false, hud_gate_out, &oled_lit_px))
            return 1;
    }

    // ---- Scenario 3: Independent 4-channel input (4 distinct frequencies, cascade broken) ----
    {
        constexpr float freqs[OLEARIA_NUM_AUDIO_CH] = {220.0f, 330.0f, 550.0f, 880.0f};
        constexpr float amps[OLEARIA_NUM_AUDIO_CH]  = {0.35f, 0.30f, 0.25f, 0.20f};
        float           phases[OLEARIA_NUM_AUDIO_CH] = {0.0f, 0.0f, 0.0f, 0.0f};

        BlockParams p;
        DefaultParamsFromMeta(hdr, p);
        for(int b = 0; b < 200; b++)
        {
            for(int ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
            {
                const float inc = kTwoPi * freqs[ch] / kSampleRate;
                for(size_t i = 0; i < kDefaultBlock; i++)
                {
                    in_buf[ch][i] = amps[ch] * std::sin(phases[ch]);
                    phases[ch] += inc;
                    if(phases[ch] > kTwoPi)
                        phases[ch] -= kTwoPi;
                }
            }
            if(!RunProcessBlock(hdr, "S3:QuadIndep", b, in_buf, out_buf, kDefaultBlock, p, nullptr))
                return 1;
        }
    }

    // ---- Scenario 4: Knob/CV sweeps & gate storms across variable block sizes ----
    {
        constexpr size_t kVarSizes[] = {1u, 4u, 8u, 16u, 32u, 48u};
        constexpr int    kNumSizes   = static_cast<int>(sizeof(kVarSizes) / sizeof(kVarSizes[0]));
        constexpr int    kS4Blocks   = 180;
        float            phase       = 0.0f;
        const float      phase_inc   = kTwoPi * 330.0f / kSampleRate;

        for(int b = 0; b < kS4Blocks; b++)
        {
            const size_t bs = kVarSizes[b % kNumSizes];
            for(size_t i = 0; i < bs; i++)
            {
                const float s = 0.5f * std::sin(phase);
                phase += phase_inc;
                if(phase > kTwoPi)
                    phase -= kTwoPi;
                in_buf[0][i] = s;
                in_buf[1][i] = -s * 0.7f;
                in_buf[2][i] = s * 0.5f;
                in_buf[3][i] = -s * 0.3f;
            }

            const float t = static_cast<float>(b) / static_cast<float>(kS4Blocks - 1);
            BlockParams p;
            p.ctrl[0]      = t;
            p.ctrl[1]      = 1.0f - t;
            p.ctrl[2]      = 0.5f + 0.5f * std::sin(t * kTwoPi * 3.0f);
            p.ctrl[3]      = 0.5f + 0.5f * std::cos(t * kTwoPi * 2.0f);
            p.gate_in[0]   = (b % 3 == 0) ? 1u : 0u;
            p.gate_in[1]   = (b % 5 < 2) ? 1u : 0u;
            p.gate_trig[0] = (b % 3 == 0) ? 1u : 0u;
            p.gate_trig[1] = (b % 5 == 0) ? 1u : 0u;
            p.bpm          = 90.0f + t * 90.0f;
            p.reset_trig   = (b == 90) ? 1u : 0u;

            OleariaMidiEvent midi[2];
            uint32_t         mc = 0u;
            if(b % 16 == 0)
            {
                midi[0] = {0x90u, static_cast<uint8_t>(48 + (b % 24)), 100u, 0u};
                midi[1] = {0xB0u, 1u, static_cast<uint8_t>(t * 127.0f), 0u};
                mc      = 2u;
            }
            else if(b % 16 == 8)
            {
                midi[0] = {0x80u, static_cast<uint8_t>(48 + ((b - 8) % 24)), 0u, 0u};
                mc      = 1u;
            }
            p.midi_events = mc ? midi : nullptr;
            p.midi_count  = mc;

            if(!RunProcessBlock(hdr, "S4:SweepStorm", b, in_buf, out_buf, bs, p, nullptr))
                return 1;
        }

        if(hdr->on_encoder)
        {
            hdr->on_encoder(1, false);
            hdr->on_encoder(-1, true);
        }
    }

    // ---- Scenario 5: Hostile input stress (+/-5.0 rails, -0.0f, subnormals 1e-40f) ----
    {
        BlockParams p;
        for(int b = 0; b < 60; b++)
        {
            for(size_t i = 0; i < kDefaultBlock; i++)
            {
                const size_t pattern = (static_cast<size_t>(b) + i) % 5u;
                float        v       = 0.0f;
                if(pattern == 0u)
                    v = 5.0f;
                else if(pattern == 1u)
                    v = -5.0f;
                else if(pattern == 2u)
                    v = -0.0f;
                else if(pattern == 3u)
                    v = 1e-40f;
                else
                    v = -1e-40f;

                in_buf[0][i] = v;
                in_buf[1][i] = -v;
                in_buf[2][i] = (i & 1u) ? 5.0f : 1e-40f;
                in_buf[3][i] = (i & 1u) ? -5.0f : -0.0f;
            }
            p.ctrl[0]      = (b & 1) ? 1.0f : 0.0f;
            p.ctrl[1]      = (b & 2) ? 1.0f : 0.0f;
            p.ctrl[2]      = (b & 4) ? 1.0f : 0.0f;
            p.ctrl[3]      = (b & 8) ? 1.0f : 0.0f;
            p.gate_in[0]   = (b & 1) ? 1u : 0u;
            p.gate_in[1]   = (b & 2) ? 1u : 0u;
            p.gate_trig[0] = (b & 1) ? 1u : 0u;
            p.gate_trig[1] = (b & 2) ? 1u : 0u;

            if(!RunProcessBlock(hdr, "S5:Hostile", b, in_buf, out_buf, kDefaultBlock, p, nullptr))
                return 1;
        }
    }

    // ---- Scenario 6: Lifecycle idempotency (deinit -> arena reset -> init -> state -> process) ----
    {
        if(hdr->deinit)
            hdr->deinit();

        ResetHostPerInit();
        if(!hdr->init(&host))
        {
            std::fprintf(stderr, "FAIL: %s [S6:Lifecycle] second init() returned false\n", hdr->meta.name);
            return 1;
        }

        BlockParams p;
        DefaultParamsFromMeta(hdr, p);
        float       phase     = 0.0f;
        const float phase_inc = kTwoPi * 440.0f / kSampleRate;

        auto fill_sine = [&](size_t bs) {
            for(size_t i = 0; i < bs; i++)
            {
                const float s = 0.25f * std::sin(phase);
                phase += phase_inc;
                if(phase > kTwoPi)
                    phase -= kTwoPi;
                for(int ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
                    in_buf[ch][i] = s;
            }
        };

        for(int b = 0; b < 25; b++)
        {
            fill_sine(kDefaultBlock);
            if(!RunProcessBlock(hdr, "S6:PreSave", b, in_buf, out_buf, kDefaultBlock, p, nullptr))
                return 1;
        }

        if(hdr->save_state && hdr->load_state)
        {
            std::vector<uint8_t> snapshot(65536u, 0u);
            const size_t         saved = hdr->save_state(snapshot.data(), snapshot.size());
            if(saved > snapshot.size())
            {
                std::fprintf(stderr, "FAIL: %s [S6:Lifecycle] save_state overflowed buffer\n", hdr->meta.name);
                return 1;
            }
            if(saved > 0u && !hdr->load_state(snapshot.data(), saved))
            {
                std::fprintf(stderr, "FAIL: %s [S6:Lifecycle] load_state returned false\n", hdr->meta.name);
                return 1;
            }
        }

        for(int b = 0; b < 25; b++)
        {
            fill_sine(kDefaultBlock);
            if(!RunProcessBlock(hdr, "S6:PostInit", b, in_buf, out_buf, kDefaultBlock, p, nullptr))
                return 1;
        }

        if(hdr->deinit)
            hdr->deinit();
    }

    if(pgm_path && !WriteOledPgm(pgm_path))
        return 1;

    if(wav_path && !WriteStereoWav(wav_path, wav_pcm, static_cast<uint32_t>(kSampleRate)))
        return 1;

    std::printf("[PASS] %-10s | params=[%s, %s, %s, %s] | sdram=%zu B | rms=%.4f | peak=%.3f | oled_px=%d | tape=%u fr\n",
                hdr->meta.name,
                hdr->meta.params[0].name,
                hdr->meta.params[1].name,
                hdr->meta.params[2].name,
                hdr->meta.params[3].name,
                initial_sdram_bytes,
                s2_rms,
                s2_peak,
                oled_lit_px,
                g_tape_valid_frames);

    if(show_oled)
        PrintOledAscii();

    return 0;
}
