#include "daisy_patch.h"
#include "daisysp.h"
#include "util/CpuLoadMeter.h"

#include "Applet.hpp"
#include "UIHardware.h"
#include "applets/NoiseApplet.hpp"
#include "applets/ReverbApplet.hpp"

using namespace daisy;

namespace
{

constexpr uint32_t kOledUpdateRateMs    = 50;    // 20 Hz
constexpr uint32_t kScreenSaverTimeOut  = 30000; // 30 seconds
constexpr int      kNumMainMenuItems    = 1;
constexpr int      kNumApplets          = 2;

DaisyPatch        patch;
UI                ui;
UiEventQueue      eventQueue;
FullScreenItemMenu mainMenu;
CpuLoadMeter      cpuLoad;

// Reverb delay memory in SDRAM (exact size required by torus::Reverb)
uint16_t DSY_SDRAM_BSS reverb_mem[torus::Reverb::kBufferSize];

// Applets
olearia::ReverbApplet reverbApplet(reverb_mem);
olearia::NoiseApplet  noiseApplet;

olearia::Applet* applets[kNumApplets] = {&reverbApplet, &noiseApplet};
int              activeAppletIndex    = -1;

// Menus
AbstractMenu::ItemConfig mainMenuItems[kNumMainMenuItems];
const char*              algoListValuesString[kNumApplets] = {"Reverb", "Noise"};
MappedStringListValue    algoListValue(algoListValuesString, kNumApplets, 0);

void InitUi()
{
    UI::SpecialControlIds specialControlIds;
    specialControlIds.okBttnId      = bttnEncoder;
    specialControlIds.menuEncoderId = encoderMain;

    UiCanvasDescriptor oledDisplayDescriptor;
    oledDisplayDescriptor.id_                = canvasOledDisplay;
    oledDisplayDescriptor.handle_            = &patch.display;
    oledDisplayDescriptor.updateRateMs_      = kOledUpdateRateMs;
    oledDisplayDescriptor.screenSaverOn      = false;
    oledDisplayDescriptor.screenSaverTimeOut = kScreenSaverTimeOut;
    oledDisplayDescriptor.clearFunction_     = &ClearCanvas;
    oledDisplayDescriptor.flushFunction_     = &FlushCanvas;

    ui.Init(eventQueue,
            specialControlIds,
            {oledDisplayDescriptor},
            canvasOledDisplay);
}

void InitUiPages()
{
    mainMenuItems[0].type                            = AbstractMenu::ItemType::valueItem;
    mainMenuItems[0].text                            = "Algorithm";
    mainMenuItems[0].asMappedValueItem.valueToModify = &algoListValue;
    mainMenu.Init(mainMenuItems, kNumMainMenuItems);
}

void GenerateUiEvents()
{
    if(patch.encoder.RisingEdge())
        eventQueue.AddButtonPressed(bttnEncoder, 1);

    if(patch.encoder.FallingEdge())
        eventQueue.AddButtonReleased(bttnEncoder);

    const auto increments = patch.encoder.Increment();
    if(increments != 0)
        eventQueue.AddEncoderTurned(encoderMain, increments, 12);
}

void AudioCallback(AudioHandle::InputBuffer  in,
                   AudioHandle::OutputBuffer out,
                   size_t                    size)
{
    cpuLoad.OnBlockStart();

    patch.ProcessAllControls();
    GenerateUiEvents();

    int selected = algoListValue.GetIndex();
    if(selected < 0 || selected >= kNumApplets)
        selected = 0;

    if(selected != activeAppletIndex)
    {
        activeAppletIndex = selected;
        applets[activeAppletIndex]->OnSelect();
    }

    applets[activeAppletIndex]->ProcessAudio(patch, in, out, size);

    cpuLoad.OnBlockEnd();
}

} // namespace

int main(void)
{
    patch.Init();
    patch.SetAudioBlockSize(olearia::kAudioBlockSize);

    const float sample_rate = patch.AudioSampleRate();
    cpuLoad.Init(sample_rate, olearia::kAudioBlockSize);

    for(int i = 0; i < kNumApplets; i++)
    {
        applets[i]->Init(sample_rate);
    }

    InitUi();
    InitUiPages();
    ui.OpenPage(mainMenu);

    patch.StartAdc();
    patch.StartAudio(AudioCallback);

    while(true)
    {
        ui.Process();
    }
}
