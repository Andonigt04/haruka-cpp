/**
 * @file VKContext.h
 * @brief Implementación Vulkan de RHI::Context — graba cada comando en el command buffer UNICO del
 *        frame que posee VKDevice (fase 5).
 *
 * Diferencia clave con GL:
 *  - En GL cada comando se ejecuta y un nuevo beginFrame() devuelve un context "fresco". En Vulkan
 *    TODO el frame se graba en UN command buffer: beginFrame() es idempotente (no re-adquiere la
 *    imagen ni reinicia el buffer) y solo endFrame() del frame real hace submit + present.
 *  - Los draws se ejecutan DESPUÉS (vacío): por eso los UBOs no se reescriben por draw — se usan
 *    descriptores en el set compartido (ring de sets, ver VKDevice::m_descRing).
 *  - El viewport de Vulkan tiene el origen arriba a la izquierda y el de GL abajo; se invierte con
 *    altura de viewport negativa (mismo truco que el spike).
 *
 * Constate: el descriptor set COMPARTIDO (set 0) se escribe por cada bind* (host-side, todos los
 * draws del frame) y se bindea de nuevo justo antes de cada draw → correcto incluso sin
 * descriptorBindingUpdateAfterBind (la unin está "en uso" por el command buffer si la bindearas
 * antes).
 */
#pragma once

#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/Vulkan/VKCommon.h"
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace Haruka::RHI::Vulkan
{
    class VKDevice;
    struct VKTexture;

    class VKContext : public Context
    {
        public:
            explicit VKContext(VKDevice& dev) : m_dev(dev) {}
            ~VKContext() override;

            // context (command recording) interfaces
            void beginRenderPass(RenderPassHandle target, const ClearValues& clear) override;
            void endRenderPass() override;
            void setViewport(int x, int y, int w, int h) override;
            void clear(float r, float g, float b, float a) override;

            void bindPipeline(PipelineHandle) override;
            void bindVertexBuffer(BufferHandle, uint32_t binding = 0, size_t offsetBytes = 0) override;
            void bindIndexBuffer(BufferHandle) override;
            void bindUniformBuffer(uint32_t slot, BufferHandle) override;
            void bindStorageBuffer(uint32_t slot, BufferHandle) override;
            void bindTexture(uint32_t slot, TextureHandle, SamplerHandle = {}) override;

            void draw(uint32_t vertexCount, uint32_t first = 0, uint32_t instanceCount = 1) override;
            void drawIndexed(uint32_t indexCount, uint32_t first = 0, uint32_t instanceCount = 1) override;
            void drawIndexedIndirect(BufferHandle cmds, uint32_t drawCount,
                                     uint32_t stride, size_t offset = 0) override;
            void dispatch(uint32_t x, uint32_t y, uint32_t z) override;
            void dispatchIndirect(BufferHandle args, size_t offset = 0) override;

            void copyBuffer(BufferHandle src, BufferHandle dst, size_t srcOffset, size_t dstOffset, size_t bytes) override;
            void copyBufferRegions(BufferHandle src, BufferHandle dst, const BufferCopyRegion* regions, uint32_t count) override;
            FenceHandle signalFence() override;
            bool waitFence(FenceHandle, uint64_t timeoutNs = 0) override;
            void deleteFence(FenceHandle) override;

            void beginRenderPassCubemapFace(TextureHandle cubemap, int face,
                                            int mipLevel, const ClearValues& clear) override;
            void blitDepth(RenderPassHandle src, RenderPassHandle dst, int w, int h) override;
            void blitColor(RenderPassHandle src, RenderPassHandle dst, int w, int h) override;
            void memoryBarrier(uint32_t barriers = 0xFF) override;

            // ImGui (fase 7): se guarda el ImDrawData del frame; VKDevice::endFrame() lo dibuja en
            // su propio render pass sobre el backbuffer antes de presentar.
            void setUiDrawData(void* drawData) override { m_uiDrawData = drawData; }

        private:
            std::vector<VkBufferCopy> m_copyRegions;   ///< reutilizado por `copyBufferRegions`
            friend class VKDevice;

            VKDevice& m_dev;

            // Estado del pass activo: para bloquear draws fuera de un pass y para las transiciones
            // de final de pass. m_rtColorTex guarda las texturas de color del RT activo (para
            // pasarlas a SHADER_READ al acabar); m_backbuffer indica pantalla.
            RenderPassHandle m_target{};       // active render-pass target (o vacío)
            VkExtent2D       m_extent{};       // tamaño actual (viewport/scissor default)
            int              m_vpX = 0, m_vpY = 0, m_vpW = 0, m_vpH = 0;   // viewport vigente
            bool             m_vpPending = false;   // setViewport fuera de pass → se aplica al entrar
            bool             m_inPass = false;
            bool             m_hasDepth = false;   // el pass activo tiene attachment de profundidad

            // Pipeline pendiente del próximo draw + estado copiado (topología, teselación).
            PipelineHandle   m_pipeline{};
            bool             m_hasPipeline = false;
            bool             m_compute = false;

            // Vertex/index buffers pendientes de bindear (definir al draw). 8 bindings máx.
            VkBuffer m_vbs[8] = {};
            bool     m_vbUsed[8] = {};
            VkDeviceSize m_vbOff[8] = {};
            VkBuffer m_ib = VK_NULL_HANDLE;

            // Cada draw consume UN descriptor set del ring del device; todos los bind* desde el draw anterior
            // escriben en ese set. m_descDirty distingue "escribir de nuevo al mismo set (aún no
            // bindeado)" de "empezar una batch nueva (el set anterior ya se usó → pedir otro)".
            VkDescriptorSet m_curSet = VK_NULL_HANDLE;
            bool            m_descDirty = false;

            // ── ESTADO DE BINDINGS "A LA OPENGL" ────────────────────────────────────────────────
            //
            // ⚠️ ESTO ES LO QUE HACÍA QUE LA ESCENA SALIERA NEGRA EN VULKAN.
            //
            // En OpenGL los bindings son ESTADO PEGAJOSO: atas el UBO 0 una vez y sigue ahí hasta
            // que lo cambies. El motor está escrito con esa semántica — un pase ata sus texturas y
            // dibuja muchas veces sin volver a atarlas.
            //
            // En Vulkan un descriptor set es una TABLA COMPLETA. Aquí cada batch de binds consume un
            // set NUEVO del ring, y un set recién reservado tiene contenido indefinido: solo
            // contiene lo que se le escriba. Sin sombra, el primer `bind*` tras un draw estrenaba un
            // set en el que solo estaba ESE slot, y todo lo demás quedaba sin definir o —peor—
            // heredado de otro pase. Medido en una captura: el binding 0 se ataba unas veces con
            // `SimplePlanetUBO` (176 B) y otras con `PerFrameData` (240 B), así que los draws de
            // escena leían el UBO del planeta como si fuera el suyo: `view`/`projection` basura,
            // geometría fuera de pantalla, pantalla negra — mientras el terreno, que sí ata el suyo
            // justo antes, se seguía viendo.
            //
            // La sombra guarda TODO lo atado y se vuelca íntegra en cada set nuevo, que es lo que
            // devuelve la semántica pegajosa que el motor espera.
        public:
            /**
             * @brief Olvida un recurso DESTRUIDO del estado pegajoso de descriptores.
             *
             * ⚠️ SIN ESTO, DESTRUIR UN RECURSO DEJA UNA BOMBA. `flushShadowInto` replica el último
             * descriptor atado en cada set nuevo, y guardaba `VkBuffer`/`VkImageView` EN CRUDO. Si el
             * recurso se destruye —un render target que se recrea al cambiar de resolución, una
             * textura de planeta al regenerarlo, un buffer temporal— el estado sigue apuntando a un
             * objeto muerto y lo escribe en el siguiente set: SIGSEGV dentro del driver, con una
             * traza que señala a `vkUpdateDescriptorSets` y no al culpable.
             *
             * Es el mismo fallo que tenía `m_pendingTransition` con sus punteros, y se arregla igual:
             * lo que caduca tiene que poder olvidarse.
             */
            void forgetBuffer(VkBuffer b);
            void forgetImageView(VkImageView v);
            /// El mismo buffer lógico cambió de VkBuffer (copia por frame en vuelo, o renombrado al
            /// cambiar de tamaño): el estado pegajoso que apuntaba al viejo pasa al nuevo.
            void remapBuffer(VkBuffer from, VkBuffer to);

        private:
            std::map<uint32_t, VkDescriptorBufferInfo> m_shadowUbo;   // binding final -> buffer
            std::map<uint32_t, VkDescriptorBufferInfo> m_shadowSsbo;
            std::map<uint32_t, VkDescriptorImageInfo>  m_shadowTex;

            /// Vuelca la sombra entera en `set`. Se llama justo al estrenar un set del ring.
            void flushShadowInto(VkDescriptorSet set);

            // ── CACHÉ DE SETS POR CONTENIDO ─────────────────────────────────────────────────────────
            //
            // ⚠️ UN SET NUEVO POR DISPATCH AGOTABA EL ANILLO. Cada `bind*` tras un draw estrenaba un set del
            // anillo (`kDescRing` por frame en vuelo); el mar abierto (~100 dispatches por subpaso, un UBO por
            // pase) y el solve de las columnas en la GPU (~11 pases por vuelta, hasta 200 vueltas) pasaban de
            // 2048 en un frame: "anillo agotado" y un frame de 2 s en la GPU (27-10). Pero esos programas
            // REPITEN los mismos estados de enlaces frame tras frame. Ahora los `bind*` solo apuntan la sombra,
            // y antes de cada draw/dispatch se busca un set ya escrito con EXACTAMENTE ese estado (los
            // VkBuffer/VkImageView/sampler reales, que en un Dynamic cambian por frame en vuelo). Un set de la
            // caché no se reescribe NUNCA (sin update-after-bind). Si un recurso se destruye, sus sets salen de
            // la caché y se liberan pasados los frames en vuelo. Pool lleno: fuera los que no se han usado en
            // esos frames; si ni así, el anillo de siempre.
            struct CachedSet { VkDescriptorSet set = VK_NULL_HANDLE; std::vector<uint64_t> key; uint64_t lastUse = 0; };
            static constexpr uint32_t kCacheSets = 4096;
            VkDescriptorPool m_cachePool = VK_NULL_HANDLE;
            uint32_t m_cacheCount = 0;
            std::unordered_map<uint64_t, std::vector<CachedSet>> m_setCache;   ///< hash del estado → sets
            std::unordered_map<uint64_t, std::vector<uint64_t>> m_cacheByRes;  ///< recurso → hashes que lo usan
            std::vector<std::pair<VkDescriptorSet, uint64_t>> m_cacheGrave;    ///< (set, frame en que salió)
            std::vector<uint64_t> m_stateKey;                                   ///< el estado de ahora (reusado)
            VkDescriptorSet cachedSet();                ///< el set de la caché del estado de ahora (o nulo)
            void dropFromCache(uint64_t res);           ///< fuera los sets que usan `res`
            void reclaimCache(bool evictIdle);          ///< libera lo caducado (y, si hace falta, lo ocioso)

                        // Cache del render a la cara/mip de un cubemap (IBL). Vivo mientras exista el context.
            // Cada framebuffer usa una image view de una cara a un mip (owned aquí: se destruyen
            // libres en el dtor). El render pass viene del device (cachado por formato).
            std::map<std::string, VkFramebuffer> m_cubeFbs;
            std::vector<VkImageView>             m_cubeViews;

            // ImDrawData del frame (ImGui) o nullptr si no se pidió dibujar UI este frame.
            void*                                m_uiDrawData = nullptr;

            bool ensurePipeline();
            VkDescriptorSet nextDescSet();                 // siguiente set libre del ring del device
            VkImage         colorImageOf(RenderPassHandle); // imagen de color del pass (o 0)
            VkImage         depthImageOf(RenderPassHandle); // imagen de profundidad del pass (o 0)
            // Layout SEGUIDO de esas imagenes, o nullptr si no se sigue (backbuffer: queda siempre en
            // su layout de attachment). Ver `copyAttachment`.
            VkImageLayout*  colorLayoutOf(RenderPassHandle);
            VkImageLayout*  depthLayoutOf(RenderPassHandle);
            VkImageAspectFlags depthAspectOfPass(RenderPassHandle);
            void            copyAttachment(VkImage s, VkImageLayout* sLayout, VkImage d, VkImageLayout* dLayout,
                                           VkImageLayout fixedLayout, VkImageAspectFlags barrierAspect,
                                           VkImageAspectFlags copyAspect, int w, int h);

            // Transiciones UNDEFINED → SHADER_READ diferidas desde bindTexture dentro de un pase
            // activo (dónde una barrier es ilegal) y aplicadas en endRenderPass, ya fuera del pase.
            /**
             * @brief Transiciones de layout diferidas al final del pase.
             *
             * ⚠️ GUARDA HANDLES, NO PUNTEROS. Antes era `std::vector<VKTexture*>` y eso es un
             * use-after-free esperando: si una textura se DESTRUYE entre su `bindTexture` y el
             * `endRenderPass` —un rebuild de terreno, un render target que se recrea al cambiar de
             * resolución— el puntero queda muerto. Y el guard `if (!t || !t->image)` no lo detecta,
             * porque la memoria liberada todavía parece válida: se lee basura y el driver revienta
             * dentro de `vkCmdPipelineBarrier` con una traza que no señala a nadie.
             *
             * Con el handle, `m_dev.texture(h)` devuelve null en cuanto el recurso ya no está, que
             * es exactamente lo que un identificador con vida propia sabe hacer y un puntero no.
             */
            std::vector<TextureHandle> m_pendingTransition;
    };
}