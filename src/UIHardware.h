#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "daisy_patch.h"
#include "daisy.h"

enum ButtonIds
{
    bttnEncoder = 0,
    NUM_BUTTONS
};

enum EncoderIds
{
    encoderMain = 0,
    NUM_ENCODERS
};

enum CanvasIds
{
    canvasOledDisplay = 0,
    NUM_CANVASES
};

/**
 * @brief 128x64 1-bit OLED canvas wrapper mirroring all Host UI and Applet draw
 *        calls into a readable 1024-byte SSD1306 page buffer for USB-CDC capture.
 */
class MirroredOledCanvas : public daisy::OneBitGraphicsDisplayImpl<MirroredOledCanvas>
{
  public:
    using HwDisplay = decltype(daisy::DaisyPatch::display);

    static constexpr uint16_t kWidth    = 128;
    static constexpr uint16_t kHeight   = 64;
    static constexpr size_t   kBufBytes = (kWidth * kHeight) / 8; // 1024 B

    explicit MirroredOledCanvas(HwDisplay& hw) : hw_(hw)
    {
        std::memset(fb_, 0, sizeof(fb_));
    }

    uint16_t Height() const override { return kHeight; }
    uint16_t Width() const override { return kWidth; }

    void Fill(bool on) override
    {
        std::memset(fb_, on ? 0xFF : 0x00, sizeof(fb_));
        hw_.Fill(on);
    }

    void DrawPixel(uint_fast8_t x, uint_fast8_t y, bool on) override
    {
        if(x >= kWidth || y >= kHeight)
            return;
        const size_t  idx  = static_cast<size_t>(x) + (static_cast<size_t>(y) >> 3u) * kWidth;
        const uint8_t mask = static_cast<uint8_t>(1u << (y & 7u));
        if(on)
            fb_[idx] |= mask;
        else
            fb_[idx] &= static_cast<uint8_t>(~mask);
        hw_.DrawPixel(x, y, on);
    }

    void Update() override { hw_.Update(); }
    bool UpdateFinished() override { return hw_.UpdateFinished(); }

    const uint8_t* GetBuffer() const { return fb_; }

  private:
    HwDisplay& hw_;
    uint8_t    fb_[kBufBytes];
};

using OledDisplayType = MirroredOledCanvas;

inline void FlushCanvas(const daisy::UiCanvasDescriptor& canvasDescriptor)
{
    if(canvasDescriptor.id_ == canvasOledDisplay)
    {
        OledDisplayType& display = *static_cast<OledDisplayType*>(canvasDescriptor.handle_);
        display.Update();
    }
}

inline void ClearCanvas(const daisy::UiCanvasDescriptor& canvasDescriptor)
{
    if(canvasDescriptor.id_ == canvasOledDisplay)
    {
        OledDisplayType& display = *static_cast<OledDisplayType*>(canvasDescriptor.handle_);
        display.Fill(false);
    }
}
