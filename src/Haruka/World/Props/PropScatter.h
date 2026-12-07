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
#include "Haruka/World/Props/MassBurst.h"        // kMassMaxCount: el brote de la capa masiva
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
    /// Distribución por mapa [0,1] en la dirección (1 = sin mapa de distribución).
    virtual float mapDensityAt(const glm::vec3& dir, const std::string& mapPath) const { return 1.0f; }
    /// Zona del zoneMap en la dirección: nombre del material asignado (vacío = sin zona/mapa).
    virtual std::string zoneAt(const glm::vec3& dir) const { return {}; }
    /// MATERIAL del terreno en la dirección (p.ej. "sand", "forest"). Distinto de la zona nombrada.
    virtual std::string layerAt(const glm::vec3& dir) const { return {}; }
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
 *  Por qué: las bandas iban con la cámara y se re-sembraban cada ~30 m; en su borde las celdas
 *  cambiaban de golpe de sueltos a masa (arcos alrededor del jugador: "semicírculos", props que
 *  aparecen). Aquí el NIVEL de cada celda sale de cuántos píxeles ocupa:
 *   · INDIVIDUOS en las celdas finas (`lods[0].cellM`) mientras una celda fina mida ≥ `indPx` px;
 *   · más allá, UNA MASA por nodo del quadtree de la cara del cubo, al nivel cuya celda mide
 *     ~`clumpPx` px. Padre e hijos se reparten el peso (tienda 1 − |t − L|).
 *  La CPU emite un SUPERCONJUNTO (con `marginM` por lo que se mueve la cámara hasta la próxima
 *  re-siembra) y la GPU pesa cada instancia con la distancia del frame (`lib/instance_lod.glsl`).
 *  Ver docs/history/2026-12-05-props-nested-pixel-lod.md */
struct PropPixelLod {
    float pixPerRad = 0.0f;    ///< píxeles por radián de la vista (alto / (2·tan(fovY/2))); 0 = bandas
    float clumpPx   = 40.0f;   ///< lado en px de la celda de una masa
    float indPx     = 15.0f;   ///< lado en px de la celda fina por debajo del cual los sueltos se funden
    float marginM   = 120.0f;  ///< lo que puede moverse la cámara antes de la siguiente re-siembra
    float rangeM    = 6000.0f; ///< alcance (la GPU funde el último 10 %)
};

/** @brief Lo que comparten CPU (qué emitir) y GPU (cuánto pesa): t(d) = k − log2(d) es el nivel
 *  continuo que pide la distancia d. Una sola receta, o lo emitido y lo pesado no casarían. */
struct PropNestedLod {
    double k = 0.0;            ///< t(d) = k − log2(d)
    float  ind0 = 0.0f, ind1 = 0.0f;   ///< sueltos enteros antes de ind0, fuera tras ind1 (m)
    float  range = 0.0f;
    int    lFine = 0, lTop = 0, lMax = 0;   ///< nivel de los sueltos · masa más gruesa · masa más fina
    double t(double d) const { return k - std::log2(std::max(d, 1.0)); }
};
inline PropNestedLod propNestedLod(const PropPixelLod& p, double radius, float fineCellM) {
    PropNestedLod n;
    const double faceArc = radius * 1.5707963267948966;
    n.lFine = std::max(1, std::min(28, (int)std::lround(std::log2(faceArc / (double)fineCellM))));
    const double fineM = faceArc / (double)(1u << n.lFine);
    n.k = std::log2(faceArc * (double)p.pixPerRad / (double)p.clumpPx);
    const double dInd = fineM * (double)p.pixPerRad / (double)p.indPx;
    n.ind0  = (float)(0.75 * dInd);
    n.ind1  = (float)(1.25 * dInd);
    n.range = p.rangeM;
    n.lMax = std::max(0, std::min(n.lFine - 1, (int)std::ceil(n.t(n.ind0))));
    n.lTop = std::max(0, std::min(n.lMax, (int)std::floor(n.t(p.rangeM))));
    return n;
}

/** @brief Peso 0..1 de una instancia del scatter anidado a la distancia `d`: GEMELO de
 *  `harukaInstanceLodFade` (lib/instance_lod.glsl). Lo usan los tests; si uno cambia, el otro. */
inline float propNestedWeight(const PropNestedLod& n, int kind, int level, double d) {
    if (kind == 0 || n.k <= 0.0) return 1.0f;
    const double e = std::clamp((d - n.ind0) / std::max(1e-6, (double)(n.ind1 - n.ind0)), 0.0, 1.0);
    const double ind = e * e * (3.0 - 2.0 * e);   // smoothstep
    double a;
    if (kind == 1) a = 1.0 - ind;
    else {
        const double t = std::clamp(n.t(d), (double)n.lTop, (double)n.lMax);
        a = std::clamp(1.0 - std::abs(t - (double)level), 0.0, 1.0) * ind;
    }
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
    double   radius  = 6371000.0;///< radio del planeta (m) — convierte m locales en arco
    int      maxProps = 200000;  ///< cota de seguridad de instancias por scatter
/// Fundido de densidad (m) en los bordes de banda. 0 = corte seco historico (el circulo donde
    /// los props acaban). >0 suaviza el borde exterior (la densidad agota) y el paso entre bandas
    /// (la fina agota y la siguiente entra), para que no se vean "anillos". El resto de llamadas
    /// con el default no cambian: solo PropSystem lo enciende.
    float fadeInM = 0.0f;
    /// Scatter ANIDADO por píxeles (`pixPerRad` > 0): sustituye a las bandas (`lods[0]` da la celda fina).
    PropPixelLod pixelLod;
    /// ── PRIMER PLANO DE HIERBA (dentro del instancing de props) ──────────────────────────────
    /// La capa libre de HIERBA (`isGrassProp`, claimRadius == 0) multiplica su `perCell` hasta
    /// `grassNearMul` x dentro de `grassNearM` m de la camara, y vuelve a x1 tras `grassNearFadeM`
    /// m mas; el multiplicador sube TAMBIEN su probabilidad de ganar la celda (mas celdas herbosas
    /// cerca, no solo mas matas en las mismas). Con 0 o 1 queda el scatter historico (los tests no
    /// cambian); PropSystem lo enciende: la hierba densa que ANTES generaba el `GrassRenderer` con
    /// su pase de GPU aparte sale de aqui — el mismo instancing, mas barato, y aplanable como estado
    /// de props (`flattenNear`). Otras capas libres (arbusto, liquen) no se disparan. Solo sotobosque
    /// de hierba: su recuento puede depender de donde esta la camara; las exclusivas (arbol/roca/
    /// casa) siguen siendo f(celda, seed).
    float grassNearM     = 0.0f;
    float grassNearMul   = 1.0f;
    float grassNearFadeM = 80.0f;
    /// ── CAPA MASIVA (`MassBurst.h`) ──────────────────────────────────────────────────────────────
    /// true = toda capa evaluada emite UN brote por celda (`burst` = cuántas matas) en vez de N
    /// instancias (los cúmulos de lejanía siguen siendo uno por celda). Lo enciende `GrassSystem`. false = el scatter histórico, mata a mata (los
    /// tests del scatter cuentan instancias y no cambian). PropSystem lo enciende.
    bool  massBursts     = false;
    /// ── DE QUIÉN ES CADA CAPA ────────────────────────────────────────────────────────────────────
    /// Por ÍNDICE de capa: 1 = este scatter la evalúa, 0 = la salta (vacío = todas). Así dos
    /// sistemas (`PropSystem` y `GrassSystem`) se reparten la tabla sin tocarla: los hashes usan el
    /// índice de la capa como sal, y filtrar la tabla los cambiaría. Una capa saltada pesa 0, que es
    /// lo mismo que si no aceptara la celda, y las libres tiran su dado aparte: la unión de los dos
    /// scatters es EXACTAMENTE el scatter de toda la tabla (lo fija `mass_scatter_equivalence`).
    std::vector<uint8_t> layerOwned;
};

/** @brief ¿Pertenece esta capa a la CAPA MASIVA (`GrassSystem`) y no a los props? Libre (no reclama
 *  sitio) y SIN collider en ninguno de sus prototipos: la hierba se atraviesa; un arbusto o una
 *  flor con esqueleto colisionan, así que siguen siendo props aunque no reclamen sitio. */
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
    /// BROTE de la capa masiva (`params.massBursts`): >0 = este registro son `burst` matas que la GPU
    /// reconstruye (`MassBurst.h`), no una instancia. `scale` es entonces la escala MÍNIMA de la capa.
    uint32_t    burst      = 0;
    float       burstCellM = 0.0f;              ///< lado de la celda del brote (m)
    float       burstScaleMax = 1.0f;           ///< escala MÁXIMA de la capa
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
    std::vector<int> noSubmerged; ///< descartes por estar bajo el agua sin declarar `submerged`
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
    // Lo usan los dos recorridos: el de BANDAS (`Legacy`, el de siempre) y el ANIDADO por píxeles
    // (`Individual` = celdas finas cerca, `Clump` = una masa por nodo del quadtree de la cara).
    // Devuelve true = tope `maxProps` alcanzado (parar).
    enum class CellMode { Legacy, Individual, Clump };
    auto visitCell = [&](Tools::PlanetFace face, int lvl, double cells, int gi, int gj, float cell,
                         float d, float siteFade, float rad, CellMode mode) -> bool {
                const uint8_t tagKind = mode == CellMode::Individual ? 1 : mode == CellMode::Clump ? 2 : 0;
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
                // BAJO EL NIVEL DEL MAR se salta por CAPA, no global: la mayoría de los props
                // (árbol/casa/camino) no deben instalarse sumergidos — se dibujan igual pero el
                // océano los tapa (coste de draw para algo que no se ve). Las capas que declaran
                // `submerged` (la roca del lecho) sí se asientan sobre el fondo. `hM` ya es altura
                // sobre el nivel del mar.
                const float slope = sphereSlopeWithHeightAt(field, dir, R, hM);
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
                //   · EXCLUSIVAS (claimRadius > 0: árbol, roca, casa): ocupan sitio. Cada una da un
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
                    if (hM < 0.0f && !L.submerged) {              // sumergido: solo capas `submerged`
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
                    w[li] = L.density * cov * L.clumpFactor(dir, R, params.seed, li) * siteFade;
                    if (w[li] <= 0.0f) { w[li] = 0.0f; if (stats) ++stats->noDensity[(size_t)li]; continue; }
                    if (L.claimRadius <= 0.0f) continue;          // libre: su dado va aparte
                    total += w[li];
                    wmax = std::max(wmax, w[li]);
                }

                // Emisor común: `perCell` instancias de la capa `li` en esta celda. La primera en el
                // punto muestreado (con su cota exacta); las demás con otro jitter dentro de la MISMA
                // celda y la cota de la primera (a 12 m la diferencia es la del quad; la hierba no la
                // nota y así no se paga otro muestreo).
                auto emit = [&](int li, float nearD = 1.0f) {
                    const PropLayer& L = table.layers[li];
                    if (stats) {
                        ++stats->placed[(size_t)li];
                        if (biome != Planet::Biome::COUNT)
                            ++stats->placedByBiome[(size_t)li * (size_t)Planet::Biome::COUNT + (size_t)biome];
                    }
                    // `nearD` > 1 = el halo de primer plano pide mas matas aqui (capa libre cerca de
                    // la camara): mas individuos de un BROTE compartido, no mallas nuevas.
                    const int nInst = std::max(1, (int)std::lround(L.perCell * std::max(nearD, 1.0f)));
                    // CÚMULO de lejanía: la capa YA pasó la ecología (coverage + variante + sorteo);
                    // si la celda es gruesa (nivel del cubo ≤ clumpLvlMax) se instala UNA MASA por
                    // celda en vez de los individuos — cualquier forma de la capa: el bake hornea
                    // el cúmulo según su tipo (bosque, pedregal, aldea; la de hierba es decorativa,
                    // sin collider). La escala hace que el footprint nominal del bake
                    // (kClumpFootprintM=30) cubra ~0,7×celda → masa aplanada por construcción. El
                    // kind (forma), la escala y el tinte salen del hash de la celda: mismo sitio,
                    // mismo mundo → REPRODUCIBLE entre jugadores, y con estado destruible (un golpe
                    // tumba la masa, seed = hc).
                    if ((mode == CellMode::Clump || (mode == CellMode::Legacy && lvl <= clumpLvlMax)) && shouldClumpFar(protoOf[li])) {
                        const uint32_t hk = PG::hash32(hc ^ (uint32_t)(li * 0x9E3779B1u) ^ params.seed);
                        ScatteredProp pr;
                        pr.mesh       = clumpProtoName(protoOf[li], (int)(hk % (uint32_t)kClumpKinds));
                        pr.layerIndex = li;
                        pr.dir        = dir;
                        pr.heightM    = hM;
                        pr.cellSeed   = hc;
                        pr.scale      = (cell * (0.55f + 0.30f * PG::WhiteNode::hashFloat((int)hc, 301 + li, 0, params.seed)))
                                        / PG::kClumpFootprintM;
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
                        pr.lodKind = tagKind; pr.lodLevel = (uint8_t)lvl;
                        out.push_back(pr);
                        return;
                    }
                    // CAPA MASIVA: la hierba NO es un prop → UN brote por celda, aunque sea de una
                    // mata. La identidad mezcla la capa: dos capas en la misma celda son dos brotes.
                    if (params.massBursts) {
                        ScatteredProp pr;
                        pr.mesh          = protoOf[li];
                        pr.layerIndex    = li;
                        pr.dir           = dir;
                        pr.heightM       = hM;
                        pr.cellSeed      = PG::hash32(hc ^ (uint32_t)(li * 0x85EBCA6Bu) ^ 0x6D2B79F5u);
                        pr.scale         = L.scaleMin;
                        pr.burstScaleMax = L.scaleMax;
                        pr.burst         = (uint32_t)std::min(nInst, (int)kMassMaxCount);
                        pr.burstCellM    = cell;
                        pr.lodKind = tagKind; pr.lodLevel = (uint8_t)lvl;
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
                        // Tinte determinista por celda (variedad de color sin geometría nueva).
                        const float tv = PG::WhiteNode::hashFloat((int)hk, 400 + li, 0, params.seed);
                        pr.tint = glm::vec3(0.85f + 0.30f * tv);
                        pr.state = 0;
                        pr.lodKind = tagKind; pr.lodLevel = (uint8_t)lvl;
                        out.push_back(pr);
                    }
                };

                // Capas LIBRES: dado propio, independiente. El `nearD` les da masa cerca de la camara
                // (primer plano de hierba): rampa 1..grassNearMul dentro del halo, fundiendose a x1 en
                // `grassNearFadeM`. Va por DISTANCIA a la camara porque es sotobosque (decorativo, no
                // estado sincronizado); las capas EXCLUSIVAS siguen siendo f(celda, seed) a secas.
                auto nearD = [&](int li, float d) -> float {
                    if (params.grassNearM <= 0.0f || params.grassNearMul <= 1.0f) return 1.0f;
                    // Solo ALTURA DE HIERBA/Hierba: el halo sustituye al renderer GPU de hierba del
                    // primer plano; los arbustos/liquenes (otras capas libres) NO se disparan cerca.
                    if (!isGrassProp(table.layers[li].mesh)) return 1.0f;
                    const float t = (params.grassNearM - d) / std::max(params.grassNearFadeM, 1.0f);
                    return 1.0f + (params.grassNearMul - 1.0f) * std::clamp(t, 0.0f, 1.0f);
                };
                for (int li = 0; li < nL; ++li) {
                    if (w[li] <= 0.0f || table.layers[li].claimRadius > 0.0f) continue;
                    // El halo NO solo multiplica el recuento por celda: sube tambien la PROBABILIDAD
                    // de que la celda lleve hierba (el dado se juega contra `w * nearD`). Sin esto,
                    // cerca solo habria mas matas donde YA ganaba la capa (una pradera seguiria rala
                    // con montones de matas en los mismos huecos). La ecologia (`coverage/density`)
                    // sigue limitando cualitativamente donde crece.
                    const float wEff = (w[li] > 0.0f) ? w[li] * nearD(li, d) : 0.0f;
                    const float rf = PG::WhiteNode::hashFloat((int)hc, 250 + li, 0, params.seed);
                    if (rf > wEff) { if (stats) ++stats->noDensity[(size_t)li]; continue; }
                    emit(li, nearD(li, d));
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
        // La GPU pesa con la distancia 3D; aquí se decide con la horizontal. Cota de la diferencia:
        // la altura de la cámara sobre el mar + relieve (la cota del nodo no se conoce sin muestrearlo).
        const double hSpan = std::abs(cdist - R) + 1500.0;

        // 1) INDIVIDUOS: celdas finas hasta donde la GPU aún les da peso (ind1) + margen.
        {
            const int    lvl   = nl.lFine;
            const double cells = (double)(1u << lvl);
            const float  cellM = (float)(kFaceArc / cells);
            const float  radI  = nl.ind1 + (float)margin;
            const float  step  = cellM * 0.5f;     // ≥ 1 punto por celda (ver el recorrido por bandas)
            const int    n     = (int)std::ceil(radI / step);
            for (int j = -n; j <= n; ++j) {
                for (int i = -n; i <= n; ++i) {
                    const float cx = (float)i * step, cy = (float)j * step;
                    const float d = std::sqrt(cx * cx + cy * cy);
                    if (d >= radI) continue;
                    const glm::dvec3 wp = groundCam + glm::dvec3(Td) * (double)cx + glm::dvec3(Bd) * (double)cy;
                    Tools::PlanetFace face; double lx = 0.0, ly = 0.0;
                    Terrain::dirToCubeFaceClosed(glm::normalize(wp - planetC), face, lx, ly);
                    const int gi = (int)std::floor((lx * 0.5 + 0.5) * cells);
                    const int gj = (int)std::floor((ly * 0.5 + 0.5) * cells);
                    if (gi < 0 || gj < 0 || gi >= (int)cells || gj >= (int)cells) continue;
                    const uint64_t key = ((uint64_t)face << 60) ^ ((uint64_t)lvl << 54)
                                       ^ ((uint64_t)(uint32_t)gi << 27) ^ (uint64_t)(uint32_t)gj;
                    if (!seenCells.insert(key).second) continue;
                    if (visitCell(face, lvl, cells, gi, gj, cellM, d, 1.0f, d, CellMode::Individual)) return out;
                }
            }
        }

        // 2) MASAS: quadtree de la cara desde `lTop`. Un nodo se emite si su tienda de peso cabe en
        // el intervalo de niveles que piden sus distancias (cerca/lejos, con margen); se baja a los
        // hijos mientras alguna parte del nodo pida un nivel más fino.
        struct Node { Tools::PlanetFace face; int lvl, gi, gj; };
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
                    if (seenTop.insert(key).second) stack.push_back({ face, lvl, gi, gj });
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
            const double dc   = glm::length(planetC + cdir * R - groundCam);
            const double half = cellM * 0.75;   // medio lado × holgura de la deformación de la cara
            const double dN   = std::max(1.0, dc - half - margin);
            const double dF   = std::sqrt((dc + half + margin) * (dc + half + margin) + hSpan * hSpan);
            if (dN > (double)nl.range + margin) continue;    // fuera del alcance
            if (dF < (double)nl.ind0) continue;              // todo él es de sueltos: masa sin peso
            const double tHi = nl.t(dN), tLo = nl.t(dF);
            const bool wantHere = (nd.lvl == nl.lTop || tHi > nd.lvl - 1) &&
                                  (nd.lvl == nl.lMax || tLo < nd.lvl + 1);
            if (wantHere && visitCell(nd.face, nd.lvl, cells, nd.gi, nd.gj, (float)cellM, (float)dc, 1.0f,
                                      (float)dc, CellMode::Clump)) return out;
            if (nd.lvl < nl.lMax && tHi > nd.lvl)
                for (int c = 0; c < 4; ++c)
                    stack.push_back({ nd.face, nd.lvl + 1, nd.gi * 2 + (c & 1), nd.gj * 2 + (c >> 1) });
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
