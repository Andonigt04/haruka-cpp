#pragma once
#include <glm/glm.hpp>
#include <cmath>
#include <algorithm>

namespace Haruka::World {

// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  LA COLUMNA DE AIRE: de dónde sale una nube
//
//  ⚠️ ANTES HABÍA TRES CAPAS FIJAS (cúmulo en su losa, altocúmulo en 3,4–5,8 km, cirro en 6,8–10 km),
//  cada una con su función de densidad, su marcha y sus constantes. Se veían como lo que eran: tres
//  sábanas a tres cotas. Andoni: "no deberían de mostrarse nubes por capas".
//
//  Aquí una nube no es una capa: es donde el aire está SATURADO. Se describe la columna con cinco
//  números que el clima ya tiene o casi (suelo, temperatura y humedad en superficie, hasta dónde
//  llega la convección, y cuánto vapor hay en altura), y de ahí sale, para cualquier altura z:
//    · la humedad relativa RH(z) — subiendo, el aire se enfría y su RH sube hasta saturar (ahí está
//      la BASE: el nivel de condensación, que por eso es una cota plana), y por encima de la capa
//      convectiva el vapor se acaba (ahí está el TECHO);
//    · la FRACCIÓN de nube en esa altura, que es lo que el campo 3D reparte en nubes concretas.
//  El vapor en altura (frentes que adelantan, restos de convección) condensa donde el aire está
//  frío: alrededor de −10 °C sale un altocúmulo, alrededor de −40 °C (hielo) un cirro. La cota de
//  esas nubes NO es fija: es la de esas temperaturas, que en el trópico están a 11 km y en el polo
//  a 6. Y el aspecto (agua o hielo, denso o velo) sale de la temperatura del punto, no de "qué capa es".
//
//  Es la MISMA función en CPU (jugador dentro de nube, techo de la lluvia, horneado) y en GLSL
//  (`lib/cloud_column.glsl`); `test_cloud_formation` mide una contra la otra.
// ═══════════════════════════════════════════════════════════════════════════════════════════════

struct AirColumn {
    float groundM   = 0.0f;    ///< cota del suelo sobre el nivel del mar (m, ≥ 0)
    float tSurfC    = 15.0f;   ///< temperatura del aire en el suelo (°C)
    float rhSurf    = 0.5f;    ///< humedad relativa en el suelo [0,1]
    float cover     = 0.0f;    ///< fracción de cielo que los FRENTES cierran a nivel de la base [0,1]
    float blDepthM  = 1500.0f; ///< hasta dónde llega el aire de superficie (m sobre el suelo): 500 buen tiempo · 8000 tormenta
    float vaporMid  = 0.0f;    ///< vapor en altura media (condensa a ~−10 °C): fracción de nube [0,1]
    float vaporHigh = 0.0f;    ///< vapor en altura alta (condensa a ~−40 °C, hielo): fracción [0,1]
};

/// Gradiente térmico del aire (°C/m). El estándar de la troposfera.
constexpr float kLapseEnvC = 0.0065f;
/// Gradiente de una PARCELA que sube sin condensar (°C/m): adiabático seco. Es el que fija el LCL.
constexpr float kLapseDryC = 0.0098f;
/// Escala en que se acaba el vapor por encima de la capa convectiva (m): el techo se desfleca ahí.
constexpr float kBlTopFadeM = 400.0f;
/// Temperaturas de condensación del vapor en altura y anchura (en °C) de la banda que ocupan.
constexpr float kMidCloudC   = -10.0f, kMidCloudWidthC  = 9.0f;
constexpr float kHighCloudC  = -40.0f, kHighCloudWidthC = 10.0f;

/// Temperatura del aire a la cota z (m sobre el nivel del mar).
inline float airTempC(const AirColumn& c, float zM) {
    return c.tSurfC - kLapseEnvC * std::max(zM - c.groundM, 0.0f);
}

/// Presión de vapor de saturación (hPa) — Magnus. Vale ±0,1 % entre −40 y 50 °C.
inline float satVaporHPa(float tC) {
    return 6.112f * std::exp(17.67f * tC / (tC + 243.5f));
}

/// Nivel de condensación (m sobre el nivel del mar): la cota a la que una parcela de superficie,
/// subiendo a q constante y enfriándose 9,8 °C/km, satura. Es la BASE de la nube convectiva.
/// Cerrado: no hay que iterar. Con rh = 1 la base está en el suelo (niebla).
inline float condensationLevelM(const AirColumn& c) {
    const float rh = std::clamp(c.rhSurf, 0.02f, 1.0f);
    // Punto de rocío por Magnus invertido: T_d = b·γ/(a−γ), γ = ln(rh) + a·T/(b+T).
    const float a = 17.67f, b = 243.5f;
    const float g = std::log(rh) + a * c.tSurfC / (b + c.tSurfC);
    const float tDew = b * g / (a - g);
    // Espenshade: la parcela alcanza T_d subiendo (T − T_d)/(9,8 − 1,8) km ≈ 125 m/°C.
    return c.groundM + std::max(c.tSurfC - tDew, 0.0f) / (kLapseDryC - 0.0018f);
}

/// Base MÍNIMA sobre el suelo (m). Lo que se aprendió con la fórmula vieja: una base a 200-400 m se
/// lee como un techo encima de la cabeza ("la gris está muy cercana"). La niebla es otra cosa.
constexpr float kMinBaseAglM = 600.0f;

/**
 * @brief La nube de BUEN TIEMPO (sin frente) por unidad de humedad: `kFairWeatherCover · H`. Es
 * cúmulo entero; el vapor de nivel medio y el alto salen SOLO de los frentes.
 *
 * Fair-weather cumulus covers 0.1-0.3 of the sky (Earth's 0.67 is ALL cloud types): this gives 0.10
 * at the world's mean humidity (0.286) and 0.32 in jungle; fronts add the rest. For more or less
 * cloud, change it here (the climate), not in the render. See docs/history/2026-10-19-physical-sky-and-light.md
 */
constexpr float kFairWeatherCover = 0.365f;

/**
 * @brief Qué parte de la cobertura de un frente queda como vapor de NIVEL MEDIO detrás de él.
 * ⚠️ Era la cobertura entera: un frente que pasaba dejaba 0,6 de altocúmulo y, dibujado como nube
 * (no como velo), el cielo salía cerrado (Andoni, 18-10: "hay muchas nubes"). El frente sigue
 * trayendo nube media; menos.
 */
constexpr float kFrontMidVaporShare = 0.4f;

/// La BASE de la nube convectiva (m sobre el nivel del mar): el nivel de condensación, nunca más
/// bajo que `kMinBaseAglM` sobre el suelo. Es la que usan la fracción, la lluvia y el horneado.
inline float cloudBaseM(const AirColumn& c) {
    return std::max(condensationLevelM(c), c.groundM + kMinBaseAglM);
}

/// Fracción de nube CONVECTIVA a la cota z: 0 bajo la base, `cover` dentro de la capa convectiva,
/// y se desfleca en `kBlTopFadeM` por encima de ella. La base entra en 60 m (es un plano).
inline float convectiveFractionAt(const AirColumn& c, float zM) {
    if (c.cover <= 0.0f) return 0.0f;
    const float base = cloudBaseM(c);
    const float top  = c.groundM + c.blDepthM;
    if (top <= base + 1.0f) return 0.0f;
    const float in   = glm::smoothstep(base, base + 60.0f, zM);
    const float out  = 1.0f - glm::smoothstep(top, top + kBlTopFadeM, zM);
    return c.cover * in * out;
}

/// Fracción de nube del vapor en ALTURA a la cota z: una campana en temperatura alrededor de la
/// de condensación (−10 °C el nivel medio, −40 °C el hielo). La cota sale de la temperatura.
inline float aloftFractionAt(const AirColumn& c, float zM) {
    const float t = airTempC(c, zM);
    const float dm = (t - kMidCloudC)  / kMidCloudWidthC;
    const float dh = (t - kHighCloudC) / kHighCloudWidthC;
    // Campanas CORTADAS a 2,5 anchuras: fuera de su banda el vapor da exactamente 0 (y no 1e-8),
    // que es lo que deja al jugador volar por aire limpio de verdad.
    const float gm = (std::fabs(dm) < 2.5f) ? std::exp(-dm * dm) : 0.0f;
    const float gh = (std::fabs(dh) < 2.5f) ? std::exp(-dh * dh) : 0.0f;
    return std::max(c.vaporMid * gm, c.vaporHigh * gh);
}

/// LA función: fracción de nube a la cota z (m sobre el nivel del mar) en esta columna.
inline float cloudFractionAt(const AirColumn& c, float zM) {
    return std::clamp(std::max(convectiveFractionAt(c, zM), aloftFractionAt(c, zM)), 0.0f, 1.0f);
}

/// Cota (m) donde condensa el vapor en altura de una banda: la de su temperatura.
inline float altitudeOfTempM(const AirColumn& c, float tC) {
    return c.groundM + std::max(c.tSurfC - tC, 0.0f) / kLapseEnvC;
}

/// Fase del agua a esa cota: 0 = agua líquida (cúmulo denso, coliflor) · 1 = hielo (velo, fibras).
/// Entre −15 y −38 °C está mezclada. Es lo que decide el ASPECTO, en vez de "qué capa es".
inline float iceFractionAt(const AirColumn& c, float zM) {
    return glm::smoothstep(-15.0f, -38.0f, airTempC(c, zM));
}

/// Techo (m) de lo convectivo: donde su fracción cae por debajo de la mitad. Para la lluvia y el
/// "estoy dentro de la nube" del jugador, que no marchan la columna entera.
inline float convectiveTopM(const AirColumn& c) { return c.groundM + c.blDepthM + kBlTopFadeM * 0.5f; }

// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  LA CONVECCIÓN QUE ENCIENDE EL SOL — de dónde sale la ALTURA de una nube
//
//  ⚠️ El techo era una fórmula a ojo (`500 + 1400·cobertura + 5200·lluvia²` m) y la lluvia salía de la
//  cobertura (Andoni, 12-12: "nubes por altura pero sin hardcodear"). Aquí la cadena va en el sentido de
//  la física, y sin estado (todo cerrado en la posición del Sol: determinista en el servidor y en red):
//
//    1. SUPERFICIE. El Sol a esta hora y latitud (`insolationFactor`), menos lo que refleja (tierra/mar) y
//       lo que tapan las nubes, menos el enfriamiento de onda larga: radiación neta. Se reparte entre
//       evaporar (calor latente) y calentar el aire (sensible) por Priestley-Taylor: el MAR y la selva
//       evaporan casi todo; el DESIERTO calienta el aire. El mar además se traga el ciclo diario (su
//       capacidad calorífica es ~1000× la del suelo): solo cuenta la media del día.
//    2. CAPA LÍMITE. En tierra crece de día con el calor sensible ACUMULADO desde que empezó (Tennekes 1973,
//       "encroachment" contra la estabilidad de la troposfera libre) y de noche se queda en la capa que
//       mezcla el viento. En el mar es el EQUILIBRIO con la subsidencia: ~1 km de día y de noche.
//    3. CÚMULOS donde la capa límite llega al nivel de condensación (la fracción de térmicas que lo alcanzan).
//    4. TECHO: la parcela sube desde la base por la adiabática HÚMEDA, mezclándose con el aire de alrededor
//       (más seco = más se diluye), hasta donde deja de flotar. Trópico húmedo: torres de 10+ km. Aire frío
//       o seco: cúmulos bajos o ninguno.
//
//  Los parámetros son de la física (constantes, albedos, la de Priestley-Taylor, la tasa de mezcla de una
//  pluma), no alturas: ninguna cota de nube está escrita aquí.
// ═══════════════════════════════════════════════════════════════════════════════════════════════

constexpr float kSolarConstW     = 1361.0f;   ///< W/m² en lo alto de la atmósfera
constexpr float kClearSkyTrans   = 0.75f;     ///< fracción del Sol que llega al suelo con cielo despejado (Sol alto)
constexpr float kCloudSunCut     = 0.70f;     ///< lo que tapa un cielo cerrado (el resto llega difuso)
constexpr float kAlbedoLand      = 0.20f;     ///< hierba/bosque/suelo (media)
constexpr float kAlbedoSea       = 0.06f;
constexpr float kAlbedoSnow      = 0.75f;     ///< nieve asentada (la fresca 0,85, la vieja 0,5-0,6)
constexpr float kAlbedoSeaIce    = 0.50f;     ///< banquisa desnuda (con nieve encima pasa a la de la nieve)
constexpr float kSeaFreezeC      = -1.8f;     ///< el agua de mar (35 g/kg de sal) se congela aquí
constexpr float kLwNetClearW     = 70.0f;     ///< pérdida neta de onda larga con cielo despejado (W/m²)
constexpr float kCloudLwCut      = 0.60f;     ///< lo que la devuelven las nubes con el cielo cerrado
constexpr float kGroundFluxFrac  = 0.10f;     ///< parte de la radiación neta que entra en el suelo (tierra)
constexpr float kPriestleyTaylor = 1.26f;     ///< α de Priestley-Taylor (evaporación de superficie mojada)
constexpr float kRhoCp           = 1.2f * 1005.0f;   ///< ρ·cp del aire de superficie (J/m³K)
constexpr float kEntrainRatio    = 0.2f;      ///< A de Tennekes: flujo de la inversión / flujo de superficie
constexpr float kFreeTropStab    = kLapseDryC - kLapseEnvC;   ///< γ: estabilidad de la troposfera libre (K/m)
constexpr float kSubsidenceDiv   = 4.0e-6f;   ///< divergencia de gran escala (1/s): la subsidencia que tapa la capa marina
constexpr float kThermalSpread   = 0.15f;     ///< dispersión de la cima de las térmicas / profundidad de la capa
/// Mezcla lateral de la torre: la fracción de la de una pluma de Morton-Taylor-Turner, ε = 5/(3z) con z desde el
/// suelo (la pluma se ensancha al subir: R = 6/5·α·z → la torre grande mezcla menos, 1,7/km a 1 km y 0,17/km a 10 km).
/// ⚠️ CALIBRADO, no de libro (barrido del 12-12, `cloud_formation` §7, con el espectro, la inversión y la capa de
/// cúmulos): 0,10 / 0,15 / 0,20 / 0,25 dan torre tropical perturbada de 11,3 / 8,3 / 6,8 / 5,2 km, trópico sin
/// perturbación 2,4 / 1,9 / 1,6 / 1,4 km y mar sin perturbación 8,2 / 5,8 / 3,8 / 3,0 km. 0,15 es el único que deja la
/// torre por encima de 8 km; el precio, congestos de 5,8 km en el mar de los alisios (los reales: 2-3 km).
constexpr float kPlumeEntrain    = 0.15f;
constexpr float kTropopauseC     = -56.5f;    ///< la troposfera acaba donde el aire llega aquí (atmósfera estándar)
constexpr float kPlanetOmega     = 7.292e-5f; ///< giro del planeta (rad/s): Coriolis de la capa mezclada por el viento
/// Humedad relativa de la troposfera LIBRE (sobre la capa límite) / la de superficie, fuera de perturbaciones: la
/// subsidencia la seca (trópico: 80 % abajo, ~45 % a 500 hPa). Es lo que deja a los alisios en cúmulos de 2-3 km;
/// la convección profunda necesita la columna húmeda que traen las perturbaciones (Bretherton 2004).
constexpr float kFreeTropRhRatio = 0.55f;

/// La humedad de la troposfera libre: la climatológica, más la que levantan los frentes (`disturbance` [0,1]).
inline float freeTropRH(float rhSurf, float disturbance) {
    const float clim = std::clamp(rhSurf, 0.0f, 1.0f) * kFreeTropRhRatio;
    return clim + (std::clamp(rhSurf, 0.0f, 1.0f) - clim) * std::clamp(disturbance, 0.0f, 1.0f);
}

/// Presión (hPa) a la cota z (m sobre el nivel del mar): atmósfera estándar.
inline float pressureHPa(float zM) { return 1013.25f * std::pow(std::max(1.0f - 2.25577e-5f * zM, 0.05f), 5.25588f); }

/// Razón de mezcla de saturación (kg/kg).
inline float satMixRatio(float tC, float pHPa) {
    const float es = satVaporHPa(tC);
    return 0.622f * es / std::max(pHPa - es, 1.0f);
}

/// Gradiente ADIABÁTICO HÚMEDO (°C/m): lo que se enfría una parcela saturada al subir. ~4 °C/km en el trópico
/// húmedo, ~9 en el aire helado (allí casi no condensa nada y es el seco).
inline float moistLapseC(float tC, float pHPa) {
    const float T = tC + 273.15f, rs = satMixRatio(tC, pHPa);
    constexpr float g = 9.81f, cp = 1005.0f, Lv = 2.5e6f, Rd = 287.0f, eps = 0.622f;
    return g * (1.0f + Lv * rs / (Rd * T)) / (cp + Lv * Lv * rs * eps / (Rd * T * T));
}

/// EL ÁNGULO HORARIO del punto `d` con el Sol en `sun` (los dos en el marco del planeta, eje +Y): 0 a mediodía,
/// positivo por la tarde, ±π a medianoche. El planeta gira +ω alrededor de +Y (`SkyEphemeris::rotY`): por la
/// tarde el punto ya ha girado más allá del Sol.
inline float hourAngle(const glm::vec3& d, const glm::vec3& sun) {
    const glm::vec2 a(sun.x, sun.z), b(d.x, d.z);
    if (glm::dot(a, a) < 1e-12f || glm::dot(b, b) < 1e-12f) return 0.0f;
    return std::atan2(a.y * b.x - a.x * b.y, glm::dot(a, b));
}

/// Geometría del Sol en un punto: altura del Sol `sinE(h) = A + B·cos h`, con A = sen φ·sen δ, B = cos φ·cos δ.
struct SunGeometry { float A = 0.0f, B = 0.0f, h = 0.0f; };
inline SunGeometry sunGeometry(const glm::vec3& d, const glm::vec3& sun) {
    const float sinLat = glm::clamp(d.y, -1.0f, 1.0f), sinDec = glm::clamp(sun.y, -1.0f, 1.0f);
    SunGeometry g;
    g.A = sinLat * sinDec;
    g.B = std::sqrt(std::max(1.0f - sinLat * sinLat, 0.0f)) * std::sqrt(std::max(1.0f - sinDec * sinDec, 0.0f));
    g.h = hourAngle(d, sun);
    return g;
}

/// ∫ max(0, a + b·cos h) dh entre −H y h, con −H ≤ h ≤ H el tramo donde es positiva. Cerrado.
inline float positiveCosIntegral(float a, float b, float h, float H) {
    return a * (h + H) + b * (std::sin(h) + std::sin(H));
}
/// La mitad del tramo donde `a + b·cos h > c`: π si siempre, 0 si nunca.
inline float halfWidthAbove(float a, float b, float c) {
    if (b <= 1e-6f) return (a > c) ? 3.14159265f : 0.0f;
    const float x = (c - a) / b;
    return (x <= -1.0f) ? 3.14159265f : (x >= 1.0f ? 0.0f : std::acos(x));
}

/// Lo que la superficie hace con el Sol: fracción EVAPORATIVA (Priestley-Taylor) de una superficie con agua
/// disponible `wet` [0,1] (mar = 1): `α·s/(s+γ)`, con s la pendiente de la saturación. Fría evapora poco.
inline float evaporativeFraction(float tC, float wet) {
    const float es = satVaporHPa(tC);
    const float s  = es * 17.67f * 243.5f / ((tC + 243.5f) * (tC + 243.5f));   // hPa/K
    constexpr float gamma = 0.66f;                                             // psicrométrica (hPa/K)
    // ⚠️ Sobre agua caliente α·s/(s+γ) pasa de 1: recortado a 1, el mar tropical no calentaba NADA el aire (calor
    // sensible 0 → sin térmicas: ni un cúmulo de alisio, ni trombas; `weather_severe`). El océano real siempre lo
    // calienta algo: su razón de Bowen ronda la MITAD de la de equilibrio γ/s (0,1-0,2 en el trópico, 0,5 en frío).
    const float efMax = 1.0f / (1.0f + 0.5f * gamma / std::max(s, 1e-3f));
    return std::clamp(kPriestleyTaylor * s / (s + gamma) * std::clamp(wet, 0.0f, 1.0f), 0.0f, efMax);
}

/// Lo que dice la superficie de la convección en un instante.
struct Convection {
    float sensibleW = 0.0f;   ///< flujo de calor sensible ahora (W/m²); < 0 de noche (estable)
    float ziM       = 0.0f;   ///< profundidad de la capa límite ACTIVA sobre el suelo (m)
    float lclAglM   = 0.0f;   ///< nivel de condensación sobre el suelo (m)
    float cuFrac    = 0.0f;   ///< fracción de térmicas que llegan a condensar [0,1]
    float topM      = 0.0f;   ///< techo de la nube convectiva (m sobre el nivel del mar); = base si no hay
    float thetaEx   = 0.0f;   ///< exceso de temperatura de la térmica (K)
};

/// La capa mezclada por el VIENTO (sin Sol), la de la noche: la neutra 0,3·u*/|f| o, sobre la troposfera ESTABLE
/// que tiene encima, Pollard-Rhines-Thompson 1,3·u*/√(|f|·N), la menor (u* ≈ 0,04·U).
/// ⚠️ Solo con la neutra, cerca del ecuador (f → 0) salían capas de 2,9 km de noche sobre el mar tropical, y torres
/// de 10 km encima día y noche. Con la estratificación: 200-600 m, la capa nocturna que se mide.
inline float mechanicalMixingM(float windMS, float sinLat) {
    const float f  = 2.0f * kPlanetOmega * std::max(std::fabs(sinLat), 0.17f);   // el ecuador no da 0: ±10°
    const float uS = 0.04f * std::max(windMS, 2.0f);
    const float N  = std::sqrt(9.81f / 288.0f * kFreeTropStab);                    // Brunt-Väisälä de la troposfera libre
    return std::min(0.3f * uS / f, 1.3f * uS / std::sqrt(f * N));
}

/**
 * @brief LA CONVECCIÓN DE ESTA COLUMNA AHORA.
 * @param c        la columna (suelo, T y HR de superficie, cobertura de los frentes)
 * @param sg       el Sol en este punto (`sunGeometry`); sin Sol conocido, `A = B = 0` y `h` cualquiera da la media
 * @param sea      1 = mar (sin ciclo diario, evapora todo) · 0 = tierra
 * @param wetLand  agua disponible en tierra [0,1] (la humedad del suelo; el mar ignora esto)
 * @param windMS   viento en superficie (m/s)
 * @param useDayMean true = la media del día (sin Sol conocido)
 * @param rhFree   humedad relativa de la troposfera libre (`freeTropRH`); < 0 = la climatológica
 * @param subsidence fracción de la subsidencia de gran escala [0,1]: 1 fuera de perturbaciones, 0 dentro (la anulan)
 */
inline Convection convectionAt(const AirColumn& c, const SunGeometry& sg, float sea, float wetLand, float windMS,
                               float sinLat, bool useDayMean = false, float rhFree = -1.0f, float subsidence = 1.0f) {
    Convection cv;
    const float cover = std::clamp(c.cover, 0.0f, 1.0f);
    // LA BANQUISA: el mar por debajo de su punto de congelación (−1,8 °C, por la sal) es HIELO. Ni evapora como el
    // agua ni se traga el ciclo diario: se comporta como tierra helada, con el albedo del hielo (desnudo 0,5, con
    // nieve encima el de la nieve). Sin esto, un mar polar a −10 °C convectaba como el del trópico.
    // (Con la temperatura del AIRE como la del mar: es lo que llega aquí; no hay campo de temperatura del agua.)
    const bool  seaIce = sea >= 0.5f && c.tSurfC <= kSeaFreezeC;
    const bool  isSea  = sea >= 0.5f && !seaIce;
    // LA NIEVE: bajo cero el suelo suele estar nevado y refleja el Sol (sin ella, el aire polar a −8 °C hacía torres
    // de 4,5 km que llovían). Por la temperatura del aire, que es DETERMINISTA y la misma en el servidor.
    // ⚠️ NO con `snowAccum` (SkyPass): ese se integra con el reloj de pared en cada cliente; meterlo aquí daría un clima
    // distinto en cada máquina (el clima es compartido y bit a bit igual, `TestDGS`).
    const float snow   = isSea ? 0.0f : glm::smoothstep(2.0f, -5.0f, c.tSurfC);
    const float albedoGround = seaIce ? kAlbedoSeaIce : kAlbedoLand;
    const float albedo = isSea ? kAlbedoSea : albedoGround + (kAlbedoSnow - albedoGround) * snow;
    const float sunTop = kSolarConstW * (1.0f - albedo) * kClearSkyTrans * (1.0f - kCloudSunCut * cover);
    const float lw     = kLwNetClearW * (1.0f - kCloudLwCut * cover);
    // El hielo y la nieve están siempre "mojados" (subliman), pero fríos evaporan poco: lo dice `evaporativeFraction`.
    const float ef     = evaporativeFraction(c.tSurfC, (isSea || seaIce) ? 1.0f : std::max(wetLand, snow));
    const float zMech  = mechanicalMixingM(windMS, sinLat);
    // Media diaria de max(0, sen E): (A·H0 + B·sen H0)/π.
    const float H0 = halfWidthAbove(sg.A, sg.B, 0.0f);
    const float meanSinE = (sg.A * H0 + sg.B * std::sin(H0)) / 3.14159265f;
    const float omega = 2.0f * 3.14159265f / 86400.0f;
    if (isSea || useDayMean) {
        // EL MAR: se traga el ciclo diario. Su capa es el equilibrio entre lo que la levanta (el calor de
        // superficie, con la media del día) y la subsidencia que la aplasta: dzi/dt = (1+2A)·H/(ρcp·γ·zi) − D·zi = 0.
        const float rn = sunTop * meanSinE - lw;
        cv.sensibleW = (1.0f - ef) * (isSea ? 1.0f : 1.0f - kGroundFluxFrac) * rn;
        const float zEq = (cv.sensibleW > 0.0f)
            ? std::sqrt((1.0f + 2.0f * kEntrainRatio) * cv.sensibleW / (kRhoCp * kFreeTropStab * kSubsidenceDiv)) : 0.0f;
        cv.ziM = std::max(zEq, zMech);
    } else {
        // LA TIERRA: la capa crece con el calor sensible acumulado desde que la radiación neta se hizo positiva.
        // Rn(h) = S·(A + B cos h) − LW > 0 en |h| < Hn.
        const float Hn = halfWidthAbove(sunTop * sg.A, sunTop * sg.B, lw);
        const float k  = (1.0f - ef) * (1.0f - kGroundFluxFrac);
        if (Hn > 0.0f && std::fabs(sg.h) < Hn) {
            cv.sensibleW = k * (sunTop * (sg.A + sg.B * std::cos(sg.h)) - lw);
            // Con día polar (Hn = π) la capa lleva creciendo todo el día: se integra desde la medianoche anterior.
            const float Q = k * positiveCosIntegral(sunTop * sg.A - lw, sunTop * sg.B, sg.h, Hn) / omega;   // J/m²
            cv.ziM = std::sqrt(zMech * zMech + 2.0f * (1.0f + 2.0f * kEntrainRatio) * std::max(Q, 0.0f) / (kRhoCp * kFreeTropStab));
        } else {
            cv.sensibleW = k * (sunTop * std::max(sg.A + sg.B * std::cos(sg.h), 0.0f) - lw);   // < 0: noche estable
            cv.ziM = zMech;
        }
    }
    // EXCESO DE LA TÉRMICA: la escala de temperatura convectiva θ* = H/(ρcp·w*), w* = (g/T·H/ρcp·zi)^(1/3).
    if (cv.sensibleW > 0.0f) {
        const float wStar = std::cbrt(9.81f / (c.tSurfC + 273.15f) * cv.sensibleW / kRhoCp * cv.ziM);
        cv.thetaEx = cv.sensibleW / (kRhoCp * std::max(wStar, 0.1f));
    }
    // ¿Llegan las térmicas a condensar? Su cima se reparte alrededor de zi con σ = kThermalSpread·zi.
    const float base = cloudBaseM(c);
    cv.lclAglM = base - c.groundM;
    const float x = (cv.ziM - cv.lclAglM) / std::max(kThermalSpread * cv.ziM, 1.0f);
    // ⚠️ SIN CALOR SENSIBLE NO HAY TÉRMICAS: la capa que mezcla el viento de noche no lanza parcelas (el trópico de
    // noche hacía torres de 7 km desde una capa mecánica de 1,4 km; `cloud_formation` §7).
    cv.cuFrac = (cv.sensibleW > 0.0f) ? 0.5f * (1.0f + std::erf(x * 0.70710678f)) : 0.0f;
    // EL TECHO: la parcela desde la base, saturada, por la adiabática húmeda, con la mezcla lateral de una pluma que
    // se ensancha al subir (`kPlumeEntrain`). Para donde deja de flotar.
    // EL ENTORNO: mezclado (adiabático seco) hasta zi y, encima, la ADIABÁTICA HÚMEDA de su propia temperatura: la
    // troposfera que la convección misma mantiene casi neutra (el trópico: ~4 °C/km abajo, no 6,5).
    // ⚠️ Con la troposfera estándar (6,5 °C/km fijos) cualquier parcela húmeda flotaba hasta la tropopausa: el trópico
    // hacía torres de 9,6 km SIN perturbación, con el 44 % de humedad arriba, y la mezcla no lo distinguía (barrido de
    // ε 0,2-0,6: 9,6 → 5,6 km, siempre torre; `cloud_formation` §7). Así la flotación sale de lo que la capa añade
    // (térmicas, la parte de la capa que ya condensa) y la humedad de arriba decide si la torre sobrevive.
    cv.topM = base;
    if (cv.cuFrac > 1e-3f) {
        const float zi = c.groundM + cv.ziM;
        constexpr float dz = 150.0f;
        constexpr int   kEnvN = 128;
        // LA INVERSIÓN DE SUBSIDENCIA en la cima de la capa: en equilibrio el arrastre iguala a la subsidencia
        // (w_e = D·zi) y el flujo de la inversión es A·H (Tennekes): Δθ = A·H/(ρcp·D·zi). ~1 K sobre el mar; es la
        // tapa de los alisios. Una perturbación anula la subsidencia, y con ella la tapa.
        const float invJump = (cv.sensibleW > 0.0f)
            ? std::clamp(subsidence, 0.0f, 1.0f) * kEntrainRatio * cv.sensibleW / (kRhoCp * kSubsidenceDiv * std::max(cv.ziM, 100.0f))
            : 0.0f;
        float envProf[kEnvN];
        {
            float t = c.tSurfC, zz = c.groundM;
            bool jumped = false;
            for (int k = 0; k < kEnvN; ++k) {
                if (!jumped && zz >= zi) { t += invJump; jumped = true; }
                envProf[k] = t;
                // Seca en la subnube (hasta la base), la capa de CÚMULOS entre la base y la inversión con el gradiente
                // medido (`kLapseEnvC`, el de los alisios: entre seco y húmedo), y húmeda encima. ⚠️ Con la seca hasta zi
                // toda capa que pasaba de su nivel de condensación regalaba ~5 K de flotación: torres de 7-8 km en el mar.
                const float lapse = (zz < std::min(zi, base)) ? kLapseDryC
                                  : (zz < zi ? kLapseEnvC : moistLapseC(t, pressureHPa(zz)));
                t = std::max(t - lapse * dz, kTropopauseC);
                zz += dz;
            }
        }
        auto envT = [&](float z) {
            const float f = std::max(z - c.groundM, 0.0f) / dz;
            const int   k = std::min((int)f, kEnvN - 2);
            const float u = std::min(f - (float)k, 1.0f);
            return envProf[k] + (envProf[k + 1] - envProf[k]) * u;
        };
        const float rhMix  = std::clamp(c.rhSurf, 0.0f, 1.0f);
        const float rhAbove = (rhFree >= 0.0f) ? std::clamp(rhFree, 0.0f, 1.0f) : freeTropRH(c.rhSurf, 0.0f);
        // EL ESPECTRO DE NUBES (Arakawa-Schubert): en un campo de cúmulos conviven plumas que mezclan más y menos (las
        // estrechas y las anchas). Se sube una de cada (ε × ½, 1/√2, 1, √2, 2) y el techo es la MEDIA de las cimas.
        // ⚠️ Con una sola pluma la torre era un UMBRAL afilado: ε 0,25 → 0,35 llevaba el trópico de 12,4 a 4,2 km, y 12 h
        // de viento y humedad cambiaban la nube del mar 2,5 km sin ciclo diario ninguno (`cloud_formation` §7).
        constexpr float kSpectrum[5] = { 0.5f, 0.70710678f, 1.0f, 1.41421356f, 2.0f };
        float topSum = 0.0f;
        for (float sm : kSpectrum) {
            // La parcela sube SECA desde el suelo hasta la base (como la térmica que es), con su exceso.
            float z = base, tp = c.tSurfC - kLapseDryC * std::max(base - c.groundM, 0.0f) + cv.thetaEx;
            float lastBuoyant = base;
            for (int i = 0; i < 120 && z < 18000.0f; ++i) {
                const float p  = pressureHPa(z);
                const float te = envT(z);
                const float qp = satMixRatio(tp, p), qe = (z < zi ? rhMix : rhAbove) * satMixRatio(te, p);
                const float tvP = (tp + 273.15f) * (1.0f + 0.61f * qp), tvE = (te + 273.15f) * (1.0f + 0.61f * qe);
                if (tvP >= tvE) lastBuoyant = z;
                else if (z > base) break;
                // Mezcla: el aire de fuera enfría la parcela (calor) y evapora parte de su agua al secarla (latente,
                // con la re-saturación: dividido por 1 + (Lv/cp)·dqs/dT).
                const float dqsdT = qp * 17.67f * 243.5f / ((tp + 243.5f) * (tp + 243.5f));
                const float eps = sm * kPlumeEntrain * 5.0f / (3.0f * std::max(z - c.groundM, 100.0f));
                const float mix = eps * dz * ((tp - te) + 2488.0f * std::max(qp - qe, 0.0f) / (1.0f + 2488.0f * dqsdT));
                tp -= moistLapseC(tp, p) * dz + mix;
                z += dz;
                if (te <= kTropopauseC + 0.01f && tvP < tvE) break;   // la tropopausa: tapa
            }
            topSum += lastBuoyant;
        }
        // El techo de lo que condensa: la cima media del espectro, y como poco la cima de la capa (la nube que la remata).
        cv.topM = std::max(std::max(topSum / 5.0f, zi), base);
    }
    return cv;
}

/// Intensidad de la lluvia CONVECTIVA bajo la nube [0,1]: llueve cuando es lo bastante profunda para que las gotas
/// crezcan por choque (~2 km de nube cálida, unos 12 °C de enfriamiento adiabático húmedo) o su cima pasa de −10 °C
/// (hielo: Bergeron). Se mide en °C de enfriamiento base → cima: empieza a 12, plena a 40 (cumulonimbo). El aire
/// seco descarga menos (se evapora por el camino). Quien la usa decide DÓNDE (la cobertura convectiva).
inline float convectivePrecip(float tBaseC, float tTopC, float humidity) {
    const float drop = tBaseC - tTopC;
    const float warm = glm::smoothstep(12.0f, 40.0f, drop);
    const float ice  = glm::smoothstep(-10.0f, -30.0f, tTopC) * glm::smoothstep(6.0f, 20.0f, drop);
    return std::clamp(std::max(warm, ice) * (0.3f + 0.7f * std::clamp(humidity, 0.0f, 1.0f)), 0.0f, 1.0f);
}

} // namespace Haruka::World
