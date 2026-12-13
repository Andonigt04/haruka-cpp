/**
 * @file RHIContext.h
 * @brief Interfaz de comandos de dibujo de UN frame.
 *
 * El backend GL ejecuta cada comando al momento; el backend Vulkan los graba en un
 * command buffer. El código llamador no nota la diferencia.
 *
 * @par API Status — FROZEN
 * Breaking changes will not be made without a major version bump.
 */
#pragma once

#include "RHITypes.h"
#include "RHIResources.h"

namespace Haruka::RHI
{
    class Context
    {
        public:
            virtual ~Context() = default;

            // --- Render passes: a dónde se dibuja. RenderPassHandle{} (id 0) = pantalla. ---
            virtual void beginRenderPass(RenderPassHandle target, const ClearValues& clear) = 0;
            virtual void endRenderPass() = 0;

            virtual void setViewport(int x, int y, int w, int h) = 0;
            virtual void clear(float r, float g, float b, float a) = 0; // limpia el pass activo

            // --- Bindings: qué se usa para el próximo draw. ---
            virtual void bindPipeline(PipelineHandle) = 0;                 // absorbe glUseProgram + estado
            /** @brief Ata un vertex buffer a un BINDING del layout (default 0). Una malla con
             *  streams separados llama una vez por stream. Vulkan: vkCmdBindVertexBuffers. */
            /// `offsetBytes`: primer byte del stream dentro del buffer. Permite meter varios lotes
            /// (instancias de varios draws) en UN buffer por frame en vez de un buffer por draw.
            virtual void bindVertexBuffer(BufferHandle, uint32_t binding = 0, size_t offsetBytes = 0) = 0;
            virtual void bindIndexBuffer(BufferHandle) = 0;
            virtual void bindUniformBuffer(uint32_t slot, BufferHandle) = 0;
            /** @brief Storage buffer (SSBO) para el shader. Datos por-draw indexados por gl_DrawID
             *  en el camino indirecto (terreno/agua). Vulkan: descriptor de storage buffer. */
            virtual void bindStorageBuffer(uint32_t slot, BufferHandle) = 0;
            virtual void bindTexture(uint32_t slot, TextureHandle, SamplerHandle = {}) = 0;

            // --- Draws. ---
            // instanceCount: nº de instancias (1 = draw normal). En Vulkan va NATIVO en
            // vkCmdDraw/vkCmdDrawIndexed, así que es un parámetro, no un método aparte.
            virtual void draw(uint32_t vertexCount, uint32_t first = 0,
                              uint32_t instanceCount = 1) = 0;                          // glDrawArrays[Instanced]
            virtual void drawIndexed(uint32_t indexCount, uint32_t first = 0,
                                     uint32_t instanceCount = 1) = 0;                   // glDrawElements[Instanced]
            /** @brief Multi-draw INDIRECTO: la GPU lee `drawCount` comandos del buffer `cmds`
             *  (cada uno de `stride` bytes). Colapsa miles de draws en una llamada — es como
             *  dibujan el terreno y el agua. GL: glMultiDrawElementsIndirect.
             *  Vulkan: vkCmdDrawIndexedIndirect (drawCount + stride son nativos).
             *  El vertex/index buffer y el pipeline deben estar ya bindeados. */
            virtual void drawIndexedIndirect(BufferHandle cmds, uint32_t drawCount,
                                             uint32_t stride, size_t offset = 0) = 0;
            /** @brief Multi-draw indirecto con el NÚMERO de comandos en la GPU: lee un uint32 de `countBuf` en
             *  `countOffset` (lo escribe un compute, p. ej. la compactación de `ClusterCull`) y dibuja como mucho
             *  `maxDraws`. GL 4.6: glMultiDrawElementsIndirectCount. Vulkan 1.2: vkCmdDrawIndexedIndirectCount
             *  (feature `drawIndirectCount`: ver `Device::supportsIndirectCount`). */
            virtual void drawIndexedIndirectCount(BufferHandle cmds, size_t offset, BufferHandle countBuf,
                                                  size_t countOffset, uint32_t maxDraws, uint32_t stride) = 0;
            virtual void dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;          // glDispatchCompute
            /** @brief Dispatch INDIRECTO (20-11): los grupos (x, y, z: tres uint32) los lee la GPU de `args` en `offset`,
             *  escritos por un compute anterior (un buffer `BufferUsage::Indirect`, que sirve también de almacenamiento).
             *  Para lanzar solo el trabajo que hay (los bloques con agua) sin volver a la CPU.
             *  GL: glDispatchComputeIndirect. Vulkan: vkCmdDispatchIndirect. */
            virtual void dispatchIndirect(BufferHandle args, size_t offset = 0) = 0;
            /** @brief Copia GPU→GPU entre buffers GRABADA EN EL FRAME, en orden con los dispatch de
             *  alrededor y con sus barreras: ve lo que escribieron los anteriores y los siguientes ven
             *  la copia. Para leer de la GPU SIN PARAR el frame: copia a un buffer Readback +
             *  `signalFence`, y se lee cuando salte (frames después). Fuera de un render pass (en
             *  Vulkan es ilegal dentro: se omite y avisa, como `dispatch`).
             *  ⚠️ `Device::copyBuffer` NO es esto: en Vulkan se envía al momento por su cuenta, antes
             *  que lo grabado en el frame en curso. GL: glCopyNamedBufferSubData. */
            virtual void copyBuffer(BufferHandle src, BufferHandle dst, size_t srcOffset,
                                    size_t dstOffset, size_t bytes) = 0;
            /** @brief Lo mismo con VARIOS tramos y un solo par de barreras (subir solo lo que cambió). */
            virtual void copyBufferRegions(BufferHandle src, BufferHandle dst,
                                           const BufferCopyRegion* regions, uint32_t count) = 0;

            // --- Fence / sync (GPU→CPU readback). ---
            /** @brief Inserta una fence en la cola de la GPU. Útil tras un dispatch para
             *  saber cuándo los SSBO de readback están completos. GL: glFenceSync.
             *  Vulkan: vkQueueSubmit + vkGetFenceStatus. */
            virtual FenceHandle signalFence() = 0;
            /** @brief Espera (o comprueba) una fence. timeoutNs = 0 → no bloquea (solo
             *  consulta). >0 → bloquea hasta ese límite. Devuelve true si señaló, false si
             *  timeout. Para esperar indefinido pasa UINT64_MAX. */
            virtual bool waitFence(FenceHandle, uint64_t timeoutNs = 0) = 0;
            virtual void deleteFence(FenceHandle) = 0;

            // --- Extra utilities needed by the renderer ---
            /** @brief Begin rendering to one face of a cubemap texture at a given mip level.
             *  The texture must have been created with cube=true.
             *  After endRenderPass(), the face is ready for sampling.
             *  Used by IBL precomputation. */
            virtual void beginRenderPassCubemapFace(TextureHandle cubemap, int face,
                                                     int mipLevel, const ClearValues& clear) = 0;

            /** @brief Blit/copy depth from src to dst render pass. For water depth copy. */
            virtual void blitDepth(RenderPassHandle src, RenderPassHandle dst,
                                   int w, int h) = 0;
            /** @brief Blit/copy color from src to dst render pass. For fluid refraction copy. */
            virtual void blitColor(RenderPassHandle src, RenderPassHandle dst,
                                   int w, int h) = 0;
            /** @brief Memory barrier after compute writes (GL: glMemoryBarrier). */
            virtual void memoryBarrier(uint32_t barriers = 0xFF) = 0;

            // ImGui (fase 7): el host pasa el ImDrawData del frame al Context antes de endFrame(),
            // que en Vulkan lo graba en el command buffer del frame dentro de un render pass propio
            // (capa de UI sobre el backbuffer). `void*` mantiene el RHI ajeno a ImGui.
            virtual void setUiDrawData(void* drawData) {}
    };
}
