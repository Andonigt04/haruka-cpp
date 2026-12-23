#pragma once

#include <glm/glm.hpp>
#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHITypes.h"

namespace Haruka { namespace Renderer {

class Shadow {
public:
    unsigned int shadowWidth, shadowHeight;

    Shadow(unsigned int width = 1024, unsigned int height = 1024);
    ~Shadow();

    void bindForWriting();

    Haruka::RHI::RenderPassHandle pass() const { return m_pass; }
    Haruka::RHI::TextureHandle depthTexture() const { return m_depthTex; }

private:
    void setupFramebuffer();
    Haruka::RHI::OwnedRenderPass m_pass;
    Haruka::RHI::TextureHandle m_depthTex;
};

}} // namespace Haruka::Renderer

