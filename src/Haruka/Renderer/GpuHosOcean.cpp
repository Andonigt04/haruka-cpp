#include "Haruka/Renderer/GpuHosOcean.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

#include "Haruka/Physics/Fluid/HosOcean.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/Renderer/Shader.h"

namespace Haruka::Renderer {

namespace {
// Los pases de `hos_ocean.comp` (mismo orden).
enum Op { O_PAD = 0, O_SPEC_A, O_PHYS_A, O_SPEC_B, O_PHYS_B, O_SPEC_C, O_RHS, O_UNPAD_RHS, O_LIN, O_PROP, O_SINK, O_GUST, O_GUST_LAT,
          O_BRK_SPEC, O_BRK_SCAN, O_NU, O_QSPEC };
constexpr int kMaxOct = 16, kMaxEval = 4 * GpuHosOcean::kMaxSubsteps;
// std140 (todo vec4/ivec4: arrays con paso 16).
struct ParamsUBO {
    int32_t dim[4]; float phys[4]; float misc[4]; float wind[4]; float gust[4]; float brk[4]; float disp[4];
    int32_t octP[kMaxOct]; float octCell[kMaxOct]; float octW[kMaxOct];
    int32_t evalK[kMaxEval][4]; float evalShift[kMaxEval][4]; float evalWt[kMaxEval][4];
    float foreign[4];   // F4b: kLo, kHi, 1 con tasas
};
static_assert(sizeof(ParamsUBO) == 112 + 3 * 4 * kMaxOct + 3 * 16 * kMaxEval + 16, "HosParams descuadrado (std140)");
// Las roturas en curso (`hos_ocean.comp`, binding 5): cabecera ivec4 + 2 vec4 por rotura.
constexpr int kMaxBreakers = 2048;
constexpr size_t kBrkBytes = 16 + (size_t)kMaxBreakers * 32;
constexpr double kPi = 3.141592653589793;
int nextPow2(int v) { int p = 1; while (p < v) p <<= 1; return p; }
int32_t bitsOf(float f) { int32_t i; std::memcpy(&i, &f, 4); return i; }
}

bool GpuHosOcean::init(RHI::Device* dev) {
    shutdown();
    m_dev = dev;
    if (!m_dev) return false;
    const std::string hs = Shader::baseDir() + "shaders/hos_ocean.comp";
    { RHI::PipelineDesc pd; pd.computePath = hs.c_str(); m_hosPipe = m_dev->createPipeline(pd); }
    const std::string fs = Shader::baseDir() + "shaders/fft2d.comp";
    { RHI::PipelineDesc pd; pd.computePath = fs.c_str(); m_fftPipe = m_dev->createPipeline(pd); }
    if (!RHI::valid(m_hosPipe) || !RHI::valid(m_fftPipe)) { shutdown(); return false; }
    m_params = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(ParamsUBO), nullptr, RHI::BufferMemory::Dynamic);
    m_dispParams = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(ParamsUBO), nullptr, RHI::BufferMemory::Dynamic);
    m_subParams.assign((sizeof(ParamsUBO) + 7) / 8, 0);
    return RHI::valid(m_params) && RHI::valid(m_dispParams);
}

void GpuHosOcean::freeBuffers() {
    if (!m_dev) return;
    if (RHI::valid(m_fence) && m_ctx) m_ctx->deleteFence(m_fence);
    if (RHI::valid(m_stateFence) && m_ctx) m_ctx->deleteFence(m_stateFence);
    m_fence = {}; m_stateFence = {}; m_ctx = nullptr;
    for (RHI::BufferHandle* b : { &m_tw, &m_gP, &m_gS, &m_rEta, &m_rState, &m_brk, &m_rBrk, &m_rates })
        if (RHI::valid(*b)) { m_dev->destroy(*b); *b = {}; }
    for (auto& kv : m_uboCache) m_dev->destroy(kv.second);
    m_uboCache.clear(); for (auto& v : m_sub) v.clear(); m_tail.clear(); m_disp.clear();
    m_inSub = false; m_cursor = 0;
}

void GpuHosOcean::shutdown() {
    if (!m_dev) return;
    freeBuffers();
    if (RHI::valid(m_params)) { m_dev->destroy(m_params); m_params = {}; }
    if (RHI::valid(m_dispParams)) { m_dev->destroy(m_dispParams); m_dispParams = {}; }
    if (RHI::valid(m_hosPipe)) { m_dev->destroy(m_hosPipe); m_hosPipe = {}; }
    if (RHI::valid(m_fftPipe)) { m_dev->destroy(m_fftPipe); m_fftPipe = {}; }
    m_dev = nullptr;
}

// ── EL PROGRAMA DEL PASO ────────────────────────────────────────────────────────────────────────────
// Cada pase con su UBO ESTÁTICO; los iguales comparten uno (los del lado derecho se repiten cuatro veces
// por subpaso con otras rejillas de entrada, el resto es igual).
RHI::BufferHandle GpuHosOcean::ubo(const Key& k) {
    auto it = m_uboCache.find(k);
    if (it != m_uboCache.end()) return it->second;
    RHI::BufferHandle h = m_dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(Key), k.data(), RHI::BufferMemory::Static);
    m_uboCache.emplace(k, h);
    return h;
}

void GpuHosOcean::hos(std::vector<Pass>& out, int op, int y, int z, int w, std::array<int32_t, 4> arg, std::array<float, 4> coef) {
    Key k{ op, y, z, w, arg[0], arg[1], arg[2], arg[3], bitsOf(coef[0]), bitsOf(coef[1]), bitsOf(coef[2]), bitsOf(coef[3]) };
    // Los de la malla rellenada recorren np², los del estado n².
    const bool onState = op == O_UNPAD_RHS || op == O_LIN || op == O_PROP || op == O_SINK;
    const uint32_t cells = onState ? (uint32_t)(m_n * m_n) : (uint32_t)(m_np * m_np);
    // La selección de roturas va en UN grupo (en orden, como la CPU).
    out.push_back({ false, ubo(k), op == O_BRK_SCAN ? 1u : (cells + 255u) / 256u, 1u });
}

void GpuHosOcean::fft(std::vector<Pass>& out, std::initializer_list<int> grids, bool inverse) {
    int logn = 0;
    while ((1 << logn) < m_np) ++logn;
    std::vector<int> g(grids);
    for (size_t b = 0; b < g.size(); b += 8) {
        const int cnt = (int)std::min<size_t>(8, g.size() - b);
        for (int axis = 0; axis < 2; ++axis) {
            Key k{ m_np, logn, axis, inverse ? 1 : 0, 0, 0, 0, 0, 0, 0, 0, 0 };
            for (int i = 0; i < cnt; ++i) k[4 + i] = g[b + i];
            // `fft2d.comp`: cada grupo lleva 2048/n líneas.
            out.push_back({ true, ubo(k), (uint32_t)(m_np / std::min(2048 / m_np, m_np)), (uint32_t)cnt });
        }
    }
}

void GpuHosOcean::lin(std::vector<Pass>& out, int dst, int a, float ca, int b, float cb, bool useH) {
    hos(out, O_LIN, dst, a, b, { -1, -1, useH ? 1 : 0, 0 }, { ca, cb, 0.0f, 0.0f });
}

// El lado derecho de `HosOcean::rhs` + la resta de lo lineal de `nonlinear`. Por etapas: lo que sale de φs
// (y de η) de una vez; luego φ² y sus derivadas; luego φ³; luego Zakharov. Cada etapa, un pase punto a punto
// y una tanda de FFT (los campos en puntos van por parejas: ver `hos_ocean.comp`).
// Con aire, las ráfagas de la evaluación `ev` van en la parte B de PHI2 (con orden 1, solas).
void GpuHosOcean::rhs(std::vector<Pass>& o, int e, int p, int de, int dp, int ev) {
    const int M = m_order;
    const bool gust = windOn() && m_phillips > 0.0;
    hos(o, O_SPEC_A, e, p, 0);
    if (m_breakOn) fft(o, { R_A0, R_A1, R_A2, R_A3, R_A4 }, true);   // + (∇²η, ∇²φs) para la viscosidad
    else           fft(o, { R_A0, R_A1, R_A2, R_A3 }, true);
    if (M >= 2) hos(o, O_PHYS_A, 0, 0, 0);
    if (gust) { hos(o, O_GUST_LAT, ev, 0, 0); hos(o, O_GUST, ev, 0, 0); }
    if (M >= 2 || gust) fft(o, { R_PHI2 }, false);
    if (M >= 2) {
        hos(o, O_SPEC_B, 0, 0, 0);
        fft(o, { R_B0 }, true);
    }
    if (M >= 3) {
        hos(o, O_PHYS_B, 0, 0, 0);
        fft(o, { R_PHI3 }, false);
        hos(o, O_SPEC_C, 0, 0, 0);
        fft(o, { R_C0 }, true);
    }
    hos(o, O_RHS, 0, 0, 0);
    fft(o, { R_ACC }, false);
    hos(o, O_UNPAD_RHS, de, dp, e, { p, 0, 0, 0 });
}

void GpuHosOcean::buildProgram() {
    // Un subpaso de `HosOcean::step` (RK4 con factor integrante), pase por pase; uno por subpaso del lanzamiento
    // (solo cambia qué ráfagas lee cada evaluación).
    for (int sb = 0; sb < kMaxSubsteps; ++sb) buildSubstep(m_sub[sb], 4 * sb);
    // Tras los subpasos: la cota en puntos (en la malla rellenada).
    m_tail.clear();
    hos(m_tail, O_PAD, S_EH, R_ETA, 0);
    fft(m_tail, { R_ETA }, true);
    // La VISTA del juego: el estado llevado a la hora del frame con la parte lineal (τ = h de su UBO).
    // Los DOS últimos estados enteros llevados a la hora del frame (uno hacia delante, otro hacia atrás) y
    // mezclados por la hora: en los extremos ES el estado de la física (sin saltos al llegar el siguiente).
    m_disp.clear();
    lin(m_disp, S_ED, S_EK, 1.0f, -1, 0.0f, false); lin(m_disp, S_PD, S_PK, 1.0f, -1, 0.0f, false);
    hos(m_disp, O_PROP, S_ED, S_PD, 0, { 1, 0, 0, 0 });
    lin(m_disp, S_EE, S_EH, 1.0f, -1, 0.0f, false); lin(m_disp, S_PE, S_PH, 1.0f, -1, 0.0f, false);
    hos(m_disp, O_PROP, S_EE, S_PE, 0, { 2, 0, 0, 0 });
    hos(m_disp, O_LIN, S_ED, S_ED, S_EE, { -1, -1, 0, 1 });
    hos(m_disp, O_LIN, S_PD, S_PD, S_PE, { -1, -1, 0, 1 });
    hos(m_disp, O_PAD, S_ED, R_ETA, 0);
    hos(m_disp, O_QSPEC, S_PD, 0, 0);   // y el caudal de la columna, del mismo φs
    fft(m_disp, { R_ETA, R_Q }, true);
}

void GpuHosOcean::buildSubstep(std::vector<Pass>& o, int ev0) {
    o.clear();
    auto prop = [&](int e, int p, float f) { hos(o, O_PROP, e, p, 0, {}, { f, 0, 0, 0 }); };
    if (m_breakOn) {
        // LA ROTURA al principio del subpaso (`HosOcean::step` → `detectBreaking`): la señal analítica a puntos,
        // la selección en orden y ν en la malla rellenada.
        hos(o, O_BRK_SPEC, S_EH, S_PH, 0);
        fft(o, { R_A0, R_A1, R_A2, R_A3, R_B0, R_PHI3, R_C0 }, true);
        hos(o, O_BRK_SCAN, ev0, 0, 0);
        hos(o, O_NU, 0, 0, 0);
    }
    rhs(o, S_EH, S_PH, S_E1, S_P1, ev0);
    // y2 = E(h/2)·(y + h/2·k1)
    lin(o, S_ET, S_EH, 1.0f, S_E1, 0.5f, true); lin(o, S_PT, S_PH, 1.0f, S_P1, 0.5f, true);
    prop(S_ET, S_PT, 0.5f);
    rhs(o, S_ET, S_PT, S_E2, S_P2, ev0 + 1);
    // y3 = E(h/2)·y + h/2·k2
    lin(o, S_EA, S_EH, 1.0f, -1, 0.0f, false); lin(o, S_PA, S_PH, 1.0f, -1, 0.0f, false);
    prop(S_EA, S_PA, 0.5f);
    lin(o, S_ET, S_EA, 1.0f, S_E2, 0.5f, true); lin(o, S_PT, S_PA, 1.0f, S_P2, 0.5f, true);
    rhs(o, S_ET, S_PT, S_E3, S_P3, ev0 + 2);
    // y4 = E(h)·y + h·E(h/2)·k3
    lin(o, S_E3P, S_E3, 1.0f, -1, 0.0f, false); lin(o, S_P3P, S_P3, 1.0f, -1, 0.0f, false);
    prop(S_E3P, S_P3P, 0.5f);
    lin(o, S_EF, S_EH, 1.0f, -1, 0.0f, false); lin(o, S_PF, S_PH, 1.0f, -1, 0.0f, false);
    prop(S_EF, S_PF, 1.0f);
    lin(o, S_ET, S_EF, 1.0f, S_E3P, 1.0f, true); lin(o, S_PT, S_PF, 1.0f, S_P3P, 1.0f, true);
    rhs(o, S_ET, S_PT, S_E4, S_P4, ev0 + 3);
    // y' = E(h)·y + h/6·(E(h)·k1 + 2·E(h/2)·(k2 + k3) + k4)
    prop(S_E1, S_P1, 1.0f);
    lin(o, S_E2, S_E2, 1.0f, S_E3, 1.0f, false); lin(o, S_P2, S_P2, 1.0f, S_P3, 1.0f, false);
    prop(S_E2, S_P2, 0.5f);
    const float s6 = 1.0f / 6.0f;
    // El estado de antes, para la vista (ver `display`): se copia JUSTO antes de cambiar (y lo de aquí al
    // final se graba en el mismo frame, `m_atomicFrom`: la vista nunca ve uno a medias).
    m_atomicFrom = o.size();
    lin(o, S_EK, S_EH, 1.0f, -1, 0.0f, false); lin(o, S_PK, S_PH, 1.0f, -1, 0.0f, false);
    hos(o, O_LIN, S_EH, S_EF, S_E1, { S_E2, S_E4, 1, 0 }, { 1.0f, s6, 2.0f * s6, s6 });
    hos(o, O_LIN, S_PH, S_PF, S_P1, { S_P2, S_P4, 1, 0 }, { 1.0f, s6, 2.0f * s6, s6 });
    if (m_sinkOn) hos(o, O_SINK, S_EH, S_PH, 0);
}

void GpuHosOcean::setBreaking(bool on) {
    if (on == m_breakOn) return;
    m_breakOn = on;
    if (RHI::valid(m_gS)) buildProgram();
}

void GpuHosOcean::setWind(const glm::dvec2& U, double sheltering, double phillips) {
    const bool had = windOn() && m_phillips > 0.0;
    m_U = U; m_shelter = sheltering; m_phillips = phillips;
    m_gustT = -1e300;
    // Con o sin ráfagas cambian los pases (no solo los números): se rearma el programa.
    if (RHI::valid(m_gS) && had != (windOn() && m_phillips > 0.0)) buildProgram();
}

bool GpuHosOcean::alloc(const std::vector<float>& sInit) {
    const size_t NP = (size_t)m_np * m_np, NN = (size_t)m_n * m_n;
    // Twiddles de la rellenada, en double y luego a float.
    std::vector<float> tw((size_t)m_np);
    for (int k = 0; k < m_np / 2; ++k) {
        tw[2 * k] = (float)std::cos(-2.0 * kPi * k / m_np);
        tw[2 * k + 1] = (float)std::sin(-2.0 * kPi * k / m_np);
    }
    m_tw = m_dev->createBuffer(RHI::BufferUsage::Storage, tw.size() * 4, tw.data(), RHI::BufferMemory::Static);
    // ⚠️ STATIC lo que escribe la GPU (ver `GpuWaterColumns::fit`).
    std::vector<float> zeros(NP * 2 * kPGrids, 0.0f);
    m_gP = m_dev->createBuffer(RHI::BufferUsage::Storage, zeros.size() * 4, zeros.data(), RHI::BufferMemory::Static);
    m_gS = m_dev->createBuffer(RHI::BufferUsage::Storage, NN * 8 * kSGrids, sInit.data(), RHI::BufferMemory::Static);
    {   // Las tasas de la banda ajena (F4b): ceros hasta `setBandRates`.
        std::vector<float> z(NN * 2, 0.0f);
        m_rates = m_dev->createBuffer(RHI::BufferUsage::Storage, z.size() * 4, z.data(), RHI::BufferMemory::Dynamic);
        m_ratesOn = false;
    }
    m_rEta = m_dev->createBuffer(RHI::BufferUsage::Storage, NP * 8, nullptr, RHI::BufferMemory::Readback);
    m_rState = m_dev->createBuffer(RHI::BufferUsage::Storage, NN * 8 * 2, nullptr, RHI::BufferMemory::Readback);
    std::vector<uint8_t> bz(kBrkBytes, 0);   // sin roturas en curso (no se guardan con el estado, como en la CPU)
    m_brk = m_dev->createBuffer(RHI::BufferUsage::Storage, kBrkBytes, bz.data(), RHI::BufferMemory::Static);
    m_rBrk = m_dev->createBuffer(RHI::BufferUsage::Storage, 16, nullptr, RHI::BufferMemory::Readback);
    return RHI::valid(m_tw) && RHI::valid(m_gP) && RHI::valid(m_gS) && RHI::valid(m_rEta) && RHI::valid(m_rState)
        && RHI::valid(m_brk) && RHI::valid(m_rBrk);
}

bool GpuHosOcean::load(const Hos& ref) {
    if (!m_dev || !RHI::valid(m_hosPipe)) return false;
    freeBuffers();
    const auto& p = ref.params();
    m_n = p.n; m_order = std::clamp(p.order, 1, 3);
    m_np = nextPow2((int)std::ceil(0.5 * (m_order + 1) * m_n));   // como `HosOcean::init`
    if (m_np > 1024 || m_np < 8) return false;   // `fft2d.comp`: líneas enteras en memoria compartida
    m_L = p.length; m_depth = p.depth; m_g = p.gravity;
    m_maxOmega = ref.maxOmega();
    m_sinkOn = ref.tailSinkOn(); m_sinkRate = ref.tailSinkRate();
    m_time = ref.time(); m_timeK = m_time;
    m_U = ref.wind(); m_shelter = ref.sheltering(); m_phillips = ref.phillips(); m_gustT = -1e300;
    m_breakOn = ref.breakingOn();
    m_brkActive = 0; m_brkEvents = m_brkB = m_brkS = 0;
    const size_t NN = (size_t)m_n * m_n;
    std::vector<float> s(NN * 2 * kSGrids, 0.0f);
    const auto& eh = ref.etaHat();
    const auto& ph = ref.phiHat();
    for (size_t c = 0; c < NN; ++c) {
        s[2 * (S_EH * NN + c)] = (float)eh[c].real(); s[2 * (S_EH * NN + c) + 1] = (float)eh[c].imag();
        s[2 * (S_PH * NN + c)] = (float)ph[c].real(); s[2 * (S_PH * NN + c) + 1] = (float)ph[c].imag();
        for (int k = 0; k < 2; ++k) {   // el de antes = el de ahora (aún no hay otro)
            s[2 * (S_EK * NN + c) + k] = s[2 * (S_EH * NN + c) + k];
            s[2 * (S_PK * NN + c) + k] = s[2 * (S_PH * NN + c) + k];
        }
    }
    if (!alloc(s)) { freeBuffers(); return false; }
    buildProgram();
    m_eta.assign((size_t)m_np * m_np, 0.0f);
    double fLo, fHi;   // la banda ajena y sus tasas, como la referencia
    ref.foreignBand(fLo, fHi);
    setForeignBand(fLo, fHi);
    setBandRates(ref.bandRatesA(), ref.bandRatesB());
    return true;
}

void GpuHosOcean::setForeignBand(double kLo, double kHi) { m_fLo = kLo; m_fHi = kHi; }

void GpuHosOcean::setBandRates(const std::vector<double>& rateA, const std::vector<double>& rateB) {
    const size_t NN = (size_t)m_n * m_n;
    if (!RHI::valid(m_rates) || rateA.size() != NN || rateB.size() != NN) { m_ratesOn = false; return; }
    m_rateHost.resize(NN * 2);
    for (size_t c = 0; c < NN; ++c) { m_rateHost[2 * c] = (float)rateA[c]; m_rateHost[2 * c + 1] = (float)rateB[c]; }
    m_dev->updateBuffer(m_rates, 0, m_rateHost.size() * 4, m_rateHost.data());
    m_ratesFrame = m_frame;
    m_ratesOn = true;
}

void GpuHosOcean::refreshRates() {
    // ⚠️ El buffer de tasas es Dynamic: en Vulkan lleva UNA COPIA POR FRAME EN VUELO, y subido solo al cambiar, las
    // otras copias se quedaban con las tasas viejas (o con ceros): la GPU las veía uno de cada ~3 frames (lo mismo que
    // le pasó al mapa de viento, 27-10). Mientras haya tasas, se suben cada frame.
    ++m_frame;
    if (m_ratesOn && !m_rateHost.empty() && m_ratesFrame != m_frame)
        m_dev->updateBuffer(m_rates, 0, m_rateHost.size() * 4, m_rateHost.data());
}

void GpuHosOcean::record(RHI::Context* c, const std::vector<Pass>& prog, RHI::BufferHandle params) {
    // Cada pipeline tiene sus huecos: al cambiar de uno a otro se vuelven a atar.
    int cur = -1;
    for (const Pass& p : prog) {
        const int want = p.fft ? 1 : 0;
        if (want != cur) {
            if (p.fft) {
                c->bindPipeline(m_fftPipe);
                c->bindStorageBuffer(2, m_gP);
                c->bindStorageBuffer(3, m_tw);
            } else {
                c->bindPipeline(m_hosPipe);
                c->bindUniformBuffer(0, params);
                c->bindStorageBuffer(2, m_gP);
                c->bindStorageBuffer(4, m_gS);
                c->bindStorageBuffer(5, m_brk);
                c->bindStorageBuffer(6, m_rates);
            }
            cur = want;
        }
        c->bindUniformBuffer(1, p.ubo);
        c->dispatch(p.gx, 1, p.gz);
        c->memoryBarrier();
    }
}

bool GpuHosOcean::step(double dt) {
    if (!ready() || pending()) return false;
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    if (RHI::Context* c = m_dev->beginFrame()) { ok = launch(c, dt); m_dev->endFrame(); }
    if (!ok) return false;
    Poll p = Poll::Pending;
    if (RHI::Context* c2 = m_dev->beginFrame()) { p = collect(c2, true); m_dev->endFrame(); }
    m_lastMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return p == Poll::Done;
}

// Los parámetros de `sub` subpasos de `h` desde la hora `m_time` (avanza el calendario de las ráfagas, `m_gustT`).
void GpuHosOcean::fillParams(void* out, double h, int sub) {
    ParamsUBO& pu = *(ParamsUBO*)out;
    pu = ParamsUBO{};
    pu.dim[0] = m_n; pu.dim[1] = m_np; pu.dim[2] = m_order; pu.dim[3] = m_depth > 0.0 ? 1 : 0;
    pu.phys[0] = (float)m_L; pu.phys[1] = (float)m_g; pu.phys[2] = (float)m_depth; pu.phys[3] = (float)h;
    pu.misc[0] = (float)(m_sinkRate * m_maxOmega * h); pu.misc[1] = m_order >= 2 ? 1.0f : 0.0f;
    // El k más alto que empuja el aire: también el de reserva de la detección de roturas (`windKMax`).
    pu.wind[3] = (float)(2.0 * kPi / (Hos::kWindPointsPerWave * m_L / m_n));
    pu.brk[0] = m_breakOn ? 1.0f : 0.0f; pu.brk[1] = (float)Hos::kBreakB; pu.brk[2] = (float)Hos::kBreakSlope;
    pu.brk[3] = (float)(m_L / m_n);
    pu.foreign[0] = (float)m_fLo; pu.foreign[1] = (float)m_fHi; pu.foreign[2] = m_ratesOn ? 1.0f : 0.0f;
    for (int sb = 0; sb < sub; ++sb) for (int st = 0; st < 4; ++st)
        pu.evalWt[4 * sb + st][2] = (float)(m_time + sb * h + (st == 0 ? 0.0 : st == 3 ? h : 0.5 * h));
    if (!windOn()) return;
    // EL AIRE, con las mismas cuentas que `HosOcean` (setWind / refreshGusts / airPressure).
    const double g = m_g, Us = glm::length(m_U), L = m_L;
    pu.misc[2] = 1.0f;
    pu.wind[0] = (float)m_U.x; pu.wind[1] = (float)m_U.y;
    {   // LA LEY MEDIDA (ver `HosOcean::shelter`): β·u*² (con la escala `m_shelter`/kShelter); la GPU pone cos θ y g·k/ω².
        namespace Air = Physics::Fluid::AirOnWater;
        const double Us = glm::length(m_U);
        pu.wind[2] = (float)(Air::kPlant * (m_shelter / Air::kShelter) * Air::dragCd(Us) * Us * Us);
    }
    const double L0 = 4.0 * Us * Us / g, dxN = L / m_n;
    int nOct = 0;
    for (int o = 0; o < 40 && nOct < kMaxOct; ++o) {
        const double Lo = L0 / std::ldexp(1.0, o);
        if (Lo < 2.0 * dxN) break;
        const int P = std::max(1, (int)std::lround(L / Lo));
        pu.octP[nOct] = P; pu.octCell[nOct] = (float)(L / P); pu.octW[nOct] = (float)(1.0 / std::ldexp(1.0, o));
        ++nOct;
    }
    pu.gust[0] = (float)(m_phillips * Hos::kRhoAir / Hos::kRhoWater * 1.3e-3 * Us * Us / 2.0);
    pu.gust[1] = m_phillips > 0.0 ? 1.0f : 0.0f;
    pu.gust[2] = (float)(L / m_np);
    pu.gust[3] = (float)nOct;
    // Cada evaluación con las ráfagas de la hora en que la CPU las habría rehecho (en double).
    const double life = std::max(Hos::kGustLife * Us / g, 1e-3), every = Hos::kGustRefresh * Us / g;
    const glm::dvec2 Uc = 0.8 * m_U;
    const double stage[4] = { 0.0, 0.5, 0.5, 1.0 };
    for (int sb = 0; sb < sub; ++sb) for (int st = 0; st < 4; ++st) {
        const double t = m_time + sb * h + stage[st] * h;
        if (t - m_gustT >= every || t < m_gustT) m_gustT = t;
        const double kf = std::floor(m_gustT / life), wB = m_gustT / life - kf, wA = 1.0 - wB;
        const double norm = 1.0 / std::sqrt(wA * wA + wB * wB);
        const int ev = 4 * sb + st;
        pu.evalK[ev][0] = (int32_t)kf;
        const glm::dvec2 sa = Uc * (m_gustT - kf * life), sbb = Uc * (m_gustT - (kf + 1.0) * life);
        pu.evalShift[ev][0] = (float)sa.x; pu.evalShift[ev][1] = (float)sa.y;
        pu.evalShift[ev][2] = (float)sbb.x; pu.evalShift[ev][3] = (float)sbb.y;
        pu.evalWt[ev][0] = (float)(wA * norm); pu.evalWt[ev][1] = (float)(wB * norm);
    }
}

bool GpuHosOcean::launch(RHI::Context* c, double dt) {
    if (!ready() || !c || pending() || inSubstep() || !(dt > 0.0)) return false;
    const auto t0 = std::chrono::steady_clock::now();
    // El subpaso de la CPU: ω·h ≤ 2 con la ola más corta.
    const int sub = std::max(1, (int)std::ceil(dt * m_maxOmega / 2.0));
    if (sub > kMaxSubsteps) return false;   // quien llama, pasos más cortos
    const double h = dt / sub;
    ParamsUBO pu;
    fillParams(&pu, h, sub);
    m_dev->updateBuffer(m_params, 0, sizeof(pu), &pu);
    m_dev->gpuScopeBegin("hos.paso");
    for (int s = 0; s < sub; ++s) record(c, m_sub[s], m_params);
    record(c, m_tail, m_params);
    m_dev->gpuScopeEnd();
    const size_t NP = (size_t)m_np * m_np, NN = (size_t)m_n * m_n;
    c->copyBuffer(m_gP, m_rEta, (size_t)R_ETA * NP * 8, 0, NP * 8);
    if (m_readState) c->copyBuffer(m_gS, m_rState, 0, 0, NN * 8 * 2);   // S_EH y S_PH van seguidas
    if (m_breakOn) c->copyBuffer(m_brk, m_rBrk, 0, 0, 16);
    m_fence = c->signalFence();
    if (!RHI::valid(m_fence)) return false;
    m_ctx = c;
    m_pendState = m_readState;
    m_pendTime = m_time + dt;
    m_pendTimeK = m_time + dt - h;
    m_lastSub = sub;
    m_launchMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

// ── A GOTEO, EN EL JUEGO ─────────────────────────────────────────────────────────────────────────────
bool GpuHosOcean::beginSubstep(double h) {
    if (!ready() || pending() || inSubstep() || !(h > 0.0) || h * m_maxOmega > 2.0 + 1e-9) return false;
    fillParams(m_subParams.data(), h, 1);
    m_subH = h; m_cursor = 0; m_inSub = true;
    return true;
}

int GpuHosOcean::recordPasses(RHI::Context* c, int maxPasses) {
    if (!inSubstep() || !c || maxPasses <= 0) return 0;
    // Los mismos parámetros en cada frame del subpaso: en Vulkan un UBO Dynamic va por frame en vuelo.
    m_dev->updateBuffer(m_params, 0, sizeof(ParamsUBO), m_subParams.data());
    const std::vector<Pass>& prog = m_sub[0];
    size_t end = std::min(prog.size(), m_cursor + (size_t)maxPasses);
    if (end > m_atomicFrom) end = prog.size();   // del copiado del estado al final, en el mismo frame
    const std::vector<Pass> part(prog.begin() + (long)m_cursor, prog.begin() + (long)end);
    m_dev->gpuScopeBegin("hos.paso");
    record(c, part, m_params);
    m_dev->gpuScopeEnd();
    const int n = (int)(end - m_cursor);
    m_cursor = end;
    if (m_cursor >= prog.size()) { m_inSub = false; m_timeK = m_time; m_time += m_subH; }
    return n;
}

bool GpuHosOcean::display(RHI::Context* c, double t, RHI::BufferHandle dst, size_t dstOffset) {
    if (!ready() || !c) return false;
    // El último estado ENTERO (lo que el subpaso a medias no ha tocado: η̂ y φ̂s solo cambian al final)
    // llevado a la hora `t` con la parte lineal, exacta. Su propio UBO: el del subpaso puede estar en uso.
    ParamsUBO pu{};
    pu.dim[0] = m_n; pu.dim[1] = m_np; pu.dim[2] = m_order; pu.dim[3] = m_depth > 0.0 ? 1 : 0;
    pu.phys[0] = (float)m_L; pu.phys[1] = (float)m_g; pu.phys[2] = (float)m_depth;
    const double span = m_time - m_timeK;
    pu.disp[0] = (float)(t - m_timeK); pu.disp[1] = (float)(t - m_time);
    pu.disp[2] = span > 1e-9 ? (float)std::clamp((t - m_timeK) / span, 0.0, 1.0) : 1.0f;
    m_dev->updateBuffer(m_dispParams, 0, sizeof(pu), &pu);
    m_dev->gpuScopeBegin("hos.vista");
    record(c, m_disp, m_dispParams);
    m_dev->gpuScopeEnd();
    if (RHI::valid(dst)) {
        const size_t NP = (size_t)m_np * m_np;
        c->copyBuffer(m_gP, dst, (size_t)R_ETA * NP * 8, dstOffset, NP * 8);
        c->copyBuffer(m_gP, dst, (size_t)R_Q * NP * 8, dstOffset + NP * 8, NP * 8);
    }
    return true;
}

GpuHosOcean::Poll GpuHosOcean::collect(RHI::Context* c, bool wait) {
    if (!pending()) return Poll::Idle;
    if (!c) return Poll::Pending;
    if (!c->waitFence(m_fence, wait ? 10000000000ull : 0)) {
        if (!wait) return Poll::Pending;
        c->deleteFence(m_fence); m_fence = {};
        return Poll::Failed;
    }
    c->deleteFence(m_fence); m_fence = {};
    const size_t NP = (size_t)m_np * m_np, NN = (size_t)m_n * m_n;
    const float* re = (const float*)m_dev->mappedData(m_rEta);
    if (!re) return Poll::Failed;
    for (size_t i = 0; i < NP; ++i) m_eta[i] = re[2 * i];
    if (m_pendState) {
        const float* rs = (const float*)m_dev->mappedData(m_rState);
        if (!rs) return Poll::Failed;
        m_eh.resize(NN); m_ph.resize(NN);
        for (size_t i = 0; i < NN; ++i) {
            m_eh[i] = { rs[2 * i], rs[2 * i + 1] };
            m_ph[i] = { rs[2 * (NN + i)], rs[2 * (NN + i) + 1] };
        }
    }
    if (m_breakOn) {
        if (const int32_t* bh = (const int32_t*)m_dev->mappedData(m_rBrk)) {
            m_brkActive = bh[0]; m_brkEvents = bh[1]; m_brkB = bh[2]; m_brkS = bh[3];
        }
    }
    m_time = m_pendTime; m_timeK = m_pendTimeK;
    return Poll::Done;
}

bool GpuHosOcean::requestState(RHI::Context* c) {
    if (!ready() || !c || inSubstep() || pending() || RHI::valid(m_stateFence)) return false;
    const size_t NN = (size_t)m_n * m_n;
    c->copyBuffer(m_gS, m_rState, 0, 0, NN * 8 * 2);   // S_EH y S_PH van seguidas
    m_stateFence = c->signalFence();
    m_stateTime = m_time;
    m_ctx = c;
    return RHI::valid(m_stateFence);
}

int GpuHosOcean::pollState(RHI::Context* c, std::vector<std::complex<double>>& eh, std::vector<std::complex<double>>& ph, double& time) {
    if (!RHI::valid(m_stateFence)) return -1;
    if (!c || !c->waitFence(m_stateFence, 0)) return 0;
    c->deleteFence(m_stateFence); m_stateFence = {};
    const float* rs = (const float*)m_dev->mappedData(m_rState);
    if (!rs) return -1;
    const size_t NN = (size_t)m_n * m_n;
    eh.resize(NN); ph.resize(NN);
    for (size_t i = 0; i < NN; ++i) { eh[i] = { rs[2 * i], rs[2 * i + 1] }; ph[i] = { rs[2 * (NN + i)], rs[2 * (NN + i) + 1] }; }
    time = m_stateTime;
    return 1;
}

bool GpuHosOcean::readGrid(int g, std::vector<float>& out) {
    if (!ready() || pending() || g < 0 || g >= kPGrids) return false;
    const size_t NP = (size_t)m_np * m_np;
    RHI::BufferHandle rb = m_dev->createBuffer(RHI::BufferUsage::Storage, NP * 8, nullptr, RHI::BufferMemory::Readback);
    if (!RHI::valid(rb)) return false;
    RHI::FenceHandle f{};
    RHI::Context* c = m_dev->beginFrame();
    if (c) { c->copyBuffer(m_gP, rb, (size_t)g * NP * 8, 0, NP * 8); f = c->signalFence(); }
    m_dev->endFrame();
    bool ok = false;
    if (RHI::Context* c2 = m_dev->beginFrame()) {
        ok = RHI::valid(f) && c2->waitFence(f, 10000000000ull);
        if (RHI::valid(f)) c2->deleteFence(f);
        m_dev->endFrame();
    }
    if (ok) {
        const float* p = (const float*)m_dev->mappedData(rb);
        ok = p != nullptr;
        if (ok) out.assign(p, p + NP * 2);
    }
    m_dev->destroy(rb);
    return ok;
}

void GpuHosOcean::state(std::vector<std::complex<double>>& eh, std::vector<std::complex<double>>& ph) const {
    eh = m_eh; ph = m_ph;
}

} // namespace Haruka::Renderer
