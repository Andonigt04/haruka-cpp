/**
 * @file PropScatter.h
 * @brief Scatter GLOBAL de props, determinista por CELDA MUNDIAL, con LOD por bandas. GL-free.
 *
 * Es el corazón de la colocación "el mismo árbol está siempre en el mismo sitio": NO hay un
 * parche anclado al ecuador ni un hash dependiente de la cámara. Cada instancia vive en una
 * CELDA CÚBICA DEL MUNDO (coordenadas absolutas, cuantizadas a `cellM`), y su identidad,
 * posición, escala, tinte y estado salen SOLO del hash de esa celda + la semilla del planeta.
 *
 * El enumerador usa una rejilla TANGENTE alrededor del jugador (como el sistema de props del
 * Survival) SOLO para saber qué celdas del mundo existen cerca; la colocación en sí no depende
 * de esa rejilla. Resultado:
 *   · vuelves a un sitio → el mismo árbol en el mismo sitio (sin "tp" al cruzar fronteras).
 *   · el jugador se mueve → entran celdas por delante y salen por detrás, sin que nada se mueva.
 *   · es indistinguible de "todo el planeta existe": la misma función evaluada en cualquier radio.
 *
 * LOD: el radio se cubre en BANDAS de celda creciente (cerca = fina, lejos = gruesa) con FUNDIDO
 * en el borde de cada banda (encoge antes de cruzar), así NO se ve un "anillo" cortado. A 6 km en
 * un planeta de 6371 km ya estás por debajo del horizonte: no hay que cubrir la esfera entera.
 *
 * El clima/forma se pregunta al MISMO campo que pinta el planeta (humedad/temp/pendiente +
 * densityMap), a través de `IPropSphereField` — el espejo esférico de `IPropField`. Los tests lo
 * simulan; el motor lo implementa muestreando PlanetFields/SimplePlanet por dirección.
 */
#pragma once
#include <vector>
#include <cstdint>
#include <unordered_set>
#include <algorithm>
#include <cmath>
#include <glm/glm.hpp>

#include "Haruka/World/Props/PropLayer.h"        // PropLayerTable, PlacedProp
#include "Haruka/World/Props/PropCollider.h"     // shouldClumpFar (toda capa se funde en masa de lejanía)
#include "Haruka/World/Planet/Biomes.h"            // classifyBiome / biomeKey: la identidad `biome` del when
#include "Haruka/World/Planet/PlanetFields.h"    // FieldSample
#include "Haruka/World/Terrain/CubeSphere.h"      // cubeFaceToDir / dirToCubeFaceClosed: el cuantizador
#include "Haruka/Tools/ProcGraph/TreeSpawn.h"    // slopeAt pattern, IPropField
#include "Haruka/Tools/ProcGraph/TreeProp.h"     // treePoisson
#include "Haruka/Tools/ProcGraph/ProcNoise.h"    // hash32
#include "Haruka/Tools/ProcGraph/ClumpMesh.h"    // bakeClumpMesh + kClumpFootprintM

namespace Haruka::World::Props { 
namespace PG = Haruka::Tools::ProcGraph;

/** @brief Interfaz del campo ESFÉRICO (ecología + cota por DIRECCIÓN). La implementa el motor
 *  muestreando el PlanetarySystem real; los tests la simulan. Es el espejo de `IPropField`
 *  (plano) pero sin parche tangente: se pregunta por la dirección unitaria del planeta. */
class IPropSphereField {
public:
    virtual ~IPropSphereField() = default;

    /// Ecología del punto (humedad/temp/…).
    virtual Planet::FieldSample sampleAt(const glm::vec3& dir) const = 0;
    /// Cota del suelo (m) sobre el radio en la dirección, como ver para asentar el prop.
    virtual float heightAt(const glm::vec3& dir) const = 0;
    /// Cota del AGUA (m) en la dirección: el mar (0) o el lago que haya encima, lo más alto.
    virtual float waterLevelAt(const glm::vec3& dir) const { return 0.0f; }
    /// Distribución por mapa [0,1] en la dirección (1 = sin mapa de distribución).
    virtual float mapDensityAt(const glm::vec3& dir, const std::string& mapPath) const { return 1.0f; }
    /// Zona del zoneMap en la dirección: nombre del material asignado (vacío = sin zona/mapa).
    virtual std::string zoneAt(const glm::vec3& dir) const { return {}; }
    /// MATERIAL del terreno en la dirección (p.ej. "sand", "forest"). Distinto de la zona nombrada.
    virtual std::string layerAt(const glm::vec3& dir) const { return {}; }
    /// CUÁNTO DEJA CRECER lo que hay ENCIMA del terreno (0..1): la `fertility` del material de la plataforma que cubre
    /// el punto (la losa de una vía, el cimiento de un edificio; `TerrainPads::surfaceAt` + la tabla de materiales).
    /// 1 = el propio terreno. La MISMA regla que la cubierta en GPU (`ground_seed.comp`, `harukaMaterialFertility`).
    virtual float surfaceFertilityAt(const glm::vec3& dir) const { return 1.0f; }
    /// METROS LIBRES alrededor del punto hasta lo construido donde no crece nada (0 = encima; `maxM` = nada tan cerca).
    /// Lo que ocupa más que un punto (la masa de lejanía) tiene que caber ahí ENTERO.
    virtual float freeRadiusAt(const glm::vec3& dir, float maxM) const { return maxM; }
    /// ¿Cabe ESTE prop de pie aquí, sin atravesar nada sólido apoyado en el suelo (un muro, un muelle, una columna, lo que
    /// construye el jugador)? `groundM` = cota del suelo. La misma regla que la cubierta en GPU (`World/SolidFootprints.h`).
    virtual bool fitsAt(const glm::vec3& dir, float groundM, const std::string& proto, float scale) const { return true; }
};

/** @brief Pendiente local por diferencias finitas sobre el campo esférico. EPS en metros; se
 *  convierte a desplazamiento angular (arc = eps/radio). Igual idea que `slopeAt` plano.
 *  Este variante toma la altura del centro YA muestreada (el scatter la reusa en vez de volver
 *  a muestrear `dir` — ahorra una `sampleHeight` por celda, la parte cara del scatter).
 *  Nombre distinto a propósito: con `float` como 4º arg, un overload con `h0` sería ambiguo. */
inline float sphereSlopeWithHeightAt(const IPropSphereField& f, const glm::vec3& dir,
                                     double radius, float h0, float eps = 2.0f) {
    const glm::vec3 up = dir;
    glm::vec3 ref = (std::abs(up.y) < 0.99f) ? glm::vec3(0,1,0) : glm::vec3(1,0,0);
    const glm::vec3 t = glm::normalize(glm::cross(ref, up));
    const glm::vec3 b = glm::cross(up, t);
    const float arc = (float)(eps / radius);
    const glm::vec3 dtx = glm::normalize(up * std::cos(arc) + t * std::sin(arc));
    const glm::vec3 dty = glm::normalize(up * std::cos(arc) + b * std::sin(arc));
    const float hx = f.heightAt(dtx);
    const float hy = f.heightAt(dty);
    const float dx = (hx - h0) / eps;
    const float dy = (hy - h0) / eps;
    return std::atan(std::sqrt(dx * dx + dy * dy));   // rad
}

/** @brief Normal del SUELO en `dir` a la escala `eps` (m): el plano por el punto (cota `h0`) y dos
 *  vecinos a `eps` en tangente y bitangente. Mismas lecturas que `sphereSlopeWithHeightAt`, pero
 *  devuelve el vector (hacia fuera), no el ángulo. Lo usa el cúmulo de lejanía para apoyarse en la
 *  ladera a SU tamaño (decenas de m), no al de un paso. */
inline glm::vec3 sphereGroundNormalAt(const IPropSphereField& f, const glm::vec3& dir,
                                      double radius, float h0, float eps) {
    const glm::dvec3 up = glm::normalize(glm::dvec3(dir));
    const glm::dvec3 ref = (std::abs(up.y) < 0.99) ? glm::dvec3(0,1,0) : glm::dvec3(1,0,0);
    const glm::dvec3 t = glm::normalize(glm::cross(ref, up));
    const glm::dvec3 b = glm::cross(up, t);
    const double arc = (double)eps / radius;
    const glm::dvec3 dtx = up * std::cos(arc) + t * std::sin(arc);
    const glm::dvec3 dty = up * std::cos(arc) + b * std::sin(arc);
    // En DOBLE: a R = 6371 km la resta de posiciones absolutas en float pierde decímetros.
    const glm::dvec3 p0 = up  * (radius + (double)h0);
    const glm::dvec3 px = dtx * (radius + (double)f.heightAt(glm::vec3(dtx)));
    const glm::dvec3 py = dty * (radius + (double)f.heightAt(glm::vec3(dty)));
    glm::dvec3 n = glm::cross(px - p0, py - p0);   // t × b = up en llano
    const double l2 = glm::dot(n, n);
    if (!(l2 > 0.0)) return glm::vec3(up);
    n /= std::sqrt(l2);
    return glm::vec3(glm::dot(n, up) < 0.0 ? -n : n);
}

/** @brief Igual, muestreando el centro dentro (comodidad: llama a sphereSlopeWithHeightAt). */
inline float sphereSlopeAt(const IPropSphereField& f, const glm::vec3& dir,
                           double radius, float eps = 2.0f) {
    return sphereSlopeWithHeightAt(f, dir, radius, f.heightAt(dir), eps);
}

/** @brief Configuración del scatter: las BANDAS de LOD que cubren el radio alrededor del jugador. */
struct PropScatterLod {
    float radiusM  = 1000.0f;   ///< radio exterior de la banda (m)
    float cellM    = 12.0f;     ///< tamaño de celda del mundo (m) — resolución del Poisson
    float minSep   = 0.30f;     ///< separación mínima dentro de la celda (fracción de celda)
};

/** @brief Scatter ANIDADO por píxeles en vez de bandas de distancia (`pixPerRad` > 0 lo enciende).
 *
 *  LOS MISMOS PROPS A CUALQUIER DISTANCIA, EN SU SITIO Y A SU TAMAÑO; de lejos hay MENOS, siempre los mismos. Cada celda fina
 *  tiene un RANGO: el nivel más grueso del quadtree de la cara del cubo en el que es la representante de su nodo (cada nodo
 *  elige por hash a uno de sus cuatro hijos). A la distancia `d` quedan las de rango ≤ t(d), o sea una por nodo que mida
 *  `thinPx` píxeles, y la que sobra se va por TRANSPARENCIA a lo largo de una octava de distancia.
 *  ⚠️ Antes (hasta el 22-12) el suelto se ENCOGÍA hasta cero mientras crecía una masa de 40-120 m en su lugar: se veía a los
 *  props cambiar de tamaño al andar, y la masa, que miraba el suelo en un punto, tapaba calles y casas.
 *  La CPU emite un SUPERCONJUNTO (con `marginM` por lo que se mueve la cámara hasta la próxima re-siembra) y el peso de cada
 *  instancia sale de la distancia del frame (`lib/instance_lod.glsl`). */
struct PropPixelLod {
    float pixPerRad = 0.0f;    ///< píxeles por radián de la vista (alto / (2·tan(fovY/2))); 0 = bandas
    float thinPx    = 28.0f;   ///< lado en px de la celda que se queda con UN representante (lo que falta lo pinta el terreno)
    float marginM   = 120.0f;  ///< lo que puede moverse la cámara antes de la siguiente re-siembra
    float rangeM    = 6000.0f; ///< alcance (el último 10 % se funde)
};

/** @brief Lo que comparten CPU (qué emitir) y GPU (cuánto pesa): t(d) = k − log2(d) es el nivel
 *  continuo que pide la distancia d. Una sola receta, o lo emitido y lo pesado no casarían. */
struct PropNestedLod {
    double k = 0.0;            ///< t(d) = k − log2(d)
    float  range = 0.0f;
    int    lFine = 0, lTop = 0;   ///< nivel de la celda fina (el rango de la mayoría) · el rango más grueso
    double t(double d) const { return k - std::log2(std::max(d, 1.0)); }
    /// Hasta dónde está ENTERO un prop de rango `r`, y dónde ya no está (m).
    double wholeM(int r) const { return r <= lTop ? 1e30 : std::exp2(k - (double)r); }
    double goneM(int r)  const { return r <= lTop ? 1e30 : std::exp2(k - (double)r + 1.0); }
};
inline PropNestedLod propNestedLod(const PropPixelLod& p, double radius, float fineCellM) {
    PropNestedLod n;
    const double faceArc = radius * 1.5707963267948966;
    n.lFine = std::max(1, std::min(28, (int)std::lround(std::log2(faceArc / (double)fineCellM))));
    n.k = std::log2(faceArc * (double)p.pixPerRad / (double)p.thinPx);
    n.range = p.rangeM;
    n.lTop = std::max(0, std::min(n.lFine, (int)std::floor(n.t(p.rangeM))));
    return n;
}

/** @brief CUÁNTO SE RALEA LO DECIDEN LOS MS, y nada más: ni una distancia ni un número de props. El `thinPx` siguiente, dado el de
 *  ahora y su carga = coste medido / presupuesto (el mayor entre CPU y GPU: `propLoad`). El coste va con los props y estos con
 *  1/thinPx² como mucho (`propLoadSlope`). Lo único fijo es que más de un prop por píxel no se ve.
 *  Banda muerta: cambiar un poco no merece otra siembra. */
constexpr float kThinPxMin = 1.0f;
inline double propLoad(double gpuMs, double gpuBudgetMs, double cpuMs, double cpuBudgetMs) {
    return std::max(gpuBudgetMs > 0.0 ? gpuMs / gpuBudgetMs : 0.0, cpuBudgetMs > 0.0 ? cpuMs / cpuBudgetMs : 0.0);
}
/// Cómo sube el coste al ralear menos, MEDIDO entre dos siembras: coste ~ 1/thinPx^s. En un bosque s = 2; donde ya se dibujan casi
/// todos, mucho menos (bajar thinPx apenas añade), y suponer 2 allí eran nueve siembras para llegar.
inline double propLoadSlope(float thinA, double loadA, float thinB, double loadB) {
    const double dt = std::log((double)thinA / (double)thinB);
    if (!(loadA > 0.0) || !(loadB > 0.0) || std::abs(dt) < 0.05) return 2.0;
    return std::clamp(std::log(loadB / loadA) / dt, 0.05, 2.0);
}
inline float propThinPx(float now, double load, double slope = 2.0) {
    if (load <= 0.0 || (load > 0.75 && load < 1.0)) return now;
    if (load > 0.4 && load < 1.0 && slope < 0.3) return now;   // ralear menos ya no añade props: están todos
    // Apunta al centro de la banda; de una vez no más de una octava, porque lo medido es de la zona y la vista de ahora.
    return std::max(now * (float)std::clamp(std::pow(load / 0.87, 1.0 / std::max(slope, 0.3)), 0.5, 2.0), kThinPxMin);
}

/** @brief EL LAZO DEL RALEO: junta lo medido con lo sembrado y dice qué `thinPx` se quiere. Sin GPU ni planeta, para poder probarlo.
 *
 *  Cuatro reglas, y las cuatro son para que el número de props NO BAILE estando en el mismo sitio:
 *  1. LO MEDIDO VALE PARA LO QUE SE ESTÁ DIBUJANDO. Mientras se funde o falta una siembra, los ms son de la densidad ANTERIOR
 *     (la CPU recorre todo lo sembrado, se vea o no): ni se apuntan ni se decide con ellos. Si no, se raleaba dos veces por lo mismo.
 *  2. EL PICO ES DE CPU Y DE GPU. Mirar al cielo abarata las dos, y no por eso caben más al volver a mirar el bosque.
 *  3. EL PICO SE OLVIDA AL IRSE DE ALLÍ (`kForgetM`), no por girar la cabeza. Quieto también, pero despacio (`kForgetS`): un
 *     tirón ajeno no puede dejar el bosque ralo para siempre.
 *  4. EL PICO SOLO IMPIDE SEMBRAR MÁS. Para quitar props hace falta que lo de AHORA no quepa, y que quitarlos sirva: si el gasto es
 *     de los de al lado, ralear no lo baja (partida del 23-12: con el pico recordado y 0,5 ms de 6 en la GPU, el raleo se dobló
 *     siete veces, de 40 a 4445 px, y el bosque pasó de 68 000 props a 426). */
struct PropThinLoop {
    float want = 28.0f, applied = 0.0f, shown = 0.0f;   ///< el que se quiere · con el que se sembró lo aplicado · el que se dibuja
    double cpuPeakMs = 0.0, gpuPeakMs = 0.0;            ///< lo más que ha costado lo que se dibuja, por aquí
    static constexpr double kSettleS = 1.0;    ///< lo que tardan las medias de ms en olvidar lo de antes
    static constexpr double kDecideS = 2.0;    ///< cada cuánto se decide
    static constexpr double kForgetS = 300.0, kForgetM = 600.0;

    /// Ha llegado una siembra. Una por andar, con el mismo raleo, no cambia el coste: no vuelve a empezar a medir.
    void seeded(float thinPx) {
        if (std::abs(thinPx / std::max(applied, 1e-6f) - 1.0f) > 0.02f) m_steadyS = 0.0;
        applied = thinPx;
    }
    /// ¿Lo sembrado ya no es lo que se quiere? Menos props (faltan) o de más (la CPU los recorre todos).
    bool stale() const { return applied > 0.0f && (want < 0.93f * applied || shown > 1.07f * applied); }

    /** @brief Un frame. `cpuMs`/`gpuMs` = medias suaves; `movedM` = lo que se ha movido la cámara. true = hay que volver a sembrar. */
    bool step(double dt, double movedM, double cpuMs, double cpuBudgetMs, double gpuMs, double gpuBudgetMs) {
        if (applied <= 0.0f) return false;
        // El raleo que se ve va hacia el que se quiere, una octava cada 3 s: los props entran y salen fundiéndose.
        const float target = std::max(want, applied);
        if (shown <= 0.0f) shown = target;
        const float oct = std::exp2((float)dt / 3.0f);
        shown = std::max(applied, std::clamp(target, shown / oct, shown * oct));
        if (std::abs(shown / target - 1.0f) >= 0.02f) { m_steadyS = 0.0; return false; }
        if (stale()) { m_steadyS = 0.0; return true; }

        m_steadyS += dt;
        if (m_steadyS < kSettleS) return false;
        const double keep = std::exp(-dt / kForgetS - movedM / kForgetM);
        cpuPeakMs = std::max(cpuMs, cpuPeakMs * keep);
        gpuPeakMs = std::max(gpuMs, gpuPeakMs * keep);
        if (m_steadyS < kSettleS + kDecideS) return false;
        m_steadyS = kSettleS;

        const double peak = propLoad(gpuPeakMs, gpuBudgetMs, cpuPeakMs, cpuBudgetMs), now = propLoad(gpuMs, gpuBudgetMs, cpuMs, cpuBudgetMs);
        if (peak >= 1.0 && now < 1.0) return false;   // no cabía, pero ahora sí: ni quitar ni poner
        const double load  = peak >= 1.0 ? now : peak;
        // La pendiente, solo entre dos cargas MEDIDAS (no entre recuerdos corregidos: se confirmaban solos).
        const bool   measured = now > 0.9 * peak;
        const double slope = m_lastThin > 0.0f && measured ? propLoadSlope(m_lastThin, m_lastLoad, shown, load) : 2.0;
        if (load >= 1.0 && slope < 0.3) return false;   // quitar no lo ha bajado: no es cosa de cuántos hay
        const float  next  = propThinPx(shown, load, slope);
        if (std::abs(next / shown - 1.0f) <= 0.07f) return false;
        // Lo que costará con el nuevo; al ralear más se vuelve a medir desde ahí.
        const double will = std::pow((double)shown / (double)next, slope);
        cpuPeakMs *= will; gpuPeakMs *= will;
        if (measured) { m_lastThin = shown; m_lastLoad = load; } else m_lastThin = 0.0f;
        want = next; m_steadyS = 0.0;
        return stale();
    }
private:
    double m_steadyS = 0.0;                          ///< s seguidos dibujando lo que se quiere
    float  m_lastThin = 0.0f; double m_lastLoad = 0.0;   ///< la decisión anterior: de ahí sale cuánto cuesta ralear menos
};

/** @brief Peso 0..1 (OPACIDAD, nunca tamaño) de una instancia de rango `rank` a la distancia `d`: GEMELO de
 *  `harukaInstanceLodFade` (lib/instance_lod.glsl). Si uno cambia, el otro. */
/// `own` = su sitio en la cola (0..1): cada prop se va a SU distancia y deprisa, no todos a la vez durante una duplicación de la
/// distancia (23-12: casi todos los árboles se veían a medio borrar). La parte que se sigue dibujando es la misma.
constexpr double kOwnFade = 0.15;
inline double propOwnFade(double keep, double own) { return std::clamp((keep * (1.0 + kOwnFade) - own) / kOwnFade, 0.0, 1.0); }
inline float propNestedWeight(const PropNestedLod& n, int kind, int rank, double d, double own) {
    if (kind == 0 || n.k <= 0.0) return 1.0f;
    double a = rank <= n.lTop ? 1.0 : propOwnFade(std::clamp(n.t(d) - (double)rank + 1.0, 0.0, 1.0), own);
    if (n.range > 0.0f) a *= std::clamp(((double)n.range - d) / (0.1 * n.range), 0.0, 1.0);
    return (float)a;
}

/** @brief Qué parte de los props se sigue dibujando a la distancia `d` (0..1): la media de `propNestedWeight` sobre los rangos.
 *  Lo que falta (1 − esto) lo pinta el terreno. GEMELO de `harukaRankKept` (lib/rank_lod.glsl). */
inline float propNestedKept(const PropNestedLod& n, double d) {
    if (n.k <= 0.0) return 1.0f;
    const double t = std::clamp(n.t(d), (double)n.lTop, (double)n.lFine), m = std::floor(t);
    double a = std::min(1.0, std::exp2(2.0 * (m - (double)n.lFine)) * (1.0 + 3.0 * (t - m)));   // de cada nodo, 1 de sus 4 hijos ya estaba
    if (n.range > 0.0f) a *= std::clamp(((double)n.range - d) / (0.1 * n.range), 0.0, 1.0);
    return (float)a;
}

/** @brief Configuración global del scatter. Por defecto: 3 bandas que llegan al horizonte. */
struct PropScatterParams {
    std::vector<PropScatterLod> lods = {
        { 1000.0f, 12.0f,  0.30f },
        { 3000.0f, 40.0f,  0.30f },
        { 6000.0f, 120.0f, 0.30f },
    };
    uint32_t seed    = 1u;       ///< semilla del planeta
    double   radius  = 0.0;      ///< radio del planeta (m) — convierte m locales en arco; 0 = sin dar (no hay Tierra por defecto)
    int      maxProps = 200000;  ///< cota de seguridad de instancias por scatter
/// Fundido de densidad (m) en los bordes de banda. 0 = corte seco historico (el circulo donde
    /// los props acaban). >0 suaviza el borde exterior (la densidad agota) y el paso entre bandas
    /// (la fina agota y la siguiente entra), para que no se vean "anillos". El resto de llamadas
    /// con el default no cambian: solo PropSystem lo enciende.
    float fadeInM = 0.0f;
    /// Scatter ANIDADO por píxeles (`pixPerRad` > 0): sustituye a las bandas (`lods[0]` da la celda fina).
    PropPixelLod pixelLod;
    /// ── DE QUIÉN ES CADA CAPA ────────────────────────────────────────────────────────────────────
    /// Por ÍNDICE de capa: 1 = este scatter la evalúa, 0 = la salta (vacío = todas). Así dos
    /// sistemas se reparten la tabla sin tocarla: los hashes usan el
    /// índice de la capa como sal, y filtrar la tabla los cambiaría. Una capa saltada pesa 0, que es
    /// lo mismo que si no aceptara la celda, y las libres tiran su dado aparte: la unión de los dos
    /// scatters es EXACTAMENTE el scatter de toda la tabla.
    std::vector<uint8_t> layerOwned;
};

/** @brief ¿Es esta capa CUBIERTA DEL SUELO (hierba, flores, líquenes) y no un prop? Libre (no reclama
 *  sitio) y SIN collider en ninguno de sus prototipos: la hierba se atraviesa; un arbusto o una
 *  flor con esqueleto colisionan, así que siguen siendo props aunque no reclamen sitio.
 *  ⚠️ 22-12: el `GrassSystem` que las dibujaba se quitó; hasta que el sistema de cubierta nuevo (que lee el campo de suelo)
 *  las coja, PropSystem las sigue saltando: dibujarlas como props sería millones de instancias. */
inline bool isMassLayer(const PropLayer& L) {
    if (L.mesh.empty() || L.claimRadius > 0.0f) return false;
    for (const std::string& pn : L.prototypeNames())
        if (!propColliderParts(pn, 1u).empty()) return false;
    return true;
}

/** @brief Una instancia colocada con coordenadas de MUNDO (dir + cota), lista para instancing.
 *  El renderer la convierte en una entrada del buffer de instancias: malla compartida por
 *  `mesh`, transform por esta instancia. El `state` permite ocultar/destruir (tocón ausente). */
struct ScatteredProp {
    std::string mesh;             ///< tipo de objeto ("tree", "rock", …) → prototipo
    int         layerIndex = -1;  ///< de qué capa de la tabla salió
    glm::vec3   dir        = glm::vec3(0,1,0);  ///< dirección unitaria sobre la esfera
    float       heightM    = 0.0f;              ///< cota del suelo (m)
    uint32_t    cellSeed   = 0;                 ///< semilla determinista (celda del mundo)
    float       scale      = 1.0f;              ///< escala de la capa × variación de celda
    glm::vec3   tint       = glm::vec3(1.0f);   ///< tinte por instancia (variedad sin geometría)
    uint32_t    state      = 0;                 ///< 0 = vivo · >0 = oculto/destruido (tocón)
    /// Normal del SUELO para apoyar la instancia (0 = la vertical `dir`). Solo el cúmulo de lejanía.
    glm::vec3   up         = glm::vec3(0.0f);
    /// Scatter ANIDADO (`params.pixelLod`): 1 = individuo, 2 = masa; 0 = scatter por bandas. Con el
    /// nivel de su celda, la GPU calcula su peso a la distancia de cada frame (`lib/instance_lod.glsl`).
    uint8_t     lodKind    = 0;
    uint8_t     lodLevel   = 0;
};

/** @brief Coloca las capas de props delante del jugador, determinista por celda mundial.
 *
 * @param field    Campo esférico real (ecología + cota por dirección).
 * @param camPos   Posición del jugador en el MUNDO (m), para saber qué celdas enumerar.
 * @param planetC  Centro del planeta en el MUNDO (m).
 * @param params   Bandas de LOD + semilla + radio del planeta.
 * @param table    Capas de props en orden de prioridad (primero instala = mayor prioridad).
 * @return         Instancias colocadas (ya con estado/tinte deterministas), en orden de banda.
 */
/** @brief Por qué cada capa colocó lo que colocó. Diagnóstico opcional del scatter.
 *
 *  Sin esto, una capa a cero es indistinguible de otra: no se sabe si sus condiciones nunca pasan o
 *  si una capa de mayor prioridad le come las celdas antes de que le toque el turno. Son dos bugs
 *  con arreglos opuestos —tocar la capa, o reordenar la tabla— y el motor no lo decía.
 */
struct PropScatterStats {
    std::vector<int> offered;     ///< celdas en las que la capa LLEGÓ a evaluarse (tuvo turno)
    std::vector<int> noSubmerged; ///< descartes por haber más agua encima de la que aguanta (`waterMaxM`)
    std::vector<int> noCoverage;  ///< descartes por `coverage()` == 0 (total)
    std::vector<int> noDensity;   ///< descartes por el dado de `density`
    std::vector<int> noVariant;   ///< descartes porque ninguna variante de la capa vive en ese punto
    std::vector<int> placed;      ///< colocadas
    // Desglose de `noCoverage` por factor: es lo que dice QUÉ campo del JSON tocar.
    std::vector<int> failZone, failWhen, failHum, failTemp, failSlope, failMap;

    // Rangos que el terreno REALMENTE tiene en las celdas visitadas. Sin esto el desglose dice
    // "la humedad no pasa" pero no que tu banda pide 0.35-0.95 donde el terreno da 0.02-0.14.
    float humLo = 1e9f, humHi = -1e9f, tempLo = 1e9f, tempHi = -1e9f, slopeLo = 1e9f, slopeHi = -1e9f;
    int   cells = 0;

    /// Celdas visitadas por bioma y colocadas por (capa, bioma): `placedByBiome[li*COUNT + b]`. Es
    /// lo que dice si "en la taiga solo hay coníferas" es verdad en el planeta real, no en el test.
    int              cellsByBiome[(int)Planet::Biome::COUNT] = {};
    std::vector<int> placedByBiome;

    void resize(size_t n) { offered.assign(n,0); noSubmerged.assign(n,0); noCoverage.assign(n,0);
                            noDensity.assign(n,0); noVariant.assign(n,0); placed.assign(n,0);
                            failZone.assign(n,0); failWhen.assign(n,0); failHum.assign(n,0);
                            failTemp.assign(n,0); failSlope.assign(n,0); failMap.assign(n,0);
                            placedByBiome.assign(n * (size_t)Planet::Biome::COUNT, 0); }
};

inline std::vector<ScatteredProp> scatterPropsNear(
    const IPropSphereField& field,
    const glm::dvec3& camPos,
    const glm::dvec3& planetC,
    const PropScatterParams& params,
    const PropLayerTable& table,
    PropScatterStats* stats = nullptr) {
    if (stats) stats->resize(table.layers.size());

    std::vector<ScatteredProp> out;

    // Dirección del jugador desde el centro del planeta → base tangente para enumerar.
    const glm::dvec3 toCam = camPos - planetC;
    const double cdist = glm::length(toCam);
    if (cdist < 1.0) return out;
    const glm::vec3 dirCam = glm::normalize(glm::vec3(toCam));
    glm::vec3 ref = (std::abs(dirCam.y) < 0.99f) ? glm::vec3(0,1,0) : glm::vec3(1,0,0);
    const glm::vec3 Td = glm::normalize(glm::cross(ref, dirCam));
    const glm::vec3 Bd = glm::cross(dirCam, Td);

    const double R = params.radius;

    // Arco de cara completo (radianes·R): el tamaño global con que se cuantiza la celda del cubo.
    const double kFaceArc = R * 1.5707963267948966;

    // ── FUSIÓN DE LEJANÍA: "el mismo sistema con que se colocan árboles y props". El bioma/clima
    // ya decide DÓNDE hay bosque (la capa pasa coverage/pickPrototype y gana el sorteo de la celda);
    // aquí solo se pregunta a qué NIVEL de celda del cubo los individuos son demasiado escasos para
    // leerse (siluetas perdidas en 40-300 m de malla) y se FUNDEN en UNA masa por celda. Umbral:
    // celdas ≥ ~kClumpMinCellM (el de la banda 3000 m); las de 12 m del anillo próximo (el bosque
    // por el que Caminas) siguen colocando árboles sueltos. Es FUNCIÓN DE LA CELDA (face+nivel), no
    // del jugador → cualquier jugador ve la misma masa en el mismo sitio, y su estado (destruible,
    // seed = celda) se sincroniza. Nada autorado.
    const float kClumpMinCellM = 40.0f;
    const int clumpLvlMax = std::max(0, std::min(28,
        (int)std::lround(std::log2(kFaceArc / (double)kClumpMinCellM))));

    // NIVEL de celda por banda (la identidad con que cuantiza cada uno). Sirve para el crossfade
    // entre bandas: solo se funden las de nivel DISTINTO (misma rejilla = mismo contenido, corte
    // seco y no se nota); también para no fundir dos bandas que comparten nivel al estirar anillos.
    std::vector<int> bandLvl(params.lods.size());
    for (size_t bi = 0; bi < params.lods.size(); ++bi)
        bandLvl[bi] = std::max(0, std::min(28,
            (int)std::lround(std::log2(kFaceArc / (double)params.lods[bi].cellM))));

    // ¿Alguna capa usa `zones` o la condición `when`? Si ninguna, NO se muestrean el zoneMap y el
    // material por celda (2 muestreos + el match por celda): es el grueso del coste del pase en
    // la tabla por defecto (~61k celdas).
    bool needZone  = false;
    bool needLayer = false;
    bool needBiome = stats != nullptr;   // el diagnóstico cuenta por bioma aunque nadie lo pida
    for (const auto& L : table.layers) {
        if (L.usesZoneAnywhere())  needZone  = true;
        if (L.usesLayerAnywhere()) needLayer = true;
        if (L.usesBiomeAnywhere()) needBiome = true;
    }

    std::unordered_set<uint64_t> seenCells;

    // ⚠️ LAS BANDAS SON ANULARES. Antes cada una recorría su radio ENTERO desde el centro y el
    // deduplicado era POR BANDA (`cellKey ^ bi`), así que el mismo sitio recibía un prop de la banda
    // 0, otro de la 1 y otro de la 2: en los primeros 1000 m se apilaban TRES conjuntos de props
    // unos encima de otros. Cada banda cubre ahora solo lo que la anterior no alcanza.
    //
    // ⚠️ EL CORTE ERA DE CHEBYSHEV (max(|x|,|y|)) Y SE VEIA EL CUADRADO. Andoni: "se ve como hay un
    // LOD cuadrado para maximizar el render de props en ese cuadrado". Literal: con Chebyshev cada
    // banda barre un CUADRADO de semilado `radiusM`, asi que el borde exterior de la ultima banda es
    // un cuadrado y en las esquinas los props llegan `sqrt(2)` mas lejos que de frente.
    //
    // El comentario anterior defendia Chebyshev diciendo que con un corte circular "quedarian las
    // esquinas del cuadrado interior sin cubrir". Eso solo pasa si se mezclan metricas: si el corte
    // interior es circular y el exterior cuadrado, si queda un anillo de huecos. Con las DOS
    // euclideas cada banda es una CORONA y encajan sin hueco ni solape, que es lo que hay ahora.
    //
    // De rebote sale mas barato: un circulo es el 78,5% del cuadrado que lo contiene, asi que se
    // enumeran ~21% menos celdas — y la parte cara del scatter es justo muestrear la celda.
    // ── EL CUERPO DE UNA CELDA (ecología, sorteo entre capas, emisión) ──────────────────────────
    // Lo usan los dos recorridos: el de BANDAS (`Legacy`, el de siempre) y el ANIDADO por píxeles (`Nested`: siempre
    // celdas finas, con su `rank`).
    // Devuelve true = tope `maxProps` alcanzado (parar).
    enum class CellMode { Legacy, Nested };
    auto visitCell = [&](Tools::PlanetFace face, int lvl, double cells, int gi, int gj, float cell,
                         float d, float siteFade, float rad, CellMode mode, int rank = 0) -> bool {
                const uint8_t tagKind = mode == CellMode::Nested ? 1 : 0;
                const uint32_t hc = PG::hash32(PG::hash32(PG::hash32(PG::hash32(
                    params.seed ^ (uint32_t)face) ^ (uint32_t)lvl) ^ (uint32_t)gi) ^ (uint32_t)gj);

                // Centro de la celda + jitter DENTRO de ella, en coordenadas de la cara: asi el
                // desplazamiento es una fraccion de celda de verdad, no de un cubo que la corta.
                const double cw = 2.0 / cells;            // ancho de celda en (lx,ly)
                const double jx = (double)PG::WhiteNode::hashFloat((int)hc, 1, 0, params.seed) - 0.5;
                const double jy = (double)PG::WhiteNode::hashFloat((int)hc, 2, 0, params.seed) - 0.5;
                const double clx = -1.0 + ((double)gi + 0.5 + jx * 0.7) * cw;
                const double cly = -1.0 + ((double)gj + 0.5 + jy * 0.7) * cw;
                const glm::vec3 dir = glm::vec3(Terrain::cubeFaceToDir(face, clx, cly));

                // Cota de seguridad: no rellenar el buffer si hay demasiado (LOD bajo / planeta raro).
                if ((int)out.size() >= params.maxProps) return true;

                // Ecología/pendiente locales → ¿cuánto cumple la capa? 0 = fuera de su territorio.
                // La cota del suelo se muestrea UNA vez y se reusa para la pendiente y para asentar el prop.
                const Planet::FieldSample fs = field.sampleAt(dir);
                const float hM    = field.heightAt(dir);         // cota del suelo (m), precisión exacta
                // CUÁNTA AGUA HAY ENCIMA (m; negativa = altura sobre el agua), del mar o de un lago. Cada capa dice cuánta aguanta
                // (`waterMaxM`): un árbol se ahoga, un junco no, la roca va en el lecho. Hasta el 23-12 solo se miraba el mar.
                const float depthM = field.waterLevelAt(dir) - hM;
                const float slope = sphereSlopeWithHeightAt(field, dir, R, hM);
                // Lo construido encima (vía, plaza, cimiento): multiplica a TODAS las capas, como en la cubierta GPU.
                const float fertility = field.surfaceFertilityAt(dir);
                // Zona del zoneMap en esta celda (NO depende de la capa): se muestrea UNA vez y las
                // capas con `zones` declaradas la filtran. Vacío = planeta sin mapa de zonas.
                const std::string zone  = needZone ? field.zoneAt(dir) : std::string{};
                // Material del terreno en la celda: alimenta la condición booleana `when` de cada capa.
                const std::string layer = needLayer ? field.layerAt(dir) : std::string{};
                // Bioma de la celda: de lo YA muestreado (clima, cota, pendiente), sin ir al campo.
                const Planet::Biome biome = needBiome
                    ? Planet::classifyBiome(Planet::BiomeSample{fs.tempC, fs.humidity, hM, slope}) : Planet::Biome::COUNT;
                const std::string biomeK = needBiome ? std::string(Planet::biomeKey(biome)) : std::string{};

                // Lo que el terreno DA aquí, para poder contrastarlo con lo que las bandas PIDEN.
                if (stats) {
                    ++stats->cells;
                    stats->humLo   = std::min(stats->humLo,   fs.humidity);
                    stats->humHi   = std::max(stats->humHi,   fs.humidity);
                    stats->tempLo  = std::min(stats->tempLo,  fs.tempC);
                    stats->tempHi  = std::max(stats->tempHi,  fs.tempC);
                    stats->slopeLo = std::min(stats->slopeLo, slope);
                    stats->slopeHi = std::max(stats->slopeHi, slope);
                    if (biome != Planet::Biome::COUNT) ++stats->cellsByBiome[(int)biome];
                }

                // ── SORTEO ENTRE CAPAS, NO "LA PRIMERA QUE ACEPTA" ───────────────────────────────
                // Antes la celda era de la primera capa de la tabla que pasara sus bandas (`break`):
                // roca y árbol no podían convivir en el mismo territorio, sólo vetarse por orden.
                //
                // Dos clases de capa, por `claimRadius`:
                //   · EXCLUSIVAS (claimRadius > 0: árbol, roca): ocupan sitio. Cada una da un
                //     PESO = densidad × coverage × mancha; la celda se ocupa con probabilidad
                //     max(peso) y, si se ocupa, la capa sale sorteada proporcional a su peso.
                //   · LIBRES (claimRadius == 0: hierba, arbusto, líquen): sotobosque. Tiran su propio
                //     dado, independientes de las exclusivas y entre sí. Sin esto, meter hierba
                //     quitaba árboles: la hierba entraba en el sorteo y se llevaba el 60 % de las celdas.
                // Todo por hash de celda: mismo sitio, mismo resultado.
                constexpr int kMaxL = PropLayerTable::kMaxLayers;
                float       w[kMaxL];
                std::string protoOf[kMaxL];
                float total = 0.0f, wmax = 0.0f;
                const int nL = std::min((int)table.layers.size(), kMaxL);
                for (int li = 0; li < nL; ++li) {
                    w[li] = 0.0f;
                    const PropLayer& L = table.layers[li];
                    if (L.mesh.empty()) continue;                 // capa informativa: no instala
                    if (!params.layerOwned.empty() &&
                        ((size_t)li >= params.layerOwned.size() || !params.layerOwned[(size_t)li])) continue;   // de otro sistema
                    if (L.maxDistM > 0.0f && rad > L.maxDistM) continue;   // fuera de su alcance
                    if (stats) ++stats->offered[(size_t)li];
                    if (!L.livesUnder(depthM)) {                  // se ahoga
                        if (stats) ++stats->noSubmerged[(size_t)li];
                        continue;
                    }
                    const float mapD = L.densityMap.empty() ? 1.0f
                                                            : field.mapDensityAt(dir, L.densityMap);
                    // El bioma que VE esta capa: el clasificado, o el bosque pintado si el mapa manda.
                    const std::string bk = L.biomeFor(biomeK, mapD, fs.tempC);
                    const float cov  = L.coverage(fs, slope, mapD, zone, layer, bk);
                    if (cov <= 0.0f) {
                        if (stats) {
                            ++stats->noCoverage[(size_t)li];
                            const uint32_t m = L.coverageFailMask(fs, slope, mapD, zone, layer, bk);
                            if (m & PropLayer::FAIL_ZONE)  ++stats->failZone[(size_t)li];
                            if (m & PropLayer::FAIL_WHEN)  ++stats->failWhen[(size_t)li];
                            if (m & PropLayer::FAIL_HUM)   ++stats->failHum[(size_t)li];
                            if (m & PropLayer::FAIL_TEMP)  ++stats->failTemp[(size_t)li];
                            if (m & PropLayer::FAIL_SLOPE) ++stats->failSlope[(size_t)li];
                            if (m & PropLayer::FAIL_MAP)   ++stats->failMap[(size_t)li];
                        }
                        continue;
                    }
                    // QUÉ iría aquí: la variante (por bioma/material/zona) y su semilla, por hash de
                    // celda. Sin variante elegible la capa no entra en el sorteo de esta celda.
                    protoOf[li] = L.pickPrototype(layer, zone, bk,
                        PG::WhiteNode::hashFloat((int)hc, 600 + li, 0, params.seed),
                        PG::WhiteNode::hashFloat((int)hc, 700 + li, 0, params.seed));
                    if (protoOf[li].empty()) { if (stats) ++stats->noVariant[(size_t)li]; continue; }
                    w[li] = L.density * cov * L.clumpFactor(dir, R, params.seed, li) * siteFade * fertility;
                    if (w[li] <= 0.0f) { w[li] = 0.0f; if (stats) ++stats->noDensity[(size_t)li]; continue; }
                    if (L.claimRadius <= 0.0f) continue;          // libre: su dado va aparte
                    total += w[li];
                    wmax = std::max(wmax, w[li]);
                }

                // Emisor común: `perCell` instancias de la capa `li` en esta celda. La primera en el
                // punto muestreado (con su cota exacta); las demás con otro jitter dentro de la MISMA
                // celda y la cota de la primera (a 12 m la diferencia es la del quad; la hierba no la
                // nota y así no se paga otro muestreo).
                auto emit = [&](int li) {
                    const PropLayer& L = table.layers[li];
                    // LA MASA DE LEJANÍA TIENE QUE CABER: mide 40-120 m y el suelo se miró en su centro, así que tapaba la calle
                    // y las casas de al lado (22-12). Se encoge hasta lo construido más cercano; si ahí no cabe, no va.
                    const bool asClump = mode == CellMode::Legacy && lvl <= clumpLvlMax && shouldClumpFar(protoOf[li]);
                    float clumpScale = 0.0f;
                    if (asClump) {
                        clumpScale = (cell * (0.55f + 0.30f * PG::WhiteNode::hashFloat((int)hc, 301 + li, 0, params.seed)))
                                     / PG::kClumpFootprintM;
                        const float reach = clumpScale * PG::kClumpFootprintM * PG::kClumpReach;
                        const float room  = field.freeRadiusAt(dir, reach) / reach;
                        if (room < 0.15f) { if (stats) ++stats->noDensity[(size_t)li]; return; }
                        clumpScale *= std::min(room, 1.0f);
                    }
                    if (stats) {
                        ++stats->placed[(size_t)li];
                        if (biome != Planet::Biome::COUNT)
                            ++stats->placedByBiome[(size_t)li * (size_t)Planet::Biome::COUNT + (size_t)biome];
                    }
                    const int nInst = std::max(1, (int)std::lround(L.perCell));
                    // CÚMULO de lejanía: la capa YA pasó la ecología (coverage + variante + sorteo);
                    // si la celda es gruesa (nivel del cubo ≤ clumpLvlMax) se instala UNA MASA por
                    // celda en vez de los individuos — cualquier forma de la capa: el bake hornea
                    // el cúmulo según su tipo (bosque, pedregal; la de hierba es decorativa,
                    // sin collider). La escala hace que el footprint nominal del bake
                    // (kClumpFootprintM=30) cubra ~0,7×celda → masa aplanada por construcción. El
                    // kind (forma), la escala y el tinte salen del hash de la celda: mismo sitio,
                    // mismo mundo → REPRODUCIBLE entre jugadores, y con estado destruible (un golpe
                    // tumba la masa, seed = hc).
                    if (asClump) {
                        const uint32_t hk = PG::hash32(hc ^ (uint32_t)(li * 0x9E3779B1u) ^ params.seed);
                        ScatteredProp pr;
                        pr.mesh       = clumpProtoName(protoOf[li], (int)(hk % (uint32_t)kClumpKinds));
                        pr.layerIndex = li;
                        pr.dir        = dir;
                        pr.heightM    = hM;
                        pr.cellSeed   = hc;
                        pr.scale      = clumpScale;
                        const float tv = PG::WhiteNode::hashFloat((int)hc, 400 + li, 0, params.seed);
                        pr.tint = glm::vec3(0.85f + 0.30f * tv);
                        pr.state = 0;
                        // APOYADA EN LA LADERA, no en la vertical: la masa es un disco de 40-120 m;
                        // en vertical sobre una ladera la mitad de arriba se enterraba y la de abajo
                        // flotaba → lo que asomaba era MEDIO disco ("semicírculos"), uno por celda
                        // de la rejilla (escalones). Pendiente medida a la escala de la masa (medio
                        // ancho), 2 lecturas más por celda gruesa. Ver
                        // docs/history/2026-12-05-far-clumps-on-slopes.md
                        pr.up = sphereGroundNormalAt(field, dir, R, hM,
                                                     0.5f * pr.scale * PG::kClumpFootprintM);
                        pr.lodKind = tagKind; pr.lodLevel = (uint8_t)rank;
                        out.push_back(pr);
                        return;
                    }
                    for (int k = 0; k < nInst; ++k) {
                        const uint32_t hk = (k == 0) ? hc : PG::hash32(hc ^ (uint32_t)(k * 0x9E3779B9u) ^ (uint32_t)(li * 0x85EBCA6Bu));
                        glm::vec3 dk = dir;
                        if (k > 0) {
                            const double kx = (double)PG::WhiteNode::hashFloat((int)hk, 1, 0, params.seed) - 0.5;
                            const double ky = (double)PG::WhiteNode::hashFloat((int)hk, 2, 0, params.seed) - 0.5;
                            dk = glm::vec3(Terrain::cubeFaceToDir(face, -1.0 + ((double)gi + 0.5 + kx * 0.9) * cw,
                                                                       -1.0 + ((double)gj + 0.5 + ky * 0.9) * cw));
                        }
                        ScatteredProp pr;
                        pr.mesh       = protoOf[li];
                        pr.layerIndex = li;
                        pr.dir        = dk;
                        pr.heightM    = hM;
                        pr.cellSeed   = hk;
                        pr.scale      = L.scaleMin + (L.scaleMax - L.scaleMin) *
                                        PG::WhiteNode::hashFloat((int)hk, 300 + li, 0, params.seed);
                        if (!field.fitsAt(dk, hM, pr.mesh, pr.scale)) continue;
                        // Tinte determinista por celda (variedad de color sin geometría nueva).
                        const float tv = PG::WhiteNode::hashFloat((int)hk, 400 + li, 0, params.seed);
                        pr.tint = glm::vec3(0.85f + 0.30f * tv);
                        pr.state = 0;
                        pr.lodKind = tagKind; pr.lodLevel = (uint8_t)rank;
                        out.push_back(pr);
                    }
                };

                // Capas LIBRES: dado propio, independiente (f(celda, seed), como las exclusivas).
                for (int li = 0; li < nL; ++li) {
                    if (w[li] <= 0.0f || table.layers[li].claimRadius > 0.0f) continue;
                    const float rf = PG::WhiteNode::hashFloat((int)hc, 250 + li, 0, params.seed);
                    if (rf > w[li]) { if (stats) ++stats->noDensity[(size_t)li]; continue; }
                    emit(li);
                    if ((int)out.size() >= params.maxProps) return true;
                }
                if (total <= 0.0f) return false;

                // Capas EXCLUSIVAS: ¿se ocupa la celda? Dado contra el peso MAYOR (una capa sola
                // conserva su densidad). ¿Qué capa? Proporcional al peso.
                const float r = PG::WhiteNode::hashFloat((int)hc, 200, 0, params.seed);
                if (r > wmax) {
                    if (stats) for (int li = 0; li < nL; ++li)
                        if (w[li] > 0.0f && table.layers[li].claimRadius > 0.0f) ++stats->noDensity[(size_t)li];
                    return false;
                }
                int li = -1;
                {
                    const float pick = PG::WhiteNode::hashFloat((int)hc, 201, 0, params.seed) * total;
                    float acc = 0.0f;
                    for (int k = 0; k < nL; ++k) {
                        if (w[k] <= 0.0f || table.layers[k].claimRadius <= 0.0f) continue;
                        acc += w[k];
                        if (pick < acc || li < 0) li = k;
                        if (pick < acc) break;
                    }
                }
                if (li < 0) return false;
                if (stats) for (int k = 0; k < nL; ++k)
                    if (k != li && w[k] > 0.0f && table.layers[k].claimRadius > 0.0f) ++stats->noDensity[(size_t)k];
                emit(li);
                if ((int)out.size() >= params.maxProps) return true;
                return false;
    };

    // ── SCATTER ANIDADO POR PÍXELES (ver `PropPixelLod`) ───────────────────────────────────────
    if (params.pixelLod.pixPerRad > 0.0f && !params.lods.empty()) {
        const PropNestedLod nl = propNestedLod(params.pixelLod, R, params.lods[0].cellM);
        const double margin = (double)params.pixelLod.marginM;
        const glm::dvec3 groundCam = planetC + glm::dvec3(dirCam) * R;
        // El peso sale de la distancia 3D, nunca menor que la horizontal con que se decide aquí: se emite de más, no de menos.
        const double cellsF = (double)(1u << nl.lFine);
        const float  cellF  = (float)(kFaceArc / cellsF);
        // Qué hijo (0..3) representa a un nodo: del mundo (semilla, cara, nodo), no de la cámara.
        auto repChild = [&](Tools::PlanetFace face, int lvl, int gi, int gj) -> int {
            return (int)(PG::hash32(PG::hash32(PG::hash32(PG::hash32(params.seed ^ 0x5CA1AB1Eu ^ (uint32_t)face) ^ (uint32_t)lvl)
                                               ^ (uint32_t)gi) ^ (uint32_t)gj) >> 13) & 3;
        };
        // Quadtree de la cara desde `lTop`. Cada nodo que NO es el representante de su padre estrena rango: su celda fina
        // sale con el nivel del nodo. El que sí lo es ya salió con uno más grueso, y solo se abre.
        struct Node { Tools::PlanetFace face; int lvl, gi, gj; bool done; };
        std::vector<Node> stack;
        {
            const int    lvl   = nl.lTop;
            const double cells = (double)(1u << lvl);
            const float  cellM = (float)(kFaceArc / cells);
            const float  radC  = nl.range + (float)margin + cellM;
            const float  step  = cellM * 0.5f;
            const int    n     = (int)std::ceil(radC / step);
            std::unordered_set<uint64_t> seenTop;
            for (int j = -n; j <= n; ++j) {
                for (int i = -n; i <= n; ++i) {
                    const float cx = (float)i * step, cy = (float)j * step;
                    if (cx * cx + cy * cy >= radC * radC) continue;
                    const glm::dvec3 wp = groundCam + glm::dvec3(Td) * (double)cx + glm::dvec3(Bd) * (double)cy;
                    Tools::PlanetFace face; double lx = 0.0, ly = 0.0;
                    Terrain::dirToCubeFaceClosed(glm::normalize(wp - planetC), face, lx, ly);
                    const int gi = (int)std::floor((lx * 0.5 + 0.5) * cells);
                    const int gj = (int)std::floor((ly * 0.5 + 0.5) * cells);
                    if (gi < 0 || gj < 0 || gi >= (int)cells || gj >= (int)cells) continue;
                    const uint64_t key = ((uint64_t)face << 60) ^ ((uint64_t)(uint32_t)gi << 27) ^ (uint64_t)(uint32_t)gj;
                    if (seenTop.insert(key).second) stack.push_back({ face, lvl, gi, gj, false });
                }
            }
        }
        while (!stack.empty()) {
            const Node nd = stack.back();
            stack.pop_back();
            const double cells = (double)(1u << nd.lvl);
            const double cw    = 2.0 / cells;
            const double cellM = kFaceArc / cells;
            const glm::dvec3 cdir = Terrain::cubeFaceToDir(nd.face, -1.0 + ((double)nd.gi + 0.5) * cw,
                                                                     -1.0 + ((double)nd.gj + 0.5) * cw);
            const double dc = glm::length(planetC + cdir * R - groundCam);
            const double dN = std::max(1.0, dc - cellM * 0.75 - margin);   // medio lado × holgura de la deformación de la cara
            if (dN > (double)nl.range) continue;    // fuera del alcance
            if (!nd.done && dN < nl.goneM(nd.lvl)) {
                int gi = nd.gi, gj = nd.gj;
                for (int l = nd.lvl; l < nl.lFine; ++l) {
                    const int c = repChild(nd.face, l, gi, gj);
                    gi = gi * 2 + (c & 1); gj = gj * 2 + (c >> 1);
                }
                if (visitCell(nd.face, nl.lFine, cellsF, gi, gj, cellF, (float)dc, 1.0f, (float)dc, CellMode::Nested, nd.lvl)) return out;
            }
            if (nd.lvl < nl.lFine && dN < nl.goneM(nd.lvl + 1)) {
                const int rep = repChild(nd.face, nd.lvl, nd.gi, nd.gj);
                for (int c = 0; c < 4; ++c)
                    stack.push_back({ nd.face, nd.lvl + 1, nd.gi * 2 + (c & 1), nd.gj * 2 + (c >> 1), c == rep });
            }
        }
        return out;
    }

    float prevRad = 0.0f;
    for (size_t bi = 0; bi < params.lods.size(); ++bi) {
        const PropScatterLod& lod = params.lods[bi];
        const float cell  = lod.cellM;
        const float rad   = lod.radiusM;
        // ── ⚠️ SE ENUMERA AL DOBLE DE FINO QUE LA CELDA, Y NO ES DERROCHE: ES LO QUE LO HACE ESTABLE.
        //
        // Aqui habia UN punto por celda, y eso es un aliasing de libro: la rejilla de enumeracion va
        // anclada a la CAMARA y la cuantizacion va a la rejilla del MUNDO, las dos con el mismo paso.
        // Dos rejillas iguales desplazadas una fraccion arbitraria —donde este el jugador— no se
        // corresponden una a una: hay celdas del mundo que no reciben ningun punto (y su prop
        // desaparece) y otras que reciben dos (se deduplican). Al caminar cambia cuales.
        //
        // Medido con `prop_scatter_stability`, andando 5 m: **desaparecia el 15,9% de los props de
        // los primeros 900 m**. No era el borde de banda, era en todas partes.
        //
        // Un cuadrado de lado `cell` SIEMPRE contiene al menos un punto de una rejilla de paso
        // `cell/2`, asi que con esto ninguna celda del mundo se queda sin visitar. Cuesta 4x puntos
        // de enumeracion, pero el trabajo caro (muestrear el campo) va DESPUES del deduplicado, asi
        // que se paga en la parte barata. Medido: **15,9% -> 3,2%** de props perdidos al andar 5 m.
        //
        // ⚠️ EL 3% QUE QUEDA ES ESTRUCTURAL Y NO SE ARREGLA SOBREMUESTREANDO MAS. La celda del mundo
        // es un CUBO de una rejilla 3D, y lo que se recorre es la SUPERFICIE de una esfera: la
        // interseccion de un cubo con la esfera tiene area muy variable —casi cero cuando la esfera
        // roza una esquina— y esas celdas diminutas se saltan aunque afines el paso. Es el
        // cuantizador equivocado para una esfera.
        //
        // Lo correcto es direccionar los props por la parametrizacion de CARA DE CUBO del planeta
        // (`face,level,i,j`, la misma que los nodos del terreno): celdas de area pareja, enumeracion
        // exacta recorriendo enteros, e identidad que no depende de donde este la camara. Es el
        // "sistema propio con enlace al del planeta" — y ahora hay medida que lo justifica.
        const float step  = cell * 0.5f;
        const int   n     = (int)std::ceil(rad / step);

        // ── ⚠️ LA CELDA ES DE LA CARA DEL CUBO DEL PLANETA, NO DE UNA REJILLA CUBICA 3D ──────────
        //
        // Antes se cuantizaba con `floor(posicionEnLaEsfera / cell)` sobre una rejilla cubica de 3D.
        // Ese es el cuantizador equivocado para una superficie esferica: la interseccion de un cubo
        // con la esfera tiene area MUY variable —casi cero cuando la esfera roza una esquina del
        // cubo— y esas celdas diminutas se saltaban en la enumeracion aunque se afinara el paso. Es
        // lo que dejaba un 3% de props parpadeando al caminar despues de arreglar el aliasing.
        //
        // Ahora la celda es `(cara, nivel, i, j)` de la misma parametrizacion que usan los nodos del
        // terreno: celdas de area pareja, identidad que no depende de donde este la camara, y la
        // enumeracion solo tiene que ACERTAR la celda, no adivinar su tamaño.
        //
        // El nivel sale del `cellM` que pide la banda: una cara abarca `pi/2` de arco, asi que al
        // nivel L la celda mide `R*(pi/2)/2^L`. Se redondea al nivel mas cercano — el `cellM` de la
        // configuracion es un objetivo, no un contrato.
        const double faceArc = kFaceArc;
        const int    lvl     = std::max(0, std::min(28,
                                   (int)std::lround(std::log2(faceArc / (double)cell))));
        const double cells   = (double)(1u << lvl);      // celdas por lado de cara
        const float inner = prevRad;      // lo que ya cubre la banda anterior
        prevRad = rad;

        // ── CROSSFADE ENTRE BANDAS (borde compartido) ─────────────────────────────
        // El fundido viejo apagaba las DOS bandas a la vez en el borde → un ARO casi
        // vacío ("el claro") y las masas haciendo "pop" al cruzar. Ahora: la banda de
        // NIVEL distinto empieza a enumerar `f` metros ANTES de `inner` y entra con
        // rampa 0→1 mientras la anterior agota la suya 1→0 → la densidad suma ~constante
        // y la morfología cruza de árboles sueltos a masa sin hueco. Si la siguiente
        // banda comparte nivel, corte seco (es la misma rejilla, el contenido encaja).
        const bool isLast   = (bi + 1 == params.lods.size());
        const bool change   = (bi > 0) && bandLvl[bi] != bandLvl[bi - 1];
        const bool nextChng = !isLast && bandLvl[bi + 1] != bandLvl[bi];
        const float innerTo = change ? std::max(0.0f, inner - std::max(params.fadeInM, 1.0f))
                                     : inner;

        for (int j = -n; j <= n; ++j) {
            for (int i = -n; i <= n; ++i) {
                // Corona euclidea: dentro de ESTA banda y fuera de la anterior. El corte exterior
                // es lo que quita el cuadrado; el interior evita apilar un prop sobre otro.
                float d = 0.0f, siteFade = 1.0f;
                {
                    const float cx = (float)i * step, cy = (float)j * step;
                    d = std::sqrt(cx * cx + cy * cy);
                    if (d >= rad) continue;                  // fuera del alcance de la banda
                    if (inner > 0.0f && d < innerTo) continue; // ya la sembro (o la solapa) la banda anterior
                    // ── CROSSFADE: un borde se "apaga" solo si el vecino lo "enciende" ──
                    // edgeT (exterior) rampa 1→0 sobre los últimos `fadeInM` m; innerT
                    // (interior de la banda siguiente, que ya solapa ese trecho) rampa
                    // 0→1 sobre lo mismo. Las dos rampas lineales se compensan → la
                    // densidad NO cae a cero en el borde (antes caía: aro vacío). Solo el
                    // borde de la ÚLTIMA banda agota de verdad (ahí el mundo acaba) y las
                    // bandas que no cambian de nivel cortan en seco (misma rejilla).
                    if (params.fadeInM > 0.0f) {
                        const float f = std::max(params.fadeInM, 1.0f);
                        const float edgeT  = (isLast || nextChng)
                                           ? std::max(0.0f, std::min(1.0f, (rad - d) / f)) : 1.0f;
                        const float innerT = change
                                           ? std::max(0.0f, std::min(1.0f, (d - innerTo) / f)) : 1.0f;
                        siteFade = edgeT * innerT;
                    }
                }
                // Punto de la rejilla tangente (solo ENUMERA qué zona cubrir).
                const glm::dvec3 wp = planetC + glm::dvec3(dirCam) * R
                                    + glm::dvec3(Td) * (double)(i * step)
                                    + glm::dvec3(Bd) * (double)(j * step);
                // CELDA DEL PLANETA: (cara, nivel, i, j). La identidad de un prop sale SOLO de eso
                // y de la semilla — ni de la camara, ni de la banda, ni del paso de enumeracion.
                Tools::PlanetFace face; double lx = 0.0, ly = 0.0;
                Terrain::dirToCubeFaceClosed(glm::normalize(wp - planetC), face, lx, ly);
                const int gi = (int)std::floor((lx * 0.5 + 0.5) * cells);
                const int gj = (int)std::floor((ly * 0.5 + 0.5) * cells);
                if (gi < 0 || gj < 0 || gi >= (int)cells || gj >= (int)cells) continue;
                // ⚠️ La clave lleva el NIVEL, no el indice de banda. Con `bi` dentro, el mismo sitio
                // del mundo visto desde dos bandas distintas daba dos props apilados; con el nivel,
                // dos bandas que compartieran nivel comparten celda, que es lo correcto.
                const uint64_t cellKey = ((uint64_t)face << 60) ^ ((uint64_t)lvl << 54)
                                       ^ ((uint64_t)(uint32_t)gi << 27) ^ (uint64_t)(uint32_t)gj;
                if (!seenCells.insert(cellKey).second) continue;

                if (visitCell(face, lvl, cells, gi, gj, cell, d, siteFade, rad, CellMode::Legacy)) return out;
            }
        }
    }
    return out;
}

} // namespace Haruka::World::Props
