/**
 * @file PropCollider.h
 * @brief COLLIDERS de los props del scatter, derivados del MISMO esqueleto que dibuja la malla.
 *
 * El problema que resuelve: los props del scatter global (`scatterPropsNear` →
 * `InstancedObjectRegistry`) se dibujaban pero no colisionaban ni se podían talar. El sistema que
 * hacía las dos cosas era el `ResourceSystem` del juego, y quedó apagado al pasar los árboles al
 * scatter del motor — con él se fueron `registerPropColliders()` y el camino de cosecha.
 *
 * ── POR QUÉ POR PARTES Y NO UNA CAJA ─────────────────────────────────────────────────────
 * Un árbol NO es una caja. El sistema viejo le ponía un cajón de tronco (0,45 × 1,4 × 0,45) y
 * ya: no había ramas con las que chocar, ni nada que romper por separado. Aquí el collider son
 * los SEGMENTOS del esqueleto (`TreeSkeleton`): el fuste y cada rama, cada uno con su identidad
 * (`partId`). Eso da tres cosas de una vez:
 *   · caminas BAJO las ramas y chocas con el tronco, porque la copa no aporta collider;
 *   · se puede romper UNA rama sin tocar el árbol (el `partId` es el bit de la máscara);
 *   · el día que las ramas se muevan por softbody, el rig ya está — es esta misma cadena de
 *     segmentos con radio en cada extremo.
 *
 * ── UNA SOLA FUENTE ───────────────────────────────────────────────────────────────────────
 * ⚠️ La clasificación del prototipo (¿árbol? ¿roca?) y los parámetros del árbol vivían
 * ESCRITOS A MANO dentro del bake de la malla (`ApplicationRender.cpp`: `6.5f, 0.35f` y unos
 * `find("rock")`). Derivar el collider aparte habría creado una segunda copia de la misma
 * decisión, y dos copias divergen — es literalmente el fallo que costó la paridad del terreno.
 * Aquí están una vez y las consume tanto el bake como el collider.
 */
#pragma once
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>   // std::max
#include <cstdint>
#include <glm/glm.hpp>
// `glm::rotation`/`mat3_cast` viven en una extensión que GLM marca como experimental y que aborta
// la compilación si no se declara. En el motor la activaba otra cabecera incluida antes; esta se
// usa también desde los tests, que no arrastran esa cadena.
#ifndef GLM_ENABLE_EXPERIMENTAL
#define GLM_ENABLE_EXPERIMENTAL
#endif
#include <glm/gtx/quaternion.hpp>

#include "Haruka/Tools/ProcGraph/TreeMesh.h"   // TreeSkeleton / treeSkeleton / TreePartKind
#include "Haruka/Tools/ProcGraph/PropMesh.h"   // rockExtent (envolvente de la MALLA)
#include "Haruka/Tools/ProcGraph/ClumpMesh.h"  // kClumpFootprintM (huella del cúmulo)
#include "Haruka/World/Props/PropModel.h"     // la forma que es un archivo del juego manda sobre la generada

namespace Haruka::World::Props { 

/** @brief Qué clase de prop es un prototipo. Se decide por el NOMBRE porque es lo que el scatter
 *  conoce (la capa declara `mesh: "tree"`); el bake ya lo hacía así y esta es ahora la única copia. */
enum class PropShapeKind { Tree, Rock };

inline PropShapeKind propShapeKind(const std::string& name) {
    if (PropModel::find(name)) return PropShapeKind::Tree;   // los archivos de hoy son plantas (tronco y ramas)
    if (name.find("rock")  != std::string::npos ||
        name.find("roca")  != std::string::npos) return PropShapeKind::Rock;
    return PropShapeKind::Tree;
}

/** @brief ESTILO de árbol de un prototipo, también por NOMBRE (el `mesh` de la capa o de su
 *  variante): `conifer`/`pino`/`abeto`, `palm`/`palmera`, `shrub`/`arbusto`, `dead`/`muerto`,
 *  `cactus`, `grass`/`hierba`. Cualquier otro nombre es la frondosa de siempre. El sufijo `#k` de
 *  las semillas por variante no molesta: se busca por subcadena. */
inline Haruka::Tools::ProcGraph::TreeStyle propTreeStyle(const std::string& name) {
    using S = Haruka::Tools::ProcGraph::TreeStyle;
    auto has = [&](const char* w) { return name.find(w) != std::string::npos; };
    if (has("conifer") || has("pino") || has("abeto"))  return S::Conifer;
    if (has("palm"))                                    return S::Palm;
    if (has("shrub") || has("arbusto"))                 return S::Shrub;
    if (has("dead") || has("muerto"))                   return S::Dead;
    if (has("cactus"))                                  return S::Cactus;
    if (has("grass") || has("hierba"))                  return S::Grass;
    return S::Broadleaf;
}

/** @brief Parámetros con los que se hornea el árbol prototipo. Estaban sueltos en la llamada a
 *  `TreeMeshNode`; ahora se piden aquí para que el esqueleto del collider sea EL MISMO árbol.
 *  Varían por ESTILO (una palmera es alta y fina; un arbusto, bajo y ancho): la única fuente es
 *  `propTreeParams(nombre)`, para malla, LOD y collider. */
struct PropTreeParams {
    float height   = 6.5f;    ///< altura nominal (m)
    float trunkR   = 0.35f;   ///< radio del tronco en la base (m)
    float canopy   = 1.0f;    ///< escala de la copa
    int   segments = 8;       ///< lados del cono a detalle 1
    /// MÓDULO DE YOUNG del tallo/tronco (Pa): con la altura y el radio, cuánto lo dobla un peso (`PlantBend.h`). Madera
    /// verde ~8 GPa; el tallo de una hierba ~1 GPa (pared celular, hueco y fino: lo que lo hace blando es el radio);
    /// el tejido carnoso de un cactus ~0,03 GPa.
    float youngPa  = 8.0e9f;
    Haruka::Tools::ProcGraph::TreeStyle style = Haruka::Tools::ProcGraph::TreeStyle::Broadleaf;
};
inline PropTreeParams propTreeParams(const std::string& protoName = {}) {
    using S = Haruka::Tools::ProcGraph::TreeStyle;
    PropTreeParams p;
    if (const PropModel* m = PropModel::find(protoName)) { p.height = m->height; p.trunkR = m->trunkR; p.youngPa = m->youngPa; return p; }
    p.style = protoName.empty() ? S::Broadleaf : propTreeStyle(protoName);
    switch (p.style) {
        case S::Conifer: p.height = 9.0f;  p.trunkR = 0.30f; p.canopy = 0.9f; break;
        case S::Palm:    p.height = 8.0f;  p.trunkR = 0.28f; p.canopy = 1.0f; p.youngPa = 5.0e9f; break;
        case S::Shrub:   p.height = 1.6f;  p.trunkR = 0.12f; p.canopy = 1.2f; p.youngPa = 6.0e9f; break;
        case S::Dead:    p.height = 5.5f;  p.trunkR = 0.30f; p.canopy = 0.0f; p.youngPa = 1.1e10f; break;
        case S::Cactus:  p.height = 3.2f;  p.trunkR = 0.30f; p.canopy = 0.0f; p.segments = 10; p.youngPa = 3.0e7f; break;
        case S::Grass:   p.height = 1.2f;  p.trunkR = 0.02f; p.canopy = 0.0f; p.segments = 3; p.youngPa = 1.0e9f; break;
        default: break;
    }
    // LA EDAD DE CADA FORMA: `conifer#3` es un árbol concreto y nace con SU altura (de joven a viejo), con el tronco en
    // proporción (engorda algo más deprisa que crece) y su copa. Un árbol grande sale GENERADO grande, no estirado: el
    // escalado del reparto queda para pequeñas diferencias. Sin `#k` (un nombre a secas) es el árbol nominal.
    const size_t hashAt = protoName.find('#');
    if (hashAt != std::string::npos && p.style != S::Grass) {
        uint32_t h = 2166136261u;                                   // FNV-1a del nombre: el mismo en cliente y servidor
        for (char c : protoName) { h ^= (uint8_t)c; h *= 16777619u; }
        const float a = (float)(h & 0xFFFFu) / 65535.0f, b = (float)((h >> 16) & 0xFFFFu) / 65535.0f;
        const bool tree = p.style == S::Broadleaf || p.style == S::Conifer || p.style == S::Palm || p.style == S::Dead;
        const float hMul = tree ? 0.55f + 0.75f * a : 0.8f + 0.4f * a;   // árboles 0,55-1,3 × su altura; matas ±20 %
        p.height *= hMul;
        p.trunkR *= std::pow(hMul, 1.25f);
        if (p.canopy > 0.0f) p.canopy *= 0.9f + 0.2f * b;
    }
    return p;
}

/** @brief El esqueleto de un prototipo: el del ARCHIVO si lo tiene, o el generado con los mismos números que su malla. */
inline Haruka::Tools::ProcGraph::TreeSkeleton propSkeleton(const std::string& protoName, uint32_t meshSeed) {
    if (const PropModel* m = PropModel::find(protoName)) return m->skeleton;
    const PropTreeParams tp = propTreeParams(protoName);
    return Haruka::Tools::ProcGraph::treeSkeleton((int)meshSeed, tp.height, tp.trunkR, tp.style);
}

/**
 * @brief Un collider en el marco LOCAL del prop (base en el origen, +Y arriba, SIN escalar).
 *
 * Es una caja orientada al segmento: `axis` es la dirección del segmento y `half` sus semiejes
 * en el marco (radio, media longitud, radio). Se aproxima el cono truncado por una caja porque
 * es lo que Jolt consume aquí (`StaticOBB`) y porque para un tronco la diferencia entre cono y
 * caja es de centímetros — muy por debajo de lo que el jugador nota al chocar.
 */
struct PropColliderPart {
    int       partId = -1;             ///< índice en `TreeSkeleton::parts` (-1 = pieza sin identidad)
    bool      breakable = false;       ///< ¿se puede romper a hachazos por separado?
    /// true = el segmento es un CONO TRUNCADO (tronco/rama) y la física puede usar su forma real;
    /// false = una caja basta (roca).
    bool      isConeSegment = false;
    glm::vec3 center{0.0f};            ///< centro de la caja (local)
    glm::vec3 axis{0, 1, 0};           ///< eje del segmento (local, unitario)
    glm::vec3 half{0.0f};              ///< semiejes (radio, media longitud, radio)
    float     radiusA = 0.0f, radiusB = 0.0f;   ///< radios reales del cono en cada extremo
    float     length = 0.0f;           ///< longitud del segmento (m) — decide si deja un palo
};

/** @brief Radio de CULL VISIBLE (m) de un prototipo a escala 1: con el que el draw decide si se
 *  dibuja (sub-píxel < 1 px) y a qué LOD. NO es la envolvente del mesh: es cuánto "casa" su silueta
 *  lejana (el 8 m histórico es ~1 px a 12 km con 1080p/70°, y un mesh-derived lo hundiría todo).
 *  Constante por NOMBRE → reproducible entre jugadores (contenido igual para todos). */
inline float propCullRadiusM(const std::string& protoName) {
    if (protoName.rfind("clump#", 0) == 0)        return Haruka::Tools::ProcGraph::kClumpFootprintM;  // masa: su huella (30 m → ~46 km)
    if (const PropModel* m = PropModel::find(protoName)) return std::max(8.0f, m->height);   // cabe entero: la esfera sale del pie
    if (propShapeKind(protoName) == PropShapeKind::Rock) return 18.0f;   // la roca lee hasta el borde del anillo (24 km)
    return 8.0f;                                  // árbol: ~1 px a 12 km (ya su límite natural)
}

/** @brief ¿Esta capa se FUSIONA en masa de lejanía en celdas gruesas? DERIVADO, nada autorado en
 *  JSON: TODO prop que siembra el scatter — árbol (HIERBA INCLUIDA) y roca — se convierte en
 *  una masa de su MISMO tipo cuando el cubo es grueso (el bake hornea la masa por forma: bosque,
 *  o pedregal; la de hierba es decorativa, sin collider, ver `propColliderParts`). El
 *  bioma/clima ya decidió DÓNDE lo hay (la capa pasó coverage/pickPrototype y ganó el sorteo de la
 *  celda); esto solo dice si sus individuos se empaquetan. Qué celda lo hace lo decide el nivel del
 *  cubo en el scatter (celdas gruesas ≥ ~40 m). Constante por nombre → reproducible. */
inline bool shouldClumpFar(const std::string& protoName) {
    (void)protoName;
    return true;
}

/**
 * @brief Colliders locales de un prototipo. Para un árbol salen del esqueleto (tronco + ramas);
 *        para la roca es UNA caja, porque no tiene partes que romper por separado.
 * @param protoName nombre del prototipo (el `mesh` de la capa).
 * @param meshSeed  semilla del bake — la misma que dibuja la malla, o el collider sería otro árbol.
 */
inline std::vector<PropColliderPart> propColliderParts(const std::string& protoName,
                                                       uint32_t meshSeed) {
    std::vector<PropColliderPart> out;
    // CÚMULO de lejanía: la masa fundida se DESTRUYE como bloque (un golpe la tumba, como la roca).
    // Una sola caja envolvente, que es todo lo que necesita quien la parte — el hueco llegaría de
    // una malla con la masa derribada, no de 8-15 troncos individuales a millones de metros.
    if (protoName.rfind("clump#", 0) == 0) {
        const PropTreeParams tp = propTreeParams(protoName);
        // La MASA DE HIERBA no colisiona ni se rompe: igual que la mata suelta, que no tiene
        // esqueleto (`treeSkeleton` devuelve 0 partes). La pradera se atraviesa y no es golpeable.
        if (tp.style == Haruka::Tools::ProcGraph::TreeStyle::Grass) return out;
        const float r = Haruka::Tools::ProcGraph::kClumpFootprintM;
        PropColliderPart c;
        c.partId    = 0;
        c.breakable = true;               // destruible; el shader degenera los vértices de la parte 0
        c.axis      = glm::vec3(0, 1, 0);
        c.center    = glm::vec3(0.0f, tp.height * 0.30f, 0.0f);
        c.half      = glm::vec3(r, tp.height * 0.30f, r);
        c.length    = 2.0f * c.half.y;
        out.push_back(c);
        return out;
    }
    const PropShapeKind kind = propShapeKind(protoName);

    if (kind == PropShapeKind::Tree) {
        // La hierba no tiene esqueleto (`treeSkeleton` devuelve 0 partes): se atraviesa.
        const Haruka::Tools::ProcGraph::TreeSkeleton sk = propSkeleton(protoName, meshSeed);
        out.reserve(sk.parts.size());
        for (size_t i = 0; i < sk.parts.size(); ++i) {
            const auto& p = sk.parts[i];
            const float len = p.length();
            if (len < 1e-4f) continue;
            PropColliderPart c;
            c.partId    = (int)i;
            c.breakable = true;
            c.isConeSegment = true;   // tronco y ramas: la física usa un cono truncado, no una caja
            c.axis      = (p.b - p.a) / len;
            c.center    = 0.5f * (p.a + p.b);
            // ⚠️ EL RADIO MAYOR, NO EL MEDIO. Con el medio la caja queda INSCRITA en el cono: el
            // tronco mide 0,35 en la base y la caja 0,22, así que te metías dentro de la madera
            // visible antes de chocar (se ve con `HARUKA_COLLISION_WIRE=1`). Para colisión es mejor
            // envolver de más que de menos: sobra un poco en la punta, que es donde no se toca.
            const float r = std::max(p.radiusA, p.radiusB);
            c.half      = glm::vec3(r, 0.5f * len, r);   // envolvente, para quien no sepa de conos
            c.radiusA   = p.radiusA;
            c.radiusB   = p.radiusB;
            c.length    = len;
            out.push_back(c);
        }
        return out;
    }

    // Roca: una sola caja, y sus medidas SALEN DEL MISMO SITIO QUE LA MALLA (`rockExtent` en PropMesh.h). Antes estaban
    // escritas a mano aquí y NO coincidían: una caja de y=0 a y=1.44 mientras la malla va de -0,79 a +0,79 centrada en el
    // origen — la caja flotaba entera por encima de la piedra.
    const Haruka::Tools::ProcGraph::PropBoxExtent e = Haruka::Tools::ProcGraph::rockExtent();

    PropColliderPart c;
    c.partId    = 0;
    c.breakable = true;   // la roca se pica
    c.axis      = glm::vec3(0, 1, 0);
    c.center    = e.center;
    c.half      = e.half;
    c.length    = 2.0f * c.half.y;
    out.push_back(c);
    return out;
}

/**
 * @brief Base de rotación de una instancia: lleva el marco local (+Y arriba) a la vertical del
 *        planeta y le aplica el yaw.
 *
 * ⚠️ Es la MISMA receta que el render (`glm::rotation(up, dir)` y después el yaw sobre el eje
 * LOCAL +Y, no sobre `dir` — girar sobre `dir` tumbaba los árboles), pero en DOBLE. El render la
 * hace en float porque su matriz es relativa a la cámara. La diferencia entre ambas es de micras
 * sobre un árbol de 6,5 m: aquí el radio del planeta NO multiplica el error, al contrario que en
 * el terreno, donde 1 ulp de dirección son decímetros de superficie.
 */
inline glm::dmat3 propInstanceBasis(const glm::vec3& dir, float yaw,
                                    const glm::vec3& groundUp = glm::vec3(0.0f)) {
    const glm::dvec3 up(0.0, 1.0, 0.0);
    // `groundUp` (≠ 0) = the instance stands on the GROUND's plane, not the planet's vertical (far clumps).
    const glm::dvec3 d = glm::normalize(glm::dvec3(glm::dot(groundUp, groundUp) > 0.0f ? groundUp : dir));
    const glm::dmat3 toUp = glm::mat3_cast(glm::rotation(up, d));
    const glm::dmat3 spin = glm::mat3_cast(glm::angleAxis((double)yaw, up));
    return toUp * spin;   // primero el yaw en local, luego llevar +Y a la vertical
}

/** @brief Una caja de collider ya en coordenadas de MUNDO, lista para `PhysicsEngine::addPropOBB`. */
struct PropWorldOBB {
    glm::dvec3 center{0.0};
    glm::dvec3 halfExtents{0.0};
    glm::dmat3 rot{1.0};
    int        partId = -1;
    bool       breakable = false;
    double     length = 0.0;   ///< longitud del segmento en el MUNDO (ya escalada)
    /// Radios REALES del segmento en cada extremo (ya escalados). >0 solo en partes de árbol.
    /// ⚠️ Con ellos el collider puede ser un CONO TRUNCADO en vez de una caja: un tronco no es una
    /// caja, y con caja las esquinas sobresalen ~14 cm de la madera y se choca con aire.
    /// `halfExtents` se conserva como envolvente para quien no sepa de conos.
    double     rTop = 0.0, rBottom = 0.0;
    bool       isCone = false;
};

/**
 * @brief Coloca los colliders locales de un prototipo en el mundo, para una instancia concreta.
 *
 * @param parts     colliders locales (`propColliderParts`).
 * @param dir       dirección unitaria de la instancia sobre la esfera.
 * @param heightM   cota del suelo (m) en esa dirección.
 * @param scale     escala de la instancia.
 * @param yaw       giro de la instancia (rad).
 * @param planetC   centro del planeta (m).
 * @param planetR   radio del planeta (m).
 * @param breakMask máscara de partes ROTAS: las que tengan su bit puesto no generan collider.
 * @param groundUp  normal del suelo de la instancia (0 = la vertical `dir`), la misma que el render.
 */
inline std::vector<PropWorldOBB> propWorldColliders(
        const std::vector<PropColliderPart>& parts,
        const glm::vec3& dir, float heightM, float scale, float yaw,
        const glm::dvec3& planetC, double planetR, uint32_t breakMask = 0u,
        const glm::vec3& groundUp = glm::vec3(0.0f)) {
    std::vector<PropWorldOBB> out;
    out.reserve(parts.size());

    const glm::dvec3 base = planetC + glm::dvec3(glm::normalize(dir)) * (planetR + (double)heightM);
    const glm::dmat3 B    = propInstanceBasis(dir, yaw, groundUp);
    const double s        = (double)scale;

    for (const auto& p : parts) {
        if (p.partId >= 0 && p.partId < 32 && (breakMask & (1u << p.partId))) continue;  // rota

        // Marco de la caja: su eje Y sigue al segmento. Para el tronco eso es casi la vertical;
        // para una rama es su inclinación, que es lo que hace que puedas pasar por debajo.
        const glm::dvec3 ay = glm::normalize(glm::dvec3(p.axis));
        glm::dvec3 refv = (std::abs(ay.y) < 0.99) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
        const glm::dvec3 ax = glm::normalize(glm::cross(refv, ay));
        // ⚠️ `cross(ax, ay)`, NO `cross(ay, ax)`. Con el orden invertido la base (ax, ay, az) queda
        // ZURDA (determinante −1): es una REFLEXIÓN, no una rotación. `glm::quat_cast` asume una
        // rotación, así que con det −1 devuelve un cuaternión sin sentido y la física recibe una
        // orientación arbitraria.
        //
        // El síntoma era desconcertante: las ROCAS colisionaban y los ÁRBOLES no, con caja o con
        // cono. La razón es que la caja de la roca es casi isótropa (1,1 × 0,79 × 1,1) y la gires
        // como la gires ocupa el mismo sitio, mientras que el tronco (0,43 × 2,45 × 0,43) es
        // alargado: una orientación arbitraria lo tumba y deja de estar donde está el árbol.
        const glm::dvec3 az = glm::cross(ax, ay);

        PropWorldOBB o;
        o.rot         = B * glm::dmat3(ax, ay, az);          // columnas: ejes de la caja en local→mundo
        o.center      = base + B * (glm::dvec3(p.center) * s);
        o.halfExtents = glm::dvec3(p.half) * s;
        o.partId      = p.partId;
        o.breakable   = p.breakable;
        o.length      = (double)p.length * s;
        // El eje local del cono va de -Y (base, radio mayor) a +Y (punta). `parts` guarda `radiusA`
        // en el extremo `a` del segmento, que es el que se mapea a -Y por construcción de `ax/ay/az`.
        o.rBottom     = (double)p.radiusA * s;
        o.rTop        = (double)p.radiusB * s;
        o.isCone      = p.isConeSegment;
        out.push_back(o);
    }
    return out;
}

} // namespace Haruka::World::Props
