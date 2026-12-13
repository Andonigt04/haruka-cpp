#include "Haruka/Tools/Profiler.h"

#if defined(_WIN32)
namespace Haruka::Tools {
Profiler& Profiler::get() { thread_local Profiler p; return p; }
} // namespace Haruka::Tools
#endif
