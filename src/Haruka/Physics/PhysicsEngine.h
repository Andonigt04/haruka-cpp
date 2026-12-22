/**
 * @file PhysicsEngine.h
 * @brief Rigid body physics engine with octree broad-phase and impulse-based collision resolution.
 */
#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <limits>
#include <vector>
#include <unordered_map>
#include <memory>
#include <string>
#include <functional>
#include "Octree.h"
#include "WorldProvider.h"   // IWorldProvider — ventana abstracta al mundo (sin GL)
#include "Environment.h"
#include "Haruka/World/Planet/SkyEphemeris.h"   // planetSpinVector: la rotación del marco     // IEnvironment — el mundo que ven TODOS los solvers (rígido, tela, líquido)
#include "WindField.h"

namespace Haruka { namespace Physics {

/** @brief Rigid body simulation record used by the physics engine. */
struct RigidBody {
    glm::dvec3 position;
    glm::dvec3 velocity;
    glm::dvec3 acceleration;
    double mass;
    double radius;
    bool isKinematic = false;
    /// ANCLADO: está en Jolt (otros cuerpos chocan con él y se le pueden atar RAÍLES) pero nada lo
    /// mueve: ni la gravedad ni las fuerzas, ni el juego. Es el MARCO de un edificio fijo al que va
    /// atada su puerta. A diferencia de `isKinematic` —que lo saca de Jolt y lo lleva el juego—, un
    /// raíl necesita que el cuerpo exista en Jolt.
    bool anchored = false;
    bool inWater = false;   // estado agua↔aire para disparar el splash SOLO al ENTRAR (no cada frame)
    std::string name;

    // --- ANGULAR state (opt-in). Default identity/zero and comOffset=0 → bodies that do not use it
    // (player, props) do NOT rotate. ---
    glm::dquat orientation{1, 0, 0, 0};   // rotación del cuerpo (identidad = sin girar)
    glm::dvec3 angularVel{0, 0, 0};       // velocidad angular (rad/s, en el mundo)
    glm::dvec3 comOffset{0, 0, 0};        // centro de masa DESPLAZADO del centro geométrico (LOCAL, m).
                                          // ≠0 → apoyado, la gravedad hace PALANCA y el cuerpo VUELCA
                                          // hacia donde pesa (balance). =0 → equilibrado, no vuelca.

    // --- FORMA de colisión. Sphere (por defecto): esfera de `radius`. Box: caja de medios-lados
    // `halfExtents`, que colisiona con el terreno por sus 8 ESQUINAS → se apoya en su cara y vuelca
    // sobre la ARISTA de verdad (no como una esfera). `radius` sigue siendo el radio ENVOLVENTE
    // (broad-phase y colisión cuerpo-cuerpo, que sigue siendo esférica). ---
    // COMPOUND: varias cajas hijas en el marco LOCAL del cuerpo. Existe porque un vehículo con una
    // sola caja envolvente es un LADRILLO MACIZO: no hay interior donde estar, y "caminar dentro"
    // deja de tener sentido antes de empezar. Con una caja por pieza, el pasillo es hueco porque
    // NADIE lo rellena — el vacío no se modela, sale de no poner nada ahí.
    enum class Shape { Sphere, Box, Compound };
    Shape      shape = Shape::Sphere;
    glm::dvec3 halfExtents{0.5, 0.5, 0.5};   // solo si shape==Box (m); en Compound, la envolvente

    /** @brief Una caja hija de un cuerpo compuesto, en el marco LOCAL del cuerpo. */
    struct CompoundBox {
        glm::dvec3 center{0.0};
        glm::dquat rotation{1.0, 0.0, 0.0, 0.0};
        glm::dvec3 halfExtents{0.5};
        /// kg de ESTA pieza. Si TODAS las cajas la dan, la masa se reparte por pieza (densidad propia:
        /// el motor de hierro abajo, la cubierta de fibra arriba) y el centro de masas y la inercia
        /// salen de ahí. Si falta en alguna, se reparte por volumen como siempre. El total sigue siendo
        /// `RigidBody::mass`.
        double     mass = 0.0;
        /// m³ que la pieza DESPLAZA de verdad (su material, `masa/densidad`), para la flotación por volumen.
        /// 0 = la caja entera (una pieza maciza, o estanca como un depósito). Un bloque de hierro de 75 kg
        /// dibujado como caja de 0,13 m³ desplaza 0,01 m³: si no, flota como el corcho.
        double     volume = 0.0;
        /// ¿Tiene PIEL (el agua empuja en sus caras)? No en lo que ya modela su propio componente contra
        /// el agua: una hélice (BEM) o un timón (perfil) frenarían dos veces.
        bool       skin = true;
    };
    std::vector<CompoundBox> compound;        // solo si shape==Compound

    // El cuerpo NO GIRA (solo traslada). Un PERSONAJE es una esfera que no debe RODAR: si rueda, la
    // velocidad angular se convierte en avance por el contacto y sigue deslizándose aunque le pongas la
    // velocidad lineal a cero. Un objeto suelto (una piedra) sí quiere rodar → false por defecto.
    bool lockRotation = false;

    // Es un PERSONAJE: lo lleva un controlador de personaje (Jolt `CharacterVirtual`) en vez de un
    // rígido dinámico. Un rígido no es un personaje — emular a mano pisar escalones, pendientes,
    // "estar en el suelo" y la fricción sale mal pieza a pieza; el controlador lo hace nativo.
    bool isCharacter = false;
        /// PERSONAJE: si `characterHeight > 0` la forma es una CAPSULA de esa altura total y `characterRadius`
    /// de radio, con la base en `position − arriba·radius` (`radius` stays the height of the
    /// centre above the foot and the game's maths does not change). With 0 it is a sphere of `radius`
    /// (a 0.8 m ball at the feet and a head without volume: it slips under branches and waist-high walls).
    double characterHeight = 0.0;
    double characterRadius = 0.35;
    // Lo RELLENA la física: ¿el controlador dice que pisa suelo? (fuente de verdad para el salto).
    bool onGround = false;

    // "He cambiado `velocity` a propósito, aplícala" (un empujón, una explosión, lanzar algo). Un cuerpo
    // LIBRE lo posee el motor: re-imponerle su velocidad cada frame re-aplicaba la velocidad de
    // separación del solver una y otra vez → el objeto ganaba energía y SALÍA VOLANDO. La física
    // consume esta marca y la baja.
    bool velocityDirty = false;
    // "Ponlo AQUÍ" (`position` y `orientation`) y quieto. Para colocar de una vez un cuerpo dinámico
    // (una criatura que nace ya en su pose): el motor no teletransportaba cuerpos dinámicos, y montarlo
    // en otra pose y dejar que los motores lo llevaran le hacía caer en la pose de montaje. La física
    // consume esta marca y la baja; la velocidad lineal y angular quedan a 0.
    bool transformDirty = false;

    // FUERZA Y PAR QUE PONE EL JUEGO (N y N·m, en el MUNDO, sobre el centro de masas). La física los
    // aplica en CADA paso fijo hasta que el juego los cambie: no se consumen.
    //
    // ⚠️ `velocityDirty` IMPOSES a velocity: fine for a push, not for something self-sustained. A lifting
    // wing is a force competing with gravity every step; imposing velocities per frame would depend on fps
    // and cancel what physics does to it (a hit, a hinge pulling).
    glm::dvec3 externalForce{0.0};
    glm::dvec3 externalTorque{0.0};

    // NO CHOCA CON LOS PROPS (árboles, rocas): sólo con el terreno, lo colocado y lo dinámico. Para lo
    // que es tan grande que un árbol no le para, lo ARRANCA — y eso lo decide el juego por energía (una
    // criatura de 100 m contra un tronco inamovible rompía la física). Se lee al CREAR el cuerpo.
    bool ignoreProps = false;
    /// (29-11) ROZAMIENTO de su superficie (Coulomb, el de Jolt: se combina con el del otro por media geométrica). < 0 = el de Jolt
    /// (0,2). Una rueda de goma ~1,0; el terreno ~0,8 (tierra y hierba). Se lee al CREAR el cuerpo.
    double friction = -1.0;
    /// (29-11) TOPE DE VELOCIDAD ANGULAR (rad/s). < 0 = el de Jolt (¼ de vuelta por paso a 60 Hz: 47 rad/s). Una rueda de 0,5 m a
    /// 100 km/h gira a 56 rad/s: con el de serie Jolt la frenaba.
    double maxAngularVelocity = -1.0;
    /// (29-11) SIN EL AMORTIGUAMIENTO DE SERIE de Jolt (0,05/s lineal y angular: F = 0,05·m·v, un freno que no es de nadie). Lo que
    /// frena a un vehículo lo ponen sus piezas (rodadura, frenos, agua). A 56 km/h le quitaba 6,7 kN a una tractora de 8,6 t.
    bool noDefaultDamping = false;

    // SUELO POR CONSULTA lejos del jugador (más de TERRAIN_COLLIDE_UNIFORM_M): el motor COLOCA el cuerpo
    // a mano a "cota del terreno + su radio envolvente". Vale para una piedra suelta; para cuerpos
    // UNIDOS POR JUNTAS (una criatura) es veneno: cada hueso tiene otro radio (una falange de 17 m, un
    // tobillo de 1 m), cada uno se teletransporta a otra altura cada paso y las juntas se desgarran
    // (medido: huesos a 500-780 m/s posada a 300 m del jugador). `false` = lo sostiene sólo la colisión.
    bool groundByQuery = true;

    // FORMA DE COLISIÓN POR VOLÚMENES (esferas y cápsulas) en el marco del cuerpo. Si hay alguno, Jolt
    // choca con ELLOS en vez de con `compound`: un hueso de criatura con sus costillas y músculos, no la
    // caja que lo envuelve (un proyectil entre dos costillas no debe tocar nada). `compound` se queda
    // para lo que el juego calcula por su cuenta. Se cambia en caliente con `setCollisionPrims`.
    /// (29-11) `cylinder`: un CILINDRO de a a b y radio r (una RUEDA: rueda sobre su canto, no sobre una esfera).
    /// `rB ≥ 0` con `cylinder`: CONO TRUNCADO de radio `r` en a y `rB` en b (un tronco, una rama, un trozo de madera).
    struct CollisionPrim {
        bool capsule = false; glm::dvec3 a{0.0}, b{0.0}; double r = 0.0; bool cylinder = false; double rB = -1.0;
        /// ≥ 4 puntos (marco del cuerpo): esta pieza es su CASCO CONVEXO y lo demás no cuenta (un tramo de madera con
        /// el extremo cortado en V, que un cono no puede ser).
        std::vector<glm::dvec3> hull;
    };
    std::vector<CollisionPrim> collisionPrims;

    // Puntos de contacto LOCALES de la FORMA REAL del objeto (vértices del casco convexo). Si está
    // VACÍO y shape==Box, se usan las 8 esquinas de halfExtents. Rellénalo para que la colisión con el
    // terreno siga la forma REAL (no solo esfera/caja): cada vértice se prueba contra el suelo. Es el
    // primer paso de "colisión por la forma del objeto" — el modelo por-puntos de la dirección.
    // Con shape==Box y ≥ 4 puntos, Jolt usa su CASCO CONVEXO como forma (un trozo de roca partido), y `halfExtents`
    // debe ser su caja envolvente.
    std::vector<glm::dvec3> points;

    // ── EL VOLUMEN QUE DESPLAZA (opt-in): flotación con PAR ──────────────────────────────────────
    //
    // Sin esto el agua ve el cuerpo como una ESFERA en su centro con densidad fija (`waterForceOn`): da
    // empuje pero ningún par, así que un casco no se adriza, no escora y no cabecea. Con esto el agua
    // empuja CADA trozo donde está, y la estabilidad (altura metacéntrica, periodo de balanceo, vuelco)
    // sale sola de la forma. Lo construye `buildHullSegments` (Physics/HullVolume.h) desde las piezas.
    //
    // Un segmento es una columna vertical (eje Y LOCAL) de planta cuadrada. `spillY` es la cota LOCAL a
    // la que el agua de fuera llega a él: +inf = estanco (madera maciza, un compartimento cerrado);
    // la borda de un bote abierto; el fondo si tiene un boquete. Mientras el agua no la supere, ese
    // hueco DESPLAZA agua aunque esté vacío; cuando la supera, se inunda y deja de empujar.
    struct HullSegment {
        glm::vec3 center{0.0f};   ///< LOCAL (mismo marco que `compound`)
        float     halfY  = 0.0f;  ///< medio alto en Y local
        float     side   = 0.0f;  ///< lado de la planta (m)
        float     spillY = 0.0f;  ///< cota LOCAL de entrada del agua (+inf = estanco)
        float     fill   = 1.0f;  ///< fracción de la columna que DESPLAZA (una chapa fina, poco)
        /// Área (m²) de sus caras que dan AL EXTERIOR, por eje local: +x,+y,+z y −x,−y,−z. Es la que
        /// recibe el arrastre de presión: las caras interiores no ven el agua.
        glm::vec3 wetPos{0.0f}, wetNeg{0.0f};
    };
    std::vector<HullSegment> hull;
    /// La PIEL del casco: las caras de las piezas que dan al agua de fuera, con su normal de verdad. El
    /// agua empuja sobre ellas (presión de impacto ½·ρ·Cp·(v·n)² a lo largo de −n, y fricción ITTC
    /// tangente). Sin piel, el arrastre va a las caras de los vóxeles, que son siempre de ejes: una proa
    /// fina parecería una escalera de paredes de frente.
    struct HullPanel {
        glm::vec3 center{0.0f};   ///< LOCAL
        glm::vec3 normal{0.0f};   ///< LOCAL, hacia el agua
        float     area   = 0.0f;  ///< m²
        float     extent = 0.0f;  ///< medio lado del panel (para cuánto de él está mojado)
        uint32_t  box    = 0;     ///< de qué caja de `compound` es (la pieza que recibe el agua)
        /// (05-12) Cota LOCAL a la que el agua llega a esta cara: −inf = cara de fuera (siempre piel); finita = cara de DENTRO de un hueco
        /// que se inunda (bote abierto, boquete): es piel solo cuando el agua de fuera pasa de esa cota.
        float     spillY = -std::numeric_limits<float>::infinity();
    };
    std::vector<HullPanel> hullPanels;
    /// (05-12) Este paso el agua lo empujó con la PRESIÓN del líquido que lo resuelve (`IWorldProvider::waterPressureAt`),
    /// no con la cota: diagnóstico y tests.
    bool waterByPressure = false;
    double hullDragCd = 1.0;     ///< Cp de impacto (1 = estancamiento de una cara de frente)
};

/** @brief Un CONTACTO entre dos cuerpos. `normal` apunta de A hacia B (dirección para separarlos).
 *  `point` = punto de contacto en el mundo (brazo para el impulso ANGULAR → el choque hace girar). */
struct CollisionInfo {
    RigidBody* bodyA;
    RigidBody* bodyB;
    double penetration;
    glm::dvec3 normal;
    glm::dvec3 point{0.0};
};

/** @brief Axis-aligned static box for scene geometry collision. */
struct StaticBox {
    glm::dvec3 bmin;
    glm::dvec3 bmax;
};

/** @brief Caja ORIENTADA estática (objetos colocados: mesas, props…). center/halfExtents
 *  en mundo + rot (local→mundo, ortonormal). Caja ajustada al modelo, orientada a la
 *  superficie. */
struct StaticOBB {
    glm::dvec3 center;
    glm::dvec3 halfExtents;
    glm::dmat3 rot;
    /// DENSIDAD SUPERFICIAL del obstáculo (kg/m² = densidad del material × grosor). La lee la
    /// propagación del sonido (`Core::Propagation`): cuánto sonido ATRAVIESA el obstáculo sale de la
    /// ley de masas, así que una puerta de madera de 4 cm deja pasar mucho más que un muro de piedra.
    /// 0 = desconocida → la propagación supone mampostería (los muros de construcción ya colocados).
    float surfaceDensityKgM2 = 0.0f;
};

/** @brief UNA INSTANCIA de malla de colisión: qué forma, dónde y con qué escala.
 *
 *  ⚠️ La forma es la MALLA REAL del prop, no una primitiva. Un árbol no es una caja ni un cono, y
 *  una roca no es un cajón: con primitivas siempre queda holgura o se atraviesa. La malla ya está
 *  horneada en CPU para dibujarla, así que la colisión puede usar exactamente la misma geometría.
 *
 *  `shapeId` indexa el REGISTRO de mallas (`registerPropMesh`): la forma se construye UNA vez por
 *  prototipo (y por parte, para poder romper una rama sin tocar el resto) y se comparte entre todas
 *  sus instancias — construir un árbol AABB por instancia sería inviable. */
struct StaticMeshInstance {
    int        shapeId = -1;
    glm::dvec3 center{0.0};
    glm::dmat3 rot{1.0};
    double     scale = 1.0;
};

/** @brief CONO TRUNCADO estático: la forma real de un tronco o una rama.
 *
 *  ⚠️ Existe porque una CAJA no tiene la forma de un árbol. El tronco es un cono con taper y las
 *  ramas son conos finos inclinados; con cajas, las esquinas sobresalen ~14 cm de la madera visible
 *  y chocas con aire. Jolt trae `TaperedCylinderShape`, que es exactamente esto, así que el
 *  collider puede tener la forma del prop en vez de parecerse a ella.
 *
 *  `rot` lleva el eje Y local del cono a su dirección en el mundo (igual que en `StaticOBB`). */
struct StaticCone {
    glm::dvec3 center;      ///< punto medio del segmento, en el mundo
    double     halfHeight;  ///< media longitud del segmento
    double     rTop;        ///< radio en el extremo +Y local
    double     rBottom;     ///< radio en el extremo -Y local
    glm::dmat3 rot;
};

/**
 * @brief Main physics simulation coordinator.
 *
 * Owns rigid body storage, broad-phase acceleration structure, and collision state.
 */
class PhysicsEngine : public IEnvironment {
public:
    /** @brief Constructs an empty physics engine. */
    PhysicsEngine();
    ~PhysicsEngine();

    /**
     * @brief QUIÉN EJECUTA LAS TAREAS DE FONDO de la física (la malla del suelo, cercana y lejana).
     *
     * La física es una biblioteca aparte (`HarukaPhysics`) que también usa el servidor DGS sin el
     * motor, así que no puede llamar al pool central (`Core::Jobs::jobs()`, en `libHarukaEngine`). El motor se
     * pasa aquí al crearla. Without an executor (server, tests) each task runs on its own thread.
     * `urgent` = the near ground, which the character stands on NOW (frame priority).
     * El paso de Jolt NO pasa por aquí: va en un hilo a propósito, por determinismo.
     */
    using TaskRunner = std::function<void(std::function<void()> task, bool urgent)>;
    void setTaskRunner(TaskRunner runner);

    /**
     * @brief ALAMBRE DE LA MALLA DE COLISIÓN: activa la captura de la geometría que se le da a Jolt.
     *
     * Existe porque la disparidad del terreno se veía a ojo y no la detectaba ninguna medida: la sonda
     * de paridad compara la función con la malla (2 cm), los pies quedan a centímetros del suelo, y el
     * clipmap dibuja con quads de 4 m — la misma retícula que colisiona. Todo coherente, y aun así se
     * ve. Dibujando encima la malla que Jolt TIENE de verdad, la diferencia deja de ser una impresión.
     *
     * Apagado por defecto: la copia del parche de 200 km son ~88 k vértices (2 MB) por reconstrucción.
     */
    void setCollisionMeshDebug(bool on);
    bool isCollisionMeshDebug() const;
    /**
     * @brief Copia la malla capturada, en coordenadas de MUNDO. `outRevision` cambia cuando se
     *        reconstruye, así que el render solo re-sube los buffers cuando hace falta.
     * @return false si no hay captura (o está apagada).
     */
    bool getCollisionMeshDebug(std::vector<glm::dvec3>& outVerts, std::vector<uint32_t>& outTris,
                               glm::dvec3& outCenter, uint64_t& outRevision) const;

    /**
     * @brief EL ANILLO CERCANO tal cual lo colisiona Jolt, para que el RENDER lo dibuje.
     *
     * No es depuración: es el camino por el que el suelo dibujado deja de ser una segunda
     * evaluación de la función y pasa a ser **los mismos bytes** que se pisan.
     *
     * Mientras el terreno cercano lo genere el teselador, la paridad no puede ser exacta: los cuatro
     * nodos de cada quad coinciden, pero un quad no es plano y hay que partirlo en dos triángulos —
     * y `clipmap.tese` declara `layout(quads, equal_spacing, ccw)`, donde **qué diagonal usa el
     * teselador NO lo fija el spec de OpenGL**. Jolt sí la fija. La diferencia en el centro del quad,
     * medida sobre el terreno real, es de 2-4 cm bajo los pies y hasta 8,9 cm en el bloque.
     *
     * Se publican VÉRTICES E ÍNDICES ya montados, no las muestras y la regla para montarlos. La
     * diferencia importa: en cuanto hay dos montadores acaban divergiendo, y esa divergencia es
     * literalmente el bug que este camino existe para cerrar. El render sube lo que recibe.
     *
     * ⚠️ Los vértices están en el PLANO TANGENTE, no sobre la esfera. El punto con el que se generó
     * la muestra es `centro + dir·(R+h)`, pero Jolt NO vuelve a la esfera: coloca el nodo en el plano.
     * El desplazamiento tangencial (`x·h/R`, 3 cm en el borde del bloque) es parte de lo que se pisa,
     * y en cuanto los dos lados lo tienen deja de ser disparidad. "Corregirlo" volvería a separarlos.
     *
     * ⚠️ Dibujar en float RELATIVO a `anchor`, nunca en coordenadas de mundo: a 6,37e6 m un float
     * tiene ~0,5 m de resolución y el suelo temblaría. `anchor` no se mueve entre reconstrucciones.
     *
     * `outRevision` cambia solo cuando el anillo se reconstruye (al saltar el anclaje del clipmap),
     * así que el render re-sube la textura únicamente entonces.
     *
     * @return false si no hay anillo (servidor, tests, o el provider no da anillos).
     */
    struct NearGroundRing {
        /// Posiciones de MUNDO de los nodos con superficie. NO son "la función evaluada otra vez":
        /// salen de la misma función que monta el alambre y que describe lo que Jolt colisiona.
        std::vector<glm::dvec3> verts;
        /// Triangulación de Jolt (`(i,j)→(i+1,j+1)`), ya montada. Se publica hecha, y no las reglas
        /// para montarla, porque dos montadores acaban divergiendo — que es el bug entero.
        std::vector<uint32_t>   tris;
        glm::dvec3 anchor{0.0};   ///< Origen ESTABLE para dibujar en float (el punto de ancla).
        double     cell   = 0.0;  ///< Lado de la celda, m.
        double     extent = 0.0;  ///< Semi-alcance, m.
        uint64_t   revision = 0;  ///< Cambia solo al reconstruirse: el render re-sube solo entonces.
    };
    bool getNearGroundRing(NearGroundRing& out) const;

    /** @brief Adds a body to the simulation. */
    void addBody(std::shared_ptr<RigidBody> body);
    /** @brief Cambia si el cuerpo choca con los props (`RigidBody::ignoreProps`) YA CREADO: el cuerpo de
     *  Jolt nace en `addBody`, así que la marca puesta después no llegaba. false si no existe. */
    bool setIgnoreProps(const std::string& name, bool ignore);
    /** @brief (28-11) CAMBIA LA MASA de un cuerpo en marcha (lo que se gasta: el combustible de un depósito). Escala la masa y la inercia
     *  a la vez (`MotionProperties::ScaleToMass`) y deja el centro de masas donde estaba: para un depósito que se vacía despacio, el
     *  cambio de centro es pequeño y rehacer la forma con uniones colgando no compensa. */
    bool setBodyMass(const std::string& name, double massKg);
    /** @brief Sustituye la forma de colisión del cuerpo por estos volúmenes (ver
     *  `RigidBody::collisionPrims`), YA CREADO: rehace su forma en Jolt sin tocar su masa. */
    bool setCollisionPrims(const std::string& name, std::vector<RigidBody::CollisionPrim> prims);
    /** @brief Removes body by name. */
    void removeBody(const std::string& name);
    /** @brief Returns body by name or null when missing. */
    std::shared_ptr<RigidBody> getBody(const std::string& name);
    /** @brief Todos los cuerpos, solo lectura: para quien los necesita como OBSTÁCULO (el líquido 3D
     *  los mete como esferas sólidas que lo empujan, `World/Water/LiquidSea`). */
    const std::vector<std::shared_ptr<RigidBody>>& getBodies() const { return bodies; }

    // ── RAÍLES: mecanismos con UN grado de libertad ─────────────────────────────────────────────
    // Puertas, rampas, escotillas, torretas y suspensiones NO son animaciones (ver
    // `docs/archivo/PLAN_PUERTOS.md` §4). Son cuerpos restringidos, y por eso pueden BLOQUEARSE contra
    // lo que estorbe, CEDER cuando la carga supera su límite y viajar dentro de un vehículo en marcha
    // sin reautorizar nada. Aquí solo vive el MECANISMO: el dato autorizado en el asset es
    // `Game/Ports/Port.h`, que traduce a esto. ⚠️ `HarukaPhysics` no puede depender de `game/`, así
    // que la especificación se repite aquí a propósito — es la frontera de la librería, no un descuido.

    struct RailSpec {
        /// CUERDA: no es un tercer grado de libertad, es una unión que sólo TIRA. Se modela como la
        /// polea de Jolt con sus dos puntos fijos en el mismo sitio —el ANILLO—, así que su longitud
        /// es `|amarre A -> anillo| + |anillo -> amarre B|`: una cuerda que pasa por un anillo, tal
        /// cual. Cobrarla es bajar su longitud máxima, y por eso puede plegar un portalón de dos
        /// hojas: al acortar el recorrido tira primero de lo que menos se resiste.
        ///
        /// Lo que la distingue de una barra es el mínimo: `limits.x = 0` deja que se AFLOJE. Una
        /// unión que también empujara sería un vástago, y un portalón colgado de un vástago no se
        /// cae solo — que es justo lo que tiene que hacer.
        /// WELD: sin juego ninguno. Es el pestillo — ver `addLatch`. Está en el enum y no como un
        /// caso aparte porque `updateRails` recorre TODOS los raíles y hace un `static_cast` según el
        /// dof: marcar un pestillo como `Slider` para salir del paso habría casteado un
        /// `FixedConstraint` a `SliderConstraint` y leído basura.
        /// BALL (29-11): una RÓTULA con límites por eje — gira sobre `axis` dentro de `limits` (grados) y se INCLINA sobre los otros
        /// dos lo que dice `tiltDeg` (±): `.x` sobre la dirección ancla→cuerpo B, `.y` sobre la tercera. Es la QUINTA RUEDA de un camión
        /// (guiñada libre, cabeceo ±15°, balanceo ±3°): una bisagra de eje vertical bloquea el cabeceo y hace de tractora y remolque
        /// una viga rígida de 20 m — el morro quedaba en el aire. Sin motor ni muelle.
        /// STRUT (29-11): el PUNTAL de una rueda — la MANGUETA respecto al chasis: sube y baja a lo largo de `axis` con su MUELLE
        /// (`compliance`/`damping`; su largo libre deja el reposo a `springRest` m por DEBAJO del montaje: asentado con su carga, en el
        /// montaje) dentro de `limits` (m), y GIRA sobre ese mismo eje dentro de ±`steerDeg` con un motor de posición (la dirección;
        /// `railSetTarget` en grados). Con `steerDeg` 0 no gira. Los demás grados, fijos.
        enum class Dof   { Hinge, Slider, Rope, Weld, Ball, Strut };
        enum class Drive { Manual, Motor, Spring };
        Dof        dof   = Dof::Hinge;
        glm::dvec3 anchor{0.0};             ///< punto del eje, en MUNDO (double; se rebaja al marco local).
                                            ///< En una CUERDA es el ANILLO por el que pasa.
        /// Sólo CUERDA: dónde se amarra en cada cuerpo, en MUNDO. Con el raíl de bisagra o guía los
        /// dos cuerpos se juntan en `anchor`; una cuerda se ata en dos sitios distintos y pasa por un
        /// tercero, así que hacen falta los tres puntos.
        glm::dvec3 tieA{0.0}, tieB{0.0};
        glm::dvec3 axis{0.0, 1.0, 0.0};     ///< eje del giro/deslizamiento, en MUNDO
        glm::dvec2 limits{0.0, 90.0};       ///< [min,max]: GRADOS si Hinge, METROS si Slider/Rope
        double     springRest = 0.0;        ///< Sólo STRUT: el reposo del muelle (largo libre), m por debajo del montaje
        double     steerDeg = 0.0;          ///< Sólo STRUT: lo que puede girar sobre su eje (±grados; 0 = no dirige)
        double     steerTorque = 0.0;       ///< Sólo STRUT: par del motor de dirección (N·m)
        /// Sólo STRUT: la RIGIDEZ (N·m/rad) y el AMORTIGUAMIENTO (N·m·s/rad) del servo de dirección. 0 = el de mecanismo (20 Hz), que
        /// Jolt saca de la inercia de los DOS cuerpos que une — chasis y mangueta, sin la rueda que cuelga de ella: con una mangueta
        /// ligera la dirección quedaba de goma (llegaba al 60 % de lo pedido, medido 28-11).
        double     steerStiffness = 0.0, steerDamping = 0.0;
        glm::dvec2 tiltDeg{0.0, 0.0};       ///< Sólo BALL: inclinación permitida (±grados) sobre la dirección ancla→B y sobre la tercera
        Drive      drive      = Drive::Manual;
        double     motorForce = 0.0;        ///< N·m (Hinge) o N (Slider). Solo con Drive::Motor
        /// A qué RITMO obedece el motor: m/s en una cuerda o guía, grados/s en una bisagra. 0 = al
        /// instante.
        ///
        /// ⚠️ Hace falta porque un cabrestante no teletransporta. Sin esto, pedirle una longitud a
        /// una cuerda la ponía de golpe y el portalón daba un tirón; y la alternativa fácil —irla
        /// acortando un poco cada frame— ataría el mecanismo a los fps, que es justo lo que este
        /// motor no hace en ningún otro sitio. El avance se aplica en `updateRails`, que corre
        /// dentro del PASO FIJO, así que la maniobra dura lo mismo a 30 que a 200 fps.
        double     speed = 0.0;
        /// EL MUELLE, y sólo se miran con `Drive::Spring`. `compliance` es 1/k (m/N en una guía,
        /// rad/(N·m) en una bisagra) y `damping` es la `c` de `F = -k·x - c·v`. Van a
        /// `ESpringMode::StiffnessAndDamping` de Jolt tal cual: `k = 1/compliance`.
        ///
        /// ⚠️ `Drive::Spring` NO HACÍA NADA hasta el 2026-09-07. `addRail` sólo configuraba el motor
        /// `if (drive == Motor)`, así que un muelle salía como un deslizante LIBRE con topes: se
        /// desplomaba hasta el fondo del recorrido y se quedaba ahí. El reposo del muelle es SIEMPRE
        /// el 0 —la postura de montaje, que es lo que `Game/Ports/Port.h` dice que significan los
        /// límites—, y no un extremo: así el signo del recorrido no depende de en qué orden le
        /// tocaran los dos cuerpos a `addRail`, que es algo que el llamante no controla.
        double     compliance = 0.0;
        double     damping    = 0.0;
        double     breakForce = 0.0;        ///< la unión CEDE por encima de esto; <=0 = irrompible
    };

    struct RailInfo {
        double value   = 0.0;    ///< posición actual (grados o metros)
        double force   = 0.0;    ///< magnitud que atraviesa la unión ahora mismo
        double motorLoad = 0.0;  ///< BISAGRA con motor: par que usa el motor (N·m), para saber si aguanta
        bool   blocked = false;  ///< el motor no puede con lo que se le opone → se queda a medias
        bool   broken  = false;  ///< la unión cedió; el mecanismo ya no obedece
        /// AND WHERE IT IS: the rail's axis and limits, so whoever draws or inspects it needs no parallel
        /// list of `RailSpec`s.
        RailSpec spec{};
    };

    /**
     * @brief CLAVA dos cuerpos: una unión rígida, sin grados de libertad. Devuelve su id, o -1.
     *
     * Es el pestillo. Un portalón izado y colgando de la cuerda sigue siendo un péndulo: cabecea con
     * cada ola y la cuerda es lo único que lo sujeta. Estibado de verdad se ENCAJA en la borda y deja
     * de tener juego — lo que se mueve con el barco no es que la cuerda lo siga, es que ya es parte
     * del casco.
     *
     * Se quita con `removeRail`, que es lo que suelta la maniobra otra vez.
     */
    int  addLatch(const std::string& bodyA, const std::string& bodyB, const glm::dvec3& point);

    /**
     * @brief Los cuerpos de `bodyNames` dejan de chocar ENTRE LAS PAREJAS indicadas (índices en esa
     *        lista). Todo lo demás sigue chocando como siempre.
     *
     * ⚠️ WHY: there are only two layers (`NON_MOVING`/`MOVING`) and no group filter, so everything moving
     * collides with everything moving, including two pieces a constraint holds together on purpose (a
     * telescopic suspension's sleeve and rod overlap 0.35 m because one SLIDES inside the other: the
     * contact solver pushes them apart while the spring pulls).
     *
     * Se resuelve con el `GroupFilterTable` de Jolt: un grupo por vehículo, un subgrupo por cuerpo,
     * y se desactivan sólo las parejas que van unidas. La banda de oruga y la rueda NO son una de
     * ellas —ahí no hay restricción, hay contacto— y siguen chocando, que es lo que sostiene el
     * vehículo.
     */
    void setNoCollidePairs(const std::vector<std::string>& bodyNames,
                           const std::vector<std::pair<int, int>>& pairs);

    /** @brief Une dos cuerpos por un raíl. Devuelve el id, o -1 si algún cuerpo no existe.
     *         `bodyA` es el marco (el casco) y `bodyB` la hoja (la puerta). */
    int  addRail(const std::string& bodyA, const std::string& bodyB, const RailSpec& spec);
    /** @brief PIDE una posición al motor. No la impone: si algo bloquea, se queda donde pueda. */
    /** @brief (29-11) EL EJE de una bisagra que gira (una rueda): un MOTOR DE VELOCIDAD que lleva el giro de B respecto de A a
     *  `omega` rad/s con `torqueLimit` N·m de tope (0 = suelto), y `frictionTorque` N·m de rozamiento propio (la rodadura). La tracción
     *  (velocidad del motor/relación, tope = lo que pasa el embrague) y el FRENO (velocidad 0, tope = su par) son esto mismo: Jolt lo
     *  resuelve implícito, estable aunque la rueda esté en el aire. */
    bool railSetSpin(int railId, double omega, double torqueLimit, double frictionTorque);
    /** @brief El par que el motor de `railSetSpin` hizo en el último paso (N·m, con signo: + hacia `omega`). */
    double railSpinTorque(int railId) const;
    bool railSetTarget(int railId, double target);
    /** @brief Más iteraciones del solver para ESTA unión (0 = las de siempre). Para cadenas largas que
     *  cargan mucho (el ala de una criatura de 100 m): medido, una falange de 1,4 t cambiaba 333-512 m/s
     *  en un frame con sólo 67-142 g de fuerza del juego — el golpe salía de las restricciones de Jolt. */
    bool railSetSolverSteps(int railId, int velocitySteps, int positionSteps);
    /** @brief Estado actual del mecanismo. false si el id no existe. */
    bool railGet(int railId, RailInfo& out) const;
    /** @brief Quita el raíl (la hoja queda suelta, como cuando se rompe). */
    void removeRail(int railId);

    /** @brief Registers a static AABB for scene geometry collision. */
    void addStaticBox(const glm::dvec3& center, const glm::dvec3& halfExtents);
    /** @brief Removes all static boxes (e.g. on scene reload). */
    void clearStaticBoxes();

    /** @brief Registra/limpia cajas orientadas de objetos colocados (mesas, estaciones). */
    void addPlacedOBB(const glm::dvec3& center, const glm::dvec3& halfExtents, const glm::dmat3& rot,
                      float surfaceDensityKgM2 = 0.0f);
    // Obstáculos colocados (paredes/estructuras) — para navegación/propagación (sonido, conjuros).
    const std::vector<StaticOBB>& getPlacedOBBs() const { return placedOBBs; }
    /** @brief Caja orientada TEMPORAL (un muro de hechizo, una placa de hielo): se quita por su id sin
     *  tocar las demás. Entra en los estáticos de Jolt y en el solver a mano como las colocadas. */
    int  addTransientOBB(const glm::dvec3& center, const glm::dvec3& halfExtents, const glm::dmat3& rot,
                         float surfaceDensityKgM2 = 0.0f);   ///< una PUERTA de madera no suena como un muro
    void removeTransientOBB(int id);
    const std::vector<StaticOBB>& getTransientOBBs() const { return transientList; }
    void clearPlacedOBBs();
    /** @brief Sube cada vez que cambia el mundo ESTÁTICO. Jolt reconstruye sus cuerpos estáticos solo
     *  cuando cambia — son estáticos y tocarlos es raro (colocar/romper), no cosa de cada frame. */
    uint64_t staticsVersion() const { return m_staticsVersion; }

    // ── LAS PAREDES DEL CAMPO VOLUMÉTRICO (cuevas, lo picado) ───────────────────────────────────
    //
    // Una malla por chunk, con su propia forma de Jolt: NO se registra como prop porque los props
    // se vacían y recolocan enteros en cada `syncPropColliders`, y una cueva no es una instancia de
    // un prototipo. La forma (árbol AABB) se construye sólo cuando ESA malla cambia; el cuerpo se
    // recrea en cada `syncStatics` como todos los estáticos (es barato: la forma se comparte).
    /** @brief Sustituye (o crea) la malla de colisión de un chunk. Vértices `xyz` RELATIVOS a `origin`. */
    void setVoxMesh(uint64_t key, const float* verts, size_t vertCount, const uint32_t* idx, size_t idxCount,
                    const glm::dvec3& origin);
    void removeVoxMesh(uint64_t key);
    struct VoxMeshData {
        std::vector<float>    verts;
        std::vector<uint32_t> idx;
        glm::dvec3            origin{0.0};
        uint64_t              revision = 0;   ///< sube con cada `setVoxMesh`: la forma se rehace sólo entonces
    };
    const std::unordered_map<uint64_t, VoxMeshData>& voxMeshes() const { return m_voxMeshes; }

    /** @brief Cajas de los RECURSOS del mundo (árboles/rocas) — lista aparte porque se
     *  regeneran al moverse, independiente de los objetos colocados. */
    void addPropOBB(const glm::dvec3& center, const glm::dvec3& halfExtents, const glm::dmat3& rot);
    void clearPropOBBs();
    const std::vector<StaticOBB>& getPropOBBs()    const { return propOBBs; }

    /** @brief Añade un CONO TRUNCADO (tronco o rama). Ver `StaticCone`: una caja no tiene la forma
     *  de un árbol y se choca con sus esquinas. */
    void addPropCone(const glm::dvec3& center, double halfHeight, double rTop, double rBottom,
                     const glm::dmat3& rot);
    void clearPropCones();
    const std::vector<StaticCone>& getPropCones() const { return propCones; }

    /** @brief Registra una MALLA de colisión y devuelve su id (o -1 si no es válida).
     *
     *  Se construye una sola vez por prototipo/parte: el `MeshShape` de Jolt monta un árbol AABB y
     *  eso es lo caro (medido en este motor: 700 ms para 257k vértices), así que por instancia sería
     *  inviable. Con ~300 vértices por prototipo el coste es despreciable.
     *
     *  `verts` son posiciones en el marco LOCAL del prop (base en el origen, +Y arriba, sin escalar)
     *  e `idx` los índices de triángulo. GL-free: solo números. */
    int  registerPropMesh(const float* verts, size_t vertCount, const uint32_t* idx, size_t idxCount);
    /** @brief Coloca una instancia de una malla ya registrada. */
    void addPropMeshInstance(int shapeId, const glm::dvec3& center, const glm::dmat3& rot, double scale);
    void clearPropMeshInstances();
    const std::vector<StaticMeshInstance>& getPropMeshInstances() const { return propMeshes; }

    /** @brief Mallas de colisión de lo CONSTRUIDO (asentamientos): misma forma compartida que los
     *  props (`registerPropMesh`), pero en una lista APARTE — la de props se vacía entera en cada
     *  `syncPropColliders`. Quien las pone las renueva (p. ej. solo las cercanas al jugador). */
    void setPlacedMeshes(std::vector<StaticMeshInstance> list);
    void clearPlacedMeshes();
    const std::vector<StaticMeshInstance>& getPlacedMeshes() const { return placedMeshes; }

    const std::vector<StaticBox>& getStaticBoxes() const { return staticBoxes; }
    /** @brief Empuja una esfera fuera de los OBB colocados (te subes encima o te frena).
     *  Devuelve el centro corregido; pone grounded=true si el empuje fue a favor de 'up'. */
    glm::dvec3 resolveSphere(const glm::dvec3& center, double radius,
                             const glm::dvec3& up, bool& grounded) const;

    /** @brief Avanza la simulación UN paso del tamaño dado. Normalmente NO se llama directo: usar
     *  `advance()`, que trocea en pasos fijos. Directo solo para tests deterministas. */
    void update(double deltaTime);

    /** @brief Avanza la simulación con TIMESTEP FIJO (acumulador). Llamar 1×/frame con el dt de
     *  reloj. Determinista → cliente y servidor coinciden. Ver kFixedDt. */
    void advance(double frameDt);

    /** @brief Pasos fijos (1/60 s) que ejecutó el último `advance` (para el panel F5: cuánta
     *  simulación pagó el frame). 0 en frames en los que el acumulador no llega a un paso. */
    int lastSteps() const;

    /** @brief Paso fijo de la simulación (s). 1/60. La misma constante la usa el DGS. */
    static constexpr double kFixedDt  = 1.0 / 60.0;
    static constexpr double kMaxAccum = 0.25;   // tope anti-espiral (no recuperar >0.25 s de golpe)
    /** @brief Sets constant gravity acceleration. */
    /** @brief Callback de SPLASH: se dispara cuando un cuerpo dinámico CRUZA la superficie del mar
     *  hacia dentro con velocidad de entrada apreciable. (pos superficie, velocidad de impacto,
     *  radio). El juego lo engancha para emitir partículas PBF → acopla rígidos↔fluido. */
    void setWaterEntryCallback(std::function<void(const glm::dvec3&, const glm::dvec3&, double)> cb) {
        m_onWaterEntry = std::move(cb);
    }

    void setGravity(glm::dvec3 g) { gravity = g; }
    /** @brief Returns current gravity acceleration. */
    glm::dvec3 getGravity() const { return gravity; }

    /**
     * @brief FUERZA del agua sobre un cuerpo (N): empuje de Arquímedes + arrastre. 0 si no hay agua.
     *
     * ⚠️ IT LIVES HERE, IN ONE PLACE, BECAUSE THERE ARE TWO INTEGRATORS (with Jolt compiled
     * `integrateForces()` does not run). Two copies would drift at the first tweak.
     *
     * What it does, and against what:
     *  · The surface is `IWorldProvider::waterSurfaceAt` — the height WITH THE WAVE, the same the shader
     *    draws (not a sphere of radius R).
     *  · Buoyancy opposes GRAVITY: `-g·f·ratio·m`.
     *  · Drag pulls the velocity toward THE WATER'S (`waterVelocityAt`), not zero: that is what carries
     *    things ashore. See docs/history/2026-08-24-buoyancy-dead-in-game.md
     *
     * También dispara el callback de splash y mantiene `body.inWater` (por eso no es `const` en el
     * cuerpo). `dt` solo se usa para el amortiguado; la fuerza devuelta ya es la del instante.
     *
     * @param gravityAcc aceleración gravitatoria en el punto (m/s²) — la misma que integra el llamador.
     * @param comWorld   centro de masas en el mundo (para el par); null = `position`.
     * @param torqueOut  par del agua sobre el centro de masas (N·m). Solo lo hay con `body.hull`: la
     *                   esfera empuja en su centro y no da par.
     */
    glm::dvec3 waterForceOn(RigidBody& body, const glm::dvec3& gravityAcc, double dt,
                            const glm::dvec3* comWorld = nullptr, glm::dvec3* torqueOut = nullptr);
    /** @brief Centro de masas del cuerpo en el mundo: el que calcula Jolt de su forma y sus masas por
     *  pieza; sin Jolt, `position + orientation·comOffset`. Lo necesita quien aplica fuerzas fuera del
     *  centro (una hélice, un timón) para poner su par en `externalTorque`. */
    glm::dvec3 centerOfMassWorld(const RigidBody& b) const;
    /** @brief Densidad del agua (kg/m³) que usa la flotación por volumen. */
    static constexpr double kWaterDensity = 1025.0;

    /** @brief Sets the ambient WIND velocity (m/s) used for aerodynamic drag. The
     *  atmosphere (WorldSystem) provides it; the engine applies it per active body
     *  in integrateForces (O(bodies), inherentemente localizado — sin coste global). */
    void setWind(const glm::dvec3& windVel) { m_wind = windVel; }
    /// La rotación del marco (IEnvironment::frameRotation): por defecto la del planeta (`Planet::planetSpinVector`).
    glm::dvec3 frameRotation() const override { return m_frameOmega; }
    void setFrameRotation(const glm::dvec3& omega) { m_frameOmega = omega; }
    
    // ── EL ENTORNO (IEnvironment): lo que ven las telas y los líquidos, el mismo de los rígidos ──
    glm::dvec3 gravityAt(const glm::dvec3& worldPos) const override;
    bool groundSphereAt(const glm::dvec3& worldPos, glm::dvec3& outCenter, double& outRadius) const override;
    bool windNear(const glm::dvec3& center, double radius) const override;
    glm::vec3 windAt(const glm::dvec3& worldPos) const override { return m_windZones.sample(worldPos); }
    /** @brief Las ZONAS de viento local (tormenta, hechizo): las pone el juego, las avanza `advance`
     *  con el reloj de la simulación y las leen todos los solvers por `windAt`. */
    WindField& windZones() { return m_windZones; }

    /** @brief Returns collision events from last update. */
    const std::vector<CollisionInfo>& getCollisions() const { return collisions; }
    /** @brief Replaces broad-phase octree root. */
    void initOctree(glm::dvec3 center, double size) {
        octree = std::make_unique<Octree>(center, size);
    }
    
    /** @brief Inyecta la ventana al mundo (gravedad + mar + terreno). El motor no conoce
     *  WorldSystem/PlanetarySystem; el llamador pasa un adaptador (ver WorldProvider.h). */
    void setWorldProvider(IWorldProvider* provider) { m_world = provider; }
    /** @brief El proveedor de mundo inyectado (agua/terreno/gravedad), o nullptr. Lo usa el
     *  PropSystem para la hierba sumergida (`waterSurfaceAt`), sin duplicar la ventana. */
    const IWorldProvider* worldProvider() const { return m_world; }
    
    /**
     * @brief Calculates gravitational acceleration at a world position.
     * 
     * Sums gravitational contributions from all celestial bodies in the world.
     * @param worldPos Position in world space
     * @param outGravityDir Output direction of gravity (normalized)
     * @return Gravitational acceleration magnitude (m/s²)
     */
    double calculateGravityAtPosition(const glm::dvec3& worldPos, glm::dvec3& outGravityDir);
    
    /**
     * @brief Calculates gravity contribution from a single celestial body.
     * @param body Celestial body to calculate gravity from
     * @param worldPos Test position in world space
     * @return Gravitational acceleration vector (m/s²)
     */
    glm::dvec3 calculateGravityContribution(const GravBody& body, const glm::dvec3& worldPos);
    
    /**
     * @brief Checks if a position collides with terrain.
     * @param worldPos Position to check for collision
     * @param outCollisionPoint Optional: world position of collision point
     * @param outCollisionNormal Optional: surface normal at collision point
     * @return true if collision detected, false otherwise
     */
    bool checkTerrainCollision(
        const glm::dvec3& worldPos,
        glm::dvec3* outCollisionPoint = nullptr,
        glm::dvec3* outCollisionNormal = nullptr);
    
    /**
     * @brief Applies gravity force to an object.
     * @param worldPos Current position of the object
     * @param deltaTime Time step
     * @param inOutVelocity Velocity to update with gravity acceleration
     */
    void applyGravity(const glm::dvec3& worldPos, double deltaTime, glm::dvec3& inOutVelocity);
    
    /**
     * @brief Sets the gravitational constant.
     * @param G Gravitational constant to use
     */
    void setGravitationalConstant(double G) { gravitationalConstant = G; }
    
    double getGravitationalConstant() const { return gravitationalConstant; }
    

private:
    /// Flotación por VOLUMEN (cuerpos con `hull`): fuerza y par por segmento. Ver `waterForceOn`.
    glm::dvec3 hullWaterForce(RigidBody& body, const glm::dvec3& gravityAcc, const glm::dvec3& com,
                              glm::dvec3* torqueOut);

    std::vector<std::shared_ptr<RigidBody>> bodies;
    std::vector<StaticBox>                  staticBoxes;
    std::vector<StaticOBB>                  placedOBBs;   // objetos colocados por el jugador
    std::vector<std::pair<int, StaticOBB>>  transientOBBs;   // temporales (hechizos), por id
    std::vector<StaticOBB>                  transientList;   // las mismas, planas (lo que se lee)
    int                                     nextTransientId = 1;
    uint64_t                                m_staticsVersion = 0;  // ver staticsVersion()
    std::unordered_map<uint64_t, VoxMeshData> m_voxMeshes;
    std::vector<StaticOBB>                  propOBBs;     // recursos del mundo (rocas/casas)
    std::vector<StaticCone>                 propCones;    // troncos y ramas (forma real)
    std::vector<StaticMeshInstance>         propMeshes;   // props con su MALLA exacta
    std::vector<StaticMeshInstance>         placedMeshes; // lo construido (asentamientos), ver `setPlacedMeshes`
    std::vector<CollisionInfo> collisions;
    glm::dvec3 gravity{0.0, -9.81, 0.0};

    // Arrastre aerodinámico: viento ambiente (m/s) + coeficientes SUAVES (la
    // resistencia del aire amortigua hacia 0; el viento empuja sutilmente). Valores
    // pequeños para no zarandear al jugador; afecta sobre todo a objetos sueltos.
    std::function<void(const glm::dvec3&, const glm::dvec3&, double)> m_onWaterEntry; // splash al entrar al agua
    glm::dvec3 m_wind{0.0};
    glm::dvec3 m_frameOmega = World::Planet::planetSpinVector();   ///< el giro del planeta (ver `frameRotation`)
    WindField  m_windZones;        // viento LOCAL por zonas (ver windZones)
    double     m_airDamp  = 0.10;  // amortiguación del aire (1/s) hacia velocidad 0
    double     m_windCoef = 0.010; // acoplamiento cuadrático con la vel. relativa al viento

    std::unique_ptr<Octree> octree;

    // Ventana al mundo (gravedad + mar + terreno). Inyectada; el motor no conoce el resto del engine.
    IWorldProvider* m_world = nullptr;
    double gravitationalConstant = 6.67430e-11;
    double m_accum = 0.0;   // acumulador del timestep fijo (ver advance)
    int    m_lastSteps = 0; // pasos fijos del último advance (panel F5)

    // Fase 1 — wrapper de Jolt (PIMPL): Jolt NO aparece en este header (forward-decl). Solo se crea si
    // se compiló con HARUKA_HAS_JOLT; si no, `m_jolt` queda null y el motor usa el solver a mano.
    struct JoltImpl;
    std::unique_ptr<JoltImpl> m_jolt;

    /** @brief Integrates external forces for all bodies. */
    void integrateForces(double dt);
    /** @brief Detects collisions and fills collision list. */
    void detectCollisions();
    /** @brief Resolves collision responses for detected contacts. */
    void resolveCollisions();
    /** @brief Resolves sphere vs static AABB contacts. */
    void resolveStaticCollisions();
    /** @brief Runs broad-phase AABB traversal/culling. */
    void broadPhaseAABB();
};

}} // namespace Haruka::Physics

// Back-compat aliases during the namespace migration.
