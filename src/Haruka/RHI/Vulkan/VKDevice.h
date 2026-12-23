/**
 * @file VKDevice.h
 * @brief Implementación Vulkan de RHI::Device. Posee las tablas de recursos VK y el contexto VK.
 */
#pragma once

#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/Vulkan/VKCommon.h"
#include "Haruka/RHI/Vulkan/VKSwapchain.h"

#include <vector>
#include <memory>
#include <functional>
#include <map>

namespace Haruka::RHI::Vulkan
{
    class VKContext;

    // --- Recursos VK internos. Un handle.id == índice+1 en la tabla correspondiente. ---
    struct VKBuffer
    {
        VkBuffer       buffer  = VK_NULL_HANDLE;
        VkDeviceMemory memory  = VK_NULL_HANDLE;
        void*          mapped  = nullptr;   // mapeo persistente (Dynamic/Stream/Readback host-visible)
        size_t         size    = 0;
        VkBufferUsageFlags usage = 0;
        bool           hostVisible = false;
        // ── FRAMES EN VUELO (ver VKDevice::kMaxFrames) ──────────────────────────────────────────
        // `buffer/memory/mapped` son SIEMPRE la copia del frame que se graba. Un buffer que la CPU
        // reescribe (`updateBuffer`) pasa a tener UNA COPIA POR FRAME EN VUELO y una sombra en CPU:
        // escribir la del frame N+1 no toca la que la GPU aún lee del N.
        bool           versioned = false;
        bool           readback  = false;   ///< BufferMemory::Readback: leer exige esperar a la GPU
        bool           upload    = false;   ///< BufferMemory::Upload: la CPU escribe su mapeo, nunca se versiona
        bool           indirect  = false;   ///< lo escribe la GPU (contadores): nunca se versiona
        VkBuffer       vbuf[2]   = {};
        VkDeviceMemory vmem[2]   = {};
        void*          vmap[2]   = {};
        size_t         dirtyLo[2] = { 0, 0 }, dirtyHi[2] = { 0, 0 };   ///< rango de la sombra que falta copiar
        std::vector<uint8_t> shadow;
        mutable uint64_t lastUse = 0;       ///< último frame (índice + 1) que lo ató
    };
    struct VKTexture
    {
        VkImage        image  = VK_NULL_HANDLE;
        VkImageView    view   = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkSampler      sampler = VK_NULL_HANDLE;   // sampler propio (equivalente a los params GL de la textura)
        VkFormat       format = VK_FORMAT_UNDEFINED;
        uint32_t       width = 0, height = 0;
        uint32_t       layers = 1;
        uint32_t       depth = 1;      // >1 = imagen 3D (TextureDesc::depth)
        uint32_t       mipLevels = 1;
        bool           cube = false;
        bool           array = false;
        // Layout de imagen MÁS RECIENTE conocido. La fase 5 (VKContext) lo mantiene para insertar
        // solo las transiciones de layout que falten (UNDEFINED → SHADER_READ_OPTIMAL al muestrear).
        VkImageLayout  layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };
    struct VKSampler { VkSampler id = VK_NULL_HANDLE; };

    struct VKPipeline
    {
        VkPipeline       handle = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;   // layout COMPARTIDO (no owned por el pipeline)
        bool             compute = false;
        // Fase 5: pipelines SOLO se crean contra el backbuffer (fase 4). Para dibujar a targets
        // offscreen se construye una VARIANTE por (pipeline, render pass) de forma perezosa; guardamos
        // la descripcion original y el SPV compilado para poder recompilar contra otro render pass.
        PipelineDesc                          desc;
        std::vector<std::vector<uint32_t>>    spv;
        // Topología/estado copiados para que el VKContext grabe draws sin releer el pool (que puede
        // realocar). Igual que GLContext copia lo que cada draw necesita.
        PrimitiveTopology topology = PrimitiveTopology::Triangles;
        uint32_t          patchVertices = 0;      // >0 solo con topology == Patches
        uint32_t          bindingCount = 0;       // vertex bindings (máx 8)
        // Fase 4: el descriptor set layout es COMPARTIDO por todos los pipelines (set 0 con slots
        // UBO/SSBO/textura). Se crea una sola vez en el device; ver PLAN_VULKAN.md §4.3.
    };

    struct VKRenderTarget
    {
        VkRenderPass   renderPass  = VK_NULL_HANDLE;   // compartido/cacheado por el device (no owned aquí)
        VkFramebuffer  framebuffer = VK_NULL_HANDLE;
        std::vector<TextureHandle> colors;    // 0..N attachments de color (owned)
        TextureHandle  depthTex;               // profundidad como textura/cubemap (o vacío)
        VkImage        depthImage  = VK_NULL_HANDLE;   // profundidad como renderbuffer (o 0)
        VkDeviceMemory depthMemory = VK_NULL_HANDLE;
        VkImageView    depthView   = VK_NULL_HANDLE;
        /// Layout conocido de `depthImage` (el de `depthTex` va en su `VKTexture::layout`): el pase
        /// que CONSERVA la profundidad y `blitDepth` necesitan saber de donde transicionar.
        VkImageLayout  depthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        uint32_t       width = 0, height = 0;
        /// Descripción con la que se creó: hace falta para pedir la VARIANTE de render pass
        /// según se quiera limpiar o conservar (ver `renderPassFor`).
        RenderTargetDesc desc;
    };

    struct VKFence { VkFence sync = VK_NULL_HANDLE; };

    class VKDevice : public Device
    {
        public:
            /** `preferredGpus`: nombres por orden de preferencia (ver `Device::create`). */
            explicit VKDevice(SDL_Window* window, std::vector<std::string> preferredGpus = {});

            /** @brief Lista las GPUs con una instancia TEMPORAL. No toca el device en uso.
             *  @return false si Vulkan no está disponible (sin loader, sin driver) → el llamante
             *          informa de la de OpenGL en vez de dejar la lista vacía y sin explicación. */
            static bool enumerate(SDL_Window* window, std::vector<Device::AdapterInfo>& out);
            ~VKDevice() override;

            friend class VKContext;

            BufferHandle     createBuffer(BufferUsage, size_t bytes, const void* data, BufferMemory) override;
            void             updateBuffer(BufferHandle, size_t offset, size_t bytes, const void* data) override;
            void             uploadBuffer(BufferHandle, size_t bytes, const void* data) override;
            void             copyBuffer(BufferHandle src, BufferHandle dst, size_t srcOffset, size_t dstOffset, size_t bytes) override;
            TextureHandle    createTexture(const TextureDesc&) override;
            SamplerHandle    createSampler(const SamplerDesc&) override;
            PipelineHandle   createPipeline(const PipelineDesc&) override;
            RenderPassHandle createRenderTarget(const RenderTargetDesc&) override;
            TextureHandle    getColorTexture(RenderPassHandle, uint32_t index) override;
            TextureHandle    getDepthTexture(RenderPassHandle) override;
            Format           backbufferDepthFormat() override;
            uint32_t         nativeTexture(TextureHandle) override;
            uint32_t         nativeFramebuffer(RenderPassHandle) override;
            uint32_t         nativeProgram(PipelineHandle) override;
            uint32_t         nativeBuffer(BufferHandle) override;
            uint64_t         imguiTextureId(TextureHandle) override;
            const void*      mappedData(BufferHandle) override;
            void*            mappedWrite(BufferHandle) override;
            void             updateCubemapFace(TextureHandle tex, int face, int width, int height,
                                                Format format, const void* data) override;

            void destroy(BufferHandle) override;
            void destroy(TextureHandle) override;
            void destroy(SamplerHandle) override;
            void destroy(PipelineHandle) override;
            void destroy(RenderPassHandle) override;

            Context* beginFrame() override;
            void     endFrame() override;
            void gpuScopeBegin(const char* name) override;
            void gpuScopeEnd() override;
            const std::vector<GpuScope>& gpuScopes() const override { return m_gpuScopesDone; }
            uint64_t gpuScopesFrame() const override { return m_gpuScopesDoneFrame; }
            // ImGui (fase 7): inicia ImGui_ImplVulkan + render pass/framebuffers propios para dibujar
            // la UI sobre el backbuffer. Solo Vulkan; los demás backends no-op.
            bool     initUi() override;
            Backend  backend() const override { return Backend::Vulkan; }
            bool     supportsIndirectCount() const override { return m_indirectCount; }
            void     setVsync(bool fifo) override;
            const std::string& deviceName() const override { return m_deviceName; }
            size_t liveResources() const override { return m_buffers.size() - m_freeBuffers.size() + m_textures.size() - m_freeTextures.size() + m_pipelines.size() - m_freePipelines.size(); }
            void     readPixels(int x, int y, int w, int h, Format format, void* data) override;
            void     waitIdle() override;
            // Retorna el tamaño en píxeles del swapchain (extent físico de presentación). El host lo usa
            // para ajustar DisplayFramebufferScale de ImGui (el tamaño lógico de SDL puede diferir).
            void     framebufferSize(uint32_t& w, uint32_t& h) const override;

            /** @brief true si se creó un device y queue VK aprovechables. La fábrica Device::create
             *  lo consulta para decidir si quedarse con Vulkan o caer al fallback de OpenGL. */
            bool ready() const { return m_device != VK_NULL_HANDLE && m_swapchain && m_swapchain->valid(); }

            const VKBuffer*       buffer(BufferHandle h) const          { return get(m_buffers, h.id); }
            const VKTexture*      texture(TextureHandle h) const        { return get(m_textures, h.id); }
            const VKSampler*      sampler(SamplerHandle h) const        { return get(m_samplers, h.id); }
            const VKPipeline*     pipeline(PipelineHandle h) const       { return get(m_pipelines, h.id); }
            const VKRenderTarget* renderTarget(RenderPassHandle h) const { return get(m_targets, h.id); }
            const VkFence*        fence(FenceHandle h) const             { return get(m_fences, h.id); }

            // Overload NO-const: el VKContext mantiene el layout conocido de cada imagen (transiciones),
            // así que necesita mutar el VKTexture. Solo lo usa el backend VK.
            VKTexture* texture(TextureHandle h)
            { return (h.id == 0 || h.id > m_textures.size()) ? nullptr : &m_textures[h.id - 1]; }
            /// Igual, para el layout de la profundidad-renderbuffer (`VKRenderTarget::depthLayout`).
            VKRenderTarget* renderTarget(RenderPassHandle h)
            { return (h.id == 0 || h.id > m_targets.size()) ? nullptr : &m_targets[h.id - 1]; }

        private:
            std::string m_deviceName = "(sin consultar)";
            template <class T>
            static const T* get(const std::vector<T>& pool, uint32_t id)
            {
                if (id == 0 || id > pool.size()) return nullptr;
                return &pool[id - 1];
            }

            // Asigna un slot: reusa uno liberado (free-list) o crece el pool. handle.id = slot+1.
            // Evita el crecimiento sin límite de los pools bajo churn de chunks (terreno).
            template <class T>
            static uint32_t alloc(std::vector<T>& pool, std::vector<uint32_t>& freeList, const T& v)
            {
                if (!freeList.empty()) { uint32_t s = freeList.back(); freeList.pop_back(); pool[s] = v; return s + 1; }
                pool.push_back(v); return (uint32_t)pool.size();
            }
            template <class T>
            static void release(std::vector<T>& pool, std::vector<uint32_t>& freeList, uint32_t id)
            {
                if (id == 0 || id > pool.size()) return;
                pool[id - 1] = T{};              // limpia el slot
                freeList.push_back(id - 1);      // disponible para reutilizar
            }

            void createInstance();
            void createDebugMessenger();
            void pickPhysicalDevice();
            void pickDepthFormats();   // g_fmtD24 / g_fmtD24S8 segun lo que anuncie la GPU elegida
            void createLogicalDevice();
            void createBackbufferResources();
            bool createBackbufferDepth(const VkExtent2D& e);
            void destroyBackbufferDepth();
            void onSwapchainResize();

            uint32_t findMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags props);
            bool     createStagingBuffer(VkBuffer& buffer, VkDeviceMemory& memory, size_t bytes, const void* data);
            bool     submitOneShot(const std::function<void(VkCommandBuffer)>& record);
            /// Upload WITHOUT waiting on the CPU: queued before the frame being recorded (same queue,
            /// barriers at both ends); `release` (the staging) runs via deferDestroy when that frame ends.
            /// Falls back to submitOneShot + release when there is no frame in flight yet.
            void     submitUpload(const std::function<void(VkCommandBuffer)>& record, std::function<void()> release);
            void     uploadViaStaging(const VKBuffer& dst, size_t dstOffset, size_t bytes, const void* data);

            // Render pass CARHEADO por firma de attachments (reutiliza passes entre targets con
            // el mismo formato → evita un render pass por target, que bajo churn de chunks son muchos).
            std::string renderPassKey(const RenderTargetDesc&) const;
            /// `loadVariant` = (clearColor?1:0)|(clearDepth?2:0). 3 = limpiar ambos (canónico).
            VkRenderPass renderPassFor(const RenderTargetDesc&, int loadVariant = 3);

            // ImGui (fase 7): render pass de UN color para la UI sobre el backbuffer (loadOp LOAD,
            // preserva la escena ya dibujada; finalLayout PRESENT). Los framebuffers se montan por
            // image view de la swapchain (recreados al redimensionar).
            bool             createImguiResources();
            void             destroyImguiResources();
            void             drawImgui(void* drawData, VkCommandBuffer cmd);
            void             transitionBackbufferToPresent(VkCommandBuffer cmd);
            VkRenderPass               m_imguiPass = VK_NULL_HANDLE;
            std::vector<VkFramebuffer> m_imguiFbs;
            bool                       m_imguiActive = false;

            // Fase 5: pipeline para UN render pass concreto. Devuelve la variante creada contra el
            // backbuffer (fase 4) o construye y cachea una contra `pass` (offscreen). Compute: igual
            // siempre (no depende del render pass). `colorCount` = nº de color attachments del pass
            // (el Vulkan exige que el pipeline declare UN estado de blend por attachment).
            VkPipeline pipelineVariant(PipelineHandle, VkRenderPass, uint32_t colorCount);
            // Render pass de un solo color para renderizar a una cara/mip de un cubemap (init LOAD
            // CLEAR, final SHADER_READ). Cachado por formato en la phase 5.
            VkRenderPass cubeFacePass(VkFormat colorFormat);

            // Frame-sync (fase 5). Modelo SENCILLO y correcto: aun UN command buffer y UN fence por
            // frame, y se espera la fence al final de endFrame → el N-buffering real se deja para una
            // fase posterior (aquí prima que funcione sobre que vaya rápido).
            //   beginFrame(): idempotente por frame real (el renderer llama beginFrame MUCHAS veces
            //                 por frame pero endFrame UNA). Adquiere la imagen una sola vez.
            //   endFrame():   submit + present + espera la fence (sync completo) → el image disponible
            //                 para el próximo frame.
            bool     ensureFrameSync();
            void     destroyFrameSync();
            // Tamaño del "ring" de descriptor sets del frame: uno por draw. Cada draw usa un set
            // distinto dentro del frame (se reescribe el mismo set dentro del frame sería legal solo
            // con update-after-bind; la validación lo avisaría). Basta con que ring >= draws/frame.
            static constexpr uint32_t kDescRing = 2048;
            std::vector<VkDescriptorSet> m_descRing;      // sets del ring (por draw): kDescRing POR FRAME EN VUELO
            uint32_t                     m_setCursor = 0; // próximo set a usar en este frame
            uint32_t                     m_setBase = 0;   // primer set del tramo de ESTE frame en vuelo

            // ── FRAMES EN VUELO ─────────────────────────────────────────────────────────────────
            // Two frames in flight: the CPU records N+1 while the GPU draws N, so a frame costs the LARGER of
            // the two, not their sum. What that requires, and where:
            //   · un command buffer, semáforo de adquisición, fence y query pool por frame (m_slots);
            //   · un tramo del anillo de descriptor sets por frame (m_setBase);
            //   · `updateBuffer` no puede pisar lo que lee el frame en vuelo: copia por frame
            //     (VKBuffer::versioned) o, si no se puede versionar, espera a ese frame;
            //   · `destroy` se aplaza hasta que acabe el último frame que pudo usarlo (m_pending);
            //   · al empezar cada frame, una barrera de memoria completa: lo que un compute escribió
            //     en el frame N está escrito antes de que el N+1 lo lea (y al revés).
            // `HARUKA_VK_FRAMES=1` waits for the GPU every frame (for comparison). See docs/history/2026-10-10-vulkan-frames-in-flight.md
            static constexpr uint32_t kMaxFrames = 2;
            uint32_t m_framesInFlight = kMaxFrames;
            bool     m_indirectCount = false;     ///< feature `drawIndirectCount` pedida (ver createDevice)
            uint64_t m_frameIndex = 0;            ///< frames EMPEZADOS; el que se graba es m_frameIndex - 1
            uint64_t m_completedFrame = 0;        ///< todos los frames <= esto (índice + 1) han terminado en la GPU
            uint32_t m_slot = 0;                  ///< hueco del frame que se graba (o se grabó el último)
            struct FrameSlot {
                VkCommandBuffer cmd = VK_NULL_HANDLE;
                VkSemaphore     imgAvailable = VK_NULL_HANDLE;
                VkFence         fence = VK_NULL_HANDLE;
                VkQueryPool     queries = VK_NULL_HANDLE;
                uint32_t        queryUsed = 0;
                uint64_t        frame = 0;        ///< qué frame (índice + 1) se envió en este hueco; 0 = ninguno
                bool            submitted = false;
                std::vector<std::function<void()>> pending;     ///< destrucciones aplazadas
                /// (13-12) THIS FRAME'S UPLOADS: every copy asked while it is recorded goes here, sent with it (before it)
                /// in ONE submit — each upload was its own command buffer, two full barriers and its own submit, dozens
                /// a frame when models and road chunks came into view.
                VkCommandBuffer upload = VK_NULL_HANDLE;
                bool            uploadOpen = false;
                bool            uploadSent = false;   ///< sent early this frame (a waited submit needed it): the rest go alone
                /// Staging blocks for those copies, reused once the slot's frame is done (each upload allocated and
                /// freed its own memory).
                struct Stage { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void* map = nullptr; VkDeviceSize size = 0, used = 0; };
                std::vector<Stage> stage;
            };
            FrameSlot m_slots[kMaxFrames];
            std::vector<std::function<void()>> m_pendingNextFrame;   ///< aplazado FUERA de un frame: va al slot del siguiente
            std::vector<uint32_t> m_versionedIds;  ///< buffers versionados (ids de m_buffers)
            void waitSlot(uint32_t slot);          ///< espera el frame del hueco y suelta lo suyo
            void waitFrameDone(uint64_t frame);    ///< espera hasta que el frame (índice + 1) acabe
            void deferDestroy(std::function<void()> fn);
            /// The recording frame's upload command buffer (begun on first use), or null outside a frame.
            VkCommandBuffer frameUploadCmd();
            /// Sends the recording frame's uploads now (before a submit that waits and may read them).
            void flushFrameUploads();
            /// `bytes` of `data` into the recording frame's staging blocks; false outside a frame (use a staging buffer).
            bool stageBytes(size_t bytes, const void* data, VkBuffer& buf, VkDeviceSize& offset);
            void flushAllPending();
            void makeVersioned(VKBuffer& b, uint32_t id);
            void syncVersioned(uint32_t slot);     ///< al empezar el frame: copia al hueco lo que cambió
            bool allocHostBuffer(size_t bytes, VkBufferUsageFlags usage, VkBuffer& buf, VkDeviceMemory& mem, void*& mapped);
            uint64_t                     m_framesSubmitted = 0; // frames enviados: numera el log de endFrame

            SDL_Window*                m_window = nullptr;
            // GPUs preferidas por NOMBRE y en orden (ver `Device::create`). Vacío = automático.
            // Hoy solo decide cuál se usa; la lista existe para que un reparto multi-GPU futuro no
            // obligue a cambiar la forma del ajuste ya guardado por los usuarios.
            std::vector<std::string>   m_preferredGpus;
            VkInstance                 m_instance = VK_NULL_HANDLE;
            VkDebugUtilsMessengerEXT   m_debugMessenger = VK_NULL_HANDLE;
            VkPhysicalDevice           m_physical = VK_NULL_HANDLE;
            VkDevice                   m_device = VK_NULL_HANDLE;
            VkQueue                    m_graphicsQueue = VK_NULL_HANDLE;
            uint32_t                   m_graphicsFamily = 0;

            std::unique_ptr<VKSwapchain> m_swapchain;
            VkRenderPass               m_backbufferPass = VK_NULL_HANDLE;
            /// ⚠️ VARIANTES POR `loadOp`. En Vulkan el "¿limpio o conservo?" va HORNEADO en la
            /// render pass, no en la llamada. Con una sola variante (CLEAR) cada `beginRenderPass`
            /// borraba la pantalla, y el motor abre el pase VARIAS VECES por frame con
            /// `clearColor=false` esperando la semántica de OpenGL ("solo ata el FBO"): el cielo se
            /// dibujaba y el siguiente `begin` se lo comía. Resultado, pantalla NEGRA con los draws
            /// correctos uno a uno en RenderDoc.
            /// Índice = (clearColor ? 1 : 0) | (clearDepth ? 2 : 0). El 3 (limpiar ambos) es el
            /// canónico y el que se usa para compatibilidad de pipelines.
            VkRenderPass               m_backbufferPassVariant[4] = {};

            // Descriptor set layout y pipeline layout COMPARTIDOS (fase 4): UN descriptor set por
            // pipeline (bindings UBO 0..31 / SSBO 32..63 / textura 64..95 de PLAN_VULKAN.md §4.3).
            // Se crean perezosamente en el primer createPipeline y viven hasta el dtor del device.
            VkDescriptorSetLayout      m_setLayout = VK_NULL_HANDLE;
            VkPipelineLayout           m_pipelineLayout = VK_NULL_HANDLE;
            VkImage                    m_backbufferDepthImage = VK_NULL_HANDLE;
            VkDeviceMemory             m_backbufferDepthMemory = VK_NULL_HANDLE;
            VkImageView                m_backbufferDepthView = VK_NULL_HANDLE;

            // Pool de transferencias de UN SOLO uso (staging → device-local). Serializa con la
            // queue (espera su fence) → correcto para uploads puntuales; el N-buffering se decide
            // en la fase 5.
            VkCommandPool              m_transferPool = VK_NULL_HANDLE;
            VkCommandBuffer            m_transferCmd = VK_NULL_HANDLE;
            VkFence                    m_transferFence = VK_NULL_HANDLE;
            // Ring for submitUpload: each slot reused only once its fence has signalled.
            static constexpr uint32_t  kUploadSlots = 32;
            VkCommandBuffer            m_uploadCmd[kUploadSlots] = {};
            VkFence                    m_uploadFence[kUploadSlots] = {};
            bool                       m_uploadBusy[kUploadSlots] = {};
            uint32_t                   m_uploadNext = 0;

            // Fase 5: pool/cmd BUFFER de UN frame + semáfor/fen de presentación (ver ensureFrameSync).
            // m_backbufferUsed: el renderer puede no llegar a dibujar a la pantalla (id==0) en un
            // frame; si no se usó, endFrame salta el present para no mostrar basura de un acquire
            // que nunca se rasterizó.
            VkCommandPool              m_framePool = VK_NULL_HANDLE;
            // Timestamps de GPU: un query pool de `kGpuQueries` marcas por frame. Cada scope gasta dos
            // (inicio/fin); se resuelven tras el `vkDeviceWaitIdle` de endFrame (ya están listas).
            static constexpr uint32_t  kGpuQueries = 2048;   // 21-11: 256 se desbordaban con los tramos por pase de varios niveles
            uint64_t m_gpuScopesDoneFrame = 0, m_gpuScopesSerial = 0;   ///< `gpuScopesFrame`: cambia cada vez que llega una lista nueva
            VkQueryPool                m_gpuQueryPool = VK_NULL_HANDLE;
            uint32_t                   m_gpuQueryUsed = 0;
            float                      m_gpuTimestampNs = 0.0f;   ///< ns por tick (limits.timestampPeriod)
            struct GpuScopeOpen { std::string name; int depth; uint32_t q0; uint32_t q1; };
            std::vector<GpuScopeOpen>  m_gpuScopesFrame;    ///< scopes grabados este frame (en orden)
            std::vector<GpuScopeOpen>  m_gpuScopesSlot[kMaxFrames];   ///< los del frame enviado en cada hueco (se resuelven al esperarlo)
            std::vector<int>           m_gpuScopeStack;     ///< índices abiertos (anidamiento)
            std::vector<GpuScope>      m_gpuScopesDone;     ///< resultado del último frame
            void resolveGpuScopes();                       ///< modelo de 1 frame: lo del frame recién esperado
            void resolveGpuScopesFrom(VkQueryPool pool, uint32_t used, const std::vector<GpuScopeOpen>& scopes);
            VkCommandBuffer            m_frameCmd = VK_NULL_HANDLE;
            VkSemaphore                m_imgAvailable = VK_NULL_HANDLE;
            /// UNO POR IMAGEN DEL SWAPCHAIN, no uno para todos. El present espera este semaforo y
            /// nadie sabe CUANDO lo consume (vkDeviceWaitIdle no cubre la presentacion); volver a
            /// senalarlo en el submit siguiente mientras el present anterior aun no lo ha esperado es
            /// VUID 00067. Con uno por imagen, el siguiente submit que lo senala es el de la MISMA
            /// imagen, y para que acquire la haya devuelto el present anterior ya la ha consumido.
            std::vector<VkSemaphore>   m_renderFinished;
            VkSemaphore renderFinishedFor(uint32_t image);
            VkFence                    m_frameFence = VK_NULL_HANDLE;
            bool                       m_frameActive = false;
            /// Fences pedidas (`signalFence`) MIENTRAS se graba el frame: su command buffer aún no se ha
            /// enviado, así que una fence enviada al momento saltaría ANTES que lo grabado. Se envían
            /// en `endFrame`, justo detrás del frame (`flushFrameFences`).
            std::vector<VkFence>       m_frameFencesPending;
            void                       flushFrameFences();
            bool                       m_backbufferUsed = false;
            uint32_t                   m_currentImage = 0;
            /// Última imagen del swapchain PRESENTADA, y por tanto la única cuyo contenido está
            /// completo y es legible. `readPixels` la necesita: se le llama a mitad de frame, con el
            /// command buffer de ESTE frame todavía abierto y sin enviar, así que `m_currentImage`
            /// aún no tiene dibujado nada. UINT32_MAX = todavía no se ha presentado ninguna.
            uint32_t                   m_lastPresentedImage = UINT32_MAX;
            std::unique_ptr<VKContext> m_context;   // único contexto de comandos (bye per-frame it)

            // Extra (fase 5): pool de descriptores para el ring del frame, variantes de pipeline y
            // render passes de cubemap (todo perezoso, se libera en el dtor).
            VkDescriptorPool           m_descPool = VK_NULL_HANDLE;
            std::map<std::string, VkPipeline> m_pipelineVariants;
            std::map<std::string, VkRenderPass> m_cubePasses;

            std::map<std::string, VkRenderPass> m_renderPasses;

            std::vector<VKBuffer>       m_buffers;
            std::vector<VKTexture>      m_textures;
            /// Descriptor sets de ImGui por textura. La clave es TextureHandle::id, que se RECICLA:
            /// hay que borrar la entrada al destruir la textura o la siguiente heredaria el set.
            std::map<uint32_t, VkDescriptorSet> m_imguiTextures;
            std::vector<VKSampler>      m_samplers;
            std::vector<VKPipeline>     m_pipelines;
            std::vector<VKRenderTarget> m_targets;
            std::vector<VkFence>        m_fences;
            std::vector<uint32_t>       m_freeBuffers, m_freeTextures;
            std::vector<uint32_t>       m_freeSamplers, m_freePipelines, m_freeTargets, m_freeFences;
    };
}
