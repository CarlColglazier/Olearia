#include "host/ReverbCore.hpp"

namespace
{

olearia_dsp::ReverbCore g_core;

bool AppletInit(const OleariaHostApi* host)
{
    return g_core.Init(host);
}

void AppletProcess(OleariaAudioFrame* frame)
{
    g_core.Process(frame);
}

void AppletDeinit(void)
{
    g_core.Deinit();
}

} // namespace

OLEARIA_DEFINE_APPLET(olearia_dsp::ReverbCore::MakeMeta("Reverb+"),
                      AppletInit,
                      AppletProcess,
                      nullptr,
                      nullptr,
                      AppletDeinit,
                      nullptr,
                      nullptr)
