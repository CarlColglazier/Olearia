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
#include "host/HostSidecars.hpp"
#include "host/LivingTape.hpp"
#include "host/SceneDeck.hpp"

namespace olearia
{

struct RuntimeUiState
{
    const OleariaAppletHeader* active_header   = nullptr;
    const OleariaHostApi*      host_api        = nullptr;
    AppletLoader*              loader          = nullptr;
    LivingTape*                living_tape     = nullptr;
    SceneDeck*                 scene_deck      = nullptr;
    HostSidecars*              sidecars        = nullptr;
    int                        active_index    = 0;
    volatile float             ctrl_raw[4]     = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile float             ctrl_values[4]  = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile float             ctrl_mapped[4]  = {0.0f, 0.0f, 0.0f, 0.0f};
    float                      ctrl_min[4]     = {0.0f, 0.0f, 0.0f, 0.0f};
    float                      ctrl_max[4]     = {1.0f, 1.0f, 1.0f, 1.0f};
    volatile float             in_env[4]       = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile bool              gate_in[2]      = {false, false};
    volatile float             cv_out[2]       = {0.0f, 0.0f};
    volatile bool              gate_out        = false;
    volatile uint8_t           in_patched_mask = 0u;
    volatile float             cpu_load        = 0.0f;

    bool                       show_jack_map   = false;
    uint8_t                    jack_map_page   = 0u;

    // Live Host Settings (mirrored into QspiSettingsStore on [Save Settings])
    volatile uint32_t          screensaver_ms     = 30000u;
    volatile bool              guardrails_enabled = true;
    volatile uint8_t           tape_ch_mode       = 0u;

    // Pending actions consumed safely by main()
    volatile int  requested_applet_index   = -1;
    volatile bool requested_rescan         = false;
    volatile bool requested_save_default   = false;
    volatile bool requested_toggle_tape    = false;
    volatile int  requested_capture_scene  = -1;
    volatile int  requested_recall_scene   = -1;
    volatile bool requested_toggle_gate_adv = false;
    volatile bool requested_apply_settings = false;
    volatile bool requested_bounce_tape    = false;
    volatile bool requested_save_ctrl_cal  = false;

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

inline void CopyTrunc(char* dst, size_t max_chars, const char* src)
{
    size_t i = 0;
    if(src)
    {
        while(i < max_chars && src[i] != '\0')
        {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

inline void FormatCvVolts(char* dst, float norm01)
{
    float v = norm01;
    if(v < 0.0f)
        v = 0.0f;
    if(v > 1.0f)
        v = 1.0f;
    const int v10 = static_cast<int>(v * 50.0f + 0.5f);
    dst[0]        = static_cast<char>('0' + (v10 / 10));
    dst[1]        = '.';
    dst[2]        = static_cast<char>('0' + (v10 % 10));
    dst[3]        = 'V';
    dst[4]        = '\0';
}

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

class SceneSidecarPage : public daisy::UiPage
{
  public:
    explicit SceneSidecarPage(RuntimeUiState& state)
    : state_(state), cursor_(0), save_mode_(false), editing_(false)
    {
    }

    void OnShow() override
    {
        editing_ = false;
        if(state_.living_tape)
            state_.living_tape->EnterMenuAutoHold();
    }

    void OnHide() override
    {
        editing_ = false;
        if(state_.living_tape)
            state_.living_tape->ExitMenuAutoHold();
    }

    bool OnMenuEncoderTurned(int16_t turns, uint16_t) override
    {
        if(editing_ && state_.sidecars)
        {
            if(cursor_ == kRowBpm)
            {
                state_.sidecars->SetBpm(state_.sidecars->GetBpm() + static_cast<float>(turns * 2));
            }
            else if(cursor_ >= kRowLfo0 && cursor_ <= kRowLfo3)
            {
                const size_t c = static_cast<size_t>(cursor_ - kRowLfo0);
                state_.sidecars->SetCtrlModDepth(
                    c, state_.sidecars->GetCtrlModDepth(c) + static_cast<float>(turns) * 0.1f);
            }
            return true;
        }

        cursor_ += turns;
        if(cursor_ < 0)
            cursor_ = 0;
        if(cursor_ >= kTotalRows)
            cursor_ = kTotalRows - 1;
        return true;
    }

    bool OnOkayButton(uint8_t numberOfPresses, bool isRetriggering) override
    {
        if(numberOfPresses == 0)
            return true;

        if(isRetriggering)
        {
            editing_ = false;
            Close();
            return true;
        }

        if(editing_)
        {
            editing_ = false;
            return true;
        }

        if(cursor_ == kRowMode)
        {
            save_mode_ = !save_mode_;
        }
        else if(cursor_ >= kRowScene0 && cursor_ <= kRowScene3)
        {
            const int slot = cursor_ - kRowScene0;
            if(save_mode_)
                state_.requested_capture_scene = slot;
            else
                state_.requested_recall_scene = slot;
        }
        else if(cursor_ == kRowGateAdv)
        {
            state_.requested_toggle_gate_adv = true;
        }
        else if(cursor_ == kRowBpm || (cursor_ >= kRowLfo0 && cursor_ <= kRowLfo3))
        {
            editing_ = true;
        }
        else if(cursor_ == kRowBack)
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
        display.WriteString(editing_ ? "SCENES/MOD [EDIT]" : "SCENES & MOD", Font_6x8, false);

        const int kVisible = 5;
        int       first    = cursor_ - (kVisible / 2);
        if(first < 0)
            first = 0;
        if(first > kTotalRows - kVisible)
            first = kTotalRows - kVisible;

        for(int row = 0; row < kVisible && (first + row) < kTotalRows; row++)
        {
            const int  idx = first + row;
            const int  y   = 13 + row * 10;
            const bool sel = (idx == cursor_);

            if(sel)
                display.DrawRect(0, y - 1, 127, y + 8, true, true);

            daisy::FixedCapStr<24> line;
            if(idx == kRowMode)
            {
                line.Append(save_mode_ ? " Mode: SAVE" : " Mode: RECALL");
            }
            else if(idx >= kRowScene0 && idx <= kRowScene3)
            {
                const size_t slot   = static_cast<size_t>(idx - kRowScene0);
                const bool   active = state_.scene_deck && state_.scene_deck->GetActiveIndex() == slot;
                const bool   valid  = state_.scene_deck && state_.scene_deck->IsSlotValid(slot);
                line.Append(active ? "*" : " ");
                line.Append("Scene ");
                line.AppendInt(static_cast<int>(slot + 1));
                line.Append(valid ? " [OK]" : " [--]");
            }
            else if(idx == kRowGateAdv)
            {
                const bool on = state_.scene_deck && state_.scene_deck->IsGateAdvanceEnabled();
                line.Append(on ? " G2 Adv: ON" : " G2 Adv: OFF");
            }
            else if(idx == kRowBpm)
            {
                const int bpm = state_.sidecars
                                    ? static_cast<int>(state_.sidecars->GetBpm() + 0.5f)
                                    : 120;
                line.Append(editing_ && sel ? ">BPM: " : " BPM: ");
                line.AppendInt(bpm);
            }
            else if(idx >= kRowLfo0 && idx <= kRowLfo3)
            {
                const size_t c   = static_cast<size_t>(idx - kRowLfo0);
                const int    pct = state_.sidecars
                                    ? static_cast<int>(state_.sidecars->GetCtrlModDepth(c) * 100.0f
                                                       + (state_.sidecars->GetCtrlModDepth(c) >= 0.0f
                                                              ? 0.5f
                                                              : -0.5f))
                                    : 0;
                line.Append(editing_ && sel ? ">LFO>C" : " LFO>C");
                line.AppendInt(static_cast<int>(c + 1));
                line.Append(": ");
                if(pct > 0)
                    line.Append("+");
                line.AppendInt(pct);
                line.Append("%");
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
    static constexpr int kRowMode    = 0;
    static constexpr int kRowScene0  = 1;
    static constexpr int kRowScene3  = 4;
    static constexpr int kRowGateAdv = 5;
    static constexpr int kRowBpm     = 6;
    static constexpr int kRowLfo0    = 7;
    static constexpr int kRowLfo3    = 10;
    static constexpr int kRowBack    = 11;
    static constexpr int kTotalRows  = 12;

    RuntimeUiState& state_;
    int             cursor_;
    bool            save_mode_;
    bool            editing_;
};

class CalKnobsPage : public daisy::UiPage
{
  public:
    explicit CalKnobsPage(RuntimeUiState& state) : state_(state), step_(0)
    {
        for(int i = 0; i < 4; i++)
        {
            avg_raw_[i] = 0.0f;
            ccw_raw_[i] = 0.0f;
        }
    }

    void OnShow() override
    {
        step_ = 0;
        for(int i = 0; i < 4; i++)
        {
            avg_raw_[i] = state_.ctrl_raw[i];
            ccw_raw_[i] = 0.0f;
        }
        if(state_.living_tape)
            state_.living_tape->EnterMenuAutoHold();
    }

    void OnHide() override
    {
        if(state_.living_tape)
            state_.living_tape->ExitMenuAutoHold();
    }

    bool OnOkayButton(uint8_t numberOfPresses, bool isRetriggering) override
    {
        if(numberOfPresses == 0)
            return true;

        if(isRetriggering)
        {
            state_.ShowToast("Cal cancelled");
            Close();
            return true;
        }

        if(step_ == 0)
        {
            for(int i = 0; i < 4; i++)
                ccw_raw_[i] = avg_raw_[i];
            step_ = 1;
            return true;
        }

        // Validate span on all 4 channels before committing
        float next_min[4];
        float next_max[4];
        for(int i = 0; i < 4; i++)
        {
            const float cw_val = avg_raw_[i];
            const float span   = cw_val - ccw_raw_[i];
            if(span < 0.50f)
            {
                state_.ShowToast("Range too small!");
                Close();
                return true;
            }
            // Small 0.4% inward margin so parked knobs hold solid 0% / 100%
            float lo = ccw_raw_[i] + 0.004f;
            float hi = cw_val - 0.004f;
            if(lo < 0.0f)
                lo = 0.0f;
            if(hi > 1.0f)
                hi = 1.0f;
            if(hi - lo < 0.40f)
            {
                state_.ShowToast("Range too small!");
                Close();
                return true;
            }
            next_min[i] = lo;
            next_max[i] = hi;
        }

        for(int i = 0; i < 4; i++)
        {
            state_.ctrl_min[i] = next_min[i];
            state_.ctrl_max[i] = next_max[i];
        }
        state_.requested_save_ctrl_cal = true;
        Close();
        return true;
    }

    void Draw(const daisy::UiCanvasDescriptor& canvas) override
    {
        if(canvas.id_ != canvasOledDisplay)
            return;

        // Smooth live raw ADC readings while the page is displayed
        for(int i = 0; i < 4; i++)
            avg_raw_[i] += 0.25f * (state_.ctrl_raw[i] - avg_raw_[i]);

        auto& display = *reinterpret_cast<OledDisplayType*>(canvas.handle_);
        display.DrawRect(0, 0, 127, 10, true, true);
        display.SetCursor(2, 2);
        display.WriteString(step_ == 0 ? "CAL KNOBS 1/2" : "CAL KNOBS 2/2", Font_6x8, false);

        display.SetCursor(2, 14);
        display.WriteString(step_ == 0 ? "Unplug CV, turn CCW" : "Turn all knobs CW", Font_6x8, true);

        for(int i = 0; i < 4; i++)
        {
            const int x   = (i % 2) * 64 + 2;
            const int y   = 27 + (i / 2) * 11;
            int       pct = static_cast<int>(avg_raw_[i] * 100.0f + 0.5f);
            if(pct < 0)
                pct = 0;
            if(pct > 100)
                pct = 100;

            daisy::FixedCapStr<12> cell;
            cell.Append("C");
            cell.AppendInt(i + 1);
            cell.Append(": ");
            cell.AppendInt(pct);
            cell.Append("%");
            display.SetCursor(x, y);
            display.WriteString(cell.Cstr(), Font_6x8, true);
        }

        display.DrawLine(0, 52, 127, 52, true);
        display.SetCursor(2, 55);
        display.WriteString(step_ == 0 ? "Click=Set  Hold=Exit" : "Click=Save Hold=Exit",
                            Font_6x8,
                            true);
    }

  private:
    RuntimeUiState& state_;
    int             step_;
    float           avg_raw_[4];
    float           ccw_raw_[4];
};

class SettingsPage : public daisy::UiPage
{
  public:
    SettingsPage(RuntimeUiState& state, CalKnobsPage& cal_page)
    : state_(state), cal_page_(cal_page), cursor_(0), scroll_(0)
    {
    }

    void OnShow() override
    {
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
        cursor_ += turns;
        if(cursor_ < 0)
            cursor_ = 0;
        if(cursor_ >= kTotalRows)
            cursor_ = kTotalRows - 1;
        if(cursor_ < scroll_)
            scroll_ = cursor_;
        if(cursor_ >= scroll_ + kVisibleRows)
            scroll_ = cursor_ - kVisibleRows + 1;
        return true;
    }

    bool OnOkayButton(uint8_t numberOfPresses, bool isRetriggering) override
    {
        if(numberOfPresses == 0)
            return true;

        if(isRetriggering)
        {
            Close();
            return true;
        }

        if(cursor_ == kRowScreensaver)
        {
            const uint32_t cur = state_.screensaver_ms;
            if(cur == 0u)
                state_.screensaver_ms = 15000u;
            else if(cur <= 15000u)
                state_.screensaver_ms = 30000u;
            else if(cur <= 30000u)
                state_.screensaver_ms = 60000u;
            else if(cur <= 60000u)
                state_.screensaver_ms = 300000u;
            else
                state_.screensaver_ms = 0u;
            state_.requested_apply_settings = true;
        }
        else if(cursor_ == kRowGuardrails)
        {
            state_.guardrails_enabled       = !state_.guardrails_enabled;
            state_.requested_apply_settings = true;
        }
        else if(cursor_ == kRowTapeMode)
        {
            state_.tape_ch_mode = (state_.tape_ch_mode == 0u) ? 1u : 0u;
            state_.requested_apply_settings = true;
        }
        else if(cursor_ == kRowCalKnobs)
        {
            if(GetParentUI())
                GetParentUI()->OpenPage(cal_page_);
        }
        else if(cursor_ == kRowSave)
        {
            state_.requested_apply_settings = true;
            state_.requested_save_default   = true;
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
        display.WriteString("HOST SETTINGS", Font_6x8, false);

        for(int vis = 0; vis < kVisibleRows; vis++)
        {
            const int idx = scroll_ + vis;
            if(idx >= kTotalRows)
                break;

            const int  y   = 13 + vis * 10;
            const bool sel = (idx == cursor_);
            if(sel)
                display.DrawRect(0, y - 1, 127, y + 8, true, true);

            daisy::FixedCapStr<24> line;
            if(idx == kRowScreensaver)
            {
                const uint32_t ms = state_.screensaver_ms;
                line.Append(" Screen: ");
                if(ms == 0u)
                    line.Append("OFF");
                else if(ms < 60000u)
                {
                    line.AppendInt(static_cast<int>(ms / 1000u));
                    line.Append("s");
                }
                else
                {
                    line.AppendInt(static_cast<int>(ms / 60000u));
                    line.Append("m");
                }
            }
            else if(idx == kRowGuardrails)
            {
                line.Append(state_.guardrails_enabled ? " Guardrails: ON" : " Guardrails: OFF");
            }
            else if(idx == kRowTapeMode)
            {
                line.Append(state_.tape_ch_mode == 0u ? " Tape: DRY+WET" : " Tape: QUAD IN");
            }
            else if(idx == kRowCalKnobs)
            {
                line.Append(" [Cal Knobs]");
            }
            else if(idx == kRowSave)
            {
                line.Append(" [Save to QSPI]");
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
    static constexpr int kRowScreensaver = 0;
    static constexpr int kRowGuardrails  = 1;
    static constexpr int kRowTapeMode    = 2;
    static constexpr int kRowCalKnobs    = 3;
    static constexpr int kRowSave        = 4;
    static constexpr int kRowBack        = 5;
    static constexpr int kTotalRows      = 6;
    static constexpr int kVisibleRows    = 5;

    RuntimeUiState& state_;
    CalKnobsPage&   cal_page_;
    int             cursor_;
    int             scroll_;
};

class AppletListPage : public daisy::UiPage
{
  public:
    AppletListPage(RuntimeUiState& state, daisy::UiPage& browser_page)
    : state_(state), browser_page_(browser_page), cursor_(0)
    {
    }

    void OnShow() override
    {
        const int num_applets = static_cast<int>(state_.loader->GetCount());
        if(state_.active_index >= 0 && state_.active_index < num_applets)
            cursor_ = state_.active_index;
        else
            cursor_ = 0;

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

    bool OnOkayButton(uint8_t numberOfPresses, bool isRetriggering) override
    {
        if(numberOfPresses == 0)
            return true;

        if(isRetriggering)
        {
            Close();
            return true;
        }

        const int num_applets = static_cast<int>(state_.loader->GetCount());
        if(cursor_ < num_applets)
        {
            if(cursor_ != state_.active_index)
            {
                state_.requested_applet_index = cursor_;
            }
            state_.show_jack_map = false;
            daisy::UI* parent    = GetParentUI();
            Close();
            if(parent)
                parent->ClosePage(browser_page_);
        }
        else if(cursor_ == num_applets)
        {
            state_.requested_rescan = true;
            cursor_                 = 0;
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
        display.WriteString("APPLETS", Font_6x8, false);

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
                line.Append(" [Rescan SD]");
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
    int TotalItems() const { return static_cast<int>(state_.loader->GetCount()) + 2; }

    RuntimeUiState& state_;
    daisy::UiPage&  browser_page_;
    int             cursor_;
};

class BrowserPage : public daisy::UiPage
{
  public:
    BrowserPage(RuntimeUiState& state, SceneSidecarPage& scene_page, SettingsPage& settings_page)
    : state_(state),
      scene_page_(scene_page),
      settings_page_(settings_page),
      applets_page_(state, *this),
      cursor_(0)
    {
    }

    void OnShow() override
    {
        cursor_ = kRowApplets;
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
        cursor_ += turns;
        if(cursor_ < 0)
            cursor_ = 0;
        if(cursor_ >= kTotalRows)
            cursor_ = kTotalRows - 1;
        return true;
    }

    bool OnOkayButton(uint8_t numberOfPresses, bool isRetriggering) override
    {
        if(numberOfPresses == 0)
            return true;

        if(isRetriggering)
        {
            Close();
            return true;
        }

        if(cursor_ == kRowApplets)
        {
            if(GetParentUI())
                GetParentUI()->OpenPage(applets_page_);
        }
        else if(cursor_ == kRowJackMap)
        {
            state_.show_jack_map = !state_.show_jack_map;
            if(state_.show_jack_map)
                state_.jack_map_page = 0u;
            Close();
        }
        else if(cursor_ == kRowScenes)
        {
            if(GetParentUI())
                GetParentUI()->OpenPage(scene_page_);
        }
        else if(cursor_ == kRowBounceTape)
        {
            state_.requested_bounce_tape = true;
            Close();
        }
        else if(cursor_ == kRowSettings)
        {
            if(GetParentUI())
                GetParentUI()->OpenPage(settings_page_);
        }
        else if(cursor_ == kRowSaveDefault)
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

        const int num_applets = static_cast<int>(state_.loader->GetCount());
        const int kVisible    = 5;
        int       first       = cursor_ - (kVisible / 2);
        if(first < 0)
            first = 0;
        if(first > kTotalRows - kVisible)
            first = kTotalRows - kVisible;

        for(int row = 0; row < kVisible && (first + row) < kTotalRows; row++)
        {
            const int  idx = first + row;
            const int  y   = 13 + row * 10;
            const bool sel = (idx == cursor_);

            if(sel)
                display.DrawRect(0, y - 1, 127, y + 8, true, true);

            daisy::FixedCapStr<24> line;
            if(idx == kRowApplets)
            {
                line.Append(" [Applets (");
                line.AppendInt(num_applets);
                line.Append(")]");
            }
            else if(idx == kRowJackMap)
            {
                line.Append(state_.show_jack_map ? " [HUD View]" : " [Jack Map]");
            }
            else if(idx == kRowScenes)
            {
                line.Append(" [Scenes & Mod]");
            }
            else if(idx == kRowBounceTape)
            {
                line.Append(" [Bounce Tape->SD]");
            }
            else if(idx == kRowSettings)
            {
                line.Append(" [Settings]");
            }
            else if(idx == kRowSaveDefault)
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
    static constexpr int kRowApplets     = 0;
    static constexpr int kRowJackMap     = 1;
    static constexpr int kRowScenes      = 2;
    static constexpr int kRowBounceTape  = 3;
    static constexpr int kRowSettings    = 4;
    static constexpr int kRowSaveDefault = 5;
    static constexpr int kRowBack        = 6;
    static constexpr int kTotalRows      = 7;

    RuntimeUiState&   state_;
    SceneSidecarPage& scene_page_;
    SettingsPage&     settings_page_;
    AppletListPage    applets_page_;
    int               cursor_;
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
        if(state_.show_jack_map)
        {
            int p = (static_cast<int>(state_.jack_map_page) + static_cast<int>(turns)) % 3;
            if(p < 0)
                p += 3;
            state_.jack_map_page = static_cast<uint8_t>(p);
            return true;
        }
        if(state_.active_header && state_.active_header->on_encoder)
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

        if(state_.show_jack_map)
        {
            state_.show_jack_map = false;
            return true;
        }

        if(state_.active_header && state_.active_header->on_encoder)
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

    void DrawJackTopBar(OledDisplayType&           display,
                        const OleariaAppletHeader* hdr,
                        const char*                section,
                        const char*                page_tag)
    {
        display.DrawRect(0, 0, 127, 10, true, true);
        display.SetCursor(2, 2);
        display.WriteString(section, Font_6x8, false);

        char app_name[12];
        CopyTrunc(app_name, 10, hdr ? hdr->meta.name : "Olearia");
        display.SetCursor(40, 2);
        display.WriteString(app_name, Font_6x8, false);

        display.SetCursor(108, 2);
        display.WriteString(page_tag, Font_6x8, false);
    }

    void DrawJackMap(OledDisplayType& display, const OleariaAppletHeader* hdr)
    {
        const uint32_t mask = hdr->meta.jack_mask;
        const auto     lbl  = [&](uint32_t idx, const char* fallback) -> const char* {
            return (mask & OLEARIA_JACK_BIT(idx)) && hdr->meta.jack_labels[idx][0] != '\0'
                       ? hdr->meta.jack_labels[idx]
                       : fallback;
        };

        const uint8_t page = state_.jack_map_page % 3u;

        // Page 1/3: Audio IN 1-4 & OUT 1-4 with live cascade jack-sense
        if(page == 0u)
        {
            DrawJackTopBar(display, hdr, "AUDIO", "1/3");

            const uint8_t pmask  = state_.in_patched_mask;
            const auto    in_tag = [&](int ch) -> const char* {
                if(ch == 0)
                    return (pmask & 0x01u) ? "*" : " ";
                if(pmask & static_cast<uint8_t>(1u << ch))
                    return "P"; // independent cable detected
                return (state_.in_env[ch] > 0.03f) ? "=" : " "; // '=' = cascade normal
            };

            display.DrawLine(63, 12, 63, 51, true);
            for(int ch = 0; ch < OLEARIA_NUM_AUDIO_CH; ch++)
            {
                const int y = 13 + ch * 10;
                char      num_prefix[3];
                num_prefix[0] = static_cast<char>('1' + ch);
                num_prefix[1] = ':';
                num_prefix[2] = '\0';

                char in_lbl[8];
                char out_lbl[8];
                CopyTrunc(in_lbl, 7, lbl(OLEARIA_JACK_IN1 + static_cast<uint32_t>(ch), "-"));
                CopyTrunc(out_lbl, 7, lbl(OLEARIA_JACK_OUT1 + static_cast<uint32_t>(ch), "-"));

                display.SetCursor(1, y);
                display.WriteString(in_tag(ch), Font_6x8, true);
                display.SetCursor(7, y);
                display.WriteString(num_prefix, Font_6x8, true);
                display.SetCursor(19, y);
                display.WriteString(in_lbl, Font_6x8, true);

                display.SetCursor(66, y);
                display.WriteString(num_prefix, Font_6x8, true);
                display.SetCursor(78, y);
                display.WriteString(out_lbl, Font_6x8, true);
            }

            display.DrawLine(0, 53, 127, 53, true);
            display.SetCursor(2, 55);
            display.WriteString("IN: *Act P:Cab =:Nrm", Font_6x8, true);
            return;
        }

        // Page 2/3: CTRL 1-4 CV inputs (auto-derived from jack_labels or params[0..3])
        if(page == 1u)
        {
            DrawJackTopBar(display, hdr, "CV IN", "2/3");

            bool any_voct = false;
            bool any_lfo  = false;
            for(int i = 0; i < OLEARIA_NUM_CTRLS; i++)
            {
                const int               y = 13 + i * 10;
                const OleariaParamDesc& p = hdr->meta.params[i];
                const uint32_t          j = OLEARIA_JACK_CTRL1 + static_cast<uint32_t>(i);
                const char* raw_lbl = ((mask & OLEARIA_JACK_BIT(j)) && hdr->meta.jack_labels[j][0])
                                          ? hdr->meta.jack_labels[j]
                                          : (p.name[0] ? p.name : "-");

                const bool has_lfo
                    = state_.sidecars
                      && fabsf(state_.sidecars->GetCtrlModDepth(static_cast<size_t>(i))) > 0.005f;
                char mode_ch = ':';
                if(p.mode == OLEARIA_CTRL_1VOCT)
                {
                    mode_ch  = 'V';
                    any_voct = true;
                }
                else if(has_lfo)
                {
                    mode_ch = '~';
                    any_lfo = true;
                }
                else if(p.mode == OLEARIA_CTRL_RAW_CV)
                {
                    mode_ch = 'R';
                }

                char tag[4];
                tag[0] = 'C';
                tag[1] = static_cast<char>('1' + i);
                tag[2] = mode_ch;
                tag[3] = '\0';

                char c_lbl[7];
                CopyTrunc(c_lbl, 6, raw_lbl);

                display.SetCursor(2, y);
                display.WriteString(tag, Font_6x8, true);
                display.SetCursor(20, y);
                display.WriteString(c_lbl, Font_6x8, true);

                // Live knob + CV sum meter (x=58..91) + formatted unit readout (x=95..125)
                display.DrawRect(58, y + 1, 91, y + 7, true, false);
                float v = state_.ctrl_values[i];
                if(v < 0.0f)
                    v = 0.0f;
                if(v > 1.0f)
                    v = 1.0f;
                const int fill_w = static_cast<int>(v * 31.0f);
                if(fill_w > 0)
                    display.DrawRect(59, y + 2, 59 + fill_w, y + 6, true, true);

                char val_buf[10];
                char val_short[6];
                FormatParamValue(val_buf, sizeof(val_buf), p, state_.ctrl_mapped[i]);
                CopyTrunc(val_short, 5, val_buf);
                display.SetCursor(95, y);
                display.WriteString(val_short, Font_6x8, true);
            }

            display.DrawLine(0, 53, 127, 53, true);
            display.SetCursor(2, 55);
            if(any_voct)
                display.WriteString("V:1V/Oct(pot CCW)+CV", Font_6x8, true);
            else if(any_lfo)
                display.WriteString("~:HostLFO  CV+Knob", Font_6x8, true);
            else
                display.WriteString("CV sums w/ Knob 0-5V", Font_6x8, true);
            return;
        }

        // Page 3/3: GATE IN 1-2, CV OUT 1-2, GATE OUT (including Host Sidecar ownership)
        DrawJackTopBar(display, hdr, "GT/CV", "3/3");

        const bool g2_scene = state_.scene_deck && state_.scene_deck->IsGateAdvanceEnabled();
        const bool owns_cv1 = ((hdr->meta.applet_flags & OLEARIA_FLAG_OWNS_CV_OUT_1) != 0u)
                              || ((mask & OLEARIA_JACK_BIT(OLEARIA_JACK_CV_OUT1)) != 0u);
        const bool owns_cv2 = ((hdr->meta.applet_flags & OLEARIA_FLAG_OWNS_CV_OUT_2) != 0u)
                              || ((mask & OLEARIA_JACK_BIT(OLEARIA_JACK_CV_OUT2)) != 0u);
        const bool owns_go  = ((hdr->meta.applet_flags & OLEARIA_FLAG_OWNS_GATE_OUT) != 0u)
                             || ((mask & OLEARIA_JACK_BIT(OLEARIA_JACK_GATE_OUT)) != 0u);

        char name_buf[9];
        char volt_buf[5];

        // G1 IN
        CopyTrunc(name_buf, 8, lbl(OLEARIA_JACK_GATE_IN1, "-"));
        display.SetCursor(2, 13);
        display.WriteString("G1 In :", Font_6x8, true);
        display.SetCursor(46, 13);
        display.WriteString(name_buf, Font_6x8, true);
        display.SetCursor(102, 13);
        display.WriteString(state_.gate_in[0] ? "[HI]" : " -- ", Font_6x8, true);

        // G2 IN
        CopyTrunc(name_buf, 8, g2_scene ? "SceneAdv" : lbl(OLEARIA_JACK_GATE_IN2, "-"));
        display.SetCursor(2, 23);
        display.WriteString("G2 In :", Font_6x8, true);
        display.SetCursor(46, 23);
        display.WriteString(name_buf, Font_6x8, true);
        display.SetCursor(102, 23);
        display.WriteString(state_.gate_in[1] ? "[HI]" : " -- ", Font_6x8, true);

        // CV OUT 1
        CopyTrunc(name_buf, 8, owns_cv1 ? lbl(OLEARIA_JACK_CV_OUT1, "Applet") : "HostLFO");
        FormatCvVolts(volt_buf, state_.cv_out[0]);
        display.SetCursor(2, 33);
        display.WriteString("CV1Out:", Font_6x8, true);
        display.SetCursor(46, 33);
        display.WriteString(name_buf, Font_6x8, true);
        display.SetCursor(102, 33);
        display.WriteString(volt_buf, Font_6x8, true);

        // CV OUT 2
        CopyTrunc(name_buf, 8, owns_cv2 ? lbl(OLEARIA_JACK_CV_OUT2, "Applet") : "HostS&H");
        FormatCvVolts(volt_buf, state_.cv_out[1]);
        display.SetCursor(2, 43);
        display.WriteString("CV2Out:", Font_6x8, true);
        display.SetCursor(46, 43);
        display.WriteString(name_buf, Font_6x8, true);
        display.SetCursor(102, 43);
        display.WriteString(volt_buf, Font_6x8, true);

        // GATE OUT
        CopyTrunc(name_buf, 8, owns_go ? lbl(OLEARIA_JACK_GATE_OUT, "Applet") : "HostClk");
        display.SetCursor(2, 53);
        display.WriteString("Gt Out:", Font_6x8, true);
        display.SetCursor(46, 53);
        display.WriteString(name_buf, Font_6x8, true);
        display.SetCursor(102, 53);
        display.WriteString(state_.gate_out ? "[HI]" : " -- ", Font_6x8, true);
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
