#include "Haruka/Renderer/FallbackTexture.h"
#include "Haruka/RHI/RHIDevice.h"

#include <array>

namespace Haruka::Renderer {

Haruka::RHI::TextureHandle fallbackTexture(FallbackTex kind) {
    static std::array<RHI::TextureHandle, (size_t)FallbackTex::Count> s_tex{};
    static RHI::Device* s_dev = nullptr;
    const size_t k = (size_t)kind;
    if (k >= s_tex.size()) return {};
    RHI::Device* dev = RHI::device();
    if (!dev) return {};
    // Los handles son del device que los creó: con otro device (los tests GPU pasan de GL a Vulkan en el
    // mismo proceso) eran inválidos, el bind se ignoraba y quedaba atada la textura anterior.
    if (dev != s_dev) { s_tex = {}; s_dev = dev; }
    if (RHI::valid(s_tex[k])) return s_tex[k];

    uint8_t px[4] = { 255, 255, 255, 255 };
    switch (kind) {
        case FallbackTex::Normal:   px[0] = 128; px[1] = 128; px[2] = 255; break;
        case FallbackTex::Metallic: px[0] = px[1] = px[2] = 0;             break;  // 0 = NO metal
        default: break;                                                            // blanco
    }
    RHI::TextureDesc td;
    td.width = 1; td.height = 1;
    td.format = RHI::Format::RGBA8;
    td.filter = RHI::Filter::Nearest;
    td.initialData = px;
    s_tex[k] = dev->createTexture(td);
    return s_tex[k];
}

} // namespace Haruka::Renderer
