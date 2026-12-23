/**
 * @file RHIOwned.h
 * @brief A GPU resource that frees itself: when it goes out of scope, when another one is assigned over it, or on `reset()`.
 *
 * A member written as `RHI::OwnedBuffer m_ubo;` needs no line in any `shutdown()`, so it cannot be forgotten there. It
 * converts to the plain handle, so `valid(m_ubo)`, `bindUniformBuffer(3, m_ubo)`... are written as always, and
 * `m_ubo = dev->createBuffer(...)` takes ownership and frees what was there before.
 *
 * - Move only: one resource, one owner. A plain `BufferHandle` is a VIEW (borrowed): whoever holds one never destroys it.
 * - `dev->destroy(m_ubo)` does not compile (it would be freed twice): use `reset()`.
 * - Not for data that lives on the CPU and the GPU at once: that is `Renderer/ResourceStore.h`.
 * - A `static` one dies after the device: after `setDevice(nullptr)` freeing is a no-op, because the device sweeps what
 *   is left. Correct, but it holds the memory until the game closes: `reset()` it if it must go earlier.
 */
#pragma once

#include "RHIDevice.h"

namespace Haruka::RHI
{
    template <class Handle>
    class Owned
    {
        public:
            Owned() = default;
            explicit Owned(Handle h) : m_h(h) {}
            ~Owned() { reset(); }

            Owned(const Owned&) = delete;
            Owned& operator=(const Owned&) = delete;
            Owned(Owned&& o) noexcept : m_h(o.release()) {}
            Owned& operator=(Owned&& o) noexcept { if (this != &o) adopt(o.release()); return *this; }
            Owned& operator=(Handle h) { adopt(h); return *this; }

            operator Handle() const { return m_h; }
            Handle get() const { return m_h; }

            /// Frees it now (Vulkan waits for the frames in flight by itself).
            void reset() { adopt(Handle{}); }
            /// Gives the resource up without freeing it: the caller owns it from here on.
            Handle release() { Handle h = m_h; m_h = Handle{}; return h; }

        private:
            void adopt(Handle h)
            {
                if (h.id == m_h.id) return;
                const Handle old = m_h;
                m_h = h;
                if (old.id != 0) if (Device* dev = device()) dev->destroy(old);
            }
            Handle m_h{};
    };

    using OwnedBuffer     = Owned<BufferHandle>;
    using OwnedTexture    = Owned<TextureHandle>;
    using OwnedSampler    = Owned<SamplerHandle>;
    using OwnedPipeline   = Owned<PipelineHandle>;
    using OwnedRenderPass = Owned<RenderPassHandle>;
}
