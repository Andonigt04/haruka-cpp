#include "Haruka/Physics/Machine/PistonEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace Haruka::Physics::Machine {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr double kCaseP = 1.0e5;   ///< cárter a presión atmosférica: su ∮p·dV es 0 por ciclo

double wrapCentered(double deg, double cyc) {
    double x = std::fmod(deg + 0.5 * cyc, cyc);
    if (x < 0.0) x += cyc;
    return x - 0.5 * cyc;
}
} // namespace

// ── cinemática ──────────────────────────────────────────────────────────────────────────────────

double SliderCrank::s(double th) const {
    const double sn = std::sin(th);
    return r * (1.0 - std::cos(th)) + l - std::sqrt(l * l - r * r * sn * sn);
}
double SliderCrank::dsdth(double th) const {
    const double sn = std::sin(th), cs = std::cos(th);
    const double q = std::sqrt(l * l - r * r * sn * sn);
    return r * sn + r * r * sn * cs / q;
}
double SliderCrank::d2sdth2(double th) const {
    const double sn = std::sin(th), cs = std::cos(th);
    const double q2 = l * l - r * r * sn * sn, q = std::sqrt(q2);
    // d/dθ [r²·sinθ·cosθ / q] = r²·cos2θ/q + r⁴·sin²θ·cos²θ / q³
    return r * cs + r * r * (cs * cs - sn * sn) / q + r * r * r * r * sn * sn * cs * cs / (q2 * q);
}
double SliderCrank::rodAngle(double th) const { return std::asin(std::clamp(r * std::sin(th) / l, -1.0, 1.0)); }

// ── montaje desde las piezas ────────────────────────────────────────────────────────────────────

EngineSpec assembleEngine(const std::vector<EnginePart>& parts, const EngineSpec& base,
                          std::vector<std::string>* issues) {
    auto note = [&](const std::string& s) { if (issues) issues->push_back(s); };
    EngineSpec e = base;

    int nCyl = 0;
    for (const auto& p : parts) if (p.kind == "piston") nCyl = std::max(nCyl, p.cylinder + 1);
    if (nCyl <= 0) { note("no hay pistones"); nCyl = std::max(1, base.cylinders); }
    e.cylinders = nCyl;

    // Medidas comunes: la primera pieza que las declare (y se avisa si otra discrepa).
    auto firstDim = [&](const char* kind, const char* key, double def) {
        double v = def; bool found = false;
        for (const auto& p : parts) {
            if (p.kind != kind) continue;
            const double d = p.dim(key, -1.0);
            if (d <= 0.0) continue;
            if (!found) { v = d; found = true; }
            else if (std::abs(d - v) > 1e-9 * std::max(1.0, v)) note(std::string(kind) + "." + key + " distinto en " + p.id);
        }
        if (!found) note(std::string("falta ") + kind + "." + key);
        return v;
    };
    e.boreM   = firstDim("piston", "bore", base.boreM);
    e.strokeM = firstDim("crankshaft", "stroke", base.strokeM);
    e.rodM    = firstDim("connecting_rod", "length", base.rodM);
    if (e.rodM <= 0.5 * e.strokeM) note("biela mas corta que la manivela: no gira");

    // Volumen de la cámara (por cilindro) = culata + junta + holgura de bloque − bóveda del pistón.
    const double A = e.pistonArea();
    // ⚠️ Un solo Vc para todo el motor: si las dos culatas/juntas difieren manda la MAYOR (la de menos
    // compresión). Por bancada sería más fiel; hoy no hace falta.
    double head = 0.0, gasket = 0.0, deck = 0.0, dome = 0.0;
    bool domeSet = false;
    for (const auto& p : parts) {
        if (p.kind == "cylinder_head") head   = std::max(head, p.dim("chamberVolume"));
        if (p.kind == "head_gasket")   gasket = std::max(gasket, p.dim("thickness"));
        if (p.kind == "engine_block")  deck   = std::max(deck, p.dim("deck"));
        // La bóveda va con SIGNO (cazoleta = negativa): no vale `max` contra 0.
        if (p.kind == "piston" && !domeSet) { dome = p.dim("dome"); domeSet = true; }
    }
    const double Vc = head + (gasket + deck) * A - dome;
    if (Vc > 0.0) e.compressionRatio = (e.sweptPerCyl() + Vc) / Vc;
    else note("camara de combustion sin volumen (culata/junta): se queda la relacion de la base");

    for (const auto& p : parts) {
        if (p.kind == "camshaft") {
            e.ivcAfterBDCDeg  = p.dim("ivcAfterBDC", e.ivcAfterBDCDeg);
            e.evoBeforeBDCDeg = p.dim("evoBeforeBDC", e.evoBeforeBDCDeg);
        }
        // La admisión: el colector (volumen) y lo que lo alimenta (mariposa, válvula de ralentí).
        if (p.kind == "intake_manifold" && p.ok) e.manifoldVolume = p.dim("volume", e.manifoldVolume);
        if (p.kind == "throttle_body")  e.throttleBoreM = p.dim("bore", e.throttleBoreM);
        if (p.kind == "idle_air_valve") e.idleAirM2 = p.ok ? p.dim("area", e.idleAirM2) : 0.0;
        if (p.kind == "scavenge_blower") e.boostP = p.ok ? p.dim("boost", e.boostP) : 1.0e5;
        if ((p.kind == "rev_limiter" || p.kind == "governor") && p.ok && p.dim("rpm") > 0.0) e.revLimitRpm = p.dim("rpm");
        if (p.kind == "fuel_pump" && p.ok && p.dim("maxFuelMg") > 0.0) e.maxFuelPerCycle = p.dim("maxFuelMg") * 1e-6;
        if (p.kind == "governor" && p.ok && p.dim("ratedRpm") > 0.0) {
            e.governorIdleRpm = p.dim("idleRpm", 0.2 * p.dim("ratedRpm"));
            e.governorRatedRpm = p.dim("ratedRpm");
            e.governorDroop = p.dim("droop", e.governorDroop);
        }
    }

    // DOBLE EFECTO: lo dicen las piezas (una tapa inferior y el vástago que la atraviesa).
    for (const auto& p : parts) {
        if (p.kind == "lower_cylinder_cover") e.doubleActing = true;
        if (p.kind == "piston_rod") e.rodDiameterM = std::max(e.rodDiameterM, p.dim("diameter"));
    }
    const int nCh = e.chambers();

    // Por cilindro (masas) y por CÁMARA (encendido, estanqueidad).
    e.reciprocatingKg.assign(nCyl, 0.0);
    e.igniterOk.assign(nCh, 0);
    e.sealOk.assign(nCh, 1);
    auto chamberOf = [&](const EnginePart& p) { return p.cylinder + (e.doubleActing && p.dim("lower") > 0.5 ? nCyl : 0); };
    std::vector<uint8_t> linked(nCyl, 1), hasPiston(nCyl, 0), hasRod(nCyl, 0);
    const char* igniterKind = e.ignition == Ignition::Spark ? "spark_plug" : "injector";
    double rodRot = 0.0, inertia = 0.0;
    const double r = 0.5 * e.strokeM;
    for (const auto& p : parts) {
        const int c = p.cylinder;
        const bool inCyl = c >= 0 && c < nCyl;
        if (p.kind == "crankshaft" || p.kind == "flywheel" || p.kind == "damper")
            inertia += p.ok ? p.dim("inertia") : 0.0;
        if (!inCyl) continue;
        if (p.kind == "piston") { hasPiston[c] = 1; if (!p.ok) linked[c] = 0; e.reciprocatingKg[c] += p.massKg; }
        else if (p.kind == "piston_ring") { e.reciprocatingKg[c] += p.massKg; if (!p.ok) e.sealOk[chamberOf(p)] = 0; }
        else if (p.kind == "wrist_pin" || p.kind == "crosshead") { e.reciprocatingKg[c] += p.massKg; if (!p.ok) linked[c] = 0; }
        else if (p.kind == "piston_rod") { e.reciprocatingKg[c] += p.massKg; if (!p.ok) linked[c] = 0; }
        else if (p.kind == "lower_cylinder_cover") { if (!p.ok && e.doubleActing) e.sealOk[c + nCyl] = 0; }
        else if (p.kind == "cylinder_liner") { if (!p.ok) { e.sealOk[c] = 0; if (e.doubleActing) e.sealOk[c + nCyl] = 0; } }
        else if (p.kind == "connecting_rod") {
            hasRod[c] = 1;
            if (!p.ok) linked[c] = 0;
            e.reciprocatingKg[c] += p.massKg * (1.0 - e.rodBigEndFraction);
            rodRot += p.massKg * e.rodBigEndFraction * r * r;
        }
        else if (p.kind == igniterKind) {
            // Varias por cámara (un diésel grande lleva 2-3 inyectores): basta una sana para encender.
            if (p.ok) e.igniterOk[chamberOf(p)] = 1;
            if (p.ok) e.advanceDeg = p.dim("advanceDeg", e.advanceDeg);
        }
        else if (p.kind == "intake_valve" || p.kind == "exhaust_valve") { if (!p.ok) e.sealOk[chamberOf(p)] = 0; }
    }
    for (int c = 0; c < nCyl; ++c) {
        if (!hasPiston[c]) note("cilindro " + std::to_string(c) + " sin piston");
        if (!hasRod[c])    { note("cilindro " + std::to_string(c) + " sin biela"); linked[c] = 0; }
        if (!linked[c]) {
            // Sin biela (o sin bulón) el pistón NO está unido al cigüeñal: ni empuja ni pesa en él.
            e.reciprocatingKg[c] = 0.0; e.igniterOk[c] = 0; e.sealOk[c] = 0;
            if (e.doubleActing) { e.igniterOk[c + nCyl] = 0; e.sealOk[c + nCyl] = 0; }
        }
    }
    e.rotatingInertia = inertia + rodRot;
    if (e.rotatingInertia <= 0.0) { note("sin inercia giratoria (cigueñal/volante)"); e.rotatingInertia = base.rotatingInertia; }

    if ((int)e.firingDeg.size() != nCyl) {
        note("orden de encendido de " + std::to_string(e.firingDeg.size()) + " cilindros para " + std::to_string(nCyl) + ": reparto uniforme");
        e.firingDeg.resize(nCyl);
        for (int c = 0; c < nCyl; ++c) e.firingDeg[c] = c * e.cycleDeg() / nCyl;
    }
    return e;
}

// ── motor ───────────────────────────────────────────────────────────────────────────────────────

PistonEngine::PistonEngine(const EngineSpec& spec) : m_spec(spec) {
    m_kin = { 0.5 * m_spec.strokeM, m_spec.rodM };
    const int n = m_spec.cylinders;
    if ((int)m_spec.firingDeg.size() != n) {
        m_spec.firingDeg.resize(n);
        for (int i = 0; i < n; ++i) m_spec.firingDeg[i] = i * m_spec.cycleDeg() / n;
    }
    const int nc = m_spec.chambers();
    if ((int)m_spec.reciprocatingKg.size() != n) m_spec.reciprocatingKg.assign(n, 0.0);
    if ((int)m_spec.igniterOk.size() != nc) m_spec.igniterOk.resize(nc, 1);
    if ((int)m_spec.sealOk.size() != nc) m_spec.sealOk.resize(nc, 1);
    m_cyl.assign(nc, {});
    m_sCache.assign(n, 0.0);
    for (int j = 0; j < nc; ++j) m_cyl[j].V = chamberVolume(j, localDeg(j % n));
}

double PistonEngine::chamberVolume(int j, double pistonDeg) const {
    const int n = m_spec.cylinders;
    const double s = m_kin.s(pistonDeg * kDeg);
    if (j < n) return m_spec.sweptPerCyl() / (m_spec.compressionRatio - 1.0) + m_spec.pistonArea() * s;
    const double Al = m_spec.lowerArea();
    return Al * m_spec.strokeM / (m_spec.compressionRatio - 1.0) + Al * (m_spec.strokeM - s);
}
double PistonEngine::chamberLocalDeg(int j) const {
    const int n = m_spec.cylinders;
    const double d = localDeg(j % n);
    return j < n ? d : wrapCentered(d - 180.0, m_spec.cycleDeg());
}

double PistonEngine::crankDeg() const {
    double d = std::fmod(m_theta / kDeg, m_spec.cycleDeg());
    return d < 0.0 ? d + m_spec.cycleDeg() : d;
}
void PistonEngine::setCrankDeg(double deg) {
    m_theta = deg * kDeg;
    for (int j = 0; j < m_spec.chambers(); ++j) {
        m_cyl[j].V = chamberVolume(j, localDeg(j % m_spec.cylinders));
        m_cyl[j].closed = false;
    }
}
double PistonEngine::localDeg(int i) const {
    return wrapCentered(m_theta / kDeg - m_spec.firingDeg[i], m_spec.cycleDeg());
}
double PistonEngine::reciprocating(int i) const { return m_spec.reciprocatingKg[i]; }

double PistonEngine::frictionTorque(double omega) const {
    if (!m_spec.friction) return 0.0;
    const double N = std::abs(omega) * 60.0 / (2.0 * kPi) / 1000.0;
    const double fmep = (m_spec.fmepC0 + m_spec.fmepC1 * N + m_spec.fmepC2 * N * N) * 1.0e5;   // Pa
    const double perRev = m_spec.cycle == Cycle::FourStroke ? 4.0 * kPi : 2.0 * kPi;
    const double T = fmep * m_spec.chamberDisplacement() / perRev;
    // Cerca de parado la fricción no invierte el giro: se reparte lineal en ±1 rad/s.
    return T * std::clamp(omega, -1.0, 1.0);
}

void PistonEngine::substep(double dth, double dt, const EngineControl& ctl, double& gasWork) {
    const EngineSpec& S = m_spec;
    const double cyc = S.cycleDeg();
    const bool realManifold = S.manifoldVolume > 0.0;
    const bool diesel = S.ignition == Ignition::Compression;
    // Un diésel no estrangula el aire: el colector va a la presión de barrido/soplante.
    const double boost = S.boostP > 0.0 ? S.boostP : ctl.boostP;
    const double pMan = realManifold ? m_pMan
                      : diesel ? boost
                      : ctl.idleManifoldP + (boost - ctl.idleManifoldP) * std::clamp(ctl.throttle, 0.0, 1.0);
    const double rack = m_rack >= 0.0 ? m_rack : std::clamp(ctl.throttle, S.idleRack, 1.0);
    double drawn = 0.0;   // kg que los cilindros sacan del colector en este subpaso (− si devuelven)
    const double th1 = m_theta + dth;
    const bool four = S.cycle == Cycle::FourStroke;
    const double closeDeg = four ? -180.0 + S.ivcAfterBDCDeg : -180.0 + S.portDeg;
    const double openDeg  = four ?  180.0 - S.evoBeforeBDCDeg : 180.0 - S.portDeg;
    const double Sp = S.strokeM * std::abs(m_omega) / kPi;   // velocidad media del pistón (m/s)
    // Woschni sin `pow` por cámara: h = 3,26·B^−0,2·w^0,8 · exp(0,8·ln p[kPa] − 0,55·ln T). Lo que no
    // depende de la cámara, una vez por subpaso.
    const double woschniK = 3.26 * std::pow(S.boreM, -0.2) * std::pow(std::max(2.28 * Sp, 0.1), 0.8);

    for (int i = 0; i < S.chambers(); ++i) {
        CylinderState& c = m_cyl[i];
        const int cylI = i % S.cylinders;
        const bool lower = i >= S.cylinders;
        const double A = lower ? S.lowerArea() : S.pistonArea();
        const double pist1 = wrapCentered(th1 / kDeg - S.firingDeg[cylI], cyc);
        // Ángulo de la CÁMARA (lumbreras, combustión): la de abajo va 180° detrás del pistón.
        const double phi1 = lower ? wrapCentered(pist1 - 180.0, cyc) : pist1;
        const double V0 = c.V;
        // La cámara de abajo usa el MISMO pistón: su desplazamiento se calcula una vez por cilindro.
        if (!lower) m_sCache[cylI] = m_kin.s(pist1 * kDeg);
        const double sNow = m_sCache[cylI];
        const double V1 = lower ? A * S.strokeM / (S.compressionRatio - 1.0) + A * (S.strokeM - sNow)
                                : S.sweptPerCyl() / (S.compressionRatio - 1.0) + A * sNow;
        const double p0 = c.p;
        const bool closedNow = phi1 >= closeDeg && phi1 < openDeg && S.sealOk[i];
        if (!closedNow) {
            c.closed = false;
            // Abierto: escape tras la apertura, admisión antes del cierre (4T); barrido (2T).
            const bool intakeOpen = !S.sealOk[i] || !four || phi1 < openDeg;   // no cierra / barrido / admisión
            c.p = intakeOpen ? pMan : S.exhaustP;
            // Con la admisión abierta, lo que barre el pistón sale del colector (y vuelve si sube antes
            // del cierre: el rendimiento volumétrico sale del calado del árbol, no se declara).
            if (intakeOpen) drawn += pMan * (V1 - V0) / (S.gasR * S.intakeT);
        } else if (!c.closed) {
            // CIERRE: atrapa la carga a la presión del colector.
            c.closed = true;
            c.p = pMan;
            c.massTrapped = pMan * V1 / (S.gasR * S.intakeT);
            const bool overRev = S.revLimitRpm > 0.0 && std::abs(m_omega) * 60.0 / (2.0 * kPi) > S.revLimitRpm;
            const bool fires = ctl.ignitionOn && S.igniterOk[i] && !overRev;
            // Gasolina: dosado fijo (λ) sobre el aire que entró. Diésel: la cremallera sobre el límite de humos.
            const double fuel = !fires ? 0.0
                              : diesel ? rack * (S.maxFuelPerCycle > 0.0 ? std::min(c.massTrapped / (S.fuel.stoichAFR * S.lambdaMin), S.maxFuelPerCycle)
                                                                         : c.massTrapped / (S.fuel.stoichAFR * S.lambdaMin))
                                       : c.massTrapped / (S.fuel.stoichAFR * std::max(ctl.lambda, 0.3));
            c.qTotal = fuel * S.fuel.lhvJkg * S.combustionEff;
            c.burned = 0.0;
            c.peakP = c.p;
        } else {
            // CERRADO: adiabático exacto en el volumen + calor de combustión − pared.
            double p = p0 * std::exp(S.gamma * std::log(V0 / V1));
            double dQ = 0.0;
            if (c.qTotal > 0.0) {
                const double u = (phi1 + S.advanceDeg) / S.burnDeg;
                const double uc = std::min(u, 1.0);
                const double um = S.wiebeM == 2.0 ? uc * uc * uc : std::pow(uc, S.wiebeM + 1.0);
                const double xb = u <= 0.0 ? 0.0 : 1.0 - std::exp(-S.wiebeA * um);
                if (xb > c.burned) { dQ = c.qTotal * (xb - c.burned); c.burned = xb; }
            }
            double dQw = 0.0;
            if (S.wallHeat && c.massTrapped > 0.0 && dt > 0.0) {
                const double T = p * V1 / (c.massTrapped * S.gasR);
                // WOSCHNI: h = 3,26·B^−0,2·p[kPa]^0,8·T^−0,55·w^0,8, w = 2,28·Sp (sin término de combustión).
                const double h = woschniK * std::exp(0.8 * std::log(p * 1e-3) - 0.55 * std::log(T));
                const double Aw = 2.0 * A + kPi * S.boreM * (V1 / A);
                dQw = h * Aw * (T - S.wallT) * dt;
                // La pared no puede llevar el gas MÁS ALLÁ de su temperatura: U' = U + dQ − dQw queda
                // entre U + dQ y la energía a temperatura de pared.
                const double U = p * V1 / (S.gamma - 1.0);
                const double Uw = c.massTrapped * S.gasR * S.wallT / (S.gamma - 1.0);
                const double room = U + dQ - Uw;
                dQw = std::clamp(dQw, std::min(0.0, room), std::max(0.0, room));
            }
            p += (S.gamma - 1.0) * (dQ - dQw) / V1;
            c.p = std::max(p, 1.0e3);
            c.peakP = std::max(c.peakP, c.p);
            m_heat += dQ;
        }
        c.V = V1;
        // Trabajo del gas en este subpaso (trapecio en p): ∮ (p − p_cárter)·dV.
        gasWork += (0.5 * (p0 + c.p) - kCaseP) * (V1 - V0);
    }
    m_theta = th1;

    if (realManifold) {
        // EL COLECTOR: masa que entra por la mariposa − la que aspiran los cilindros. La presión SALE de
        // ese balance; con la mariposa casi cerrada el motor la vacía hasta que el caudal crítico del
        // hueco iguala lo que aspira, y ese es el ralentí.
        // ⚠️ UN DIÉSEL NO TIENE MARIPOSA (29-11): su palanca es la CREMALLERA (el regulador), y el conducto va siempre abierto. Abriéndolo
        // con `ctl.throttle`, al ralentí (gas 0) solo entraba el aire de ralentí de un gasolina: el diésel se ahogaba (1 % de la carga,
        // vacío en el colector) y se calaba por debajo de su regulador — el camión que no se quedaba al ralentí.
        const double D = S.throttleBoreM;
        const double opening = diesel ? 1.0 : std::clamp(ctl.throttle, 0.0, 1.0);
        const double area = 0.25 * kPi * D * D * (1.0 - std::cos(opening * 0.5 * kPi)) + S.idleAirM2;
        const double mdot = throttleFlow(boost, m_pMan, area);
        const double RT = S.gasR * S.intakeT;
        double m = m_pMan * S.manifoldVolume / RT;
        m += mdot * dt - drawn;
        m_pMan = std::max(m * RT / S.manifoldVolume, 1.0e3);
        m_air += mdot * dt;
    }
}

double PistonEngine::throttleFlow(double pUp, double pDown, double area) const {
    // Orificio COMPRESIBLE (ISO 5167 / Heywood ap. C): subsónico ψ(r), sónico (bloqueado) por debajo de
    // r* = (2/(γ+1))^(γ/(γ−1)). Simétrico: si el colector está por encima, el aire vuelve.
    if (area <= 0.0 || pUp == pDown) return 0.0;
    const double sgn = pUp > pDown ? 1.0 : -1.0;
    const double p0 = std::max(pUp, pDown), p1 = std::min(pUp, pDown);
    const double g = m_spec.intakeGamma;
    const double r = p1 / p0, rc = std::pow(2.0 / (g + 1.0), g / (g - 1.0));
    const double psi = r > rc ? std::sqrt(2.0 * g / (g - 1.0) * (std::pow(r, 2.0 / g) - std::pow(r, (g + 1.0) / g)))
                              : std::sqrt(g) * std::pow(2.0 / (g + 1.0), (g + 1.0) / (2.0 * (g - 1.0)));
    return sgn * m_spec.throttleCd * area * p0 / std::sqrt(m_spec.gasR * m_spec.intakeT) * psi;
}

void PistonEngine::step(double dt, const EngineControl& ctl, const LoadFn& load) {
    const EngineSpec& S = m_spec;
    const double A = S.pistonArea();
    const double maxRad = maxStepDeg * kDeg;
    // EL REGULADOR (diésel con `governor`): la palanca pide RPM y la cremallera sale del error, con caída.
    m_rack = -1.0;
    if (S.ignition == Ignition::Compression && S.governorRatedRpm > 0.0) {
        const double set = S.governorIdleRpm + std::clamp(ctl.throttle, 0.0, 1.0) * (S.governorRatedRpm - S.governorIdleRpm);
        m_rack = std::clamp((set - rpm()) / (S.governorDroop * S.governorRatedRpm), 0.0, 1.0);
    }
    int n = std::max(1, (int)std::ceil(std::abs(m_omega) * dt / maxRad));
    // El colector se vacía/llena en milisegundos: con el motor casi parado los pasos de cigüeñal son
    // pocos y el balance explícito oscilaría. Tope de 0,2 ms por subpaso.
    if (S.manifoldVolume > 0.0) n = std::max(n, (int)std::ceil(dt / 2.0e-4));
    const double h = dt / n;

    double sumInd = 0.0, sumFric = 0.0, sumLoad = 0.0;
    const double heat0 = m_heat, air0 = m_air;
    double alpha = 0.0;
    for (int k = 0; k < n; ++k) {
        const double th0 = m_theta;
        double W = 0.0;
        substep(m_omega * h, h, ctl, W);
        const double dth = m_theta - th0;

        // Inercia efectiva J(θ) = I_giro + Σ m·s'² y su derivada: la ecuación de Lagrange de 1 GDL es
        //   J·ω̇ + ½·J'·ω² = T_gas − T_fric − T_carga
        // y el término ½·J'·ω² ES la fuerza de inercia de las masas alternativas (−m·ω²·s''·s').
        double J = S.rotatingInertia, Jp = 0.0, Tgas0 = 0.0;
        const bool lastSub = k == n - 1;   // las fuerzas de biela/camisa solo se LEEN: se calculan al final
        for (int i = 0; i < S.cylinders; ++i) {
            const double th = localDeg(i) * kDeg;
            // s', s'' y el ángulo de biela con UN seno, UN coseno y UNA raíz (antes, tres veces cada uno).
            const double sn = std::sin(th), cs = std::cos(th), r = m_kin.r, l = m_kin.l;
            const double q2 = l * l - r * r * sn * sn, q = std::sqrt(q2);
            const double sp  = r * sn + r * r * sn * cs / q;
            const double spp = r * cs + r * r * (cs * cs - sn * sn) / q + r * r * r * r * sn * sn * cs * cs / (q2 * q);
            const double m = reciprocating(i);
            J  += m * sp * sp;
            Jp += 2.0 * m * sp * spp;
            CylinderState& c = m_cyl[i];
            // Arriba empuja hacia el cigüeñal; abajo, con doble efecto, empuja hacia arriba (su área sin vástago).
            double Fgas = (c.p - kCaseP) * A;
            if (S.doubleActing) Fgas -= (m_cyl[S.cylinders + i].p - kCaseP) * S.lowerArea();
            Tgas0 += Fgas * sp;
            if (lastSub) {
                c.pistonForce = Fgas - m * (m_omega * m_omega * spp + alpha * sp);
                const double cb = q / l, tb = r * sn / q;   // cos β y tan β (sin β = r·sin θ / l)
                c.rodForce  = c.pistonForce / cb;
                c.sideForce = c.pistonForce * tb;
                c.torque    = c.pistonForce * sp;
            }
        }
        const double Tgas = std::abs(dth) > 1e-12 ? W / dth : Tgas0;
        const double Tf = frictionTorque(m_omega);
        const double Tl = load ? load(m_omega) : 0.0;
        const double drive = Tgas + ctl.starterTorque - 0.5 * Jp * m_omega * m_omega;
        alpha = (drive - Tf - Tl) / J;
        const double w1 = m_omega + alpha * h;
        // La fricción y la carga frenan, no invierten: si cruzarían el cero, se paran en él.
        m_omega = (m_omega > 0.0 && w1 < 0.0 && drive <= 0.0) ? 0.0 : w1;
        m_work += W;
        sumInd += Tgas - 0.5 * Jp * m_omega * m_omega;
        sumFric += Tf; sumLoad += Tl;
    }
    m_lastLoad = sumLoad / n;
    m_out.rpm = rpm();
    m_out.manifoldP = S.manifoldVolume > 0.0 ? m_pMan : 0.0;
    m_out.airKgPerS = dt > 0.0 ? (m_air - air0) / dt : 0.0;
    m_out.indicatedTorque = sumInd / n;
    m_out.frictionTorque = sumFric / n;
    m_out.loadTorque = m_lastLoad;
    m_out.brakeTorque = m_out.indicatedTorque - m_out.frictionTorque;
    m_out.heatInW = dt > 0.0 ? (m_heat - heat0) / dt : 0.0;
    m_out.fuelKgPerS = m_out.heatInW / (S.fuel.lhvJkg * S.combustionEff);
}

} // namespace Haruka::Physics::Machine
