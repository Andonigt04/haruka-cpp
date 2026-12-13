#include "Haruka/Tools/StartupReport.h"

namespace Haruka { namespace Tools {
StartupReport& StartupReport::get() { static StartupReport inst; return inst; }
}} // namespace Haruka::Tools
