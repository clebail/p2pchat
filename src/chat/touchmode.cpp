#include "touchmode.h"

#include <QtGlobal>

namespace {

#ifdef Q_OS_ANDROID
bool g_enabled = true;
#else
bool g_enabled = qEnvironmentVariableIntValue("P2P_PHONE") != 0;
#endif

} // namespace

bool TouchMode::enabled()
{
    return g_enabled;
}

void TouchMode::setEnabled(bool on)
{
    g_enabled = on;
}
