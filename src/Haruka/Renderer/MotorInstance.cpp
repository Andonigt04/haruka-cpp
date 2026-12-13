#include "MotorInstance.h"


namespace Haruka { namespace Renderer {
MotorInstance& MotorInstance::getInstance() { static MotorInstance instance; return instance; }
}} // namespace Haruka::Renderer
