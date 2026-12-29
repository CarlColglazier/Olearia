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
    volatile float             ctrl_values[4]  = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile float             ctrl_mapped[4]  = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile float             in_env[4]       = {0.0f, 0.0f, 0.0f, 0.0f};
    volatile bool              gate_in[2]      = {false, false};
    volatile bool              gate_out        = false;
    volatile float             cpu_load        = 0.0f;

    bool                       show_jack_map   = false;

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

class SettingsPage : public daisy::UiPage
{
  public:
    explicit SettingsPage(RuntimeUiState& state) : state_(state), cursor_(0) {}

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

        for(int idx = 0; idx < kTotalRows; idx++)
        {
            const int  y   = 13 + idx * 10;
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
    static constexpr int kRowSave        = 3;
    static constexpr int kRowBack        = 4;
    static constexpr int kTotalRows      = 5;

    RuntimeUiState& state_;
    int             cursor_;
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
            Close();
        }
        else if(cursor_ == kRowScenes)
        {
            if(GetParentUI())
                GetParentUI()->OpenPage(scene_page_);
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
    static constexpr int kRowSettings    = 3;
    static constexpr int kRowSaveDefault = 4;
    static constexpr int kRowBack        = 5;
    static constexpr int kTotalRows      = 6;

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
