#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include "daisy_patch.h"
#include "ui/UI.h"
#include "util/FixedCapStr.h"
#include "olearia_sdk.h"
#include "olearia_applet.hpp"
#include "UIHardware.h"
#include "host/AppletLoader.hpp"
#include "host/CrashGuard.hpp"
#include "host/LivingTape.hpp"

namespace olearia
{

struct RuntimeUiState
{
    const OleariaAppletHeader* active_header   = nullptr;
    const OleariaHostApi*      host_api        = nullptr;
    AppletLoader*              loader          = nullptr;
    LivingTape*                living_tape     = nullptr;
    int                        active_index    = 0;
    volatile float             ctrl_values[4]  = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile float             ctrl_mapped[4]  = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile float             in_env[4]       = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile bool              gate_in[2]      = {false, false};
    volatile bool              gate_out        = false;
    volatile float             cpu_load        = 0.0f;

    bool                       show_jack_map   = false;

    // Pending actions consumed safely by main()
    volatile int  requested_applet_index = -1;
    volatile bool requested_rescan       = false;
    volatile bool requested_save_default = false;
    volatile bool requested_toggle_tape  = false;

    // Toast notification banner
    char     toast_msg[32]   = {0};
    uint32_t toast_expire_ms = 0;

    void ShowToast(const char* msg, uint32_t duration_ms = 2500)
    {
        if(!msg)
            return;
        std::strncpy(toast_msg, msg, sizeof(toast_msg) - 1);
        toast_msg[sizeof(toast_msg) - 1] = '\0';
        toast_expire_ms                  = daisy::System::GetNow() + duration_ms;
    }
};

inline void FormatParamValue(char* dst, size_t dst_len, const OleariaParamDesc& p, float val)
{
    daisy::FixedCapStr<12> s;
    switch(p.unit)
    {
        case OLEARIA_UNIT_PCT:
            s.AppendInt(static_cast<int>(val + (val >= 0.0f ? 0.5f : -0.5f)));
            s.Append("%");
            break;
        case OLEARIA_UNIT_HZ:
            if(val >= 1000.0f)
            {
                const int khz10 = static_cast<int>(val / 100.0f + 0.5f);
                s.AppendInt(khz10 / 10);
                s.Append(".");
                s.AppendInt(khz10 % 10);
                s.Append("k");
            }
            else
            {
                s.AppendInt(static_cast<int>(val + 0.5f));
                s.Append("Hz");
            }
            break;
        case OLEARIA_UNIT_MS:
            s.AppendInt(static_cast<int>(val + 0.5f));
            s.Append("ms");
            break;
        case OLEARIA_UNIT_SEC:
        {
            const int s10 = static_cast<int>(val * 10.0f + 0.5f);
            s.AppendInt(s10 / 10);
            s.Append(".");
            s.AppendInt(s10 % 10);
            s.Append("s");
            break;
        }
        case OLEARIA_UNIT_DB:
            s.AppendInt(static_cast<int>(val + (val >= 0.0f ? 0.5f : -0.5f)));
            s.Append("dB");
            break;
        case OLEARIA_UNIT_SEMI:
            s.AppendInt(static_cast<int>(val + (val >= 0.0f ? 0.5f : -0.5f)));
            s.Append("st");
            break;
        case OLEARIA_UNIT_STEP:
            s.Append("#");
            s.AppendInt(static_cast<int>(val + 0.5f) + 1);
            break;
        default:
            s.AppendInt(static_cast<int>(val * 100.0f + 0.5f));
            break;
    }

    const char* cstr = s.Cstr();
    size_t      i    = 0;
    while(i + 1 < dst_len && cstr[i] != '\0')
    {
        dst[i] = cstr[i];
        i++;
    }
    dst[i] = '\0';
}

class BrowserPage : public daisy::UiPage
{
  public:
    explicit BrowserPage(RuntimeUiState& state) : state_(state), cursor_(0) {}

    void OnShow() override
    {
        cursor_ = state_.active_index >= 0 ? state_.active_index : 0;
        if(state_.living_tape)
            state_.living_tape->EnterMenuAutoHold();
    }

    void OnHide() override
    {
        if(state_.living_tape)
            state_.living_tape->ExitMenuAutoHold();
    }

    bool OnMenuEncoderTurned(int16_t turns, uint16_t) override
    {
        const int total = TotalItems();
        if(total <= 0)
            return true;
        cursor_ += turns;
        if(cursor_ < 0)
            cursor_ = 0;
        if(cursor_ >= total)
            cursor_ = total - 1;
        return true;
    }

    bool OnOkayButton(uint8_t numberOfPresses, bool) override
    {
        if(numberOfPresses == 0)
            return true;

        const int num_applets = static_cast<int>(state_.loader->GetCount());
        if(cursor_ < num_applets)
        {
            if(cursor_ != state_.active_index)
            {
                state_.requested_applet_index = cursor_;
            }
            state_.show_jack_map = false;
            Close();
        }
        else if(cursor_ == num_applets)
        {
            state_.show_jack_map = !state_.show_jack_map;
            Close();
        }
        else if(cursor_ == num_applets + 1)
        {
            state_.requested_rescan = true;
            cursor_                 = 0;
        }
        else if(cursor_ == num_applets + 2)
        {
            state_.requested_save_default = true;
            Close();
        }
        else
        {
            Close();
        }
        return true;
    }

    void Draw(const daisy::UiCanvasDescriptor& canvas) override
    {
        if(canvas.id_ != canvasOledDisplay)
            return;

        auto& display = *reinterpret_cast<OledDisplayType*>(canvas.handle_);

        display.DrawRect(0, 0, 127, 10, true, true);
        display.SetCursor(2, 2);
        display.WriteString("OLEARIA", Font_6x8, false);

        daisy::FixedCapStr<12> sd_badge;
        sd_badge.Append(state_.loader->IsSdMounted() ? "SD:OK" : "NO SD");
        display.SetCursor(94, 2);
        display.WriteString(sd_badge.Cstr(), Font_6x8, false);

        const int total       = TotalItems();
        const int num_applets = static_cast<int>(state_.loader->GetCount());
        const int kVisible    = 5;
        int       first       = cursor_ - (kVisible / 2);
        if(first < 0)
            first = 0;
        if(first > total - kVisible)
            first = total - kVisible;
        if(first < 0)
            first = 0;

        for(int row = 0; row < kVisible && (first + row) < total; row++)
        {
            const int  idx = first + row;
            const int  y   = 13 + row * 10;
            const bool sel = (idx == cursor_);

            if(sel)
                display.DrawRect(0, y - 1, 127, y + 8, true, true);

            daisy::FixedCapStr<24> line;
            if(idx < num_applets)
            {
                const auto& e = state_.loader->GetEntry(static_cast<size_t>(idx));
                line.Append(idx == state_.active_index ? "*" : " ");
                line.Append(e.is_builtin ? "I:" : (e.cached_bin ? "H:" : "S:"));
                line.Append(e.display_name);
            }
            else if(idx == num_applets)
            {
                line.Append(state_.show_jack_map ? " [HUD View]" : " [Jack Map]");
            }
            else if(idx == num_applets + 1)
            {
                line.Append(" [Rescan SD]");
            }
            else if(idx == num_applets + 2)
            {
                line.Append(" [Save Default]");
            }
            else
            {
                line.Append(" [Back]");
            }

            display.SetCursor(2, y);
            display.WriteString(line.Cstr(), Font_6x8, !sel);
        }
    }

  private:
    int TotalItems() const { return static_cast<int>(state_.loader->GetCount()) + 4; }

    RuntimeUiState& state_;
    int             cursor_;
};

class HudPage : public daisy::UiPage
{
  public:
    HudPage(RuntimeUiState& state, BrowserPage& browser)
    : state_(state), browser_(browser)
    {
    }

    bool OnMenuEncoderTurned(int16_t turns, uint16_t) override
    {
        if(!state_.show_jack_map && state_.active_header && state_.active_header->on_encoder)
        {
            CrashGuard::AppletCallScope scope;
            state_.active_header->on_encoder(turns, false);
            return true;
        }
        if(GetParentUI())
        {
            GetParentUI()->OpenPage(browser_);
        }
        return true;
    }

    bool OnOkayButton(uint8_t numberOfPresses, bool isRetriggering) override
    {
        if(numberOfPresses == 0)
            return true;

        // Long press (retrigger) ALWAYS opens Host Browser
        if(isRetriggering)
        {
            if(GetParentUI())
                GetParentUI()->OpenPage(browser_);
            return true;
        }

        if(!state_.show_jack_map && state_.active_header && state_.active_header->on_encoder)
        {
            CrashGuard::AppletCallScope scope;
            state_.active_header->on_encoder(0, true);
            return true;
        }

        if(GetParentUI())
        {
            GetParentUI()->OpenPage(browser_);
        }
        return true;
    }

    void Draw(const daisy::UiCanvasDescriptor& canvas) override
    {
        if(canvas.id_ != canvasOledDisplay)
            return;

        auto&                      display = *reinterpret_cast<OledDisplayType*>(canvas.handle_);
        const OleariaAppletHeader* hdr     = state_.active_header;

        if(state_.show_jack_map && hdr)
        {
            DrawJackMap(display, hdr);
            DrawToastIfActive(display);
            return;
        }

        // Delegate custom OLED drawing to applet (inside CrashGuard attribution scope)
        if(hdr && hdr->draw && state_.host_api)
        {
            {
                CrashGuard::AppletCallScope scope;
                hdr->draw(state_.host_api);
            }
            if(hdr->meta.applet_flags & OLEARIA_FLAG_ALLOW_HOST_BAR)
            {
                DrawHostTopBar(display, hdr);
            }
            DrawToastIfActive(display);
            return;
        }

        // Default self-documenting 4-bar HUD with real parameter units
        DrawHostTopBar(display, hdr);

        for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
        {
            const int y = 14 + i * 10;
            const OleariaParamDesc* p = hdr ? &hdr->meta.params[i] : nullptr;
            const char* label = (p && p->name[0] != '\0') ? p->name : "Ctrl";

            display.SetCursor(2, y);
            display.WriteString(label, Font_6x8, true);

            // Compact bar x=44..93 (50 px) + formatted unit readout x=96..127
            display.DrawRect(44, y + 1, 93, y + 7, true, false);
            float v = state_.ctrl_values[i];
            if(v < 0.0f)
                v = 0.0f;
            if(v > 1.0f)
                v = 1.0f;
            const int fill_w = static_cast<int>(v * 47.0f);
            if(fill_w > 0)
            {
                display.DrawRect(45, y + 2, 45 + fill_w, y + 6, true, true);
            }

            if(p)
            {
                char val_buf[10];
                FormatParamValue(val_buf, sizeof(val_buf), *p, state_.ctrl_mapped[i]);
                display.SetCursor(96, y);
                display.WriteString(val_buf, Font_6x8, true);
            }
        }

        // Bottom status bar: Gate indicators + Living Tape + source tag
        display.DrawLine(0, 54, 127, 54, true);
        display.SetCursor(2, 56);
        display.WriteString(state_.gate_in[0] ? "G1*" : "G1 ", Font_6x8, true);
        display.SetCursor(24, 56);
        display.WriteString(state_.gate_in[1] ? "G2*" : "G2 ", Font_6x8, true);
        display.SetCursor(46, 56);
        display.WriteString(state_.gate_out ? "GO*" : "GO ", Font_6x8, true);

        const bool tape_frozen = state_.living_tape && state_.living_tape->IsFrozen();
        display.SetCursor(68, 56);
        display.WriteString(tape_frozen ? "TP:H" : "TP:R", Font_6x8, true);

        const bool is_sd = (state_.active_index > 0);
        display.SetCursor(98, 56);
        display.WriteString(is_sd ? "[SD]" : "[INT]", Font_6x8, true);

        DrawToastIfActive(display);
    }

  private:
    void DrawHostTopBar(OledDisplayType& display, const OleariaAppletHeader* hdr)
    {
        display.DrawRect(0, 0, 127, 10, true, true);
        display.SetCursor(2, 2);
        display.WriteString(hdr ? hdr->meta.name : "Olearia", Font_6x8, false);

        int cpu_pct = static_cast<int>(state_.cpu_load * 100.0f + 0.5f);
        if(cpu_pct < 0)
            cpu_pct = 0;
        if(cpu_pct > 99)
            cpu_pct = 99;
        daisy::FixedCapStr<8> cpu_str;
        cpu_str.AppendInt(cpu_pct);
        cpu_str.Append("%");
        display.SetCursor(106, 2);
        display.WriteString(cpu_str.Cstr(), Font_6x8, false);
    }

    void DrawJackMap(OledDisplayType& display, const OleariaAppletHeader* hdr)
    {
        display.DrawRect(0, 0, 127, 10, true, true);
        display.SetCursor(2, 2);
        display.WriteString("JACKS:", Font_6x8, false);
        display.SetCursor(40, 2);
        display.WriteString(hdr->meta.name, Font_6x8, false);

        const uint32_t mask = hdr->meta.jack_mask;
        const auto     lbl  = [&](uint32_t idx, const char* fallback) -> const char* {
            return (mask & OLEARIA_JACK_BIT(idx)) && hdr->meta.jack_labels[idx][0] != '\0'
                       ? hdr->meta.jack_labels[idx]
                       : fallback;
        };

        // Row 1: IN 1-2 & OUT 1-2
        display.SetCursor(2, 13);
        display.WriteString(state_.in_env[0] > 0.05f ? "*" : " ", Font_6x8, true);
        display.SetCursor(8, 13);
        display.WriteString(lbl(OLEARIA_JACK_IN1, "I1:-"), Font_6x8, true);
        display.SetCursor(66, 13);
        display.WriteString(lbl(OLEARIA_JACK_OUT1, "O1:-"), Font_6x8, true);

        display.SetCursor(2, 23);
        display.WriteString(state_.in_env[1] > 0.05f ? "*" : " ", Font_6x8, true);
        display.SetCursor(8, 23);
        display.WriteString(lbl(OLEARIA_JACK_IN2, "I2:-"), Font_6x8, true);
        display.SetCursor(66, 23);
        display.WriteString(lbl(OLEARIA_JACK_OUT2, "O2:-"), Font_6x8, true);

        // Row 3: IN 3-4 & OUT 3-4
        display.SetCursor(2, 33);
        display.WriteString(state_.in_env[2] > 0.05f ? "*" : " ", Font_6x8, true);
        display.SetCursor(8, 33);
        display.WriteString(lbl(OLEARIA_JACK_IN3, "I3:-"), Font_6x8, true);
        display.SetCursor(66, 33);
        display.WriteString(lbl(OLEARIA_JACK_OUT3, "O3:-"), Font_6x8, true);

        display.SetCursor(2, 43);
        display.WriteString(state_.in_env[3] > 0.05f ? "*" : " ", Font_6x8, true);
        display.SetCursor(8, 43);
        display.WriteString(lbl(OLEARIA_JACK_IN4, "I4:-"), Font_6x8, true);
        display.SetCursor(66, 43);
        display.WriteString(lbl(OLEARIA_JACK_OUT4, "O4:-"), Font_6x8, true);

        // Row 5: Gates & CV Out summary
        display.DrawLine(0, 53, 127, 53, true);
        display.SetCursor(2, 55);
        display.WriteString(lbl(OLEARIA_JACK_GATE_IN1, "G1"), Font_6x8, true);
        display.SetCursor(46, 55);
        display.WriteString(lbl(OLEARIA_JACK_CV_OUT1, "CV1"), Font_6x8, true);
        display.SetCursor(90, 55);
        display.WriteString(lbl(OLEARIA_JACK_GATE_OUT, "GO"), Font_6x8, true);
    }

    void DrawToastIfActive(OledDisplayType& display)
    {
        if(state_.toast_msg[0] == '\0')
            return;
        if(static_cast<int32_t>(daisy::System::GetNow() - state_.toast_expire_ms) >= 0)
        {
            state_.toast_msg[0] = '\0';
            return;
        }
        display.DrawRect(2, 48, 125, 62, false, true);
        display.DrawRect(2, 48, 125, 62, true, false);
        display.SetCursor(6, 52);
        display.WriteString(state_.toast_msg, Font_6x8, true);
    }

    RuntimeUiState& state_;
    BrowserPage&    browser_;
};

} // namespace olearia
