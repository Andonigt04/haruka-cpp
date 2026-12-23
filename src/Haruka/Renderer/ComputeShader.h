#pragma once

#include <string>
#include <glm/glm.hpp>
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHITypes.h"
#include "Haruka/RHI/RHIContext.h"

namespace Haruka { namespace Renderer {

class ComputeShader
{
public:
    ComputeShader(const std::string& computePath);
    ComputeShader(const char* computeSource);
    ~ComputeShader();

    void use() const;
    void dispatch(unsigned int x, unsigned int y, unsigned int z, RHI::Context* ctx = nullptr) const;

    Haruka::RHI::PipelineHandle getPipe() const { return m_pipe; }
    bool linked() const;

private:
    Haruka::RHI::OwnedPipeline m_pipe;
    std::string readFile(const std::string& filePath);
};

}} // namespace Haruka::Renderer

