#include "Haruka/World/Water/PlanetSwell.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "Haruka/Core/Jobs/JobSystem.h"
#include "Haruka/Core/Modules.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/World/WeatherSystem.h"

namespace Haruka::World::Water {

PlanetSwell::OceanFn PlanetSwell::oceanFromBed(std::function<double(const glm::dvec3&)> bed, double spreadRad, double minDepthM) {
    return [bed = std::move(bed), spreadRad, minDepthM](const glm::dvec3& d) {
        const glm::dvec3 n = glm::normalize(d);
        glm::dvec3 e = glm::cross(glm::dvec3(0, 1, 0), n);
        e = glm::length(e) > 1e-9 ? glm::normalize(e) : glm::dvec3(1, 0, 0);
        const glm::dvec3 u = glm::cross(n, e);
        int wet = 0;
        for (int a = -1; a <= 1; ++a)
            for (int b = -1; b <= 1; ++b)
                if (bed(glm::normalize(n + spreadRad * ((double)a * e + (double)b * u))) < -minDepthM) ++wet;
        return wet >= 5;
    };
}

#ifdef HARUKA_MOD_FLUIDS
using Physics::Fluid::SpectralOcean;

namespace {
// UN MAR DE FONDO FIJO Y CONOCIDO (22-11, Andoni: tests en el juego "con olas prehechas para simular lo que hace el juego"):
// `HARUKA_SEA_FIXED="Hs,Tp,dir"` (m, s, grados HACIA donde va la ola, desde el ESTE, antihorario mirando desde arriba — el marco del
// espectro). En vez del modelo del planeta (días de pasado de fondo), un JONSWAP (γ 3,3) con reparto cos^2s (s 20: mar de fondo
// estrecho), el mismo en todo el planeta, listo desde el primer frame. Llega a las DOS aguas por donde llega el de verdad
// (`OpenSea::updateSwell` al estado del mar abierto; `swellSpectrumAt` a los niveles del líquido): la comparación es justa.
struct FixedSwell { bool on = false, analytic = false; double hs = 0.0, tp = 0.0, dir = 0.0; };
const FixedSwell& fixedSwell() {
    static const FixedSwell f = [] {
        FixedSwell r;
        if (const char* e = std::getenv("HARUKA_SEA_FIXED")) {
            double hs = 0.0, tp = 0.0, dd = 0.0; char mode[16] = {};
            if (std::sscanf(e, "%lf,%lf,%lf,%15s", &hs, &tp, &dd, mode) >= 2 && hs > 0.0 && tp > 0.0) {
                r.on = true; r.hs = hs; r.tp = tp; r.dir = dd * 3.14159265358979323846 / 180.0;
                r.analytic = mode[0] == 'a';
                HARUKA_LOGI("Oleaje", "mar de fondo FIJO (HARUKA_SEA_FIXED): Hs %.2f m, Tp %.1f s, hacia %.0f grados desde el este%s", hs, tp, dd,
                            r.analytic ? " · ANALITICO (montaje de test: el mar abierto no lo lleva)" : "");
            }
        }
        return r;
    }();
    return f;
}
void fixedSpectrum(const Physics::Fluid::SpectralGrid& g, std::vector<float>& E) {
    const FixedSwell& fs = fixedSwell();
    const double fp = 1.0 / fs.tp, gamma = 3.3, s = 20.0;
    E.assign((size_t)g.bins(), 0.0f);
    std::vector<double> D((size_t)g.nd, 0.0);
    double dsum = 0.0;
    for (int j = 0; j < g.nd; ++j) { D[(size_t)j] = std::pow(std::abs(std::cos(0.5 * (g.theta(j) - fs.dir))), 2.0 * s); dsum += D[(size_t)j] * g.dtheta(); }
    double m0 = 0.0;
    for (int i = 0; i < g.nf; ++i) {
        const double f = g.freq(i), sig = f <= fp ? 0.07 : 0.09;
        const double S = std::pow(f, -5.0) * std::exp(-1.25 * std::pow(fp / f, 4.0)) * std::pow(gamma, std::exp(-(f - fp) * (f - fp) / (2.0 * sig * sig * fp * fp)));
        for (int j = 0; j < g.nd; ++j) { const double e = S * D[(size_t)j] / std::max(dsum, 1e-12); E[(size_t)i * g.nd + j] = (float)e; m0 += e * g.dfreq(i) * g.dtheta(); }
    }
    const double scale = (fs.hs * fs.hs / 16.0) / std::max(m0, 1e-30);
    for (float& e : E) e = (float)(e * scale);
}
} // namespace

bool PlanetSwell::fixedOn() { return fixedSwell().on; }
bool PlanetSwell::fixedAnalytic() { return fixedSwell().on && fixedSwell().analytic; }
double PlanetSwell::fixedPeakPeriod() { return fixedSwell().tp; }
const std::vector<PlanetSwell::FixedWave>& PlanetSwell::fixedWaves() {
    // El mismo espectro, en ondas: 12 frecuencias (0,75-2 fp, geométricas) × 5 direcciones (±30°), fases fijas (deterministas).
    static const std::vector<FixedWave> w = [] {
        std::vector<FixedWave> out;
        if (!fixedAnalytic()) return out;
        const FixedSwell& fs = fixedSwell();
        const double kPi = 3.14159265358979323846, fp = 1.0 / fs.tp, gamma = 3.3, s = 20.0;
        constexpr int NF = 12, ND = 5;
        const double r = std::pow(2.0 / 0.75, 1.0 / (NF - 1)), dth = 15.0 * kPi / 180.0;
        std::vector<double> e; double m0 = 0.0;
        for (int i = 0; i < NF; ++i) for (int j = 0; j < ND; ++j) {
            const double f = 0.75 * fp * std::pow(r, i), df = f * (std::sqrt(r) - 1.0 / std::sqrt(r)), th = fs.dir + (j - ND / 2) * dth;
            const double sig = f <= fp ? 0.07 : 0.09;
            const double S = std::pow(f, -5.0) * std::exp(-1.25 * std::pow(fp / f, 4.0)) * std::pow(gamma, std::exp(-(f - fp) * (f - fp) / (2.0 * sig * sig * fp * fp)));
            const double D = std::pow(std::abs(std::cos(0.5 * (th - fs.dir))), 2.0 * s);
            e.push_back(S * D * df * dth); m0 += e.back();
            FixedWave fw; fw.dir = glm::dvec2(std::cos(th), std::sin(th)); fw.omega = 2.0 * kPi * f;
            uint32_t hsh = (uint32_t)(i * 7919 + j * 104729 + 12345); hsh ^= hsh >> 13; hsh *= 0x5bd1e995u; hsh ^= hsh >> 15;
            fw.phase = 2.0 * kPi * (hsh & 0xFFFFu) / 65536.0;
            out.push_back(fw);
        }
        const double scale = (fs.hs * fs.hs / 16.0) / std::max(m0, 1e-30);
        for (size_t q = 0; q < out.size(); ++q) out[q].a = std::sqrt(2.0 * e[q] * scale);   // ½a² = energía de la onda
        return out;
    }();
    return w;
}

PlanetSwell::PlanetSwell() = default;
PlanetSwell::~PlanetSwell() { wait(); }

void PlanetSwell::init(const Config& c, const OceanFn& ocean) {
    wait();
    m_cfg = c;
    SpectralOcean::Config oc;
    oc.cellDeg = c.cellDeg;
    oc.radius = c.radius;
    m_ocean.init(oc, ocean);
    m_cfg_grid = m_ocean.config().grid;
    m_ready = false;
    m_started = false;
    std::lock_guard<std::mutex> lk(m_snapMx);
    m_snap.reset();
}

void PlanetSwell::setParallel(ParallelFor pf) { m_ocean.setParallel(std::move(pf)); }

void PlanetSwell::advanceTo(double t, WeatherSystem& wx) {
    // A trozos del paso de las fuentes, con el clima a la hora del trozo (el viento de `SpectralOcean` se pide por
    // direcciones, sin hora: la pone esto).
    const double chunk = m_ocean.config().sourceDt;
    const SpectralOcean::WindFn wind = [&wx](const glm::dvec3* d, int n, glm::dvec3* out) { wx.windAtMany(d, n, out); };
    while (m_ocean.time() < t - 1e-6) {
        const double dt = std::min(chunk, t - m_ocean.time());
        wx.setTime(m_ocean.time());
        m_ocean.advance(dt, wind);
    }
}

void PlanetSwell::publish() {
    auto snap = std::make_unique<SpectralOcean>(m_ocean);
    std::lock_guard<std::mutex> lk(m_snapMx);
    m_snap = std::move(snap);
}

void PlanetSwell::wait() {
    if (m_job.valid()) m_job.wait();
}

void PlanetSwell::update(const WeatherSystem& wx, double worldTime) {
    if (fixedSwell().on) { m_ready = true; return; }   // el mar de fondo fijo: sin modelo que correr (también el analítico)
    if (m_job.valid()) {
        if (m_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        m_job.get();
    }
    if (!m_started) {
        m_started = true;
        m_wx = std::make_unique<WeatherSystem>(wx);
        m_ocean.setTime(worldTime - m_cfg.spinUpS);
        const double t0 = worldTime;
        m_job = Core::Jobs::jobs().submit(Core::Jobs::Priority::Background, [this, t0] {
            const auto a = std::chrono::steady_clock::now();
            advanceTo(t0, *m_wx);
            publish();
            m_ready = true;
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count();
            HARUKA_LOGI("Oleaje", "arrancado: %.1f dias de oleaje del planeta en %.1f s (malla %dx%d de %.0f°)",
                        m_cfg.spinUpS / 86400.0, s, m_ocean.nlon(), m_ocean.nlat(), m_cfg.cellDeg);
        });
        return;
    }
    if (worldTime - m_ocean.time() < m_cfg.stepS) return;
    *m_wx = wx;
    const double t1 = worldTime;
    m_job = Core::Jobs::jobs().submit(Core::Jobs::Priority::Background, [this, t1] {
        advanceTo(t1, *m_wx);
        publish();
    });
}

bool PlanetSwell::spectrumAt(const glm::dvec3& dir, std::vector<float>& E) const {
    if (fixedSwell().on) { fixedSpectrum(m_cfg_grid, E); return true; }
    std::lock_guard<std::mutex> lk(m_snapMx);
    if (!m_snap) return false;
    E.assign((size_t)m_cfg_grid.bins(), 0.0f);
    m_snap->spectrumAt(dir, E.data());
    return true;
}

Physics::Fluid::SpectralStats PlanetSwell::statsAt(const glm::dvec3& dir) const {
    if (fixedSwell().on) {
        std::vector<float> E; fixedSpectrum(m_cfg_grid, E);
        Physics::Fluid::SpectralStats st; double best = -1.0, sx = 0.0, sy = 0.0;
        for (int i = 0; i < m_cfg_grid.nf; ++i) {
            double ef = 0.0;
            for (int j = 0; j < m_cfg_grid.nd; ++j) {
                const double e = E[(size_t)i * m_cfg_grid.nd + j] * m_cfg_grid.dfreq(i) * m_cfg_grid.dtheta();
                ef += e; sx += e * std::cos(m_cfg_grid.theta(j)); sy += e * std::sin(m_cfg_grid.theta(j));
            }
            st.energy += ef;
            if (ef / m_cfg_grid.dfreq(i) > best) { best = ef / m_cfg_grid.dfreq(i); st.fp = m_cfg_grid.freq(i); }
        }
        st.Hs = 4.0 * std::sqrt(std::max(st.energy, 0.0)); st.meanDir = std::atan2(sy, sx);
        return st;
    }
    std::lock_guard<std::mutex> lk(m_snapMx);
    if (!m_snap) return {};
    return m_snap->statsAt(dir);
}

#else
// Sin el módulo de fluidos no hay modelo de oleaje: nunca está listo y no consulta nada.
bool PlanetSwell::fixedOn() { return false; }
bool PlanetSwell::fixedAnalytic() { return false; }
double PlanetSwell::fixedPeakPeriod() { return 0.0; }
const std::vector<PlanetSwell::FixedWave>& PlanetSwell::fixedWaves() { static const std::vector<FixedWave> w; return w; }
PlanetSwell::PlanetSwell() = default;
PlanetSwell::~PlanetSwell() = default;
void PlanetSwell::init(const Config& c, const OceanFn&) { m_cfg = c; }
void PlanetSwell::setParallel(ParallelFor) {}
void PlanetSwell::advanceTo(double, WeatherSystem&) {}
void PlanetSwell::publish() {}
void PlanetSwell::wait() {}
void PlanetSwell::update(const WeatherSystem&, double) {}
bool PlanetSwell::spectrumAt(const glm::dvec3&, std::vector<float>&) const { return false; }
Physics::Fluid::SpectralStats PlanetSwell::statsAt(const glm::dvec3&) const { return {}; }
#endif

} // namespace Haruka::World::Water
