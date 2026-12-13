#include "Haruka/Core/ProgressHook.h"

namespace Haruka::Core {
ProgressFn& progressHook() { static ProgressFn fn; return fn; }
double& physicsFrameMs() { static double ms = 0.0; return ms; }
} // namespace Haruka::Core
