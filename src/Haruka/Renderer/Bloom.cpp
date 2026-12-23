#include "Bloom.h"
#include "Haruka/Tools/ErrorReporter.h"
#include "Haruka/RHI/RHIDevice.h"

namespace Haruka { namespace Renderer {

Bloom::Bloom(unsigned int width, unsigned int height) : width(width), height(height) {
    setupFramebuffer();
}

void Bloom::setupFramebuffer() {
    if (RHI::Device* dev = RHI::device()) {
        RHI::RenderTargetDesc d;
        d.width = width; d.height = height;
        d.colorFormats = { RHI::Format::RGBA16F, RHI::Format::RGBA16F };
        d.hasDepth = false;
        m_pass    = dev->createRenderTarget(d);
        m_bright  = dev->getColorTexture(m_pass, 0);
        m_blurred = dev->getColorTexture(m_pass, 1);
    }
}

Bloom::~Bloom() = default;   // `m_pass` frees itself, and its textures with it

}} // namespace Haruka::Renderer
