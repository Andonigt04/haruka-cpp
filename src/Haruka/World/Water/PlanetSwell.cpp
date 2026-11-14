#include "Haruka/World/Water/PlanetSwell.h"

#include <algorithm>
#include <chrono>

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
    std::lock_guard<std::mutex> lk(m_snapMx);
    if (!m_snap) return false;
    E.assign((size_t)m_cfg_grid.bins(), 0.0f);
    m_snap->spectrumAt(dir, E.data());
    return true;
}

Physics::Fluid::SpectralStats PlanetSwell::statsAt(const glm::dvec3& dir) const {
    std::lock_guard<std::mutex> lk(m_snapMx);
    if (!m_snap) return {};
    return m_snap->statsAt(dir);
}

#else
// Sin el módulo de fluidos no hay modelo de oleaje: nunca está listo y no consulta nada.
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
