#include "Haruka/World/WeatherSystem.h"
#include <cstdlib>

#include <glm/gtc/constants.hpp>
#include <cmath>

namespace Haruka::World {

/// Metros de lámina evaporada → vapor [0,1]: 20 mm saturan una celda.
static constexpr float kLaminaToVapor = 1.0f / 0.020f;


namespace {

// Hash entero → [0,1). Determinista y barato; los frentes se siembran con esto, no con rand().
inline float h01(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16;
    return (float)(x & 0x00FFFFFFu) / (float)0x01000000u;
}
inline float hashf(uint32_t seed, int i, int k) {
    return h01(seed * 747796405u + (uint32_t)i * 2891336453u + (uint32_t)k * 2654435761u);
}

// Punto uniforme en la esfera a partir de dos uniformes [0,1). Uniforme DE VERDAD (z uniforme, no
// el ángulo): sembrar con (lat,lon) uniformes amontonaría todos los frentes en los polos.
inline glm::dvec3 spherePoint(float u1, float u2) {
    const double z   = 2.0 * (double)u1 - 1.0;
    const double r   = std::sqrt(std::max(0.0, 1.0 - z * z));
    const double phi = 2.0 * glm::pi<double>() * (double)u2;
    return glm::dvec3(r * std::cos(phi), r * std::sin(phi), z);
}

// Rodrigues: gira `v` un ángulo `ang` alrededor del eje unitario `axis`.
inline glm::dvec3 rotateAround(const glm::dvec3& v, const glm::dvec3& axis, double ang) {
    const double c = std::cos(ang), s = std::sin(ang);
    return v * c + glm::cross(axis, v) * s + axis * glm::dot(axis, v) * (1.0 - c);
}

// El NORTE local del planeta es +Y: es el mismo eje con el que `PlanetFields::computeClimate`
// calcula la latitud para la temperatura. Si aquí se usara otro, los vientos zonales (alisios,
// poniente de latitudes medias) no casarían con las bandas de temperatura y se vería raro.
constexpr glm::dvec3 kNorth{0.0, 1.0, 0.0};

} // namespace

void WeatherSystem::configure(uint32_t seed, double planetRadiusM) {
    if (!(planetRadiusM > 0.0)) return;   // sin planeta no hay clima (los frentes avanzan en m/s sobre SU radio)
    if (m_configured && m_seed == seed && m_radiusM == planetRadiusM) return;   // idempotente: reconfigurar movería las tormentas
    m_seed = seed;
    m_radiusM = planetRadiusM;
    // Lo fijo de cada hueco: su vida y el desfase de su reloj, para que no nazcan todas a la vez.
    for (int i = 0; i < kFronts; ++i) {
        Slot& sl = m_slots[i];
        sl.lifeS  = kFrontLifeMinS + kFrontLifeSpanS * (double)hashf(seed, i, 8);
        sl.phaseS = sl.lifeS * (double)hashf(seed, i, 9);
    }
    m_configured = true;
    refreshLive();
}

WeatherSystem::Front WeatherSystem::liveFront(int i, double time, double leadS) const {
    const Slot& sl = m_slots[i];
    const double tau = time * m_timeScale + sl.phaseS;          // reloj de clima del hueco
    const double gen = std::floor(tau / sl.lifeS);
    const double age = tau - gen * sl.lifeS;
    // Cada generación, otra borrasca: la seed mezclada con el número de generación.
    const uint32_t g  = (uint32_t)(int64_t)gen;
    const uint32_t gs = m_seed ^ (g * 0x9E3779B9u + 0x7F4A7C15u);

    Front f;
    // Eje de giro y punto, independientes → el frente describe un círculo máximo inclinado cualquiera.
    // Con el eje SIEMPRE en +Y todos irían en paralelo por latitudes fijas: "carriles" de tormenta.
    f.axis = glm::normalize(spherePoint(hashf(gs, i, 0), hashf(gs, i, 1)));
    glm::dvec3 st = spherePoint(hashf(gs, i, 2), hashf(gs, i, 3));
    st -= f.axis * glm::dot(f.axis, st);                         // al plano perpendicular al eje
    const double sl2 = glm::length(st);
    st = (sl2 > 1e-9) ? st / sl2 : glm::normalize(glm::cross(f.axis, glm::dvec3(1, 0, 0)));

    // Velocidad: unas más rápidas que otras y ~1/3 al revés → se alcanzan, se cruzan y se separan.
    const double rate = 0.55 + 0.9 * (double)hashf(gs, i, 4);
    const double sign = (hashf(gs, i, 5) < 0.35f) ? -1.0 : 1.0;
    f.omega = sign * rate * 2.0 * glm::pi<double>() / frontRevolutionS();

    // Tamaño y fuerza. ⚠️ Los radios 0,12-0,40 rad (760-2 500 km) son los del 18-10 (Andoni: "todavía demasiadas
    // nubes" con 0,25-0,72; y 0,32-0,89 cerraba el planeta: `weather_fronts` bajó a 111 despejadas de 9600).
    f.radius   = 0.12 + 0.28 * (double)hashf(gs, i, 6);
    f.strength = 0.55f + 0.45f * hashf(gs, i, 7);

    // La vida: crece, viaja, se deshace. El punto sembrado es el centro a MEDIA vida.
    const double u = age / sl.lifeS;
    const double r = kFrontRampFrac;
    f.strength *= (float)(glm::smoothstep(0.0, r, u) * glm::smoothstep(0.0, r, 1.0 - u));
    // (Probado 20-11: `leadS` como el frente ENTERO de ese momento —fuerza y generación también—, como antes del 14-11: los 11
    // fallos de nubes de `TestCloudFormationGPU` siguen igual, no era esto.)
    f.center = rotateAround(st, f.axis, f.omega * (age - 0.5 * sl.lifeS + leadS));
    return f;
}

WeatherSystem::Eddy WeatherSystem::liveEddy(int i, double time) const {
    // Su hueco: vida y fase propias (otra sal que los frentes), y una generación nueva al acabar cada vida.
    const uint32_t sseed = m_seed ^ 0xEDD1E5u;
    const double life = kEddyLifeMinS + kEddyLifeSpanS * (double)hashf(sseed, i, 0);
    const double tau = time * m_timeScale + life * (double)hashf(sseed, i, 1);
    const double gen = std::floor(tau / life), age = tau - gen * life;
    const uint32_t gs = sseed ^ ((uint32_t)(int64_t)gen * 0x9E3779B9u + 0x632BE5ABu);
    Eddy e;
    // Repartidos por igual en AREA (sin φ uniforme), hasta ±75°.
    const double lat = std::asin((2.0 * (double)hashf(gs, i, 2) - 1.0) * std::sin(75.0 * glm::pi<double>() / 180.0));
    const double lon0 = 2.0 * glm::pi<double>() * (double)hashf(gs, i, 3);
    // VIAJAN con el viento zonal de su latitud (el de la circulación general, ×0,8: un remolino va algo más despacio
    // que el aire que lo lleva), hacia el este en los ponientes, hacia el oeste en los alisios.
    const double alat = std::abs(lat), sl = std::sin(lat), s2 = std::sin(2.0 * lat);
    const double zonal = -std::sin(6.0 * alat) * (6.0 + 4.0 * s2 * s2) * (1.0 - 0.5 * sl * sl * sl * sl);
    const double lon = lon0 + 0.8 * zonal * (age - 0.5 * life) / (m_radiusM * std::max(std::cos(lat), 0.2));
    const double cl = std::cos(lat);
    e.center = glm::dvec3(cl * std::cos(lon), std::sin(lat), -cl * std::sin(lon));
    e.radius = 0.12 + 0.18 * (double)hashf(gs, i, 4);
    const bool low = hashf(gs, i, 5) < 0.5f;
    const double str = (0.6 + 0.4 * (double)hashf(gs, i, 6)) *
                       glm::smoothstep(0.0, 0.25, age / life) * glm::smoothstep(0.0, 0.25, 1.0 - age / life);
    e.spin = (low ? 1.0 : -0.7) * (double)kEddyWindMS * str;
    e.cosOut = std::cos(e.radius) - 1e-9;
    return e;
}

int WeatherSystem::eddyCubeCell(const glm::dvec3& d) {
    const glm::dvec3 a = glm::abs(d);
    const int ax = (a.x >= a.y && a.x >= a.z) ? 0 : (a.y >= a.z ? 1 : 2);
    const double m = a[ax] > 1e-12 ? a[ax] : 1e-12;
    const int face = ax * 2 + (d[ax] < 0.0 ? 1 : 0);
    const double u = d[(ax + 1) % 3] / m, v = d[(ax + 2) % 3] / m;
    const int iu = glm::clamp((int)((u + 1.0) * 0.5 * kEddyCubeN), 0, kEddyCubeN - 1);
    const int iv = glm::clamp((int)((v + 1.0) * 0.5 * kEddyCubeN), 0, kEddyCubeN - 1);
    return (face * kEddyCubeN + iv) * kEddyCubeN + iu;
}

void WeatherSystem::refreshLive() {
    if (!m_configured) return;
    for (int i = 0; i < kEddies; ++i) m_eddy[i] = liveEddy(i, m_time);
    // Las listas del cubo: un remolino entra en una celda si su borde alcanza el CÍRCULO que la contiene (semidiagonal
    // de la celda más grande del cubo de 16: < 0,1 rad). Si una celda se llenara, se marca para mirar todos.
    for (int c = 0; c < 6 * kEddyCubeN * kEddyCubeN; ++c) {
        const int face = c / (kEddyCubeN * kEddyCubeN), iv = (c / kEddyCubeN) % kEddyCubeN, iu = c % kEddyCubeN;
        const int ax = face / 2;
        glm::dvec3 dc(0.0);
        dc[ax] = (face % 2) ? -1.0 : 1.0;
        dc[(ax + 1) % 3] = ((iu + 0.5) / kEddyCubeN) * 2.0 - 1.0;
        dc[(ax + 2) % 3] = ((iv + 0.5) / kEddyCubeN) * 2.0 - 1.0;
        dc = glm::normalize(dc);
        int n = 0;
        for (int i = 0; i < kEddies && n <= kEddyCellMax; ++i) {
            if (m_eddy[i].spin == 0.0) continue;
            if (glm::dot(dc, m_eddy[i].center) < std::cos(std::min(m_eddy[i].radius + 0.1, glm::pi<double>()))) continue;
            if (n < kEddyCellMax) m_eddyCell[c][n] = (uint8_t)i;
            ++n;
        }
        m_eddyCellN[c] = (uint8_t)std::min(n, kEddyCellMax + 1);   // kEddyCellMax + 1 = desbordada: se miran todos
    }
    {
        const double ph = 2.0 * glm::pi<double>() * m_time * m_timeScale / (12.0 * 86400.0) - (double)(m_seed % 628) * 0.01;
        m_wobC = std::cos(ph); m_wobS = -std::sin(ph);
    }
    for (int i = 0; i < kFronts; ++i) {
        m_live[0][i] = liveFront(i, m_time);
        m_live[1][i] = liveFront(i, m_time, +cirrusLeadS());
        m_live[2][i] = liveFront(i, m_time, -midLagS());
        m_cosOut[i]  = std::cos(m_live[0][i].radius) - 1e-9;
    }
}

float WeatherSystem::cloudCoverAt(const glm::dvec3& dir, float humidity) const {
    if (!m_configured) return 0.0f;
    return coverWith(glm::normalize(dir), humidity, m_live[0]);
}

/// La cobertura en OTRO instante (los frentes de ese instante, calculados aquí). El vapor en altura
/// de `sampleAt` no pasa por aquí: usa los frentes adelantados/atrasados de la MISMA borrasca, que se
/// calculan al mover el reloj (`refreshLive`).
float WeatherSystem::cloudCoverAtTime(const glm::dvec3& dir, float humidity, double time) const {
    if (!m_configured) return 0.0f;
    if (time == m_time) return coverWith(glm::normalize(dir), humidity, m_live[0]);
    Front fr[kFronts];
    for (int i = 0; i < kFronts; ++i) fr[i] = liveFront(i, time);
    return coverWith(glm::normalize(dir), humidity, fr);
}

float WeatherSystem::coverWith(const glm::dvec3& d, float humidity, const Front* fr) const {
    // Cobertura = lo que aportan los frentes que tapan el punto. Se suma en vez de tomar el máximo
    // para que dos frentes solapados den cielo REALMENTE cerrado (el clamp final lo acota).
    float cover = 0.0f;
    for (int i = 0; i < kFronts; ++i) {
        const Front& f = fr[i];
        if (f.strength <= 0.0f) continue;
        const double cosang = glm::clamp(glm::dot(d, f.center), -1.0, 1.0);
        const double ang    = std::acos(cosang);
        if (ang >= f.radius) continue;
        // Perfil suave del casquete: 1 en el núcleo → 0 en el borde. `t·t·(3−2t)` = smoothstep.
        const double t = 1.0 - ang / f.radius;
        cover += f.strength * (float)(t * t * (3.0 - 2.0 * t));
    }

    // La humedad del CAMPO modula: el mismo frente descarga sobre la selva y cruza el desierto casi
    // vacío. Y un fondo de nube proporcional a la humedad (la selva rara vez está del todo despejada).
    const float H = glm::clamp(humidity, 0.0f, 1.0f);

    // ⚠️ BACKGROUND COVER: linear in humidity WITHOUT a constant floor, so dry air can really clear (a
    // constant floor nobody drops below gives permanent overcast) and humid air closes. The world's
    // humidity is skewed low (mean ~0.29, max ~0.88), so curves fitted at the mean fail in the tail; what
    // raises the MEAN without touching the floor are the FRONTS (they vary in space and time; widened in
    // `configure`). Coefficient set for an AREA-weighted mean near Earth's 0.67 (a per-texel mean on an
    // equirect grid overweights the poles). Where exactly between ~0.4 and 0.67 this world sits is a design
    // decision. See docs/history/2026-08-17-weather-calibration.md
    const float background = kFairWeatherCover * H;   // ver CloudColumn.h: solo cúmulo
    return glm::clamp(cover * (0.70f + 1.00f * H) + background, 0.0f, 1.0f);
}

float WeatherSystem::bakeSky(const float* tempC, const float* humidity, int W, int H,
                             float* outRGBA, float* outBaseMin, float* outTopMax,
                             const float* water, float* outHiRGBA,
                             const float* groundM) const {
    float coverMax = 0.0f, baseMin = 1e9f, topMax = 0.0f;
    const double kPi = glm::pi<double>();
    // Las capas altas, con el reloj desfasado (ver `cirrusLeadS`). Copias: el sistema son 14
    // frentes y un reloj, y así el horneado sigue siendo `const` y puro.
    for (int y = 0; y < H; ++y) {
        const double lat = (0.5 - ((double)y + 0.5) / H) * kPi;
        for (int x = 0; x < W; ++x) {
            const double lon = (((double)x + 0.5) / W - 0.5) * 2.0 * kPi;
            const glm::dvec3 d(std::cos(lat) * std::cos(lon), std::sin(lat),
                               std::cos(lat) * std::sin(lon));
            const size_t i = (size_t)y * W + x;
            const float hSky = skyHumidity(humidity[i], water ? water[i] : 0.0f);
            // La columna entera sale de `sampleAt` (base = nivel de condensacion SOBRE EL SUELO,
            // techo = capa convectiva, vapor en altura = frentes adelantados/atrasados).
            const WeatherSample s = sampleAt(d, tempC[i], hSky, groundM ? groundM[i] : 0.0f, water ? water[i] : 0.0f);
            outRGBA[i * 4 + 0] = s.cloudCover;
            outRGBA[i * 4 + 1] = s.cloudBaseM;
            outRGBA[i * 4 + 2] = s.cloudTopM;
            outRGBA[i * 4 + 3] = s.precip;
            coverMax = std::max(coverMax, s.cloudCover);
            baseMin  = std::min(baseMin, s.cloudBaseM);
            topMax   = std::max(topMax, s.cloudTopM);
            if (outHiRGBA) {
                // x = vapor alto (hielo, cirro) · y = vapor medio · z = humedad que ve el cielo ·
                // w = temperatura en superficie (°C): con ella el shader sabe a que cota esta cada
                // temperatura, que es donde condensa cada vapor (ver `aloftFractionAt`).
                outHiRGBA[i * 4 + 0] = s.column.vaporHigh;
                outHiRGBA[i * 4 + 1] = s.column.vaporMid;
                outHiRGBA[i * 4 + 2] = hSky;
                outHiRGBA[i * 4 + 3] = s.column.tSurfC;
            }
        }
    }
    if (outBaseMin) *outBaseMin = baseMin;
    if (outTopMax)  *outTopMax  = topMax;
    return coverMax;
}

float WeatherSystem::cloudDensityAt(const WeatherSample& w, float altM) {
    // La MISMA función que el shader: fracción de nube de la columna a esa cota (CloudColumn.h).
    // Fuera de donde el aire satura es exactamente 0: es lo que permite volar por debajo y salir
    // por encima. Ya no hay un perfil a mano con constantes gemelas que mantener.
    return cloudFractionAt(w.column, altM);
}

WeatherSample WeatherSystem::sampleAt(const glm::dvec3& dir, float tempC, float humidity, float groundM, float water) const {
    WeatherSample w;
    w.tempC    = tempC;
    w.humidity = glm::clamp(humidity, 0.0f, 1.0f);
    w.column.groundM = std::max(groundM, 0.0f);
    w.column.tSurfC  = tempC;
    w.column.rhSurf  = w.humidity;
    if (!m_configured) return w;

    const glm::dvec3 d = glm::normalize(dir);
    const glm::dvec3 wind = windAt(d);
    const double speed = glm::length(wind);

    // ── DÓNDE: LOS FRENTES (y el fondo de humedad) ───────────────────────────────────────────────
    const float frontCover = cloudCoverAt(d, humidity);
    const float bg = kFairWeatherCover * w.humidity;
    w.column.cover = glm::clamp(frontCover, 0.0f, 1.0f);
    // Base de la nube = nivel de condensación de la columna SOBRE EL SUELO (`cloudBaseM`: Espenshade, con la
    // cota mínima de 600 m que se aprendió con la fórmula vieja). Es el techo desde el que cae la lluvia.
    w.cloudBaseM = cloudBaseM(w.column);
    const float frontPart = std::max(frontCover - bg, 0.0f);

    // VAPOR EN ALTURA: los frentes ADELANTADOS (cirro, hielo) y ATRASADOS (nivel medio), como ya
    // hacía el horneado; sin el fondo de humedad, que sería otra capa cerrada. Condensan a SU
    // temperatura (−40 / −10 °C), a la cota que toque en esta columna (ver `aloftFractionAt`).
    {
        w.column.vaporHigh = glm::clamp((coverWith(d, w.humidity, m_live[1]) - bg) / std::max(1.0f - bg, 0.05f), 0.0f, 1.0f);
        w.column.vaporMid  = kFrontMidVaporShare * glm::clamp((coverWith(d, w.humidity, m_live[2]) - bg) / std::max(1.0f - bg, 0.05f), 0.0f, 1.0f);
    }

    // ── LA CONVECCIÓN: EL SOL, LA TIERRA Y EL MAR (`convectionAt`, CloudColumn.h) ───────────────
    // ⚠️ La ALTURA ya no es una fórmula a ojo (`500 + 1400·cobertura + 5200·lluvia²` m, retocada tres veces a mano)
    // ni la lluvia sale de la cobertura (Andoni, 12-12: "nubes por altura pero sin hardcodear", "la completa, con
    // calentamiento solar y tierra/mar"). Sin reloj del cielo, la media del día en el equinoccio.
    const glm::vec3 df(d);
    const SunGeometry sg = sunGeometry(df, m_hasSun ? m_sunDir : glm::vec3(1.0f, 0.0f, 0.0f));
    // La troposfera libre: seca fuera de perturbaciones (alisios: cúmulos bajos), húmeda donde un frente la levanta o
    // trae vapor a nivel medio (ahí, y solo ahí, crecen las torres que llueven).
    const float disturbance = std::max(frontPart / std::max(1.0f - bg, 0.05f), w.column.vaporMid / kFrontMidVaporShare);
    // ⚠️ THE COAST IS A FRACTION, not a yes/no. A sky texel is ~156 km; `water` is the share of it that is sea
    // (`bakeSurfaceFields`). Deciding the whole texel as sea or land drew the coast as TEXEL STEPS: over land by day
    // cumulus, over sea almost none, and the sky from orbit showed blue patches with straight edges (Andoni 12-12,
    // test `cloud_formation` §8). On a coast each part convects as what it is and the cover mixes BY AREA.
    const float seaShare = std::clamp(water, 0.0f, 1.0f);
    const float rhFree = freeTropRH(w.humidity, disturbance), subs = 1.0f - std::clamp(disturbance, 0.0f, 1.0f);
    const bool anySea = seaShare > 0.0f, anyLand = seaShare < 1.0f;
    const Convection cvSea  = anySea  ? convectionAt(w.column, sg, 1.0f, w.humidity, (float)speed, df.y, !m_hasSun, rhFree, subs) : Convection{};
    const Convection cvLand = anyLand ? convectionAt(w.column, sg, 0.0f, w.humidity, (float)speed, df.y, !m_hasSun, rhFree, subs) : cvSea;

    // CÚMULO DE BUEN TIEMPO: el fondo de humedad (`kFairWeatherCover·H`) es el cielo que tapan los cúmulos CUANDO
    // HAY TÉRMICAS que condensan. Con el Sol conocido: por la tarde en tierra sí, de noche se deshacen; en el mar,
    // casi siempre. Sin reloj, el fondo entero (el comportamiento de antes, que es lo que mide `TestTerrain`).
    struct ColumnOut { float topM, rainI, cuCover; };
    const float base = w.cloudBaseM;
    const float frontStrength = glm::smoothstep(kPrecipCover, 0.94f, w.column.cover);
    const float midTopM = altitudeOfTempM(w.column, kMidCloudC - kMidCloudWidthC);
    auto columnOf = [&](const Convection& cv) {
        const float cuShallow = m_hasSun ? bg * cv.cuFrac : bg;

        // ── EL TECHO: la nube más alta que hay en esta columna ─────────────────────────────────────
        //   · la TORRE: la parcela que deja de flotar (`cv.topM`), si hay térmicas que condensan;
        //   · el ESTRATOCÚMULO: una capa límite que llega a condensar se queda con nube hasta su cima;
        //   · el FRENTE: al cerrar el cielo, su nube baja se funde con la de nivel medio que él mismo trae (la banda de
        //     −10 ± 9 °C, `kMidCloudC`): el nimbostrato llega hasta la cima de esa banda. Cuánto, lo da cuánto cierra.
        float topM = base;
        if (cv.cuFrac > 0.02f)                    topM = std::max(topM, cv.topM);
        if (w.column.groundM + cv.ziM > base)     topM = std::max(topM, w.column.groundM + cv.ziM);
        topM = std::max(topM, base + frontStrength * std::max(midTopM - base, 0.0f));
        // ⚠️ Una nube que se dibuja necesita algo de cuerpo: 180 m (la niebla alta / el estrato fino) es lo mínimo que
        // el campo 3D resuelve. Es del RENDER, no del clima.
        topM = std::max(topM, base + 180.0f);

        // ── LA LLUVIA SALE DEL ESPESOR ──────────────────────────────────────────────────────────────
        // La intensidad la da cuánto se enfría el aire de la base a la cima (`convectivePrecip`: choque de gotas o
        // hielo); DÓNDE, que el cielo esté cerrado ahí. Una torre profunda abre su yunque y cierra su celda: la
        // cobertura convectiva crece con lo que llueve. Sin nube encima no llueve nunca (el invariante de siempre).
        const float rainI = convectivePrecip(airTempC(w.column, base), airTempC(w.column, topM), w.humidity);
        const float cuDeep = (cv.cuFrac > 0.02f && cv.topM >= topM - 1.0f) ? cv.cuFrac * rainI : 0.0f;
        const float cuCover = cuShallow + (1.0f - cuShallow) * cuDeep;
        return ColumnOut{ topM, rainI, cuCover };
    };
    const ColumnOut cl = anyLand ? columnOf(cvLand) : ColumnOut{}, cs = anySea ? columnOf(cvSea) : cl;
    // By area: the cover; the top and the rain of the part that brings the cloud (weighted by its cover).
    const float cuCover = seaShare * cs.cuCover + (1.0f - seaShare) * cl.cuCover;
    const float wS = seaShare * (cs.cuCover + 1e-3f), wL = (1.0f - seaShare) * (cl.cuCover + 1e-3f);
    const float topM  = (wS * cs.topM + wL * cl.topM) / (wS + wL);
    const float rainI = (wS * cs.rainI + wL * cl.rainI) / (wS + wL);
    w.cloudCover = glm::clamp(1.0f - (1.0f - frontPart) * (1.0f - cuCover), 0.0f, 1.0f);
    w.column.cover = w.cloudCover;
    w.precip = glm::clamp(rainI * glm::smoothstep(kPrecipCover, 0.94f, w.cloudCover), 0.0f, 1.0f);
    // La lluvia arrecia con el viento (la borrasca sopla y descarga a la vez): +30 % como techo.
    w.precip = glm::clamp(w.precip * (float)(1.0 + 0.02 * glm::min(speed, 15.0)), 0.0f, 1.0f);
    if (w.precip > 0.01f) w.type = (tempC <= kSnowTempC) ? Precip::Snow : Precip::Rain;
    else                  { w.precip = 0.0f; w.type = Precip::None; }

    // La capa convectiva llega hasta el techo; se desfleca `kBlTopFadeM` por encima (`convectiveFractionAt`).
    w.column.blDepthM = std::max(topM - w.column.groundM - 0.5f * kBlTopFadeM, base - w.column.groundM);
    w.cloudTopM = convectiveTopM(w.column);
    w.wind   = glm::vec3(wind);
    return w;
}

glm::dvec3 WeatherSystem::windAt(const glm::dvec3& dir) const {
    glm::dvec3 out;
    windAtMany(&dir, 1, &out);
    return out;
}

void WeatherSystem::windAtMany(const glm::dvec3* dirs, int n, glm::dvec3* out) const {
    // Lo que solo depende del reloj, una vez.
    // `cosOut`: por debajo de este coseno el punto está FUERA del frente seguro (con margen frente al redondeo de
    // `acos`, que es lo que decide de verdad): sin `acos` para los que no tocan, mismo resultado.
    // (Los frentes de ahora y sus `cosOut` ya están: se calculan al mover el reloj, `refreshLive`.)
    // floor + int64: la hora de simulación puede ser NEGATIVA (convertir un double negativo a uint32 es UB).
    const float gust = 0.75f + 0.5f * h01((uint32_t)(int64_t)std::floor(m_time * 0.35) * 2654435761u + m_seed);
    for (int k = 0; k < n; ++k) out[k] = windAtWith(dirs[k], m_live[0], m_cosOut, gust);
}

glm::dvec3 WeatherSystem::windAtWith(const glm::dvec3& dir, const Front* fr, const double* cosOut, float gust) const {
    const glm::dvec3 d = glm::normalize(dir);
    // ── VIENTO ──────────────────────────────────────────────────────────────────────────────────
    // Solo el viento (sin la columna de aire): lo piden también las columnas del agua, celda a celda.
    // Marco tangente local (este/norte) para poder hablar de vientos zonales como en la Tierra.
    glm::dvec3 east = glm::cross(kNorth, d);
    const double el = glm::length(east);
    east = (el > 1e-6) ? east / el : glm::dvec3(1, 0, 0);       // en el polo el "este" degenera
    const glm::dvec3 north = glm::cross(d, east);

    // (1) CIRCULACIÓN GENERAL (las tres células, como en la Tierra), igual en los dos hemisferios:
    //       0-30°  alisios del ESTE que van hacia el ecuador (Hadley),
    //      30-60°  PONIENTE que va hacia el polo (Ferrel), el más fuerte,
    //      60-90°  levante polar, flojo.
    //     Calmas en el ecuador, a 30° y a 60°, donde cambia la célula.
    //
    // ⚠️ EVEN in latitude (both hemispheres), with all three cells (`weather_wind_climate`). See docs/history/2026-08-17-weather-calibration.md
    const double lat  = std::asin(glm::clamp(glm::dot(d, kNorth), -1.0, 1.0));
    // LAS FRONTERAS ENTRE CÉLULAS ONDULAN (ondas planetarias, 14-11): la dorsal subtropical y la de 60° se desplazan
    // ±8° con la longitud y derivan en unos 12 días. Clavadas en 30° exactos, allí el viento de fondo era cero SIEMPRE
    // (la calma muerta de la costa de 31° N); así un punto fijo pasa días con alisios y días con poniente.
    // sin(4·lon − φ) sin trigonometría: e^{i·lon} = (x − i·z)/r, a la cuarta, por e^{−iφ} (de `refreshLive`).
    double wobble = 0.0;
    {
        const double r = std::sqrt(d.x * d.x + d.z * d.z);
        if (r > 1e-9) {
            const double c1 = d.x / r, s1 = -d.z / r;
            const double c2 = c1 * c1 - s1 * s1, s2l = 2.0 * c1 * s1;
            const double c4 = c2 * c2 - s2l * s2l, s4 = 2.0 * c2 * s2l;
            wobble = (8.0 * glm::pi<double>() / 180.0) * (s4 * m_wobC + c4 * m_wobS);
        }
    }
    const double alat = glm::clamp(std::abs(lat) + wobble * std::cos(lat), 0.0, 0.5 * glm::pi<double>());
    const double s6 = std::sin(6.0 * alat), s2 = std::sin(2.0 * lat), sl = std::sin(lat);
    const double polar = 1.0 - 0.5 * sl * sl * sl * sl;   // las células polares son más flojas
    const double zonal = -s6 * (6.0 + 4.0 * s2 * s2) * polar;                          // + = poniente
    const double merid = -2.0 * s6 * (lat >= 0.0 ? 1.0 : -1.0) * polar;               // + = hacia el norte
    glm::dvec3 wind = east * zonal + north * merid;

    // (2) Cada frente arrastra el aire EN SU DIRECCIÓN DE AVANCE, con el peso de cuánto tapa. Así el
    //     viento gira cuando la tormenta pasa por encima, que es lo que se nota al jugar: primero
    //     cambia el viento, luego llega la nube. La velocidad del frente en el punto es ω × r.
    for (int i = 0; i < kFronts; ++i) {
        const Front& f = fr[i];
        if (f.strength <= 0.0f) continue;
        const glm::dvec3& c = f.center;
        const double cd = glm::clamp(glm::dot(d, c), -1.0, 1.0);
        if (cd < cosOut[i]) continue;
        // El ángulo por la cuerda (como los remolinos): < 0,7 % del ángulo hasta 0,4 rad, el radio máximo de un frente.
        const double ang = std::sqrt(std::max(0.0, 2.0 * (1.0 - cd)));
        if (ang >= f.radius) continue;
        const double t = 1.0 - ang / f.radius;
        const double wgt = f.strength * t * t * (3.0 - 2.0 * t);
        glm::dvec3 adv = glm::cross(f.axis, d);                  // dirección de avance en ESTE punto
        const double al = glm::length(adv);
        if (al < 1e-9) continue;
        // ⚠️ ERA `f.omega * 6371000.0 * 0.35` = la velocidad de AVANCE del frente, que son km/s
        // porque el frente cruzaba el planeta en media hora (hasta 04-11). Ver `kFrontWindMS` en la cabecera: se
        // conserva el SIGNO de ω (los frentes retrógrados soplan al revés) y el peso, no su módulo.
        const double sign = (f.omega < 0.0) ? -1.0 : 1.0;
        wind += (adv / al) * (sign * (double)kFrontWindMS) * wgt;
        // LA BORRASCA GIRA: el aire da vueltas alrededor de su centro (baja presión), ciclónico — contra
        // las agujas del reloj en el hemisferio norte, a favor en el sur —, más fuerte a media distancia
        // del centro y nulo en el ojo y en el borde. Sin esto el viento de un frente solo empujaba en
        // la dirección de avance y el planeta tenía la mitad de viento que la Tierra (medido en
        // `weather_wind_climate`): son las borrascas las que levantan el mar fuerte.
        glm::dvec3 rot = glm::cross(c, d);
        const double rl = glm::length(rot);
        if (rl > 1e-9) {
            const double hemi = glm::dot(c, kNorth) >= 0.0 ? 1.0 : -1.0;
            wind += (rot / rl) * (hemi * (double)kCycloneWindMS * f.strength * 4.0 * t * (1.0 - t));
        }
    }

    // (2b) LOS REMOLINOS SINÓPTICOS (ver `kEddies`): giro alrededor de su centro, nulo en el ojo y en el borde.
    const int cell = eddyCubeCell(d);
    const int nc = m_eddyCellN[cell];
    const bool all = nc > kEddyCellMax;
    for (int q = 0; q < (all ? kEddies : nc); ++q) {
        const Eddy& e = m_eddy[all ? q : m_eddyCell[cell][q]];
        if (e.spin == 0.0) continue;
        const double cd = glm::dot(d, e.center);
        if (cd < e.cosOut) continue;
        // El ángulo por la CUERDA, √(2·(1 − cos)) = 2·sin(a/2): a menos de 0,4 % del ángulo hasta 0,3 rad (el radio
        // máximo), sin `acos` (era casi todo el coste de los remolinos).
        const double t = 1.0 - std::sqrt(std::max(0.0, 2.0 * (1.0 - cd))) / e.radius;
        if (t <= 0.0) continue;
        glm::dvec3 rot = glm::cross(e.center, d);
        const double rl = glm::length(rot);
        if (rl < 1e-9) continue;
        const double hemi = glm::dot(e.center, kNorth) >= 0.0 ? 1.0 : -1.0;
        wind += (rot / rl) * (hemi * e.spin * 4.0 * t * (1.0 - t));
    }

    // (3) Racha: variación lenta y determinista (nada de rand()). ±25 % sobre el vector.
    wind *= (double)gust;

    // (4) TECHO. Aunque cada sumando esté acotado, 14 frentes solapados podrían apilarse; y este
    //     vector sale del sistema hacia consumidores que no lo van a volver a mirar. Se acota el
    //     MÓDULO (no cada eje) para no torcer la dirección, que es la mitad de la información.
    {
        const double sp = glm::length(wind);
        if (sp > (double)kMaxWindMS) wind *= (double)kMaxWindMS / sp;
    }
    return wind;
}

// ════════════════════════════════════════════════════════════════════════════════════════════════
//  TIEMPO ADVERSO. Ver la cabecera: la severidad sale de las condiciones y el embudo de la
//  severidad, igual que la lluvia sale de la cobertura. Nada de esto guarda estado.
// ════════════════════════════════════════════════════════════════════════════════════════════════

const char* WeatherSystem::severityName(Severity s) {
    switch (s) {
        case Severity::Calm:   return "calma";
        case Severity::Breezy: return "brisa";
        case Severity::Windy:  return "viento";
        case Severity::Gale:   return "temporal";
        case Severity::Storm:  return "tormenta";
        case Severity::Severe: return "tormenta severa";
    }
    return "?";
}

float WeatherSystem::severityAt(const WeatherSample& w) {
    // La TORRE pesa más que nada porque es lo que separa un día feo de una tormenta: el mismo cielo
    // cubierto con 800 m de estrato y con 9 km de cumulonimbo no es el mismo tiempo.
    // ⚠️ La ventana acaba en `kVortexFullTowerM` y no en un número redondo mayor por lo mismo que
    // allí: la torre de este mundo tope medida es 6397 m, así que una escala que llegue a 9000
    // dedica su tercio superior a nubes que no existen — y entonces «tormenta severa» no se alcanza
    // nunca y el escalón más alto es decorativo.
    const float tower = glm::smoothstep(1500.0f, kVortexFullTowerM, w.cloudThicknessM());
    const float rain  = glm::clamp(w.precip, 0.0f, 1.0f);
    // El viento entra desde 8 m/s (donde ya se nota) hasta el techo del campo de fondo.
    const float windS = glm::smoothstep(8.0f, kMaxWindMS, glm::length(w.wind));
    return glm::clamp(0.45f * tower + 0.32f * rain + 0.23f * windS, 0.0f, 1.0f);
}

WeatherSystem::Severity WeatherSystem::severityClass(float s) {
    if (s < 0.12f) return Severity::Calm;
    if (s < 0.30f) return Severity::Breezy;
    if (s < 0.48f) return Severity::Windy;
    if (s < 0.64f) return Severity::Gale;
    if (s < 0.80f) return Severity::Storm;
    return Severity::Severe;
}

float WeatherSystem::vortexPotential(const WeatherSample& w, bool overWater) {
    // (1) CONVECCIÓN PROFUNDA, con umbral y no en rampa desde cero. Sin cumulonimbo no hay embudo,
    //     por mucho que sople: es la diferencia entre un temporal y una tormenta tornádica.
    const float tower = glm::smoothstep(kVortexMinTowerM, kVortexFullTowerM, w.cloudThicknessM());
    if (tower <= 0.0f) return 0.0f;

    // (2) ENERGÍA disponible: aire cálido y húmedo. Sobre el mar el listón de temperatura es más
    //     bajo — el agua entrega calor y humedad sin límite, y por eso las trombas marinas se forman
    //     en condiciones que en tierra no darían nada.
    const float warm  = glm::smoothstep(overWater ? 8.0f : 16.0f, 30.0f, w.tempC);
    const float humid = glm::smoothstep(0.25f, 0.85f, w.humidity);
    const float energy = warm * humid;

    // (3) La tormenta tiene que estar DESCARGANDO, y el viento ayuda poco a propósito: un vendaval
    //     limpio no hace embudos.
    const float rain = glm::smoothstep(0.25f, 0.80f, w.precip);
    const float gust = 0.85f + 0.15f * glm::smoothstep(5.0f, 30.0f, glm::length(w.wind));

    float p = tower * (0.45f + 0.55f * energy) * (0.50f + 0.50f * rain) * gust;
    if (overWater) p *= 1.20f;      // más frecuentes, y más abajo se verá que también más débiles
    return glm::clamp(p, 0.0f, 1.0f);
}

namespace {

// ── LA RETÍCULA DE EMBUDOS ──────────────────────────────────────────────────────────────────────
// Rejilla del CUBO, como el terreno: cada dirección cae en (cara, i, j) y esa terna es la semilla
// del hueco. Una rejilla lat/lon amontonaría los huecos en los polos, que es donde menos tormentas
// hay. El lado real de la celda varía ~1,4× entre el centro de una cara y su esquina — da igual
// para sembrar, y evita tener que proyectar de verdad.

/// Nº de celdas por lado de cara. La cara abarca 90° de arco en su centro.
inline int cellsPerFace() {
    return (int)std::lround((glm::pi<double>() * 0.5) / WeatherSystem::kVortexCellRad);
}

inline void dirToFaceUV(const glm::dvec3& d, int& face, double& u, double& v) {
    const double ax = std::fabs(d.x), ay = std::fabs(d.y), az = std::fabs(d.z);
    if (ax >= ay && ax >= az)      { face = (d.x > 0) ? 0 : 1; u = d.y / ax; v = d.z / ax; }
    else if (ay >= az)             { face = (d.y > 0) ? 2 : 3; u = d.x / ay; v = d.z / ay; }
    else                           { face = (d.z > 0) ? 4 : 5; u = d.x / az; v = d.y / az; }
}

inline glm::dvec3 faceUVToDir(int face, double u, double v) {
    switch (face) {
        case 0:  return glm::normalize(glm::dvec3( 1.0, u,   v));
        case 1:  return glm::normalize(glm::dvec3(-1.0, u,   v));
        case 2:  return glm::normalize(glm::dvec3( u,   1.0, v));
        case 3:  return glm::normalize(glm::dvec3( u,  -1.0, v));
        case 4:  return glm::normalize(glm::dvec3( u,   v,   1.0));
        default: return glm::normalize(glm::dvec3( u,   v,  -1.0));
    }
}

/// Clave entera de la celda. Estable: es lo que hace que dos observadores distintos que miren la
/// misma celda vean EL MISMO tornado, sin hablar entre ellos.
inline uint32_t cellKey(int face, int i, int j, int n) {
    return (uint32_t)face * (uint32_t)(n * n) + (uint32_t)j * (uint32_t)n + (uint32_t)i;
}

} // namespace

int WeatherSystem::activeVortices(const glm::dvec3& nearDir, double searchRadiusM,
                                  double planetRadiusM, Vortex* out, int maxOut,
                                  float tempC, float humidity, bool overWater) const {
    struct Fixed { float t, h; bool w; } fx{ tempC, humidity, overWater };
    return activeVortices(nearDir, searchRadiusM, planetRadiusM, out, maxOut,
        [](const glm::dvec3&, void* u, float& t, float& h, bool& w) {
            const Fixed* f = (const Fixed*)u; t = f->t; h = f->h; w = f->w;
        }, &fx);
}

int WeatherSystem::activeVortices(const glm::dvec3& nearDir, double searchRadiusM,
                                  double planetRadiusM, Vortex* out, int maxOut,
                                  FieldProbe probe, void* user) const {
    if (!m_configured || !out || maxOut <= 0 || planetRadiusM <= 0.0) return 0;

    const glm::dvec3 obs = glm::normalize(nearDir);
    const double tS       = m_time * m_timeScale;
    const double lifeFrac = kVortexLifeS / kVortexCycleS;   // techo de cuánto PUEDE haber embudo
    const int    N        = cellsPerFace();
    const double searchRad = searchRadiusM / planetRadiusM;  // el arco, en radianes

    // Celdas a mirar: se barre una rejilla TANGENTE alrededor del observador y cada punto se mapea
    // a su celda. Es aproximado para radios grandes, pero no hace falta que sea exacto —sólo que
    // cubra— porque luego cada candidato se descarta por distancia de verdad. La alternativa
    // (recorrer la rejilla del cubo cruzando caras) es diez veces más código para el mismo conjunto.
    glm::dvec3 e1 = glm::cross(obs, kNorth);
    if (glm::length(e1) < 1e-6) e1 = glm::cross(obs, glm::dvec3(1, 0, 0));
    e1 = glm::normalize(e1);
    const glm::dvec3 e2 = glm::cross(obs, e1);

    const int k = glm::clamp((int)std::ceil(searchRad / kVortexCellRad) + 1, 1, 14);
    uint32_t seen[(2 * 14 + 1) * (2 * 14 + 1)];
    int nSeen = 0;
    int n = 0;

    for (int dj = -k; dj <= k && n < maxOut; ++dj) {
        for (int di = -k; di <= k && n < maxOut; ++di) {
            const glm::dvec3 probeDir = glm::normalize(
                obs + e1 * ((double)di * kVortexCellRad) + e2 * ((double)dj * kVortexCellRad));
            int face; double u, v;
            dirToFaceUV(probeDir, face, u, v);
            const int ci = glm::clamp((int)std::floor((u + 1.0) * 0.5 * N), 0, N - 1);
            const int cj = glm::clamp((int)std::floor((v + 1.0) * 0.5 * N), 0, N - 1);
            const uint32_t key = cellKey(face, ci, cj, N);

            bool dup = false;                                   // la rejilla tangente repite celdas
            for (int s = 0; s < nSeen; ++s) if (seen[s] == key) { dup = true; break; }
            if (dup) continue;
            if (nSeen < (int)(sizeof(seen) / sizeof(seen[0]))) seen[nSeen++] = key;

            // VENTANA DE VIDA del hueco de esta celda. Casi siempre se sale por aquí, y por eso
            // mirar 100 celdas no cuesta 100 muestreos de terreno.
            const double u0    = (double)h01(key * 2654435761u + m_seed * 747796405u);
            const double cyc   = tS / kVortexCycleS + u0;
            const double phase = cyc - std::floor(cyc);
            if (phase >= lifeFrac) continue;
            const float age = (float)(phase / lifeFrac);

            // Punto de nacimiento: centro de la celda con una sacudida dentro de ella, para que los
            // embudos no salgan alineados en una cuadrícula visible desde el aire.
            const double cu = ((ci + 0.5) / (double)N) * 2.0 - 1.0
                            + (h01(key * 374761393u + m_seed) - 0.5) * (2.0 / N);
            const double cv = ((cj + 0.5) / (double)N) * 2.0 - 1.0
                            + (h01(key * 668265263u + m_seed) - 0.5) * (2.0 / N);
            glm::dvec3 dir = faceUVToDir(face, cu, cv);

            // LA CONDICIÓN. Aquí es donde el embudo puede no existir, y es lo que hace que el
            // sistema sea «clima adverso generado por las condiciones» y no un temporizador.
            float tC = 15.0f, hu = 0.5f; bool water = false;
            probe(dir, user, tC, hu, water);
            const WeatherSample w = sampleAt(dir, tC, hu, 0.0f, water ? 1.0f : 0.0f);
            const float pot = vortexPotential(w, water);
            if (pot <= kVortexTrigger) continue;

            // SE DESPLAZA CON SU TORMENTA: la dirección la da el viento en ese punto, que ya lleva
            // dentro el arrastre del frente. Un embudo quieto se lee como un decorado.
            glm::dvec3 tr = glm::dvec3(w.wind);
            tr -= dir * glm::dot(tr, dir);                       // sólo la parte tangente
            const double trl = glm::length(tr);
            const float travelMS = 8.0f + 12.0f * hashf(m_seed, (int)(key & 0xFFFF), 7);
            if (trl > 1e-6) {
                tr /= trl;
                // Recorre su surco durante la vida: nace en la celda y muere corriente abajo.
                const double travelled = (double)travelMS * (double)age * kVortexLifeS;
                const glm::dvec3 axis = glm::normalize(glm::cross(dir, tr));
                dir = rotateAround(dir, axis, travelled / planetRadiusM);
            }

            // ¿Ha caído dentro de lo que se preguntaba? El corte va DESPUÉS de moverlo: si no, un
            // embudo que entra en tu radio a mitad de vida aparecería de la nada.
            const double ang = std::acos(glm::clamp(glm::dot(obs, dir), -1.0, 1.0));
            if (ang > searchRad) continue;

            // Envolvente de vida: nace de nada y se muere a nada. El exponente < 1 ensancha la
            // meseta — un tornado pasa la mayor parte de su vida a plena fuerza, no en un pico.
            const float env   = std::pow(std::sin(glm::pi<float>() * age), 0.45f);
            const float drive = glm::smoothstep(kVortexTrigger, 1.0f, pot);

            Vortex& vx = out[n++];
            vx.dir       = dir;
            vx.overWater = water;
            vx.cell      = key;
            vx.age01     = age;
            vx.topM      = w.cloudBaseM;     // la columna llega hasta su nube madre, ni más ni menos
            vx.travel    = (trl > 1e-6) ? tr : glm::dvec3(0);
            vx.travelMS  = travelMS;
            // La tromba marina es MÁS PEQUEÑA y MÁS DÉBIL que el tornado: se forma con menos
            // energía (arriba) y por eso mismo no llega tan lejos. Si tuvieran la misma fuerza, el
            // mar —que es donde más fácil salen— sería el sitio más peligroso del planeta.
            vx.windMS      = (water ? 26.0f + 42.0f * drive : 34.0f + 76.0f * drive) * env;
            vx.coreRadiusM = (water ? 12.0 + 38.0 * (double)drive
                                    : 25.0 + 175.0 * (double)drive) * (0.55 + 0.45 * (double)env);
            // Giro: ciclónico según el hemisferio (Coriolis), con una minoría anticiclónica — que
            // también existe, y así no todos los embudos del hemisferio giran igual.
            const float flip = h01(key * 2246822519u + m_seed);
            vx.spin = ((glm::dot(dir, kNorth) >= 0.0) ? 1.0f : -1.0f) * ((flip < 0.12f) ? -1.0f : 1.0f);
            // `id` cambia en cada aparición del hueco, no sólo por celda: dos tornados distintos de
            // la misma celda no deben compartir efectos.
            vx.id = key * 2654435761u + (uint32_t)((int64_t)std::floor(cyc)) * 2891336453u + m_seed;
        }
    }
    return n;
}

float WeatherSystem::strikePotential(const WeatherSample& w) {
    const float tower = glm::smoothstep(kStrikeMinTowerM, kStrikeFullTowerM, w.cloudThicknessM());
    if (tower <= 0.0f) return 0.0f;
    const float rain = glm::smoothstep(0.20f, 0.70f, w.precip);              // la precipitación separa la carga
    const float notFrozen = glm::smoothstep(-25.0f, -5.0f, w.tempC);         // sin agua líquida en la nube, no hay graupel que cargue
    return glm::clamp(tower * rain * notFrozen, 0.0f, 1.0f);
}

int WeatherSystem::lightningStrikes(const glm::dvec3& nearDir, double searchRadiusM, double planetRadiusM, double t0, double t1,
                                    Strike* out, int maxOut, FieldProbe probe, void* user) const {
    if (!m_configured || !out || maxOut <= 0 || planetRadiusM <= 0.0 || !(t1 > t0)) return 0;
    t0 = std::max(t0, t1 - 32.0);
    const glm::dvec3 obs = glm::normalize(nearDir);
    const int N = cellsPerFace();
    const double searchRad = searchRadiusM / planetRadiusM;
    const double cellKm = kVortexCellRad * planetRadiusM * 1e-3;
    const double pMax = kStrikeRatePerKm2S * cellKm * cellKm * kStrikeSlotS;   // con potencial 1
    glm::dvec3 e1 = glm::cross(obs, kNorth);
    if (glm::length(e1) < 1e-6) e1 = glm::cross(obs, glm::dvec3(1, 0, 0));
    e1 = glm::normalize(e1);
    const glm::dvec3 e2 = glm::cross(obs, e1);
    const int k = glm::clamp((int)std::ceil(searchRad / kVortexCellRad) + 1, 1, 14);
    uint32_t seen[(2 * 14 + 1) * (2 * 14 + 1)];
    int nSeen = 0, n = 0;
    const int64_t s0 = (int64_t)std::floor(t0 / kStrikeSlotS), s1 = (int64_t)std::floor(t1 / kStrikeSlotS);
    for (int dj = -k; dj <= k && n < maxOut; ++dj)
        for (int di = -k; di <= k && n < maxOut; ++di) {
            const glm::dvec3 probeDir = glm::normalize(obs + e1 * ((double)di * kVortexCellRad) + e2 * ((double)dj * kVortexCellRad));
            int face; double u, v;
            dirToFaceUV(probeDir, face, u, v);
            const int ci = glm::clamp((int)std::floor((u + 1.0) * 0.5 * N), 0, N - 1);
            const int cj = glm::clamp((int)std::floor((v + 1.0) * 0.5 * N), 0, N - 1);
            const uint32_t key = cellKey(face, ci, cj, N);
            bool dup = false;
            for (int s = 0; s < nSeen; ++s) if (seen[s] == key) { dup = true; break; }
            if (dup) continue;
            if (nSeen < (int)(sizeof(seen) / sizeof(seen[0]))) seen[nSeen++] = key;
            for (int64_t sl = s0; sl <= s1 && n < maxOut; ++sl) {
                const uint32_t h = key * 2246822519u + (uint32_t)sl * 3266489917u + m_seed * 668265263u;
                const float roll = h01(h);
                if (roll >= pMax) continue;                               // casi siempre: sin mirar el clima
                const double ts = ((double)sl + (double)h01(h ^ 0x9e3779b9u)) * kStrikeSlotS;
                if (ts < t0 || ts >= t1) continue;
                const double cu = ((ci + h01(h * 374761393u + 1u)) / (double)N) * 2.0 - 1.0;
                const double cv = ((cj + h01(h * 668265263u + 2u)) / (double)N) * 2.0 - 1.0;
                const glm::dvec3 dir = faceUVToDir(face, cu, cv);
                if (std::acos(glm::clamp(glm::dot(obs, dir), -1.0, 1.0)) > searchRad) continue;
                float tC = 15.0f, hu = 0.5f; bool water = false;
                if (probe) probe(dir, user, tC, hu, water);
                const float pot = strikePotential(sampleAt(dir, tC, hu, 0.0f, water ? 1.0f : 0.0f));
                if (roll >= pMax * pot) continue;                         // LA CONDICIÓN: la tormenta de este punto
                Strike& s = out[n++];
                s.dir = dir; s.timeS = ts; s.id = h;
                // Corriente: log-normal (mediana 30 kA, σ_ln 0,7) por Box-Muller del mismo hash.
                const double a = std::max((double)h01(h * 2654435761u + 3u), 1e-6), b = (double)h01(h * 2891336453u + 4u);
                s.peakKA = (float)std::exp(std::log(30.0) + 0.7 * std::sqrt(-2.0 * std::log(a)) * std::cos(6.283185307179586 * b));
                s.ground = h01(h * 747796405u + 5u) < 0.25f;
            }
        }
    return n;
}

glm::dvec3 WeatherSystem::vortexWindAt(const Vortex& v, const glm::dvec3& dir,
                                       double planetRadiusM, float altM) {
    if (v.windMS <= 0.0f || v.coreRadiusM <= 0.0) return glm::dvec3(0.0);

    const glm::dvec3 d = glm::normalize(dir);
    const double cosang = glm::clamp(glm::dot(d, v.dir), -1.0, 1.0);
    const double r = std::acos(cosang) * planetRadiusM;      // distancia al EJE, en metros

    const double reach = v.coreRadiusM * kVortexReachCores;
    if (r > reach) return glm::dvec3(0.0);                   // corte duro: ver `kVortexReachCores`

    // Altura: la columna muere en su nube madre. Por encima del techo no hay vórtice — y eso es lo
    // que permite volar por encima de un tornado, igual que `cloudDensityAt` permite dejar la capa.
    if (altM >= v.topM) return glm::dvec3(0.0);
    const float hf = 1.0f - glm::smoothstep(v.topM * 0.75f, v.topM, altM);

    // (1) TANGENCIAL — perfil de Rankine: sólido rígido dentro del núcleo, 1/r fuera. El máximo está
    //     EN el núcleo, no en el centro: en el eje el viento horizontal es cero. Por eso el daño de
    //     un tornado tiene forma de anillo y no de disco.
    double vt = (r <= v.coreRadiusM) ? (double)v.windMS * (r / v.coreRadiusM)
                                     : (double)v.windMS * (v.coreRadiusM / std::max(r, 1e-6));
    // El 1/r no llega a cero nunca; se apaga suave antes del corte para no dejar un escalón de
    // viento en el borde (un salto ahí se siente como una pared y delata el radio de corte).
    vt *= (1.0 - (double)glm::smoothstep(0.6 * reach, reach, r));
    vt *= (double)hf;

    // (2) ENTRADA RADIAL cerca del suelo. Es la que ARRASTRA hacia dentro; sin ella todo orbitaría
    //     eternamente a distancia fija y nada sería succionado. Se concentra en la capa de fricción.
    // Los del JUEGO (tornados conjurados, columna de decenas de metros) escalan estas alturas con su
    // propia columna: con los 60 m y 30 m de uno del clima, uno de 31 m no levantaría nada.
    const float inflowH = v.game ? v.topM * 0.35f : std::max(60.0f, v.topM * 0.12f);
    const float nearGnd = 1.0f - glm::smoothstep(0.0f, inflowH, altM);
    const double vr = 0.50 * vt * (0.30 + 0.70 * (double)nearGnd);

    // (3) ASCENDENTE en el núcleo: la que LEVANTA. En una tromba marina es literalmente lo que se
    //     ve — la columna de agua. Arranca justo sobre el suelo para que sí levante lo que hay ahí.
    const double rn = r / v.coreRadiusM;
    const double vz = 0.85 * (double)v.windMS * std::exp(-rn * rn)
                    // (del juego: ya a ras de suelo vale la mitad — en una columna de 30 m, lo que
                    //  levanta está en los primeros metros, no a partir de ellos)
                    * (double)(v.game ? glm::smoothstep(-1.5f, 1.5f, altM) : glm::smoothstep(0.0f, 30.0f, altM)) * (double)hf;

    // Marco local en el punto consultado. En el eje el radial degenera: sólo queda el ascendente.
    glm::dvec3 toAxis = v.dir - d * cosang;
    const double tl = glm::length(toAxis);
    if (tl < 1e-9) return d * vz;
    toAxis /= tl;                                            // tangente, apunta HACIA el eje
    const glm::dvec3 tang = glm::cross(d, -toAxis) * (double)v.spin;

    return tang * vt + toAxis * vr + d * vz;
}



// ── El ciclo del agua: la humedad dinámica ──────────────────────────────────────────────────────

void WeatherSystem::setMoistureFields(const float* tempC, const float* water, int W, int H) {
    if (W <= 0 || H <= 0 || !tempC || !water) return;
    const size_t n = (size_t)W * H;
    m_mW = W; m_mH = H;
    m_mTemp.assign(tempC, tempC + n);
    m_mWater.assign(water, water + n);
    if (m_moist.size() != n) { m_moist.assign(n, 0.0f); m_wet.assign(n, 0.0f); }
    m_moistTmp.assign(n, 0.0f);
}

namespace {
inline void dirToEquirect(const glm::dvec3& d, int W, int H, float& fx, float& fy) {
    const double lat = std::asin(glm::clamp(d.y, -1.0, 1.0));
    const double lon = std::atan2(d.z, d.x);
    fx = (float)((lon / 6.283185307179586 + 0.5) * W);          // columna 0 = lon −180°
    fy = (float)((0.5 - lat / 3.14159265358979) * H);           // fila 0 = polo norte
}
} // namespace

float WeatherSystem::moistureAt(const glm::dvec3& dir) const {
    if (m_moist.empty()) return 0.0f;
    float fx, fy;
    dirToEquirect(glm::normalize(dir), m_mW, m_mH, fx, fy);
    fx -= 0.5f; fy -= 0.5f;
    const int x0 = (int)std::floor(fx), y0 = glm::clamp((int)std::floor(fy), 0, m_mH - 1);
    const int y1 = glm::clamp(y0 + 1, 0, m_mH - 1);
    const float ax = fx - (float)x0, ay = glm::clamp(fy - (float)y0, 0.0f, 1.0f);
    auto at = [&](int x, int y) { x = ((x % m_mW) + m_mW) % m_mW; return m_moist[(size_t)y * m_mW + x]; };   // la longitud envuelve
    const float a = at(x0, y0) + (at(x0 + 1, y0) - at(x0, y0)) * ax;
    const float b = at(x0, y1) + (at(x0 + 1, y1) - at(x0, y1)) * ax;
    return a + (b - a) * ay;
}

void WeatherSystem::effectiveHumidityField(const float* staticHum, float* out, int W, int H) const {
    const size_t n = (size_t)W * H;
    if (m_moist.size() != n) { for (size_t i = 0; i < n; ++i) out[i] = staticHum[i]; return; }
    for (size_t i = 0; i < n; ++i) out[i] = glm::clamp(staticHum[i] + kMoistureGain * m_moist[i], 0.0f, 1.0f);
}

void WeatherSystem::addMoisture(const glm::dvec3& dir, double m3) {
    if (m_moist.empty() || m3 <= 0.0 || !(m_radiusM > 0.0)) return;   // sin radio no hay área de celda
    float fx, fy;
    dirToEquirect(glm::normalize(dir), m_mW, m_mH, fx, fy);
    const int x = ((int)std::floor(fx) % m_mW + m_mW) % m_mW, y = glm::clamp((int)std::floor(fy), 0, m_mH - 1);
    // Una celda equirect de 256x128 en la Tierra son ~150x150 km; el parche del jugador son
    // 420x420 m. Su evaporación es un grano de arena en la celda, y ASÍ TIENE QUE SER: la
    // conversión es honesta (m³ / área de la celda → metros de lámina → vapor con la misma
    // constante que la evaporación global). Lo que cierra el ciclo a lo grande es la evaporación
    // global del agua del mundo; esto es lo que hace que un charco que se seca cuente.
    const double cellAreaM2 = (4.0 * 3.14159265358979 * m_radiusM * m_radiusM) / ((double)m_mW * m_mH);
    m_moist[(size_t)y * m_mW + x] = glm::clamp(m_moist[(size_t)y * m_mW + x] + (float)(m3 / cellAreaM2 * kLaminaToVapor), 0.0f, 1.0f);
}

double WeatherSystem::cycleSpeed() {
    static const double s = [] { const char* e = std::getenv("HARUKA_WATER_CYCLE_SPEED"); const double v = e ? std::atof(e) : 1.0; return v > 0.0 ? v : 1.0; }();
    return s;
}

void WeatherSystem::stepMoisture(double dt, const float* precipRGBA) {
    if (m_moist.empty() || dt <= 0.0) return;
    dt *= cycleSpeed();
    const int W = m_mW, H = m_mH;
    const size_t n = (size_t)W * H;
    // ── Constantes de JUEGO (segundos de clima) ──
    // Evaporación sobre agua a 25 °C y pleno sol: 1 mm/h de lámina = 2,8e-7 m/s; a escala de juego
    // (la lluvia plena vierte 1e-3 m/s = 3,6 m/h) se multiplica por el mismo 36x de la lluvia:
    // 1e-5 m/s. `kLaminaToVapor` convierte metros de lámina evaporada en vapor [0,1]: 20 mm de
    // lámina → m = 1 (una celda no puede "sobrecargarse": el clamp es la saturación).
    constexpr float kEvapWaterMPerS = 1.0e-5f;
    constexpr float kEvapWetMPerS   = 0.5e-5f;     // suelo mojado: la mitad (menos superficie libre)
    constexpr float kRainSinkPerS   = 1.0f / 1800.0f;   // lloviendo a tope, el vapor se agota en 30 min
    constexpr float kWetRisePerS    = 1.0f / 600.0f;    // 10 min de lluvia plena mojan el suelo del todo
    constexpr float kWetDryPerS     = 1.0f / 5400.0f;   // 1,5 h de sol lo secan
    constexpr float kDiffusion      = 0.01f;            // fracción que se reparte a los 4 vecinos por paso de 60 s (0,05 disolvia una celda sola en una hora)
    constexpr float kLeakPerS       = 1.0f / 21600.0f;  // fuga lenta (6 h): el vapor no se queda para siempre
    const float dtf = (float)std::min(dt, 120.0);        // un paso grande no puede saltar el clamp
    double evap = 0.0, rain = 0.0, sum = 0.0, mx = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const float T = m_mTemp[i];
        const float fT = glm::clamp((T + 5.0f) / 35.0f, 0.0f, 1.5f);   // −5 °C: nada · 25 °C: 0,86 · 47 °C: 1,5
        const float precip = precipRGBA ? glm::clamp(precipRGBA[i * 4 + 3], 0.0f, 1.0f) : 0.0f;
        const float cover  = precipRGBA ? glm::clamp(precipRGBA[i * 4 + 0], 0.0f, 1.0f) : 0.3f;
        const float sun = 1.0f - 0.8f * cover;
        float& m = m_moist[i];
        float& wet = m_wet[i];
        // Suelo mojado: sube con la lluvia, baja con el sol (y al bajar, evapora).
        wet = glm::clamp(wet + precip * kWetRisePerS * dtf - sun * fT * kWetDryPerS * dtf, 0.0f, 1.0f);
        const float lamina = (kEvapWaterMPerS * m_mWater[i] + kEvapWetMPerS * wet * (1.0f - m_mWater[i])) * fT * sun * dtf;
        const float dm = lamina * kLaminaToVapor - precip * kRainSinkPerS * dtf - m * kLeakPerS * dtf;
        evap += lamina; rain += precip * kRainSinkPerS * dtf;
        m = glm::clamp(m + dm, 0.0f, 1.0f);
    }
    // Difusión a 4 vecinos (la longitud envuelve; los polos se sujetan).
    const float k = kDiffusion * dtf / 60.0f;
    if (k > 0.0f) {
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const size_t i = (size_t)y * W + x;
                const float l = m_moist[(size_t)y * W + (x + W - 1) % W], r = m_moist[(size_t)y * W + (x + 1) % W];
                const float u = m_moist[(size_t)std::max(y - 1, 0) * W + x], d = m_moist[(size_t)std::min(y + 1, H - 1) * W + x];
                m_moistTmp[i] = m_moist[i] + std::min(k, 0.25f) * (l + r + u + d - 4.0f * m_moist[i]);
            }
        m_moist.swap(m_moistTmp);
    }
    for (size_t i = 0; i < n; ++i) { sum += m_moist[i]; mx = std::max(mx, (double)m_moist[i]); }
    m_moistStats.meanM = sum / (double)n; m_moistStats.maxM = mx;
    m_moistStats.evapTotal += evap; m_moistStats.rainTotal += rain;
}

} // namespace Haruka::World
