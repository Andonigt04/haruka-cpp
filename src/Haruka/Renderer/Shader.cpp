#include "Haruka/Renderer/Shader.h"
#include <glad/glad.h>

namespace Haruka { namespace Renderer {

std::string Shader::s_baseDir = "assets/";

void Shader::use() const {
    if (ID) glUseProgram(ID);
}

}} // namespace Haruka::Renderer
