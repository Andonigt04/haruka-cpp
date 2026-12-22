#pragma once
/**
 * @file Fracture.h
 * @brief ROMPER POR CAPACIDAD: lo que un golpe le hace a una pieza sólida, con los números de la tabla de materiales.
 *
 * Una sola regla para todo lo que se rompe, igual que cavar (`Dig::toolsJm3`): un golpe de E julios con una herramienta
 * arranca E / toolsJm3[herramienta] m³ del material. Si la tabla no tiene esa herramienta para ese material, el golpe
 * no le hace nada (como cavar piedra con una pala).
 *
 * Dos formas de romperse, según cómo es el material (no según qué objeto es):
 *
 *  · CON FIBRA (madera): las piezas son CONOS TRUNCADOS enlazados (tronco, ramas, un tronco ya caído). Cada golpe
 *    ahonda una MUESCA en V donde da; cuando la muesca atraviesa la sección, la pieza se separa justo AHÍ y se lleva
 *    todo lo que cuelga por encima: cortas el tronco a 50 cm → queda un tocón y cae el árbol con sus ramas; cortas una
 *    rama → cae la rama; cortas un tronco caído → dos troncos. Lo arrancado (las astillas) es masa que sale de la pieza.
 *
 *  · FRÁGIL (roca, hielo; `Material::breakJm2 > 0`): las piezas son SÓLIDOS CONVEXOS (intersección de semiespacios). Un
 *    golpe en una arista o esquina salta una LASCA del volumen que arranca; en una cara plana solo machaca. Todo golpe
 *    suma DAÑO; cuando el daño llega a breakJm2 × área de la grieta más barata que pasa por el golpe (la grieta sigue la
 *    dirección del golpe y elige el plano de menos área), la pieza se PARTE por ahí; con daño para varias grietas, se
 *    abre en cuñas alrededor del golpe. Lo que queda menor que `kMinPieceM3` es polvo.
 *
 * La masa se conserva: las piezas que salen suman el volumen de la que entra (menos astillas/polvo, que se cuentan).
 * Todo es función pura de la entrada, sin trigonometría de la libc (ángulos por rotaciones con constantes): el dgs
 * podrá repetir la misma rotura que el cliente. Marco: el de la pieza, en metros.
 */
#include <cstdint>
#include <string>
#include <vector>
#include <glm/glm.hpp>

namespace Haruka::World::Materials {

struct Material;

/** @brief Un golpe: dónde da (punto de la superficie), hacia dónde empuja (unitario, hacia DENTRO de la pieza), con
 *  cuánta energía y con qué herramienta (el tipo de item: "axe", "pick"...; la tabla dice qué puede con qué). */
struct Hit {
    glm::dvec3  point{0.0};
    glm::dvec3  dir{0.0, -1.0, 0.0};
    double      energyJ = 0.0;
    std::string tool;
};

/// Lo que queda por debajo de esto (~2,2 cm de lado) no es una pieza: es polvo o astilla.
constexpr double kMinPieceM3 = 1.0e-5;
/// Boca de la muesca de un hacha: 45°, dada por su media tangente (tan 22,5° = √2 − 1) para no llamar a la libc.
/// Decide cuánta madera hay que sacar para atravesar.
constexpr double kNotchTanHalf = 0.41421356237309504880;

// ── CON FIBRA ───────────────────────────────────────────────────────────────────────────────────────────────────

/** @brief Un tramo de cono truncado de una pieza de madera: la parte `partId` del esqueleto original, del parámetro
 *  t0 al t1 (0 = extremo a, 1 = extremo b). `parent` = índice del tramo del que nace (-1 = la raíz de esta pieza) y
 *  `attachT` = en qué parámetro de la PARTE padre nace. */
struct WoodSegment {
    int        partId = 0;
    int        parent = -1;
    double     attachT = 0.0;
    glm::dvec3 a{0.0}, b{0.0};      ///< la parte ENTERA (no solo el tramo): t se mide sobre ella
    double     ra = 0.0, rb = 0.0;
    double     t0 = 0.0, t1 = 1.0;
    /// La cara de cada extremo: cero = la del árbol (plana o natural); si no, ese extremo es la mitad de una MUESCA en V
    /// que lo separó, abierta hacia este lado (unitario, ⊥ al eje). Ver `woodEndPlane`.
    glm::dvec3 faceA{0.0}, faceB{0.0};

    glm::dvec3 at(double t) const { return a + (b - a) * t; }
    double     radiusAt(double t) const { return ra + (rb - ra) * t; }
};

/** @brief Una muesca abierta: en qué parte, a qué altura de ella, cuánta madera lleva sacada. */
struct Notch {
    int partId = 0; double t = 0.0; double removedM3 = 0.0;
    glm::dvec3 side{0.0};   ///< hacia dónde abre la boca (del eje hacia quien golpea; unitario, ⊥ al eje)
};

struct WoodPiece {
    std::vector<WoodSegment> segs;
    std::vector<Notch>       notches;
    bool   rooted = false;          ///< plantado en el suelo (el árbol vivo, el tocón)
};

/** @brief La pieza de madera de un esqueleto: conos (a = nacimiento grueso, b = punta), el primero es la raíz. El
 *  padre de cada uno se deduce de dónde nace (el tramo anterior más cercano a su extremo a): pura geometría, así
 *  vale para cualquier modelo con esqueleto. */
WoodPiece woodFromCones(const std::vector<glm::dvec3>& a, const std::vector<glm::dvec3>& b,
                        const std::vector<double>& ra, const std::vector<double>& rb, bool rooted,
                        const std::vector<int>* partIds = nullptr);   ///< la parte de cada cono en el modelo (por defecto, su índice)

/// Volumen de la GEOMETRÍA (los conos); la madera que hay de verdad es esto menos lo que llevan sacado sus muescas.
double woodVolumeM3(const WoodPiece& p);
double woodNotchedM3(const WoodPiece& p);
glm::dvec3 woodCentroid(const WoodPiece& p);
/** @brief Madera que hay que sacar para atravesar con una muesca en V de boca 45° una sección de diámetro
 *  D: ∫ cuerda(x)·anchura(x) dx = π/4 · tan(θ/2) · D³. */
double notchCutVolumeM3(double diameterM);

struct ChopResult {
    bool      hit = false;          ///< el golpe dio en madera (y la herramienta puede con ella)
    bool      severed = false;      ///< la muesca atravesó: `lower` y `upper` sustituyen a la pieza
    int       seg = -1;             ///< tramo donde dio
    double    t = 0.0;              ///< altura en su parte
    double    removedM3 = 0.0;      ///< madera que sacó este golpe
    double    notchM3 = 0.0, neededM3 = 0.0;   ///< lo que lleva la muesca / lo que hace falta para atravesar
    WoodPiece lower, upper;         ///< lower = la del lado de la raíz de la pieza
};

/** @brief Un golpe sobre una pieza de madera. Sin separar, la muesca queda en `piece`. Separada, `piece` no cambia y
 *  las dos mitades salen en el resultado. */
ChopResult chop(WoodPiece& piece, const Hit& hit, const Material& wood);

/** @brief La CARA EN V de un extremo cortado (`faceA` abajo si `top` es false, `faceB` arriba si true), como plano del
 *  marco del trozo: la madera que queda cumple n·x ≤ d. Pasa por la arista del fondo de la muesca (el lado opuesto a la
 *  boca, donde queda la BISAGRA) y se abre kNotchTanHalf hacia la boca: el trozo de arriba solo apoya en esa arista, con
 *  su centro de masas hacia la boca, y por eso vuelca hacia ella. false si ese extremo no tiene cara en V. */
bool woodEndPlane(const WoodSegment& s, bool top, glm::dvec3& n, double& d);

/** @brief Separa a la altura t del tramo `seg` (sin muesca: lo usa chop y sirve para probar). */
void splitWood(const WoodPiece& piece, int seg, double t, WoodPiece& lower, WoodPiece& upper);

// ── FRÁGIL ──────────────────────────────────────────────────────────────────────────────────────────────────────

/** @brief Sólido convexo: dentro = n·x ≤ d para cada plano (n unitario, xyz; d en w). */
struct ConvexPiece {
    std::vector<glm::dvec4> planes;
    double damageJ = 0.0;           ///< energía de golpes acumulada que aún no abrió grieta
};

ConvexPiece convexBox(const glm::dvec3& halfExtents);
/** @brief La envolvente de unos puntos (los vértices de una roca) como 26-DOP: un plano por cada una de las 26
 *  direcciones de ejes, aristas y diagonales, pegado al punto más saliente. Ciñe una roca redondeada mucho mejor que
 *  su caja, y es convexa por construcción. */
ConvexPiece convexFromPoints(const std::vector<glm::dvec3>& pts);
std::vector<glm::dvec3> convexVertices(const ConvexPiece& p);
double convexVolumeM3(const ConvexPiece& p);
glm::dvec3 convexCentroid(const ConvexPiece& p);
/** @brief Área de la sección de la pieza por el plano n·x = d. */
double convexSectionM2(const ConvexPiece& p, const glm::dvec3& n, double d);
/** @brief Las dos mitades por el plano (cualquiera puede salir vacía: volumen 0). */
void splitConvex(const ConvexPiece& p, const glm::dvec3& n, double d, ConvexPiece& below, ConvexPiece& above);

struct StrikeResult {
    bool   hit = false;             ///< la herramienta puede con el material
    std::vector<ConvexPiece> pieces;   ///< lo que queda: 1 = la misma pieza (quizá menos una lasca), ≥ 2 = se partió
    std::vector<ConvexPiece> chips;    ///< lascas sueltas
    double dustM3 = 0.0;            ///< lo que salió como polvo (piezas menores que kMinPieceM3)
    int    cracks = 0;              ///< grietas abiertas por este golpe
    double crackAreaM2 = 0.0;       ///< área de la grieta más barata por el golpe
    double neededJ = 0.0;           ///< daño que hacía falta para abrirla
};

/** @brief Un golpe sobre una pieza frágil. `seed` da la pequeña variación natural de las cuñas (determinista). */
StrikeResult strike(const ConvexPiece& piece, const Hit& hit, const Material& mat, uint32_t seed);

} // namespace Haruka::World::Materials
