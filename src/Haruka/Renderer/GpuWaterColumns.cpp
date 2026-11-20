#include "Haruka/Renderer/GpuWaterColumns.h"
#include "Haruka/RHI/RHIGPUScope.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"

namespace Haruka::Renderer {

namespace {
constexpr int T = Physics::Fluid::WaterColumns::kTile, CELLS = T * T;
constexpr int LIN = Physics::Fluid::WaterColumns::kLinksIn;
enum Pass { P_PREP = 0, P_FLUX_IN, P_FLUX_B, P_FAC, P_SCALE_IN, P_SCALE_B, P_MOVE, P_U, P_ACC, P_GRAD, P_AIR };
// Los de `water_columns_nh.comp` (mismo orden). Los del solve van a partir de 16 (`lib/bicgstab.glsl`).
enum NhPass { N_BRK = 0, N_MARK, N_LINK_IN, N_LINK_B, N_ROW, N_TOL, N_ZERO, N_CORR_IN, N_CORR_B, N_CORR_CELL, N_LOG,
              N_RATIO, N_PADE, N_BICG = 16 };
enum Bicg { B_SPMV = 0, B_INIT_R, B_INIT_S, B_A, B_B, B_C, B_D, B_E, B_FINAL };   // los de `lib/bicgstab.glsl`
constexpr int kBicgPartSlots = 3;   // BICG_PART_SLOTS
enum BicgVec { BV_X = 0, BV_R, BV_R0, BV_P, BV_V, BV_PH, BV_SH, BV_Y, kNhVecs = 13 };   // + la diagonal + 4 acoplamientos
// Los huecos de UBO de NH: 0..11 los pases propios; luego los del solve.
enum NhSlot { S_SPMV_X_Y = 12, S_INIT_R, S_INIT_S, S_A, S_B, S_C, S_D, S_E, S_FINAL, S_PADE };
constexpr int kNhCell = 7, kNhScal = 17;   // por celda: W, q, h, t, rompe, nueva, K (Padé)
// std140: los dvec4 van a 32. `water_columns.comp` solo declara hasta uStep (lo de después es de NH).
struct ParamsUBO { int32_t count[4]; int32_t pad[4]; double step[4]; double nh[4]; double nh2[4]; double adv[4]; double rot[4]; };   // nh2.x = tolerancia · adv.x = kAdvShockFr²·g · rot = 2Ω, ¿hay?
static_assert(sizeof(ParamsUBO) == 192, "StepParams descuadrado (std140)");
}

bool GpuWaterColumns::init(RHI::Device* dev) {
    shutdown();
    m_dev = dev;
    if (!m_dev) return false;
    const std::string cs = Shader::baseDir() + "shaders/water_columns.comp";
    { RHI::PipelineDesc pd; pd.computePath = cs.c_str(); m_pipe = m_dev->createPipeline(pd); }
    const std::string nh = Shader::baseDir() + "shaders/water_columns_nh.comp";
    { RHI::PipelineDesc pd; pd.computePath = nh.c_str(); m_nhPipe = m_dev->createPipeline(pd); }
    if (!RHI::valid(m_pipe) || !RHI::valid(m_nhPipe)) { m_dev = nullptr; return false; }
    m_params = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(ParamsUBO), nullptr, RHI::BufferMemory::Dynamic);
    for (int p = 0; p < kPasses; ++p) {
        const int32_t v[4] = { p, 0, 0, 0 };
        m_passUbo[p] = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(v), v, RHI::BufferMemory::Static);
    }
    const int32_t nhSlots[kNhSlots][4] = {
        { N_BRK, 0, 0, 0 }, { N_MARK, 0, 0, 0 }, { N_LINK_IN, 0, 0, 0 }, { N_LINK_B, 0, 0, 0 }, { N_ROW, 0, 0, 0 },
        { N_TOL, 0, 0, 0 }, { N_ZERO, 0, 0, 0 }, { N_CORR_IN, 0, 0, 0 }, { N_CORR_B, 0, 0, 0 }, { N_CORR_CELL, 0, 0, 0 },
        { N_LOG, 0, 0, 0 }, { N_RATIO, 0, 0, 0 },
        { N_BICG + B_SPMV, BV_X, BV_Y, 0 }, { N_BICG + B_INIT_R, 0, 0, 0 }, { N_BICG + B_INIT_S, 0, 0, 0 },
        { N_BICG + B_A, 0, 0, 0 }, { N_BICG + B_B, 0, 0, 0 }, { N_BICG + B_C, 0, 0, 0 }, { N_BICG + B_D, 0, 0, 0 },
        { N_BICG + B_E, 0, 0, 0 }, { N_BICG + B_FINAL, 0, 0, 0 }, { N_PADE, 0, 0, 0 } };
    for (int k = 0; k < kNhSlots; ++k)
        m_nhUbo[k] = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(nhSlots[k]), nhSlots[k], RHI::BufferMemory::Static);
    return true;
}

void GpuWaterColumns::shutdown() {
    if (!m_dev) return;
    // Lo que esté en vuelo se suelta sin esperarlo (los buffers los suelta el device cuando acabe su frame).
    if (RHI::valid(m_fence) && m_ctx) m_ctx->deleteFence(m_fence);
    m_fence = {}; m_ctx = nullptr;
    for (Buf* b : { &m_cH, &m_cStat, &m_cMan, &m_cVec, &m_cFA, &m_cWind, &m_sFlags, &m_aScr, &m_lQ, &m_lGeo,
                    &m_bQ, &m_bAB, &m_bGeo, &m_cbOff, &m_cb, &m_nhCell, &m_nhLink, &m_nhVec, &m_nhPart, &m_nhScal,
                    &m_rH, &m_rLQ, &m_rBQ, &m_rNhCell, &m_rNhScal })
    {
        if (RHI::valid(b->h)) m_dev->destroy(b->h);
        if (RHI::valid(b->stage)) m_dev->destroy(b->stage);
        *b = {};
    }
    for (auto& u : m_passUbo) if (RHI::valid(u)) { m_dev->destroy(u); u = {}; }
    for (auto& u : m_nhUbo) if (RHI::valid(u)) { m_dev->destroy(u); u = {}; }
    if (RHI::valid(m_nhPipe)) { m_dev->destroy(m_nhPipe); m_nhPipe = {}; }
    if (RHI::valid(m_params)) { m_dev->destroy(m_params); m_params = {}; }
    if (RHI::valid(m_pipe)) { m_dev->destroy(m_pipe); m_pipe = {}; }
    m_dev = nullptr;
}

bool GpuWaterColumns::fit(Buf& b, size_t bytes, bool readback) {
    bytes = std::max<size_t>(bytes, 16);
    if (RHI::valid(b.h) && b.cap >= bytes) return true;
    if (RHI::valid(b.h)) m_dev->destroy(b.h);
    b.mirror.clear();   // uno nuevo no tiene nada: la próxima subida va entera
    const size_t cap = bytes + bytes / 4;   // +25 %: no rehacerlo a cada tesela que despierta
    // ⚠️ STATIC, no Dynamic: en Vulkan un Dynamic ya usado se versiona (una copia por frame en vuelo) y lo
    // que el shader escribe en una copia no lo ve el paso ni la copia de vuelta del frame siguiente (medido:
    // la GPU "no hacía nada"). Static = memoria de la GPU subida por staging (Vulkan) / glBufferSubData (GL).
    b.h = m_dev->createBuffer(RHI::BufferUsage::Storage, cap, nullptr, readback ? RHI::BufferMemory::Readback : RHI::BufferMemory::Static);
    b.cap = RHI::valid(b.h) ? cap : 0;
    return RHI::valid(b.h);
}

// SUBIR SOLO LO QUE CAMBIÓ. `b.mirror` es lo que la GPU YA tiene en `b` (lo subido, y lo que devolvió un paso al
// recogerlo): se compara por tramos de `kChunk` y solo los distintos se escriben en el buffer de subida de `b`
// (Upload: la CPU escribe su mapeo, sin copias por frame ni esperas; mismo desplazamiento) y se copian dentro
// del frame de `c`, delante de los subpasos. Un tramo sin tocar desde el paso anterior no se vuelve a subir: la
// geometría de una tesela, o su agua si la CPU no la cambió entre pasos.
// ⚠️ Reescribir el buffer de subida solo es seguro porque no se lanza un paso hasta recoger el anterior (su
// fence ya saltó: su copia acabó).
bool GpuWaterColumns::upload(RHI::Context* c, Buf& b, const void* data, size_t bytes) {
    if (!fit(b, bytes)) return false;
    if (bytes == 0) return true;
    if (!RHI::valid(b.stage) || b.stageCap < bytes) {
        if (RHI::valid(b.stage)) m_dev->destroy(b.stage);
        b.stageCap = b.cap;
        b.stage = m_dev->createBuffer(RHI::BufferUsage::Storage, b.stageCap, nullptr, RHI::BufferMemory::Upload);
        if (!RHI::valid(b.stage)) { b.stageCap = 0; return false; }
    }
    uint8_t* st = (uint8_t*)m_dev->mappedWrite(b.stage);
    if (!st) return false;
    const uint8_t* src = (const uint8_t*)data;
    const size_t had = std::min(b.mirror.size(), bytes);
    b.mirror.resize(bytes);
    m_regions.clear();
    for (size_t off = 0; off < bytes; off += kChunk) {
        const size_t len = std::min(kChunk, bytes - off);
        if (off + len <= had && std::memcmp(src + off, b.mirror.data() + off, len) == 0) continue;
        std::memcpy(st + off, src + off, len);
        std::memcpy(b.mirror.data() + off, src + off, len);
        if (!m_regions.empty() && m_regions.back().srcOffset + m_regions.back().bytes == off) m_regions.back().bytes += len;
        else m_regions.push_back({ off, off, len });
        m_upBytes += len;
    }
    if (!m_regions.empty()) c->copyBufferRegions(b.stage, b.h, m_regions.data(), (uint32_t)m_regions.size());
    return true;
}

// SUBIR TRAMOS CONOCIDOS: quien llama sabe qué PUEDE haber cambiado (lo demás ni se mira). Mismo buffer de subida y
// espejo que `upload`.
bool GpuWaterColumns::uploadRanges(RHI::Context* c, Buf& b, const void* data, size_t bytes, const std::vector<RHI::BufferCopyRegion>& rs) {
    if (rs.empty()) return true;
    if (!RHI::valid(b.h) || !RHI::valid(b.stage)) return false;   // sin subida entera previa: no
    uint8_t* st = (uint8_t*)m_dev->mappedWrite(b.stage);
    if (!st) return false;
    const uint8_t* src = (const uint8_t*)data;
    // Sin espejo (el del estado NH vive en el buffer de vuelta hasta que hace falta, ver `launch`): se sube igual,
    // y lo subido estará en esa vuelta.
    // Con espejo, dentro de cada tramo solo los trozos de `kChunk` distintos (como `upload`); lo que pasa del espejo
    // (el buffer creció dentro de su holgura) no se sabe qué tiene: va siempre.
    const bool mir = !b.mirror.empty();
    const size_t had = b.mirror.size();
    if (mir && bytes > had) b.mirror.resize(bytes);
    m_regions.clear();
    for (const auto& r : rs) {
        if (r.srcOffset + r.bytes > std::min(b.cap, b.stageCap) || (mir && r.srcOffset + r.bytes > b.mirror.size())) return false;
        for (size_t off = r.srcOffset, end = r.srcOffset + r.bytes; off < end; off += kChunk) {
            const size_t len = std::min(kChunk, end - off);
            if (mir && off + len <= had && std::memcmp(src + off, b.mirror.data() + off, len) == 0) continue;
            std::memcpy(st + off, src + off, len);
            if (mir) std::memcpy(b.mirror.data() + off, src + off, len);
            if (!m_regions.empty() && m_regions.back().srcOffset + m_regions.back().bytes == off) m_regions.back().bytes += len;
            else m_regions.push_back({ off, off, len });
            m_upBytes += len;
        }
    }
    if (!m_regions.empty()) c->copyBufferRegions(b.stage, b.h, m_regions.data(), (uint32_t)m_regions.size());
    return true;
}

void GpuWaterColumns::pass(RHI::Context* c, RHI::BufferHandle ubo, uint32_t threads) {
    if (threads == 0) return;
    c->bindUniformBuffer(1, ubo);
    c->dispatch((threads + 255u) / 256u, 1, 1);
    c->memoryBarrier();
}

// Cada pipeline lee los mismos buffers en otros huecos: al cambiar de uno a otro se vuelven a atar todos.
void GpuWaterColumns::bindMain(RHI::Context* c) {
    c->bindPipeline(m_pipe);
    c->bindUniformBuffer(0, m_params);
    Buf* binds[] = { &m_cH, &m_cStat, &m_cMan, &m_cVec, &m_cFA, &m_cWind, &m_sFlags, &m_aScr,
                     &m_lQ, &m_lGeo, &m_bQ, &m_bAB, &m_bGeo, &m_cbOff, &m_cb };
    for (int i = 0; i < 15; ++i) c->bindStorageBuffer(2 + i, binds[i]->h);
    c->memoryBarrier();
}

void GpuWaterColumns::bindNh(RHI::Context* c) {
    c->bindPipeline(m_nhPipe);
    c->bindUniformBuffer(0, m_params);
    Buf* binds[] = { &m_cH, &m_cStat, &m_sFlags, &m_aScr, &m_lQ, &m_lGeo, &m_bQ, &m_bAB, &m_bGeo, &m_cbOff, &m_cb,
                     &m_nhCell, &m_nhLink, &m_nhVec, &m_nhPart, &m_nhScal };
    for (int i = 0; i < 16; ++i) c->bindStorageBuffer(2 + i, binds[i]->h);
    c->memoryBarrier();
}

bool GpuWaterColumns::step(Columns::ExternalStepView& v, double h, int substeps) {
    if (!ready() || pending()) return false;
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    if (RHI::Context* c = m_dev->beginFrame()) { ok = launch(c, v, h, substeps); m_dev->endFrame(); }
    if (!ok) return false;
    Poll p = Poll::Pending;
    if (RHI::Context* c2 = m_dev->beginFrame()) { p = collect(c2, v, true); m_dev->endFrame(); }
    m_lastMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return p == Poll::Done;
}

bool GpuWaterColumns::launch(RHI::Context* c, Columns::ExternalStepView& v, double h, int substeps) {
    if (!ready() || !c || pending() || v.scrSlots <= 0 || substeps <= 0) return false;
    const auto t0 = std::chrono::steady_clock::now();
    const int nScr = v.scrSlots, cells = nScr * CELLS, nAw = v.nAwake, nb = (int)v.border.size();

    // ── COMPACTAR: las teselas con hueco de scratch, por ese hueco ──────────────────────────────────
    // El viento, el arrastre y las ráfagas ya vienen por hueco de scratch (como los guarda la CPU).
    const bool air = v.wind && v.windS && v.tauS && v.gustS;
    const bool adv = v.advect && v.tileAdv;
    // ¿La misma GEOMETRÍA que el lanzamiento anterior? (época, pasos de la CPU, aire; los huecos de scratch, los mismos
    // o MÁS). Entonces lo que no cambia sin eso (lecho, área, la geometría de las tuberías interiores, el estado no
    // hidrostático, que con el paso fuera lleva la GPU) solo se rehace en los huecos que CAMBIAN DE DUEÑO (una tesela
    // que despierta, se duerme o toma un hueco nuevo mueve el reparto): el resto de lo que hay en la GPU vale.
    // Rehacerlo todo a cada cambio de despiertas eran picos de 4,5-9,8 ms de lanzamiento, uno de cada ocho (medido en
    // el juego, 30-10).
    const bool geoSame = v.geoEpoch == m_lastEpoch && v.cpuSteps == m_lastCpuSteps && air == m_lastAir && v.extDirty
                      && v.tileSlots == (int)m_lastScr.size() && nScr >= m_lastScrSlots && (int)m_slotOwner.size() == m_lastScrSlots;
    const bool grew = geoSame && nScr > m_lastScrSlots;
    const bool scrSame = geoSame && !grew && std::equal(v.scr, v.scr + v.tileSlots, m_lastScr.begin());
    const bool sameAwake = scrSame && nAw == (int)m_lastAwake.size() && nb == m_lastNb
                        && std::equal(v.awake, v.awake + nAw, m_lastAwake.begin());
    if (!scrSame) { m_lastEpoch = v.geoEpoch; m_lastCpuSteps = v.cpuSteps; m_lastAir = air; m_lastScr.assign(v.scr, v.scr + v.tileSlots); m_lastScrSlots = nScr; }
    if (!sameAwake) { m_lastAwake.assign(v.awake, v.awake + nAw); m_lastNb = nb; }
    const bool full = !geoSame;
    // Quién lleva cada hueco ahora, y cuáles cambiaron de dueño (con `full`, todos; los huecos nuevos, también).
    m_owner.assign((size_t)nScr, -1);
    for (int t = 0; t < v.tileSlots; ++t) if (v.scr[t] >= 0) m_owner[v.scr[t]] = t;
    m_moved.assign((size_t)nScr, 1);
    if (!full) for (int s = 0; s < (int)m_slotOwner.size(); ++s) m_moved[s] = m_owner[s] != m_slotOwner[s];
    m_slotOwner = m_owner;
    // Si algo falla a medias, el próximo lanzamiento lo sube todo (lo de aquí ya no dice qué tiene la GPU).
    auto fail = [this] { m_lastEpoch = 0; return false; };
    // Con la misma geometría, de lo que la CPU calcula para el paso (ráfagas en stat[3], uFloor en man[1], viento)
    // solo se reescribe lo de las teselas que lo cambiaron (`v.extDirty`) o cambiaron de hueco, y se sube por
    // TRAMOS. Si hay huecos nuevos, lo de los viejos se queda (resize, no assign).
    m_h.assign(cells, 0.0);
    if (full) {
        m_stat.assign((size_t)4 * cells, 0.0);
        m_man.assign((size_t)4 * cells, 0.0f);
        m_wind.assign(air ? (size_t)8 * cells : 8, 0.0f);
        m_lgeo.assign((size_t)std::max(nScr, 1) * LIN * 8, 0.0f);
    } else if (grew) {
        m_stat.resize((size_t)4 * cells, 0.0);
        m_man.resize((size_t)4 * cells, 0.0f);
        if (air) m_wind.resize((size_t)8 * cells, 0.0f);
        m_lgeo.resize((size_t)std::max(nScr, 1) * LIN * 8, 0.0f);
    }
    m_rStat.clear(); m_rMan.clear(); m_rWind.clear(); m_rGeo.clear(); m_rNh.clear();
    m_flags.assign((size_t)4 * nScr, 0);
    for (int t = 0; t < v.tileSlots; ++t) {
        const int s = v.scr[t];
        if (s < 0) continue;
        const size_t src = (size_t)t * CELLS, dst = (size_t)s * CELLS;
        std::copy_n(v.h + src, CELLS, m_h.begin() + dst);
        const bool mv = m_moved[s] != 0;
        const uint8_t d = mv ? 0xFF : v.extDirty[t];
        const bool dGust = (d & Columns::kExtGust) != 0, dFloor = (d & Columns::kExtFloor) != 0, dWind = air && (d & Columns::kExtWind) != 0;
        if (mv || dGust || dFloor || dWind) {
            for (int i = 0; i < CELLS; ++i) {
                double* st = &m_stat[4 * (dst + i)];
                if (mv) { st[0] = v.bed[src + i]; st[1] = v.area[src + i]; st[2] = v.invA[src + i]; m_man[4 * (dst + i)] = v.manning[src + i]; }
                if (dGust) st[3] = air ? v.gustS[dst + i] : 0.0;
                if (dFloor) m_man[4 * (dst + i) + 1] = v.uFloor[src + i];
                if (dWind) {
                    float* w = &m_wind[8 * (dst + i)];
                    const glm::vec3 U = v.windS[dst + i], tau = v.tauS[dst + i];
                    w[0] = U.x; w[1] = U.y; w[2] = U.z; w[4] = tau.x; w[5] = tau.y; w[6] = tau.z;
                }
            }
            if (!full) {
                if (mv || dGust) m_rStat.push_back({ dst * 32, dst * 32, (size_t)CELLS * 32 });
                if (mv || dFloor) m_rMan.push_back({ dst * 16, dst * 16, (size_t)CELLS * 16 });
                if (dWind)  m_rWind.push_back({ dst * 32, dst * 32, (size_t)CELLS * 32 });
            }
        }
        // La geometría de sus tuberías interiores, POR HUECO (la lee el shader por `aScr`): solo si cambió de dueño.
        if (mv) {
            const size_t ls = (size_t)t * LIN, ld = (size_t)s * LIN;
            for (int l = 0; l < LIN; ++l) {
                float* g = &m_lgeo[8 * (ld + l)];
                g[0] = v.iwd[ls + l]; g[1] = v.iinvW[ls + l]; g[2] = v.iinvD[ls + l]; g[3] = v.iw[ls + l];
                const glm::vec3 n = v.in ? v.in[ls + l] : glm::vec3(0.0f);
                g[4] = n.x; g[5] = n.y; g[6] = n.z; g[7] = v.ihalfD ? v.ihalfD[ls + l] : 0.0f;
            }
            if (!full) m_rGeo.push_back({ ld * 32, ld * 32, (size_t)LIN * 32 });
        }
        int32_t* f = &m_flags[4 * s];
        // x = despierta k (o −1) · y = bit 0 advección, bit 1 viento · z = (en la entrada j) el hueco de la j-ésima
        // no hidrostática · w = su índice no hidrostático + 1 (0 = no lo es). Ver `water_columns_nh.comp`.
        f[0] = -1; f[1] = (adv && v.tileAdv[t] ? 1 : 0) | (air && (size_t)t < v.tileWindy.size() && v.tileWindy[t] ? 2 : 0);
    }
    // M3: el estado no hidrostático de cada celda de scratch y qué despiertas lo llevan.
    bool nh = false;
    int nNh = 0;
    if (v.nonHydro && v.tileNh && v.W && v.qnh && v.hNh && v.hNhT && v.brk) {
        // EL SOLVE SOLO EN LAS CELDAS DE LAS NO HIDROSTÁTICAS (en orden de despierta): las demás no son incógnita
        // y recorrerlas eran ~55 % de los hilos de cada pase (medido en el juego, 30-10: 65 de 143 huecos).
        for (int k = 0; k < nAw; ++k) {
            const int s = v.scr[v.awake[k]];
            if (!v.tileNh[v.awake[k]]) continue;
            nh = true;
            m_flags[4 * nNh + 2] = s;
            m_flags[4 * s + 3] = ++nNh;
        }
    }
    const int nhCells = nNh * CELLS;
    // Entero: la primera vez, con otra geometría o si el paso anterior no lo llevaba (lo de la GPU no se sabe).
    // Si no, solo los huecos que cambiaron de dueño y las teselas cuyo estado tocó la CPU (`kExtNh`: dormir).
    const size_t nhN = (size_t)kNhCell * cells;
    const bool nhFull = nh && (full || !m_prevNh || m_nhc.size() > nhN || m_nhCell.cap < nhN * 8);
    if (nh && !nhFull && m_nhc.size() < nhN) m_nhc.resize(nhN, 0.0);   // huecos nuevos (van como cambiados de dueño)
    auto nhSlot = [&](int t, int s) {
        for (int i = 0; i < CELLS; ++i) {
            const size_t src = (size_t)t * CELLS + i, gc = (size_t)s * CELLS + i;
            double* n = &m_nhc[kNhCell * gc];
            n[0] = v.W[src]; n[1] = v.qnh[src]; n[2] = v.hNh[src]; n[3] = v.hNhT[src]; n[4] = v.brk[src] ? 1.0 : 0.0;
        }
    };
    if (nhFull) {
        // El espejo del estado NH se quedó en el buffer de vuelta al recoger (copiarlo siempre eran 6,7 MB por
        // recogida en el juego); solo hace falta aquí.
        if (m_nhMirrorPending) {
            if (const uint8_t* rn = (const uint8_t*)m_dev->mappedData(m_rNhCell.h)) m_nhCell.mirror.assign(rn, rn + m_pendBytesNhLast);
            else m_nhCell.mirror.clear();
            m_nhMirrorPending = false;
        }
        m_nhc.assign((size_t)kNhCell * cells, 0.0);
        // El 6.º valor (¿incógnita?, `N_NEW`) lo rehace la GPU al principio de cada solve: se deja el que ya tiene
        // (del espejo). Con 0 desde la CPU no coincidía con él en ninguna celda mojada y se volvía a subir el estado
        // NH entero en cada lanzamiento (2,4 MB de 8 en el juego, 27-10).
        const double* mir = m_nhCell.mirror.size() >= (size_t)kNhCell * cells * 8 ? (const double*)m_nhCell.mirror.data() : nullptr;
        for (int s = 0; s < nScr; ++s) {
            const int t = m_owner[s];
            if (t < 0) continue;
            nhSlot(t, s);
            if (mir) for (int i = 0; i < CELLS; ++i) { const size_t gc = (size_t)s * CELLS + i; m_nhc[kNhCell * gc + 5] = mir[kNhCell * gc + 5]; }
        }
    } else if (nh) {
        for (int s = 0; s < nScr; ++s) {
            const int t = m_owner[s];
            if (t < 0 || !(m_moved[s] || (v.extDirty[t] & Columns::kExtNh))) continue;
            nhSlot(t, s);   // su 6.º valor da igual: la GPU lo rehace al empezar cada solve
            const size_t off = (size_t)s * CELLS * kNhCell * 8;
            m_rNh.push_back({ off, off, (size_t)CELLS * kNhCell * 8 });
        }
    }
    m_aSc.assign(std::max(nAw, 1), 0);
    m_lq.assign((size_t)std::max(nAw, 1) * LIN, 0.0);
    for (int k = 0; k < nAw; ++k) {
        const int t = v.awake[k], s = v.scr[t];
        if (s < 0) return fail();   // una despierta siempre tiene hueco (ver `assignScratch`)
        m_aSc[k] = s; m_flags[4 * s] = k;
        std::copy_n(v.iq + (size_t)t * LIN, LIN, m_lq.begin() + (size_t)k * LIN);
    }
    m_bq.assign(std::max(nb, 1), 0.0);
    if (!sameAwake) { m_bab.assign((size_t)2 * std::max(nb, 1), 0); m_bgeo.assign((size_t)12 * std::max(nb, 1), 0.0f); m_off.assign((size_t)cells + 1, 0); }
    for (int j = 0; j < nb; ++j) {
        const auto& L = v.border[j];
        if (L.sa < 0 || L.sb < 0) return fail();
        m_bq[j] = L.q;
        if (sameAwake) continue;
        m_bab[2 * j] = L.sa; m_bab[2 * j + 1] = L.sb;
        float* g = &m_bgeo[12 * j];
        g[0] = L.wOverD; g[1] = L.invW; g[2] = L.invD; g[3] = L.width;
        g[4] = L.n.x; g[5] = L.n.y; g[6] = L.n.z; g[7] = L.armA; g[8] = L.armB;
        ++m_off[L.sa + 1]; ++m_off[L.sb + 1];
    }
    if (!sameAwake) {
        for (int c = 0; c < cells; ++c) m_off[c + 1] += m_off[c];
        m_list.assign(std::max(m_off[cells], 1), 0);
        std::vector<int32_t> fill(m_off.begin(), m_off.end() - 1);
        for (int j = 0; j < nb; ++j) { m_list[fill[v.border[j].sa]++] = 2 * j; m_list[fill[v.border[j].sb]++] = 2 * j + 1; }
    }

    // ── SUBIR ───────────────────────────────────────────────────────────────────────────────────
    // SOLO LO QUE CAMBIÓ, copiado en el frame (ver `upload`).
    const double compactMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();   // DIAG
    m_upBytes = 0;
    // `HARUKA_WATER_GPU_DIAG=1`: bytes subidos por buffer (cambiados/total) y lo que tardan compactar y subir.
    static const bool s_diag = std::getenv("HARUKA_WATER_GPU_DIAG") != nullptr;
    static int s_diagN = 0;
    std::string diag;
    auto up = [&](Buf& b, const void* data, size_t bytes) {
        const size_t before = m_upBytes;
        const bool r = upload(c, b, data, bytes);
        if (s_diag) { char t[64]; std::snprintf(t, sizeof t, " %zu/%zu", (m_upBytes - before) / 1024, bytes / 1024); diag += t; }
        return r;
    };
    bool ok = true;
    ok &= up(m_cH, m_h.data(), m_h.size() * 8);
    // Por tramos si cabe en lo que ya hay en la GPU; si creció más que su holgura, entero (comparado).
    auto part = [&](Buf& b, const void* data, size_t bytes, const std::vector<RHI::BufferCopyRegion>& rs) {
        if (full || b.cap < bytes || b.stageCap < bytes) return up(b, data, bytes);
        return uploadRanges(c, b, data, bytes, rs);
    };
    ok &= part(m_cStat, m_stat.data(), m_stat.size() * 8, m_rStat);
    ok &= part(m_cMan, m_man.data(), m_man.size() * 4, m_rMan);
    ok &= part(m_cWind, m_wind.data(), m_wind.size() * 4, m_rWind);
    ok &= fit(m_cVec, (size_t)cells * 64);                ok &= fit(m_cFA, (size_t)cells * 16);
    ok &= up(m_sFlags, m_flags.data(), m_flags.size() * 4); ok &= up(m_aScr, m_aSc.data(), m_aSc.size() * 4);
    ok &= up(m_lQ, m_lq.data(), m_lq.size() * 8);         ok &= up(m_bQ, m_bq.data(), m_bq.size() * 8);
    ok &= part(m_lGeo, m_lgeo.data(), m_lgeo.size() * 4, m_rGeo);
    if (!sameAwake) {
        ok &= up(m_bAB, m_bab.data(), m_bab.size() * 4);
        ok &= up(m_bGeo, m_bgeo.data(), m_bgeo.size() * 4);   ok &= up(m_cbOff, m_off.data(), m_off.size() * 4);
        ok &= up(m_cb, m_list.data(), m_list.size() * 4);
    }
    ok &= fit(m_rH, m_h.size() * 8, true); ok &= fit(m_rLQ, m_lq.size() * 8, true); ok &= fit(m_rBQ, m_bq.size() * 8, true);
    if (nh) {
        // Los escalares del solve y detrás, por despierta, lo que mueve su corrección (`kNhSkipRatio`), desde cero.
        std::vector<double> scal((size_t)kNhScal + 2 * nAw, 0.0);
        scal[14] = v.time;
        const size_t groups = ((size_t)nhCells + 255) / 256;
        if (nhFull) ok &= up(m_nhCell, m_nhc.data(), m_nhc.size() * 8);
        else        ok &= uploadRanges(c, m_nhCell, m_nhc.data(), m_nhc.size() * 8, m_rNh);
        ok &= fit(m_nhLink, ((size_t)nAw * LIN + nb) * 32 + 32);
        ok &= fit(m_nhVec, (size_t)kNhVecs * nhCells * 8);
        ok &= fit(m_nhPart, 2 * kBicgPartSlots * groups * 8);
        m_nhScal.mirror.clear();   // la GPU acumula detrás: se sube entero siempre (es pequeño)
        ok &= up(m_nhScal, scal.data(), scal.size() * 8);
        ok &= fit(m_rNhCell, m_nhc.size() * 8, true); ok &= fit(m_rNhScal, scal.size() * 8, true);

    }
    if (s_diag && ++s_diagN % 25 == 0) std::fprintf(stderr, "[DIAG subida KB cambiado/total] h stat man wind flags aScr lq lgeo bq bab bgeo off list nhc nhs:%s · compactar %.2f ms, subir %.2f ms\n", diag.c_str(),
        compactMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() - compactMs);
    if (!ok) return fail();
    ParamsUBO pu{};
    pu.count[0] = cells; pu.count[1] = nAw; pu.count[2] = nb; pu.count[3] = (adv ? 1 : 0) | (air ? 2 : 0);
    pu.pad[0] = nhCells;   // `uNhCount.x` en water_columns_nh.comp (el hueco de std140 antes de los double)
    pu.step[0] = h; pu.step[1] = v.g; pu.step[2] = v.dryM; pu.step[3] = v.jeffreys;
    pu.nh[0] = v.nhMinDepth; pu.nh[1] = v.breakAlpha * v.breakAlpha; pu.nh[2] = v.breakBeta * v.breakBeta;
    pu.nh[3] = v.breakOn ? 1.0 : 0.0;
    pu.nh2[0] = v.nhTol; pu.nh2[1] = v.nhTheta;
    pu.nh2[2] = Physics::Fluid::WaterColumns::nhKappa(); pu.nh2[3] = Physics::Fluid::WaterColumns::nhPadeB();   // la dispersión de Padé (`WaterColumns::kNhPadeB`)
    { const double fr = Physics::Fluid::WaterColumns::advShockFr(); pu.adv[0] = fr * fr * v.g; pu.adv[1] = Physics::Fluid::WaterColumns::kAdvAccEk; }
    pu.adv[2] = v.seaLevel; pu.adv[3] = v.breakEtaH;   // la rotura por la cresta (`WaterColumns::kBreakEtaH`)
    pu.rot[0] = v.rot2.x; pu.rot[1] = v.rot2.y; pu.rot[2] = v.rot2.z; pu.rot[3] = v.rot2 != glm::dvec3(0.0) ? 1.0 : 0.0;   // Coriolis   // = `WaterColumns::advect` (el sensor de frentes)
    m_dev->updateBuffer(m_params, 0, sizeof(pu), &pu);

    // ── LOS SUBPASOS, grabados en el frame de `c` ──────────────────────────────────────────────
    {
        bindMain(c);
        const uint32_t nl = (uint32_t)nAw * LIN;
        auto P = [&](int p, uint32_t n) { pass(c, m_passUbo[p], n); };
        auto N = [&](int slot, uint32_t n) { pass(c, m_nhUbo[slot], n); };
        for (int s = 0; s < substeps; ++s) {
            // El mismo orden que `substep`: advección y aire con el estado del principio del subpaso.
            if (adv) { P(P_U, cells); P(P_ACC, cells); }
            if (air) { P(P_GRAD, cells); P(P_AIR, cells); }
            P(P_PREP, cells);
            P(P_FLUX_IN, nl);
            P(P_FLUX_B, nb);
            if (nh) {
                // La presión no hidrostática (`nhProject`): corrige los caudales antes del factor de salida.
                HARUKA_GPU_SCOPE("agua.columnas.nh");   // su parte del coste (`PlanetWater` la da aparte en el registro)
                bindNh(c);
                N(N_BRK, nhCells); N(N_MARK, nhCells);
                N(N_LINK_IN, nl); N(N_LINK_B, nb);
                N(S_PADE, nhCells);   // K de cada incógnita (Padé): lo leen P_ROW y las correcciones
                N(N_ROW, nhCells); N(N_TOL, 1);
                N(S_SPMV_X_Y, nhCells); N(S_INIT_R, nhCells); N(S_INIT_S, 1); N(N_ZERO, 1);
                for (int it = 0; it < m_nhBudget; ++it) {
                    // A y C, un grupo por tesela (el precondicionador por tesela, ver `lib/bicgstab.glsl`).
                    N(S_A, (uint32_t)nNh * 256); N(S_B, nhCells); N(S_C, (uint32_t)nNh * 256); N(S_D, nhCells); N(S_E, nhCells);
                }
                N(S_FINAL, 1);   // ¿convergió la última vuelta?
                N(N_CORR_IN, nl); N(N_RATIO, (uint32_t)nAw * 256); N(N_CORR_B, nb); N(N_CORR_CELL, nhCells); N(N_LOG, 1);
                bindMain(c);
            }
            P(P_FAC, cells);
            P(P_SCALE_IN, nl);
            P(P_SCALE_B, nb);
            P(P_MOVE, cells);
        }
        // LAS COPIAS DE VUELTA, en el MISMO frame detrás de los subpasos (`Context::copyBuffer`, con sus
        // barreras). ⚠️ No `Device::copyBuffer`: en Vulkan se envía al momento por su cuenta, ANTES que lo
        // grabado (medido en M1: "la GPU no hacía nada").
        c->copyBuffer(m_cH.h, m_rH.h, 0, 0, m_h.size() * 8);
        c->copyBuffer(m_lQ.h, m_rLQ.h, 0, 0, m_lq.size() * 8);
        c->copyBuffer(m_bQ.h, m_rBQ.h, 0, 0, m_bq.size() * 8);
        if (nh) {
            c->copyBuffer(m_nhCell.h, m_rNhCell.h, 0, 0, m_nhc.size() * 8);
            c->copyBuffer(m_nhScal.h, m_rNhScal.h, 0, 0, ((size_t)kNhScal + 2 * nAw) * 8);
        }
        m_fence = c->signalFence();   // salta detrás del frame (Vulkan: `flushFrameFences`)
    }
    // Lo que la CPU había cambiado ya va en la GPU.
    if (v.extDirty) std::fill(v.extDirty, v.extDirty + v.tileSlots, (uint8_t)0);
    if (!RHI::valid(m_fence)) return fail();
    m_prevNh = nh;
    m_ctx = c;
    m_pendNh = nh; m_pendAw = nAw; m_pendNb = nb;
    m_pendBytesH = m_h.size() * 8; m_pendBytesLQ = m_lq.size() * 8; m_pendBytesBQ = m_bq.size() * 8;
    m_pendBytesNh = nh ? m_nhc.size() * 8 : 0;
    if (nh) m_pendBytesNhLast = m_pendBytesNh;   // lo que quedará en el buffer de vuelta del estado NH
    m_launchMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

GpuWaterColumns::Poll GpuWaterColumns::collect(RHI::Context* c, Columns::ExternalStepView& v, bool wait) {
    if (!pending()) return Poll::Idle;
    if (!c) return Poll::Pending;
    if (!c->waitFence(m_fence, wait ? 10000000000ull : 0)) {
        if (!wait) return Poll::Pending;
        c->deleteFence(m_fence); m_fence = {};   // 10 s: la GPU no va a acabar; que siga la CPU
        m_lastEpoch = 0;                          // y el próximo lanzamiento sube todo
        return Poll::Failed;
    }
    c->deleteFence(m_fence); m_fence = {};
    const auto t0 = std::chrono::steady_clock::now();
    const bool nh = m_pendNh;
    const int nAw = m_pendAw, nb = m_pendNb;
    // Lo que hay ahora en la GPU es lo que dejó el paso: los espejos de lo que escribe ya no valen hasta
    // apuntarlo abajo (si algo falla, la próxima subida va entera).
    for (Buf* b : { &m_cH, &m_lQ, &m_bQ, &m_nhCell }) b->mirror.clear();
    if (nAw != v.nAwake || nb != (int)v.border.size()) { m_lastEpoch = 0; return Poll::Failed; }   // la vista cambió en vuelo
    const double* rh = (const double*)m_dev->mappedData(m_rH.h);
    const double* rl = (const double*)m_dev->mappedData(m_rLQ.h);
    const double* rb = (const double*)m_dev->mappedData(m_rBQ.h);
    if (!rh || !rl || !rb) return Poll::Failed;
    m_cH.mirror.assign((const uint8_t*)rh, (const uint8_t*)rh + m_pendBytesH);
    m_lQ.mirror.assign((const uint8_t*)rl, (const uint8_t*)rl + m_pendBytesLQ);
    m_bQ.mirror.assign((const uint8_t*)rb, (const uint8_t*)rb + m_pendBytesBQ);

    // ── DEVOLVER ────────────────────────────────────────────────────────────────────────────────
    for (int t = 0; t < v.tileSlots; ++t) {
        const int s = v.scr[t];
        if (s >= 0) std::copy_n(rh + (size_t)s * CELLS, CELLS, v.h + (size_t)t * CELLS);
    }
    for (int k = 0; k < nAw; ++k) std::copy_n(rl + (size_t)k * LIN, LIN, v.iq + (size_t)v.awake[k] * LIN);
    for (int j = 0; j < nb; ++j) v.border[j].q = rb[j];
    v.nhIters = 0; v.nhRes = 0.0; m_nhShort = false;
    if (nh) {
        const double* rn = (const double*)m_dev->mappedData(m_rNhCell.h);
        const double* rs = (const double*)m_dev->mappedData(m_rNhScal.h);
        if (!rn || !rs) return Poll::Failed;
        m_nhMirrorPending = true;   // el espejo está en `m_rNhCell` hasta el próximo lanzamiento (ver `launch`)
        // Solo cambia lo de las despiertas no hidrostáticas. (La subida entera del estado NH en cada lanzamiento no venía
        // de aquí sino de su 6.º valor, ver la compactación.)
        for (int k = 0; k < nAw; ++k) {
            const int t = v.awake[k];
            if (!v.tileNh[t]) continue;
            const int s = v.scr[t];
            for (int i = 0; i < CELLS; ++i) {
                const size_t dst = (size_t)t * CELLS + i;
                const double* n = rn + kNhCell * ((size_t)s * CELLS + i);
                v.W[dst] = n[0]; v.qnh[dst] = n[1]; v.hNh[dst] = n[2]; v.hNhT[dst] = n[3]; v.brk[dst] = n[4] > 0.5 ? 1 : 0;
            }
        }
        if (v.nhDq && v.nhQ)
            for (int k = 0; k < nAw; ++k) {   // detrás de los escalares (ver `launch`)
                const int t = v.awake[k];
                if (!v.tileNh[t]) continue;
                v.nhDq[t] += rs[kNhScal + 2 * k]; v.nhQ[t] += rs[kNhScal + 2 * k + 1];
            }
        v.nhIters = (int)rs[10]; v.nhRes = rs[11];
        m_nhLastB2 = rs[15]; m_nhLastN = (int)rs[16];
        // EL PRESUPUESTO del paso siguiente: el doble de las que hicieron falta (las de más no hacen nada,
        // pero se despachan); si alguno no llegó, el doble del de ahora. Tope: el de la CPU (200).
        m_nhShort = rs[12] > 0.5;
        const int need = (int)rs[13];
        m_nhBudget = std::clamp(m_nhShort ? 2 * m_nhBudget : 2 * need + 2, 4, 200);
    }
    m_collectMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return Poll::Done;
}

} // namespace Haruka::Renderer
