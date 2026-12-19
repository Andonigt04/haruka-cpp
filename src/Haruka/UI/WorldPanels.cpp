#include "Haruka/UI/WorldPanels.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/Renderer/Shader.h"
#include "Haruka/Core/Logger.h"

#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace Haruka::UI {

namespace {

struct UiVert   { float x, y, u, v, r, g, b, a, cx0, cy0, cx1, cy1; };   // ui_drawlist
struct QuadVert { float x, y, z, u, v, r, g, b, a; };                    // textured_quad
struct UiTarget { float w, h, _p0, _p1; };                               // UBO de ui_drawlist

// Lo que el renderizador de paneles dice de sí mismo a cada contexto: crea y actualiza sus texturas
// (atlas dinámico de 1.92+, glifos a cualquier tamaño) y no hay ventanas de plataforma.
void configureContext(ImGuiContext* ctx, const WorldPanelDesc& d) {
    ImGui::SetCurrentContext(ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendRendererName = "haruka-world-panels";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigFlags  |= ImGuiConfigFlags_NoMouseCursorChange;
    io.DisplaySize = ImVec2((float)d.widthPx, (float)d.heightPx);
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.FontSizeBase   = d.fontPx;
    st.WindowRounding = 0.0f;
    st.WindowPadding  = ImVec2(d.fontPx * 0.6f, d.fontPx * 0.5f);
    st.FramePadding   = ImVec2(d.fontPx * 0.4f, d.fontPx * 0.25f);
    st.ItemSpacing    = ImVec2(d.fontPx * 0.4f, d.fontPx * 0.3f);
    st.ScrollbarSize  = d.fontPx * 0.8f;
    st.Colors[ImGuiCol_WindowBg] = ImVec4(0.10f, 0.09f, 0.08f, 1.0f);   // opaco: el panel tapa lo de detrás
}

} // namespace

WorldPanels& WorldPanels::get() { static WorldPanels s; return s; }

WorldPanel* WorldPanels::create(const WorldPanelDesc& desc) {
    if (WorldPanel* p = find(desc.id)) return p;
    m_panels.emplace_back(new WorldPanel(desc));
    return m_panels.back().get();
}

WorldPanel* WorldPanels::find(const std::string& id) {
    for (auto& p : m_panels) if (p->id() == id) return p.get();
    return nullptr;
}

void WorldPanels::destroy(const std::string& id) {
    for (auto it = m_panels.begin(); it != m_panels.end(); ++it) {
        if ((*it)->id() != id) continue;
        WorldPanel& p = **it;
        if (p.m_ctx) {
            ImGuiContext* prev = ImGui::GetCurrentContext();
            ImGui::DestroyContext(p.m_ctx);
            ImGui::SetCurrentContext(prev == p.m_ctx ? nullptr : prev);
        }
        if (RHI::Device* dev = RHI::device()) {
            if (RHI::valid(p.m_rt)) dev->destroy(p.m_rt);
            for (RHI::BufferHandle b : { p.m_uiVbo, p.m_uiIbo, p.m_uiUbo, p.m_quadVbo, p.m_quadIbo })
                if (RHI::valid(b)) dev->destroy(b);
        }
        m_panels.erase(it);
        return;
    }
}

void WorldPanels::clear() {
    while (!m_panels.empty()) destroy(m_panels.back()->id());
}

bool WorldPanels::hit(const glm::dvec3& center, const glm::dvec3& right, const glm::dvec3& up,
                      double widthM, double heightM, const glm::dvec3& origin, const glm::dvec3& dir,
                      double& t, glm::dvec2& uv) {
    const glm::dvec3 n = glm::cross(right, up);          // hacia quien lo lee
    const double denom = glm::dot(dir, n);
    if (denom > -1e-9) return false;                      // de canto o por detrás
    t = glm::dot(center - origin, n) / denom;
    if (t < 0.0) return false;
    const glm::dvec3 p = origin + dir * t - center;
    uv.x = glm::dot(p, right) / widthM + 0.5;
    uv.y = 0.5 - glm::dot(p, up) / heightM;
    return uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0;
}

WorldPanel* WorldPanels::pointer(const glm::dvec3& origin, const glm::dvec3& dir, double maxDist,
                                 bool buttonDown, float wheel) {
    WorldPanel* best = nullptr; double bestT = maxDist; glm::dvec2 bestUv(0.0);
    for (auto& up : m_panels) {
        WorldPanel& p = *up;
        p.m_hit = false; p.m_down = false; p.m_wheel = 0.0f;
        if (!p.visible) continue;
        double t; glm::dvec2 uv;
        if (hit(p.m_center, p.m_right, p.m_up, p.m_desc.widthM, p.m_desc.heightM, origin, dir, t, uv) && t <= bestT) {
            best = &p; bestT = t; bestUv = uv;
        }
    }
    if (best) {
        best->m_hit = true; best->m_down = buttonDown; best->m_wheel = wheel;
        best->m_px = glm::vec2((float)(bestUv.x * best->m_desc.widthPx), (float)(bestUv.y * best->m_desc.heightPx));
    }
    return best;
}

bool WorldPanels::inView(const WorldPanel& p, const glm::dvec3& camPos) {
    if (!p.visible || !p.content) return false;
    const glm::dvec3 toCam = camPos - p.m_center;
    if (glm::dot(toCam, toCam) > p.m_desc.drawDistanceM * p.m_desc.drawDistanceM) return false;
    return glm::dot(toCam, glm::cross(p.m_right, p.m_up)) > 0.0;   // de frente: por detrás no se lee
}

bool WorldPanels::ensurePipelines() {
    if (m_triedPso) return RHI::valid(m_uiPso) && RHI::valid(m_quadPso);
    RHI::Device* dev = RHI::device();
    if (!dev) return false;
    m_triedPso = true;
    const std::string base = Renderer::Shader::baseDir() + "shaders/";
    {
        const std::string vs = base + "ui_drawlist.vert", fs = base + "ui_drawlist.frag";
        RHI::PipelineDesc pd;
        pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
        pd.vertexLayout.strides = { (uint32_t)sizeof(UiVert) };
        pd.vertexLayout.attributes = {
            { 0, offsetof(UiVert, x),   RHI::Format::RG32F },
            { 1, offsetof(UiVert, u),   RHI::Format::RG32F },
            { 2, offsetof(UiVert, r),   RHI::Format::RGBA32F },
            { 3, offsetof(UiVert, cx0), RHI::Format::RGBA32F },
        };
        pd.depth.test = false; pd.depth.write = false;
        pd.blend.enable = true; pd.blend.mode = RHI::BlendMode::Alpha;
        pd.cull = RHI::CullMode::None;
        m_uiPso = dev->createPipeline(pd);
    }
    {
        const std::string vs = base + "textured_quad.vert", fs = base + "textured_quad.frag";
        RHI::PipelineDesc pd;
        pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
        pd.vertexLayout.strides = { (uint32_t)sizeof(QuadVert) };
        pd.vertexLayout.attributes = {
            { 0, offsetof(QuadVert, x), RHI::Format::RGB32F },
            { 1, offsetof(QuadVert, u), RHI::Format::RG32F },
            { 2, offsetof(QuadVert, r), RHI::Format::RGBA32F },
        };
        pd.depth.test = true; pd.depth.write = true;            // un tablero: tapa y se tapa
        pd.blend.enable = true; pd.blend.mode = RHI::BlendMode::Alpha;
        pd.cull = RHI::CullMode::None;                           // la cara trasera la quita inView
        m_quadPso = dev->createPipeline(pd);
    }
    HARUKA_LOGI("WorldPanels", "pipelines: ui %s · quad %s",
                RHI::valid(m_uiPso) ? "ok" : "FALLO", RHI::valid(m_quadPso) ? "ok" : "FALLO");
    return RHI::valid(m_uiPso) && RHI::valid(m_quadPso);
}

// El ATLAS DINÁMICO (ImGui 1.92+): ImGui pide crear, ampliar o soltar sus texturas y el backend lo hace.
// RHI no actualiza trozos de una textura 2D, así que una ampliación RECREA la textura entera: pasa
// cuando aparecen glifos nuevos (los primeros frames), no en régimen.
void WorldPanels::syncTextures(ImDrawData* dd) {
    if (!dd || !dd->Textures) return;
    RHI::Device* dev = RHI::device();
    for (ImTextureData* t : *dd->Textures) {
        if (t->Status == ImTextureStatus_OK || t->Status == ImTextureStatus_Destroyed) continue;
        const RHI::TextureHandle old{ (uint32_t)t->TexID };
        auto forget = [&] {
            if (!old.id) return;
            dev->destroy(old);
            m_atlasTex.erase(std::remove_if(m_atlasTex.begin(), m_atlasTex.end(),
                                            [&](RHI::TextureHandle h) { return h.id == old.id; }), m_atlasTex.end());
        };
        if (t->Status == ImTextureStatus_WantDestroy) {
            if (t->UnusedFrames <= 0) continue;
            forget();
            t->SetTexID(ImTextureID_Invalid);
            t->SetStatus(ImTextureStatus_Destroyed);
            continue;
        }
        // WantCreate / WantUpdates: la textura entera desde sus píxeles (RGBA32: lo pide el atlas).
        RHI::TextureDesc td;
        td.width = (uint32_t)t->Width; td.height = (uint32_t)t->Height;
        td.format = RHI::Format::RGBA8;
        td.filter = RHI::Filter::Linear;
        td.wrap = RHI::Wrap::ClampToEdge;
        td.initialData = t->GetPixels();
        const RHI::TextureHandle h = dev->createTexture(td);
        forget();
        m_atlasTex.push_back(h);
        t->SetTexID((ImTextureID)h.id);
        t->SetStatus(ImTextureStatus_OK);
    }
}

void WorldPanels::paint(WorldPanel& p, float dt) {
    RHI::Device* dev = RHI::device();
    const WorldPanelDesc& d = p.m_desc;
    ImGuiContext* prev = ImGui::GetCurrentContext();
    if (!m_atlas) {
        m_atlas = IM_NEW(ImFontAtlas)();
        m_atlas->TexDesiredFormat = ImTextureFormat_RGBA32;
        m_atlas->AddFontDefaultVector();                 // escalable: se lee a cualquier tamaño
    }
    if (!p.m_ctx) { p.m_ctx = ImGui::CreateContext(m_atlas); configureContext(p.m_ctx, d); }
    if (!RHI::valid(p.m_rt)) {
        RHI::RenderTargetDesc rd;
        rd.width = (uint32_t)d.widthPx; rd.height = (uint32_t)d.heightPx;
        rd.colorFormats = { RHI::Format::RGBA8 };
        rd.hasDepth = false;
        p.m_rt = dev->createRenderTarget(rd);
        p.m_color = dev->getColorTexture(p.m_rt);
        p.m_uiUbo   = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(UiTarget), nullptr, RHI::BufferMemory::Dynamic);
        p.m_uiVbo   = dev->createBuffer(RHI::BufferUsage::Vertex, 0, nullptr, RHI::BufferMemory::Stream);
        p.m_uiIbo   = dev->createBuffer(RHI::BufferUsage::Index,  0, nullptr, RHI::BufferMemory::Stream);
        p.m_quadVbo = dev->createBuffer(RHI::BufferUsage::Vertex, 0, nullptr, RHI::BufferMemory::Stream);
        const uint32_t qi[6] = { 0, 1, 2, 0, 2, 3 };
        p.m_quadIbo = dev->createBuffer(RHI::BufferUsage::Index, sizeof(qi), qi, RHI::BufferMemory::Static);
        const UiTarget ut{ (float)d.widthPx, (float)d.heightPx, 0.0f, 0.0f };
        dev->updateBuffer(p.m_uiUbo, 0, sizeof(ut), &ut);
    }

    // 1) EL FRAME DE ImGui del panel, con la mira como ratón.
    ImGui::SetCurrentContext(p.m_ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.DeltaTime = std::max(dt, 1e-4f);
    io.MouseDrawCursor = p.m_hit;                         // se ve DÓNDE apunta quien lo usa
    if (p.m_hit) io.AddMousePosEvent(p.m_px.x, p.m_px.y);
    else         io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    io.AddMouseButtonEvent(0, p.m_hit && p.m_down);
    if (p.m_wheel != 0.0f) io.AddMouseWheelEvent(0.0f, p.m_wheel);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##panel", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    p.content();
    ImGui::End();
    ImGui::Render();
    ImDrawData* dd = ImGui::GetDrawData();
    syncTextures(dd);

    // 2) A VÉRTICES PROPIOS: el recorte de cada comando en cada vértice que usa (RHI no tiene scissor),
    // índices de 32 bits con el desplazamiento global ya sumado → un draw por cambio de textura.
    std::vector<UiVert> verts; std::vector<uint32_t> idx;
    struct Draw { uint32_t first, count; ImTextureID tex; };
    std::vector<Draw> draws;
    for (int l = 0; l < dd->CmdListsCount; ++l) {
        const ImDrawList* dl = dd->CmdLists[l];
        const uint32_t base = (uint32_t)verts.size();
        for (const ImDrawVert& v : dl->VtxBuffer) {
            const ImVec4 c = ImGui::ColorConvertU32ToFloat4(v.col);
            verts.push_back({ v.pos.x, v.pos.y, v.uv.x, v.uv.y, c.x, c.y, c.z, c.w, 0, 0, 0, 0 });
        }
        for (const ImDrawCmd& cmd : dl->CmdBuffer) {
            if (cmd.UserCallback || cmd.ElemCount == 0) continue;
            const uint32_t first = (uint32_t)idx.size();
            for (unsigned i = 0; i < cmd.ElemCount; ++i) {
                const uint32_t vi = base + cmd.VtxOffset + dl->IdxBuffer[cmd.IdxOffset + i];
                UiVert& v = verts[vi];
                v.cx0 = cmd.ClipRect.x; v.cy0 = cmd.ClipRect.y; v.cx1 = cmd.ClipRect.z; v.cy1 = cmd.ClipRect.w;
                idx.push_back(vi);
            }
            const ImTextureID tex = cmd.GetTexID();
            if (!draws.empty() && draws.back().tex == tex && draws.back().first + draws.back().count == first)
                draws.back().count += cmd.ElemCount;
            else draws.push_back({ first, cmd.ElemCount, tex });
        }
    }
    ImGui::SetCurrentContext(prev);

    // 3) A SU TEXTURA.
    RHI::Context* ctx = dev->beginFrame();
    RHI::ClearValues cv; cv.clearColor = true; cv.clearDepth = false;
    cv.color[0] = cv.color[1] = cv.color[2] = 0.0f; cv.color[3] = 0.0f;
    ctx->beginRenderPass(p.m_rt, cv);
    ctx->setViewport(0, 0, d.widthPx, d.heightPx);
    if (!idx.empty()) {
        dev->uploadBuffer(p.m_uiVbo, verts.size() * sizeof(UiVert), verts.data());
        dev->uploadBuffer(p.m_uiIbo, idx.size() * sizeof(uint32_t), idx.data());
        ctx->bindPipeline(m_uiPso);
        ctx->bindUniformBuffer(1, p.m_uiUbo);
        ctx->bindVertexBuffer(p.m_uiVbo);
        ctx->bindIndexBuffer(p.m_uiIbo);
        for (const Draw& dr : draws) {
            if (dr.tex == ImTextureID_Invalid) continue;
            ctx->bindTexture(0, RHI::TextureHandle{ (uint32_t)dr.tex });
            ctx->drawIndexed(dr.count, dr.first);
        }
    }
    ctx->endRenderPass();
    if (!p.m_everPainted)   // una línea por panel, la primera vez: "¿se pinta?" se lee en el log
        HARUKA_LOGI("WorldPanels", "'%s' pintado: %zu vértices, %zu draws", d.id.c_str(), verts.size(), draws.size());
    p.m_everPainted = true;
    p.m_painted = true;
}

void WorldPanels::renderTargets(const glm::dvec3& camPos, float dt) {
    for (auto& p : m_panels) p->m_painted = false;
    if (m_panels.empty() || !RHI::device() || !ensurePipelines()) return;
    for (auto& p : m_panels)
        if (inView(*p, camPos)) paint(*p, dt);
}

void WorldPanels::draw(const glm::dvec3& camPos) {
    RHI::Device* dev = RHI::device();
    if (!dev || !RHI::valid(m_quadPso)) return;
    RHI::Context* ctx = nullptr;
    for (auto& up : m_panels) {
        WorldPanel& p = *up;
        if (!p.m_painted) continue;
        // Cámara-relativo en DOBLE: el mundo mide ~1e8 m y un float ahí tiembla al centímetro.
        const glm::dvec3 hr = p.m_right * (p.m_desc.widthM * 0.5), hu = p.m_up * (p.m_desc.heightM * 0.5);
        const glm::dvec3 c = p.m_center - camPos;
        const glm::dvec3 corner[4] = { c - hr + hu, c + hr + hu, c + hr - hu, c - hr - hu };
        const float uv[4][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 1} };   // v = 0 ARRIBA (ui_drawlist.vert)
        const float b = p.brightness;
        QuadVert q[4];
        for (int i = 0; i < 4; ++i)
            q[i] = { (float)corner[i].x, (float)corner[i].y, (float)corner[i].z, uv[i][0], uv[i][1], b, b, b, 1.0f };
        dev->uploadBuffer(p.m_quadVbo, sizeof(q), q);
        if (!ctx) { ctx = dev->beginFrame(); ctx->bindPipeline(m_quadPso); }
        ctx->bindVertexBuffer(p.m_quadVbo);
        ctx->bindIndexBuffer(p.m_quadIbo);
        ctx->bindTexture(0, p.m_color);
        ctx->drawIndexed(6);
    }
}

void WorldPanels::shutdown() {
    clear();
    if (RHI::Device* dev = RHI::device()) {
        for (RHI::TextureHandle h : m_atlasTex) dev->destroy(h);
        if (RHI::valid(m_uiPso))   dev->destroy(m_uiPso);
        if (RHI::valid(m_quadPso)) dev->destroy(m_quadPso);
    }
    m_atlasTex.clear();
    m_uiPso = {}; m_quadPso = {}; m_triedPso = false;
    if (m_atlas) { IM_DELETE(m_atlas); m_atlas = nullptr; }
}

} // namespace Haruka::UI
