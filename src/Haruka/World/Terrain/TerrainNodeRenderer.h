/**
 * @file TerrainNodeRenderer.h
 * @brief El pase de terreno por NODOS, entero (v5, F3). Opt-in con `HARUKA_TERRAIN_V5=1`.
 *
 * Junta las cinco piezas que ya están probadas por separado —selector con horizonte y frustum, pool
 * con LRU, generador en GPU, cosido entre niveles y el shader que lee el pool— y las corre por frame.
 *
 * ── POR QUÉ VIVE AQUÍ Y NO EN `Planet.cpp` ──────────────────────────────────────────────────────
 *
 * `Planet.cpp` es el fichero con más cicatrices del repo: tres superficies coplanares peleándose por
 * el z-buffer, un sesgo de profundidad que decide quién gana, y una vista de depuración que existe
 * solo para saber cuál pintó un píxel. Meter un cuarto camino ahí dentro sería repetir la historia.
 *
 * Encapsulado, el diff en `Planet.cpp` es un miembro y dos líneas, y se puede BORRAR de un tirón si
 * no funciona. Esa reversibilidad es la que permite probarlo en el juego sin apostar nada.
 *
 * ⚠️ Y por eso mismo es EXCLUYENTE, no aditivo: cuando está activo, la malla base y el clipmap NO se
 * dibujan. Dos superficies coplanares más serían exactamente el bug que el v5 viene a quitar.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>
#include <functional>
#include <list>

#include "Haruka/World/Terrain/TerrainLOD.h"   // TERRAIN_RING_FINE_CELL: la celda de la malla que se PISA
#include "Haruka/World/ViewCull.h"   // OcclusionMap: no dibujar lo tapado (Hi-Z)
#include "Haruka/World/Terrain/TerrainNode.h"
#include "Haruka/World/Terrain/TerrainNodePool.h"   // nodeKey
#include "Haruka/World/Terrain/TerrainNodeGpu.h"
#include "Haruka/RHI/RHIDevice.h"
#include "Haruka/RHI/RHIContext.h"
#include "Haruka/RHI/RHIResources.h"
#include "Haruka/RHI/RHIGPUScope.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/Tools/Profiler.h"   // HARUKA_PROFILE: el reparto del CPU del pase v5 (select/stride/gen)
#include "Haruka/World/Props/LoadController.h"   // el lazo de ms de la franja de rompiente
#include "Haruka/World/Water/PlanetWater.h"       // el agua de columnas: su vista por nodo
#include <chrono>

namespace Haruka::World { namespace Terrain {

class TerrainNodeRenderer {
public:
    /** @brief ¿Está activado el camino v5? Se lee UNA vez (getenv por frame es búsqueda lineal). */
    /// ⚠️ ACTIVO POR DEFECTO desde el 2026-08-24: el pase de nodos ES el terreno. `HARUKA_TERRAIN_V5=0`
    /// lo apaga, pero ya no hay clipmap detrás — sin él no se dibuja suelo.
    static bool enabled() {
        static const bool s_on = [] {
            const char* e = std::getenv("HARUKA_TERRAIN_V5");
            return !(e && e[0] == '0');
        }();
        return s_on;
    }

    /**
     * @brief Presupuesto de error en píxeles, ajustable sin recompilar (`HARUKA_TERRAIN_V5_ERRPX`).
     *
     * ⚠️ EXISTE PORQUE EL VALOR CORRECTO NO SE PUEDE DEDUCIR, HAY QUE MEDIRLO, y cada medida cuesta
     * reconstruir el juego. Con 1 px el selector pidió **1 011 nodos** y el pase se fue a 53 ms
     * (contra 26 del clipmap): 1 011 draws de 32 768 triángulos son 33 M de triángulos por frame.
     * El error por téxel y el coste no son la misma curva, y sin poder barrer el parámetro la
     * pregunta "¿es el diseño o es la constante?" no tiene respuesta.
     */
    static double errorPx() {
        static const double s_px = []() {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_ERRPX");
            return v ? std::atof(v) : (double)TERRAIN_NODE_ERROR_PX;
        }();
        return s_px;
    }

    /**
     * @brief Píxeles que se quieren entre VÉRTICES al dibujar (`HARUKA_TERRAIN_V5_VERTPX`).
     *
     * ⚠️ ES OTRA COSA QUE `errorPx`, Y CONFUNDIRLAS ERA EL BUG. `errorPx` decide cuánto DETALLE
     * necesita el heightmap (a qué nivel se subdivide); esto decide cuántos TRIÁNGULOS se dibujan de
     * él. Estaban acoplados —un vértice por téxel— así que con un téxel de 1 px salía **un vértice
     * por píxel**: 1 011 nodos × 32 768 triángulos = 33 M por frame, y el pase a 53 ms contra los 26
     * del clipmap.
     *
     * El clipmap dibuja quads de 4,1 px, y por eso 4 es el valor que hace la comparación justa.
     */
    /** @brief Vista de depuración del pase (`HARUKA_TERRAIN_V5_DEBUG`). Ver `terrain_node.frag`. */
    /// Fuerza la vista de depuración desde código (>=0). `debugView()` la lee de una variable de
    /// entorno UNA vez, así que un test no puede cambiarla: esto es la puerta para hacerlo.
    void setDebugViewOverride(int v) { m_debugOverride = v; }

    /// Fraccion de la profundidad que se admite perder por el diezmado bajo el agua. 0,25 sale de la
    /// medida: con un cuarto de la profundidad, el salto de la banda deja de mover el regimen somero
    /// (Green, rompiente, espuma) lo bastante para verse como un circulo.
    static constexpr double kWaterReliefFrac = 0.25;
    /** @brief `HARUKA_TERRAIN_V5_WATERFIX=0` apaga LOS DOS parches de costa (tope de zancada y
     *  particion bajo agua somera) para medir su coste en el juego con `HARUKA_PROF_LOG`. Existe
     *  porque el volcado de GPU del 20-09 dio `v5.agua` 22-26 ms de 36-42 del terreno en la costa, y
     *  la unica forma honesta de atribuirselo es apagarlo y volver a medir en la MISMA escena. */
    static bool waterFixOn() {
        static const bool s_on = [] { const char* e = std::getenv("HARUKA_TERRAIN_V5_WATERFIX");
                                      return !(e && e[0] == '0'); }();
        return s_on;
    }

    static int debugView() {
        static const int s_v = []() {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_DEBUG");
            return v ? std::atoi(v) : 0;
        }();
        return s_v;
    }

    /**
     * @brief INTERRUPTORES DE BISECCION (`HARUKA_TERRAIN_V5_*`). Existen para responder "¿desde
     *        cuando?" en una ejecucion en vez de en una tarde de hipotesis.
     *
     * ⚠️ Se anadieron el 2026-08-25 porque los pinchos reportados sobrevivieron a CUATRO causas
     * medidas y descartadas (caida profunda a ancestro, hambre del selector, rango vacio, el
     * `SwapWindow` del generador). Reconstruir los 3,07 M de vertices en CPU da **+0,0000 m** de
     * exceso sobre el campo, asi que la aritmetica no es. Lo que queda es aislar POR SUBSISTEMA.
     *
     *   · `STRIDE=n`  fija el stride de TODOS los nodos a n (1,2,4…), como antes de que fuera por
     *                 nodo. Si los pinchos se van, son del stride por nodo o de su cosido.
     *   · `MORPH=1`   DEVUELVE el geomorph, que ahora va apagado por defecto (ver `morphOn`). El
     *                 aviso que habia aqui —"sin morph reaparecen los escalones entre niveles"— era
     *                 cierto en metros y enganoso en pantalla: ese salto subtiende 0,03 px al
     *                 relevo, y a cambio el morph desplazaba el suelo medio metro de forma
     *                 permanente. Medido con la vista 10 y mirado: sin morph no aparece ni un pop.
     */
    static uint32_t forcedStride() {
        static const uint32_t s_v = []() -> uint32_t {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_STRIDE");
            if (!v) return 0;
            const long n = std::strtol(v, nullptr, 10);
            return (n >= 1 && n <= 64) ? (uint32_t)n : 0u;
        }();
        return s_v;
    }
    /**
     * @brief ¿Se aplica el geomorph por distancia? **APAGADO POR DEFECTO desde el 2026-08-30.**
     *
     * ⚠️ EL MORPH TAPABA UN POP DE 0,03 PIXELES Y COSTABA 0,5 m DE SUELO. Existe para ocultar el
     * salto del momento en que un nodo se funde con su padre, mezclando hacia la superficie del padre
     * antes del relevo. Pero la rampa (`clamp(2(errPx - e)/errPx)`) llega a 1 en cuanto `e` baja de
     * `errPx/2`, o sea que el nodo dibuja ENTERAMENTE la superficie de su padre durante casi toda su
     * vida — no solo al fundirse.
     *
     * Las dos mitades de la cuenta, con cifras del propio banco:
     *
     *   · Lo que TAPA: `terrain_node_morph_no_pop` da 1,231 m como peor salto (nivel 11 -> 10). Ese
     *     relevo ocurre a ~41 km (el texel del nivel 10 son ~76 m y el criterio es `errPx`), asi que
     *     1,231 m ahi subtienden **0,03 px**. Invisible por tres ordenes de magnitud.
     *   · Lo que CUESTA: el suelo dibujado se separa del dato propio 0,3-0,5 m de forma PERMANENTE.
     *     Medido con la vista 10 (mapa de disparidad): con morph, manchas amarillas (0,5 m) por todo
     *     el suelo; sin morph, **todo verde (<5 cm)**.
     *
     * Y se ve porque el terreno se morfea mientras los props, la colision y el agua NO: el suelo
     * queda desplazado respecto a todo lo que se apoya en el. Andoni lo reporto como "disparidad de
     * 0,5-2 m dentro de cada nodo", y confirmo mirando que sin morph no aparece ni un pop.
     *
     * El parpadeo al caminar, que es lo que de verdad se reportaba en su dia, lo resuelve la
     * HISTERESIS del stride (`nodeStrideQuantise`), no esto.
     *
     * `HARUKA_TERRAIN_V5_MORPH=1` lo devuelve, para poder carear si alguna vez reaparece un pop.
     */
    static bool morphOn() {
        static const bool s_v = []() {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_MORPH");
            return v && v[0] == '1';
        }();
        return s_v;
    }

    /**
     * @brief Radio (m) del tope de stride de cerca. `HARUKA_TERRAIN_V5_STRIDEMATCH` lo ajusta.
     *
     * Ajustable en caliente porque es un cambio de CALIDAD CONTRA MS y el punto justo depende del
     * monitor y del gusto: la disparidad ver-vs-pisar subtiende 5,6 px a 76 m y 1,6 px a 300 m, y el
     * coste crece rapido con el radio (la banda 300-600 m sola vale 15,8x en triangulos). 0 lo apaga
     * y devuelve el comportamiento anterior, que es como se saca la linea base al medir.
     */
    /// Fuerza un radio concreto (>= 0) o vuelve al entorno con un valor negativo. Solo para el banco:
    /// `strideMatchM()` cachea en un `static`, asi que sin esto un barrido mediria cuatro veces la
    /// primera pasada.
    void setStrideMatchOverride(double m) { m_strideMatchOverride = m; }
    /// Fracción de la rampa del mapa por zancada (`TERRAIN_NODE_STRIDE_RAMP`); 0 = el escalón de
    /// antes. Es la contraprueba del banco (`testStrideRingsOnLand`); <0 = la constante.
    void setStrideRampOverride(double f) { m_strideRampOverride = f; }
    /// La rampa que corre: `HARUKA_TERRAIN_V5_STRIDE_RAMP` (fraccion; 0 = el escalon de antes) o la
    /// constante. Para poder mirar el juego con y sin ella sin recompilar.
    static double strideRamp() {
        static const double s_v = []() {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_STRIDE_RAMP");
            return (v && *v) ? std::max(0.0, std::atof(v)) : TERRAIN_NODE_STRIDE_RAMP;
        }();
        return s_v;
    }

    static double strideMatchM() {
        static const double s_m = []() {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_STRIDEMATCH");
            if (!v || !*v) return TERRAIN_NODE_STRIDE_MATCH_M;
            return std::max(0.0, atof(v));
        }();
        return s_m;
    }

    /** @brief Repartir el presupuesto de vertices por RELIEVE y no solo por distancia
     *  (`HARUKA_TERRAIN_V5_RELIEF=1`). Ver la nota larga de `nodeStrideWant`.
     *
     *  ⚠️ VA DETRAS DE UN INTERRUPTOR A PROPOSITO. Cambia la densidad de TODO el terreno, y el unico
     *  juicio que vale sobre si mejora es mirarlo. Con el interruptor se compara la misma escena con
     *  y sin el en dos ejecuciones; cableado, habria que revertir el codigo para volver atras. */
    static bool reliefStride() {
        static const bool s_on = []() {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_RELIEF");
            return v && *v && *v != '0';
        }();
        return s_on;
    }

    /** @brief Elegir el stride por ERROR proyectado en vez de por densidad fija.
     *  `HARUKA_TERRAIN_V5_ERRLOD=<fraccion de errorPx>`; 0 o sin poner = apagado.
     *
     *  ⚠️ ES SU PROPIO PRESUPUESTO, NO `errorPx`. Reutilizar `errorPx` tal cual salio demasiado
     *  permisivo — medido: 2,8 -> 1,1 M triangulos pero el 21 % de los pixeles cambiaban, y el
     *  reparto por franjas mostraba que engrosaba TAMBIEN cerca (20,4 % en la franja de los pies,
     *  25,0 % en el horizonte), donde si se ve. Es la misma confusion que el propio codigo ya
     *  documenta entre `errorPx` y `vertexPx`: uno decide cuando PARTIR un nodo y el otro cuanto se
     *  puede diezmar dentro de el, y son dos decisiones distintas aunque compartan unidades.
     *
     *  Se aplica escalando `radPerPx`, que entra multiplicando en el presupuesto: `budget =
     *  errorPx x dist x radPerPx x f`. Sin parametro nuevo y con el mismo significado. */
    static double errorLod() {
        static const double s_f = []() {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_ERRLOD");
            if (!v || !*v) return 0.0;
            const double f = std::atof(v);
            return (f > 0.0) ? std::min(f, 1.0) : 0.0;
        }();
        return s_f;
    }

    static double vertexPx() {
        static const double s_px = []() {
            const char* v = std::getenv("HARUKA_TERRAIN_V5_VERTPX");
            // ⚠️ 8, NO 4, Y LA DECISION ES DE ANDONI MIRANDO. Con 4 px entre vertices el pase de
            // terreno emite 6,9 M de triangulos y cuesta **~22 ms de GPU**; con 8 son 2,0 M y 4,3 ms.
            // Medido con `HARUKA_NO_VSYNC=1` y el profiler (`present.swap`), Vulkan:
            //
            //     VERTPX=4   GPU 29,8-32,8 ms   frame 35,1 ms   6,9 M tris
            //     VERTPX=8   GPU 12,2-12,6 ms   frame 16,9 ms   2,0 M tris
            //     sin pase   GPU  7,9- 8,1 ms   frame 17,0 ms
            //
            // O sea: **18 ms de GPU** por un cambio que Andoni juzgo *"se sigue viendo bien"*. El coste
            // del terreno NUNCA fue generarlo (85 nodos = 4,7 ms) sino dibujarlo.
            //
            // ⚠️ AHORA 24 (23-09): el objetivo era entrar en el presupuesto de 60 fps. Con 16 el pase
            // de terreno quedaba en ~10,25 ms de GPU (medido con HARUKA_PROF_LOG=600); con 24 baja a
            // **~8 ms** y el total de GPU de ~18,44 a ~16,2 ms — por debajo de los 16,67 del frame a
            // 60 Hz. Andoni lo juzgó *"se sigue viendo bien"*. El stride de cerca NO cambia: bajo los
            // pies la ley está bloqueada en 1 por paridad con colisión (`collWant`, `nodeStrideWant`),
            // así que editar terreno no queda limitado. `HARUKA_TERRAIN_V5_VERTPX` vuelve a 16 (o 8)
            // sin recompilar.
            return v ? std::atof(v) : 24.0;
        }();
        return s_px;
    }

    /**
     * @param capacity huecos del pool. ⚠️ **El selector solo usa el 75 %**: el resto es la cache de
     *        lo que acaba de salir de cuadro. Con 1024 el juego medía `sel 1008 / residentes
     *        1024/1024` — sin margen, y el nivel más fino se quedaba en 14 en vez de 17.
     *        `HARUKA_TERRAIN_V5_POOL` lo cambia sin recompilar: cada hueco son 66,6 KB de VRAM.
     */
    /**
     * ⚠️ **EL 1024 DE ANTES SE QUEDO CORTO Y NO ERA OBVIO.** Venia de cuando el pool publicaba rangos
     * vacios y el criterio media la distancia al NIVEL DEL MAR, o sea subdividiendo de menos. Con el
     * rango de verdad la demanda REAL —ya recortada por el cono del frustum— es de **1 013 nodos a
     * pie**, contra un presupuesto de 768 (el 75 % de 1024). Saturado permanentemente, y de un
     * selector hambriento salen las dos cosas que se reportaron juntas: vecinos con mas de un nivel
     * de diferencia (pinchos) y reparto que cambia con la camara (parpadeo). El log lo decia:
     * `tope del selector 768 SATURADO · por ancestro 180` de 767.
     *
     * Medido en `terrain_node_demand_with_range`:
     *
     *     altura    demanda con cono    pool necesario (demanda / 0,75)
     *        2 m         1 013                1 350
     *      200 m           955                1 273
     *    2 000 m           528                  704
     *
     * 2048 deja el presupuesto en 1 536, un 50 % por encima del pico medido — margen para girar (que
     * mete nodos nuevos de golpe) y para mirar a una ladera, que pide mas. Son 399 MB a 195 KB/nodo (tres mapas: propio, padre y abuelo).
     */
    /// ⚠️ 4 096, Y BAJA LA VRAM IGUAL. Con tres mapas por nodo (195 KB) 2 048 huecos costaban 390 MB
    /// y aun asi no cubrian el pico medido de **2 445 nodos VIVOS a la vez** — de ahi las caidas por
    /// ancestro. Con un solo mapa (65 KB) 4 096 huecos son 266 MB: mas cobertura y menos memoria.
    bool init(RHI::Device* dev, const std::string& shaderDir, size_t capacity = 4096) {
        if (const char* e = std::getenv("HARUKA_TERRAIN_V5_POOL")) {
            const long v = std::strtol(e, nullptr, 10);
            if (v >= 64 && v <= 65536) capacity = (size_t)v;
        }
        if (m_ready || !dev) return m_ready;
        m_dev = dev;
        // El presupuesto de generación escala con el pool: con más huecos que llenar, el mismo
        // número por frame tardaría proporcionalmente más en converger.
        // ── EL PRESUPUESTO NO SE ATA A LA CAPACIDAD ─────────────────────────────────────────────
        //
        // ⚠️ Era `capacity/24`, asi que al subir el pool a 4 096 huecos —que se hizo por COBERTURA, no
        // por ritmo— el presupuesto salto solo de 85 a 170 nodos por frame, y con el el coste de
        // generacion del frame. Son dos decisiones distintas y ahora estan separadas.
        //
        // El numero sale de la medida, no de una proporcion. Coste por nodo con fence, nivel 18,
        // tanda amortizada (`v5 F1: coste de generar nodos en GPU`):
        //
        //     tres mapas por nodo (antes)   0,1393 ms/nodo  ->  85 nodos = 11,8 ms de frame
        //     un mapa por nodo   (ahora)    0,0555 ms/nodo  ->  85 nodos =  4,7 ms
        //                                                      170 nodos =  9,4 ms
        //
        // Con 85 se paga menos de la mitad que antes por el mismo ritmo de carga. Y el reparto dice
        // que no hay mas que rascar por nodo: el 73 % es evaluar el relieve —56 hashes por texel, 8
        // esquinas x 7 octavas— y eso no se abarata sin cambiar los valores, que romperia la paridad
        // con la fisica. Lo que queda por rascar es CUANTOS nodos, no cuanto cuesta cada uno.
        m_genPerFrameBase = 85;
        m_pool = TerrainNodePool(capacity, m_genPerFrameBase);
        const std::string comp = shaderDir + "terrain_node.comp";
        if (!m_gpu.init(dev, comp.c_str(), capacity)) {
            HARUKA_LOGW("TerrenoV5", "fallo el generador (compute '%s' o el SSBO de %.1f MB)",
                        comp.c_str(), (double)(capacity * TerrainNodeGpu::kBytesPerNode) / 1048576.0);
            return false;
        }

        RHI::PipelineDesc pd;
        const std::string vs = shaderDir + "terrain_node.vert";
        const std::string fs = shaderDir + "terrain_node.frag";
        pd.vertexPath = vs.c_str(); pd.fragmentPath = fs.c_str();
        pd.vertexLayout.strides = { (uint32_t)(2 * sizeof(float)) };
        pd.vertexLayout.attributes.push_back({ 0, 0, RHI::Format::RG32F, 0 });
        pd.depth.test = true; pd.depth.write = true;
        // ⚠️ SIGUE EN `None`, Y NO POR DESCUIDO — ESTÁ PROBADO Y REVERTIDO (2026-08-25).
        //
        // Con `None` cada nodo rasteriza SUS DOS CARAS: en el limbo y a distancia rasante la de
        // delante y la de detrás del mismo relieve compiten por el depth (parpadeo) y se pagan el
        // doble de fragmentos sobre 9,8 M de triángulos. O sea que activarlo interesa.
        //
        // El bobinado NO es el problema: `terrain_node_winding` lo verifica CCW-desde-fuera en las
        // seis caras, 612/612, con contraprueba. Aun así, con `CullMode::Back` medido en el banco:
        //     OpenGL  cobertura en pantalla 97,4 %   (correcto)
        //     Vulkan  cobertura en pantalla  3,4 %   (se descarta la cara BUENA)
        // `VKPipeline.cpp` fija `VK_FRONT_FACE_COUNTER_CLOCKWISE`, y otros pipelines con
        // `cull = Back` (props, malla base, `nearground.vert`) sí se ven bien en Vulkan — así que la
        // causa es específica de este pase y no un fallo general del RHI. Sin entender ESO, activarlo
        // deja el planeta casi vacío en un backend. Es la primera pregunta del hilo `vulkan-is-opengl-assumed`:
        // ¿qué está asumiendo de GL este pase que los otros no?
        // A/B sin recompilar mientras se investiga el descarte en Vulkan.
        { static const bool s_cull = [] { const char* e = std::getenv("HARUKA_TERRAIN_V5_CULL");
                                          return e && e[0] == '1'; }();
          if (s_cull) pd.cull = RHI::CullMode::Back; }
        m_pipe = dev->createPipeline(pd);
        if (!RHI::valid(m_pipe)) {
            HARUKA_LOGW("TerrenoV5", "fallo el pipeline de dibujo ('%s' + '%s')", vs.c_str(), fs.c_str());
            return false;
        }

        // ── EL AGUA, SOBRE LOS MISMOS NODOS ─────────────────────────────────────────────────────
        //
        // Mismo vertex layout, mismas instancias, mismo grid. Lo único que cambia es dónde se coloca
        // el vértice (la cota del agua en vez de la del relieve) y que se mezcla en vez de escribir
        // profundidad. Ver la nota de `terrain_node_water.vert`.
        //
        // ⚠️ `cull = None`: por el mismo motivo que el mar del clipmap —al bajar del nivel del agua se
        // mira la superficie DESDE DENTRO y con `Back` no queda un solo triángulo—. La profundidad SÍ
        // se escribe (ver abajo): lo de detrás ya está dibujado y se ve por la mezcla.
        {
            const std::string wvs = shaderDir + "terrain_node_water.vert";
            const std::string wfs = shaderDir + "terrain_node_water.frag";
            RHI::PipelineDesc wd;
            wd.vertexPath   = wvs.c_str();
            wd.fragmentPath = wfs.c_str();
            wd.vertexLayout = pd.vertexLayout;
            // ⚠️ AHORA SÍ ESCRIBE PROFUNDIDAD (2026-10-25). Lo que va DESPUÉS del agua se compone contra el
            // depth (las nubes volumétricas, la lluvia): sin él se pintaba ENCIMA de la superficie — las
            // nubes "a través del agua" en el horizonte y, bajo el mar, sobre el techo de reflexión total.
            // Lo que hay DEBAJO del agua ya está dibujado (terreno, fondo, props) y se ve igual por la
            // mezcla; solo se pierde, desde debajo, el cielo de la ventana de Snell que va después.
            wd.depth.test   = true;  wd.depth.write = true;
            wd.depth.compare = pd.depth.compare;
            wd.cull         = RHI::CullMode::None;
            wd.blend.enable = true;  wd.blend.mode = RHI::BlendMode::Alpha;
            m_waterPipe = dev->createPipeline(wd);
            HARUKA_LOGD("TerrenoV5", "pipeline de AGUA sobre nodos: %s",
                        RHI::valid(m_waterPipe) ? "ok" : "FALLO (el agua no se dibujara)");

            // ── RELLENOS: TODO LO QUE EL SHADER DECLARA SE ATA, SE USE O NO ─────────────────────
            //
            // ⚠️ NO ES CELO, ES UN FALLO YA COMETIDO. La primera versión ataba el campo de lagos y el
            // parche sólo `if (valid(...))`, y en un cuerpo sin ellos el shader leía descriptores SIN
            // ESCRIBIR — indefinidos en Vulkan, no ceros. `harukaWaterLevelAt` devolvía basura y **el
            // agua no dibujaba ni un píxel**. Lo cazó `testNodeWaterDraws`, que es justo el test que
            // no existía. La misma advertencia está tres veces en el pase de terreno.
            const float dryLake[1] = { -1.0e30f };   // sin lago
            RHI::TextureDesc dd;
            dd.width = 1; dd.height = 1; dd.format = RHI::Format::R32F;
            dd.filter = RHI::Filter::Nearest; dd.wrap = RHI::Wrap::ClampToEdge;
            dd.mipmaps = false; dd.initialData = dryLake;
            m_lakeDummy = dev->createTexture(dd);
            // El UBO del recorte volumétrico (bocas de cueva). Se rellena en cada draw.
            {
                VoxCutUBO vc{};
                m_voxCutUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(vc), &vc,
                                                RHI::BufferMemory::Dynamic);
                CraterUBO cu{};
                m_craterUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(cu), &cu,
                                                RHI::BufferMemory::Dynamic);
            }
            // `uInlandMisc.w = 0` -> `harukaInlandWaterAt` devuelve su centinela sin leer el SSBO.
            const float inlandOff[16] = { 0.0f };
            m_inlandDummyUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(inlandOff),
                                                 inlandOff, RHI::BufferMemory::Static);
            const float zero4[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            m_inlandDummySSBO = dev->createBuffer(RHI::BufferUsage::Storage, sizeof(zero4),
                                                  zero4, RHI::BufferMemory::Static);
            // El recuadro de la ventana fina cuando no hay ninguna. Los `inv` a 0 mandan cualquier
            // punto al centro del UV, pero da igual: sin ventana el binding 19 lleva el 1x1 seco y
            // `harukaWindowLakeAt` sale por el `textureSize <= 1` sin llegar a mirar esto.
            m_lakeWinDummyUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(zero4),
                                                  zero4, RHI::BufferMemory::Static);
            // Lo que solo lee el pase de agua (binding 30, `WaterDraw`): se rellena en cada draw.
            const float zeroWaterDraw[16] = {};
            m_waterDrawUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(zeroWaterDraw),
                                               zeroWaterDraw, RHI::BufferMemory::Dynamic);
            // ── EL BLOQUE DEL MAR (29) TAMBIEN, Y ERA EL UNICO QUE NO LO TENIA ──────────────────
            //
            // ⚠️ `oceanParams` se ataba SOLO `if (valid(...))`, mientras que sus tres vecinos (24, 25,
            // 26) tienen relleno desde el dia que costo que el agua no dibujara. O sea que el pase de
            // agua podia emitirse con el binding 29 SIN ESCRIBIR. `lib/ocean_params.glsl` lleva una
            // red de seguridad para eso —si `uOceanMisc.y <= 0.5` usa una tabla de olas de
            // referencia—, pero su nota dice literalmente *"un UBO sin atar lee CEROS"*, y eso es
            // cierto en OpenGL y FALSO en Vulkan: ahi un descriptor sin escribir es INDEFINIDO. Con
            // basura, `uOceanMisc.y` pasa el umbral y `uOceanWave[i].x` entra como lambda: el numero
            // de onda `k = 2*pi/lambda` se dispara y el mar sale, en palabras del propio fichero,
            // "como ruido blanco". Es el mismo error de fondo que ya cazamos nueve veces: dar por
            // hecho que Vulkan inicializa a cero porque GL lo hacia.
            //
            // Con este relleno a ceros la red de seguridad del shader entra SIEMPRE que no haya
            // estado del mar, y entra igual en los dos backends: el mar a su cota base en vez de basura.
            // (Desde el 14-11 el bloque es solo `uOceanMisc`: los trenes se fueron con el Gerstner.)
            const float oceanZeros[4] = { 0.0f };   // gemelo de `OceanParams`: misc
            m_oceanDummyUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(oceanZeros),
                                                oceanZeros, RHI::BufferMemory::Static);
            // Lo mismo para el mar abierto: `uSeaAnchor.w` = 0 = apagado (y los SSBO, algo atado).
            const float seaZeros[13 * 4] = { 0.0f };   // gemelo de `OpenSeaParams` (208 B = `sizeof(ParamsUBO)` de OpenSea.cpp)
            m_openSeaDummyUBO = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(seaZeros), seaZeros, RHI::BufferMemory::Static);
            m_openSeaDummySSBO = dev->createBuffer(RHI::BufferUsage::Storage, 16, seaZeros, RHI::BufferMemory::Static);
        }

        // LA REJILLA ES ÚNICA para todos los nodos: solo enteros (u,v). Lo que distingue a un nodo de
        // otro es su UBO, así que miles de nodos residentes comparten un vertex y un index buffer.
        const uint32_t N = TERRAIN_NODE_TEXELS;
        std::vector<float> verts; verts.reserve((size_t)N * N * 2);
        for (uint32_t v = 0; v < N; ++v)
            for (uint32_t u = 0; u < N; ++u) { verts.push_back((float)u); verts.push_back((float)v); }
        // ── UN ÍNDICE POR STRIDE, todos sobre el MISMO vertex buffer ────────────────────────────
        //
        // El stride `s` dibuja uno de cada `s` téxeles: 129², 65², 33²… hasta 3². Como los vértices
        // gruesos son un SUBCONJUNTO exacto de los finos (la propiedad de F1), cambiar de stride no
        // mueve ningún vértice — solo deja de dibujar los de en medio. Por eso basta con cambiar de
        // índice: la geometría sigue describiendo la misma superficie.
        //
        // Se precalculan los 7 y se elige por frame. Un vertex buffer, siete index buffers, y el
        // coste de dibujo baja con el cuadrado del stride.
        std::vector<uint32_t> idx;
        for (uint32_t k = 0; k < kStrides; ++k) {
            const uint32_t st = 1u << k;
            if (TERRAIN_NODE_CELLS % st != 0u) break;
            idx.clear();
            for (uint32_t v = 0; v + st < N; v += st)
                for (uint32_t u = 0; u + st < N; u += st) {
                    const uint32_t a = v * N + u, b = a + st, c = a + st * N, d = c + st;
                    // Bobinado (a,b,c): con `p = (1, ly, -lx)` en la cara FRONT, `∂lx × ∂ly` apunta
                    // hacia FUERA, así que recorrer +u antes que +v da CCW visto desde el exterior —
                    // lo que espera el convenio del motor. El orden anterior era (a,c,b), o sea el
                    // inverso. Hoy no descartaba nada porque el pipeline va con `CullMode::None`,
                    // pero dejarlo mal impide activar el culling y esconde el error hasta entonces.
                    idx.insert(idx.end(), { a, b, c, c, b, d });
                }
            m_indexCount[k] = (uint32_t)idx.size();
            m_ibs[k] = dev->createBuffer(RHI::BufferUsage::Index, idx.size() * sizeof(uint32_t),
                                         idx.data(), RHI::BufferMemory::Static);
            if (!RHI::valid(m_ibs[k])) return false;
            // EL AGUA: la misma rejilla MÁS un FALDÓN por arista (una tira hacia abajo desde el borde). Dos nodos de
            // agua vecinos leen su cota de vistas distintas (cada una muestrea las columnas en su retícula), así que
            // en la arista común no coinciden bit a bit y por la rendija se veía el fondo (puntos naranjas, 14-11).
            // El faldón la tapa con agua. Sus vértices son copias de los del borde marcadas (`kSkirtFlag`). Va en su
            // PROPIO index buffer y se dibuja DESPUÉS de todas las superficies: así la profundidad lo esconde salvo
            // en la rendija (en el mismo dibujo, la superficie del vecino se mezclaba encima: rombos oscuros).
            auto sk = [&](uint32_t u, uint32_t v) { return N * N + skirtIndex(u, v, N); };
            idx.clear();
            for (uint32_t e = 0; e < 4; ++e)
                for (uint32_t q = 0; q + st < N; q += st) {
                    uint32_t ua, va, ub, vb;
                    if (e == 0)      { ua = 0;     va = q; ub = 0;     vb = q + st; }
                    else if (e == 1) { ua = N - 1; va = q; ub = N - 1; vb = q + st; }
                    else if (e == 2) { ua = q; va = 0;     ub = q + st; vb = 0; }
                    else             { ua = q; va = N - 1; ub = q + st; vb = N - 1; }
                    const uint32_t a = va * N + ua, b = vb * N + ub;
                    idx.insert(idx.end(), { a, b, sk(ua, va), sk(ua, va), b, sk(ub, vb) });
                }
            m_indexCountSkirt[k] = (uint32_t)idx.size();
            m_ibsSkirt[k] = dev->createBuffer(RHI::BufferUsage::Index, idx.size() * sizeof(uint32_t),
                                              idx.data(), RHI::BufferMemory::Static);
            if (!RHI::valid(m_ibsSkirt[k])) return false;
            ++m_strideCount;
        }
        // Los vértices del FALDÓN del agua (ver arriba): copia de cada vértice del borde con u + kSkirtFlag.
        for (uint32_t i = 0; i < 4 * (N - 1); ++i) {
            const glm::uvec2 uv = skirtTexel(i, N);
            verts.push_back((float)(uv.x + kSkirtFlag)); verts.push_back((float)uv.y);
        }
        m_vb = dev->createBuffer(RHI::BufferUsage::Vertex, verts.size() * sizeof(float),
                                 verts.data(), RHI::BufferMemory::Static);
        DrawUBO du{};
        m_ubo = dev->createBuffer(RHI::BufferUsage::Uniform, sizeof(du), &du, RHI::BufferMemory::Dynamic);
        m_ready = RHI::valid(m_vb) && m_strideCount > 0 && RHI::valid(m_ubo);
        // ⚠️ LA VRAM DEL POOL NO ES UN DETALLE: con el geomorph cada hueco guarda DOS mapas, así que
        // son 195 KB por nodo (propio + padre + abuelo). 4096 huecos = 798 MB, encima de los
        // 720 MB del array de terreno — a partir de 2048 hay que mirar la VRAM de verdad.
        if (m_ready)
            HARUKA_LOGI("TerrenoV5", "pool de %zu huecos = %.0f MB de VRAM (%.1f KB/nodo)"
                                     " · generacion %zu nodos/frame",
                        capacity, (double)m_gpu.bytes() / (1024.0 * 1024.0),
                        (double)TerrainNodeGpu::kBytesPerNode / 1024.0,
                        m_genPerFrameBase);
        return m_ready;
    }

    void shutdown() {
        if (!m_dev) return;
        if (RHI::valid(m_ubo)) { m_dev->destroy(m_ubo); m_ubo = {}; }
        if (RHI::valid(m_voxCutUBO)) { m_dev->destroy(m_voxCutUBO); m_voxCutUBO = {}; }
        if (RHI::valid(m_craterUBO)) { m_dev->destroy(m_craterUBO); m_craterUBO = {}; }
        if (RHI::valid(m_waterDrawUBO)) { m_dev->destroy(m_waterDrawUBO); m_waterDrawUBO = {}; }
        if (RHI::valid(m_colAtlas)) { m_dev->destroy(m_colAtlas); m_colAtlas = {}; }
        m_colSlots.clear(); m_colFree.clear();
        for (uint32_t k = 0; k < kStrides; ++k) {
            if (RHI::valid(m_ibs[k]))      { m_dev->destroy(m_ibs[k]);      m_ibs[k] = {}; }
            if (RHI::valid(m_ibsSkirt[k])) { m_dev->destroy(m_ibsSkirt[k]); m_ibsSkirt[k] = {}; }
            if (RHI::valid(m_instSSBO[k])) { m_dev->destroy(m_instSSBO[k]); m_instSSBO[k] = {}; m_instCap[k] = 0; }
            if (RHI::valid(m_instWaterSSBO[k])) { m_dev->destroy(m_instWaterSSBO[k]); m_instWaterSSBO[k] = {}; m_instWaterCap[k] = 0; }
        }
        m_strideCount = 0;
        if (RHI::valid(m_vb))  { m_dev->destroy(m_vb);  m_vb  = {}; }
        if (RHI::valid(m_pipe)){ m_dev->destroy(m_pipe);m_pipe= {}; }
        m_gpu.shutdown();
        m_dev = nullptr; m_ready = false;
    }

    struct FrameStats {
        size_t drawn = 0, generated = 0, resident = 0, ancestors = 0, tris = 0;
        size_t waterNodes = 0;   ///< nodos que pasaron por el pase de agua (ver Water::lakeLevelFn)
        size_t waterColumnViews = 0;   ///< nodos que leyeron su agua de las columnas
        /// Con columnas mandando, nodos de agua que este frame NO se dibujaron (sin agua hasta que llegue su vista):
        /// porque su vista aún no estaba hecha (presupuesto de `PlanetWater::view`) o el atlas estaba lleno.
        size_t waterNoView = 0, waterSlotFull = 0;
        size_t waterColumnUploads = 0; ///< vistas subidas al atlas este frame
        size_t waterCoarsened = 0; ///< de esos, los que el agua dibuja con MAS zancada que el terreno (Water::waveQuadMinM)
        size_t waterTris = 0;      ///< triangulos del pase de agua (los del terreno estan en `tris`)
        size_t waterByStride[8] = {}; ///< nodos de agua por indice de zancada (0 = zancada 1, 1 = 2, ...)
        size_t trisByStride[8]  = {}; ///< triangulos del TERRENO por indice de zancada
        /// ⚠️ CUANTO DE PROFUNDA es la caida a ancestro, que es lo que decide el ESCALON contra el
        /// vecino: `ancestors` solo dice cuantos nodos cayeron, y un nodo caido UN nivel lo cierran
        /// el cosido y el geomorph sin dejar nada. A partir de dos ya no: el geomorph apunta al
        /// PADRE, y si el vecino esta a dos o mas niveles el padre no es el vecino.
        ///   k=1  ->  lo cierra el cosido (0 m)
        ///   k=2  ->  0,339 m de escalon
        ///   k=4  ->  1,372 m
        /// Las cifras salen de `terrain_node_level_balance`. Sin esta k el log no distingue una caida
        /// inofensiva de la que produce pinchos, y `ancestors` sale igual en los dos casos.
        size_t   genBudget = 0;     ///< presupuesto de generacion vigente (lazo cerrado)
        double   dtSeen = 0.0, dtBest = 0.0;   ///< lo que ve el lazo: sin esto no se puede depurar
        uint32_t ancDepthMax = 0;   ///< la caida MAS profunda del frame (0 = ninguna)
        size_t   ancDeep = 0;       ///< nodos caidos DOS niveles o mas: los que dejan escalon
        /// ⚠️ NODOS SALTADOS POR SER MESETA EN EL HORIZONTE. Un nodo MAS ALLA del horizonte de la
        /// esfera lisa solo se ve por lo que su relieve levanta sobre la tangente; si se dibuja con
        /// los datos de un ancestro lejano su superficie es casi PLANA, y esa meseta a cota constante
        /// recorta el cielo en un rectangulo del ancho del nodo: la silueta del horizonte sale en
        /// ESCALERA (capturas de Andoni, 19-09). Ahi es mejor no dibujar nada —el cielo, que es lo
        /// que habia antes— y que aparezca cuando el nodo tenga SUS datos, un par de frames despues.
        /// Cerca del observador NO se aplica: un hueco bajo los pies seria mucho peor.
        size_t   plateauSkipped = 0;
        /// Nodos cuya zancada se acoto por estar bajo agua SOMERA (ver la nota en `draw`): es lo que
        /// quita los anillos de la costa, y lo que cuesta triangulos donde el agua es poco profunda.
        size_t   waterStrideCapped = 0;
        /// Particiones del quadtree que pidio el AGUA SOMERA y no la pantalla (ver
        /// `nodeShallowWantsSplit`): la version por NIVEL de `waterStrideCapped`. Es lo que quita los
        /// circulos de la frontera entre niveles, y lo que cuesta nodos en la costa.
        size_t   waterSplit = 0;
        /// ⚠️ CUANTO COSTARIA LA REGLA "no dibujar lo que no tiene padre residente". Los `ancDeep`
        /// nodos se sustituirian por sus ancestros, y varios hijos comparten ancestro: lo que se
        /// dibujaria de menos es `ancDeep - ancDeepCovers`. Es el numero que decide si esa regla es
        /// viable o es la avalancha que ya se midio por el otro lado (2 902 nodos -> 277).
        size_t   ancDeepCovers = 0; ///< ancestros DISTINTOS que cubririan a los `ancDeep`
        size_t live = 0;      ///< nodos que hacen falta A LA VEZ este frame: lo que debe caber
        double nodesPerSec = 0.0;  ///< ritmo REAL de streaming: `generated / dt`
        uint32_t stride = 1;      ///< el MAS GRUESO del frame (los nodos ya no comparten stride)
        uint32_t strideMin = 1;   ///< el mas fino: es el que hay bajo tus pies
        uint32_t drawCalls = 0;   ///< uno por grupo de stride con nodos, <= 7
        /// ⚠️ EL TOPE REAL, no la capacidad. El log imprimia `capacity()` (4096) mientras el selector
        /// corria con `capacity - capacity/4` (3072), asi que "sel 3053 · tope 4096" parecia holgado
        /// cuando estaba a 19 del limite. Saturar significa dibujar nodos BASTOS, y quien se queda
        /// basto lo decide el orden de recorrido, no la cercania (`terrain_node_budget_starvation`).
        size_t   selBudget = 0;
        /// ⚠️ Nodos dibujados SIN rango publicado por el pool. No es contabilidad: sin rango,
        /// `nodeStrideIndex` cree que la superficie esta en R y mide la distancia al NIVEL DEL MAR.
        /// A 1026 m de cota eso convierte 2 m en 1028 y el stride se queda en 4 donde tocaba 1 —
        /// el sintoma es `stride 4..4` en vez de `1..4`. Ver `terrain_node_stride_per_node`.
        size_t   rangeMissing = 0;
        // Diagnóstico: sin esto, "falta terreno" no se puede separar de "no se selecciona",
        // "no cabe en el pool" o "se recorta". Cada causa se arregla en un sitio distinto.
        size_t   selected = 0, culledHorizon = 0, culledFrustum = 0, noSlot = 0;
        size_t   culledOccluded = 0;   ///< tapados por lo dibujado (Hi-Z, `setOcclusion`): seleccionados y residentes, no dibujados
        uint32_t levelMin = 99, levelMax = 0;
        double   farthestKm = 0.0;
    };

    // ── POR QUÉ ESTO SON DOS FUNCIONES Y NO UNA ─────────────────────────────────────────────────
    //
    // ⚠️ EN VULKAN, DESPACHAR COMPUTE DENTRO DE UN RENDER PASS NO DIBUJA NADA. No es lento: es
    // ILEGAL. `generatePending` emite un `vkCmdPipelineBarrier`, y una barrera dentro de un subpass
    // sin self-dependency INVALIDA el command buffer entero — la capa de validación lo dice literal
    // ("Barriers cannot be set during subpass 0 ... with no self-dependency"). Todo lo que venga
    // detrás, incluido el dibujo del terreno, se descarta en silencio.
    //
    // Esto era una sola `render()` que hacía las dos cosas, llamada desde dentro del pase. En GL
    // funcionaba —GL no tiene render passes— y en Vulkan el terreno no salía. Es EL MISMO patrón que
    // los otros ocho bugs de "Vulkan asumido como OpenGL": la API tolerante enseña una costumbre que
    // la estricta prohíbe.
    //
    // Partirlo obliga al orden correcto en el sitio de llamada, que es la única forma de que no
    // vuelva a pasar. `render()` ya no existe a propósito: no se puede escribir el orden malo.

    /**
     * @brief Fase 1 — seleccionar, pedir al pool y GENERAR en compute. **FUERA del render pass.**
     *
     * @param viewDir    eje del cono de visión, para el recorte de frustum.
     */
    /// El bake del planeta, que el pase necesita para que el nodo tenga continentes. Ver
    /// `TerrainNodeGpu::setBaseField`. Lo usan el compute (altura) y el vértice (clima).
    /// @brief Muestreador de altura para el rango de los nodos. Ver `TerrainNodeGpu::setHeightSampler`.
    /// Los residentes se re-acotan con el muestreador nuevo (ver `TerrainNodePool::rerange`): el
    /// rango es DEL MUESTREADOR, y un pool con rangos de otro —o sin rango— deja sin morder al
    /// horizonte por cota, al frustum, al stride y a la particion bajo el agua.
    void setHeightSampler(NodeBaseHeightFn fn, void* ctx) {
        m_gpu.setHeightSampler(fn, ctx);
        m_pool.rerange([&](const NodeId& n) { return nodeEstimateRange(n, 0.0, fn, ctx); });
    }

    void setBaseField(RHI::TextureHandle t) { m_gpu.setBaseField(t); m_baseField = t; }

    /// El bake, o el 1x1 de relleno si todavía no lo hay. **Siempre válido** (mientras el pase esté
    /// inicializado), que es lo que necesita cualquier otro pase que declare la ranura 15.
    ///
    /// ⚠️ Existe porque el ANILLO CERCANO de `Planet.cpp` ataba `m_baseFieldTex` a pelo: sin bake es
    /// un handle inválido, y eso es justo lo que hace saltar el aviso `bindTexture(15): handle sin
    /// textura` del backend de GL. El aviso no es cosmético — en Vulkan esa ranura queda sin escribir
    /// y muestrear un descriptor indefinido puede perder el dispositivo. El relleno ya existía aquí
    /// dentro; lo único que faltaba era poder alcanzarlo desde fuera.
    RHI::TextureHandle baseFieldOrDummy() const { return m_gpu.baseFieldOrDummy(); }

    /// El bake EQUIRECT de altura: la MISMA fuente de elevación que el clipmap y la física.
    void setHeightTex(RHI::TextureHandle t) { m_gpu.setHeightTex(t); }

    /**
     * @brief Lo que hace falta para sombrear como el clipmap: mismas texturas, mismo UBO de
     *        materiales, misma ancla de patrón. Sin esto el pase pinta la luz plana de geometría.
     *
     * ⚠️ Son EXACTAMENTE los recursos que ata `biome.frag`, y a propósito: el color del nodo sale de
     * `lib/terrain_shade.glsl`, la misma función. Si divergieran, la transición nodo↔clipmap se
     * vería como una costura.
     */
    struct Shade {
        RHI::TextureHandle albedo{}, normal{}, macro{}, biome{}, zone{};
        RHI::BufferHandle  materialUBO{};
        float     tiling     = 1.0f;    ///< metros por tile
        int       shoreLayer = -1;      ///< capa de arena de orilla (−1 = no hay)
        glm::vec3 texAnchor{0.0f};      ///< ancla planetaria, reducida módulo el tile en doubles
        glm::vec3 lightDir{0.0f, 1.0f, 0.0f};
        glm::vec4 aerial{0.0f};         ///< perspectiva aérea (lib/aerial.glsl): x = 1/L · y = día
        bool      on = false;           ///< false = luz plana (el lado A del A/B de coste)
        /// El recorte del campo volumétrico (bocas de cueva, lo picado): ventana R8 + su matriz.
        /// Inválido = no se recorta nada. Ver `VoxRenderer::cutTexture`.
        RHI::TextureHandle cutTex{};
        glm::mat4 cutSpace{1.0f};
        /// The FINE cut window (decimetre holes; lib/vox_cut.glsl): its matrix, the radius around the
        /// eye where it applies (0 = none) and where each window sits in the texture (x = 0: no atlas).
        glm::mat4 cutFineSpace{1.0f};
        float     cutFineR = 0.0f;
        glm::vec4 cutAtlas{0.0f};
        /// Los CRÁTERES cercanos (`VoxWorld::surfaceDeltaM`), hasta `kMaxCraters`: c = centro
        /// RELATIVO AL OJO (m) + radio en w · u = vertical del cráter + hondo en w. El vértice evalúa
        /// la misma suma de cuencos que la física, a su propia resolución.
        std::vector<glm::vec4> craterC, craterU;
    };
    static constexpr int kMaxCraters = 64;
    void setShade(const Shade& sh) { m_shade = sh; }

    /**
     * @brief Lo que el pase de AGUA necesita de fuera. Mismo patrón que `Shade`.
     *
     * ⚠️ EL AGUA PASA A VIVIR AQUÍ Y NO EN LA REJILLA DEL CLIPMAP. El mar cercano no tenía geometría
     * propia: reusaba `m_ringGridVB` —la rejilla CUADRADA que el clipmap dejó al borrarse— con sus
     * `ClipParams` por anillo y anclada bajo la cámara. Eso le daba una ley de LOD propia que no se
     * hablaba con la del terreno, esquinas dibujadas planas y un marco que mantener sólo para el
     * agua. Aquí el agua usa EL MISMO nodo: mismas instancias, mismo grid, mismo LOD.
     */
    struct Water {
        RHI::TextureHandle heightTex{};    ///< bake equirect de altura: da la PROFUNDIDAD
        RHI::TextureHandle lakeTex{};      ///< campo de lagos horneado (R = cota)
        RHI::BufferHandle  oceanParams{};  ///< trenes de olas + cota de la lámina con marea
        RHI::BufferHandle  inlandUBO{};    ///< parche dinámico (lluvia/caudal), opcional
        /// ── LA VENTANA FINA DE LAGOS ────────────────────────────────────────────────────────────
        /// `lakeTex` es de 78 km/téxel y no puede tener lagos; esto es el recuadro de ±8 km alrededor
        /// del observador, a 62 m/téxel. Va SIEMPRE atado (dummy cuando no hay) porque en Vulkan un
        /// descriptor sin atar es INDEFINIDO, no ceros — ya costó que el agua no dibujara un píxel.
        RHI::TextureHandle lakeWinTex{};
        RHI::BufferHandle  lakeWinUBO{};
        RHI::BufferHandle  inlandSSBO{};
        /// EL MAR ABIERTO (`World/Water/OpenSea`, `lib/open_sea.glsl`): UBO 27, cota del mar vivo (SSBO 22) y
        /// cotas de los niveles de la escalera (SSBO 23). Vacíos = sin mar abierto (se atan rellenos a cero).
        RHI::BufferHandle  openSeaUBO{}, openSeaSurface{}, openSeaWind{};
        /// ¿El OJO está bajo el agua? 1 sí, 0 no, −1 no se sabe (el shader lo decide por fragmento, como antes).
        int eyeInWater = -1;
        /// La zona que ya tiene otro dueño, relativa al ojo (ver `uOwner*` en terrain_node_water.frag). w del origen 0 = ninguna.
        glm::vec4 ownerOrigin{ 0.0f }, ownerX{ 0.0f }, ownerZ{ 0.0f };
        bool on = false;                   ///< false = este cuerpo no tiene agua (ver `hasWater`)
        /// EL AGUA DE COLUMNAS (`PlanetWater`): si está, CADA nodo lee de ella si lleva agua y a qué
        /// cota (su vista, en el atlas del binding 21). Un nodo cuya vista aún no está hecha sigue
        /// con lo de abajo hasta que lo esté. Nulo = el agua de siempre.
        ::Haruka::World::Water::PlanetWater* columns = nullptr;
        /// ── QUÉ NODOS LLEVAN AGUA ─────────────────────────────────────────────────────────────
        /// El pase de agua redibujaba TODOS los nodos con el shader de olas: medido con timestamps
        /// de GPU, 16 de los 27 ms del terreno, a 1 000 m de altitud y 50 km tierra adentro. Un nodo
        /// cuyo suelo queda por encima del agua que pueda tocarle (mar + margen de marea y ola, o
        /// el lago más alto que el mapa de lagos conozca en su huella) no se dibuja en este pase.
        /// `lakeLevelFn(dir)` = cota del lago en esa dirección (0 = no hay); lo pone el planeta.
        std::function<float(const glm::dvec3&)> lakeLevelFn;
        /// ⚠️ ÉPOCA DE LO QUE `lakeLevelFn` MUESTREA: la ventana fina (cambia al recentrar) + el campo
        /// global (cambia solo en bake/rebuild) + el margen (`seaMarginM`). El filtro de agua cachea el
        /// 9x9 por nodo y se invalida ENTERO cuando esta época cambia. Si no se pasara, cada frame
        /// recalcularía las mismas 81 lecturas de `lakeLevelAt` (2 pares de trig doble por muestra →
        /// 9,2 ms medidos en `v5.water.inst`) para nodos cuya respuesta no cambia.
        uint64_t lakeEpoch = 0;
        float seaMarginM = 15.0f;          ///< marea + amplitud de ola + margen
        /// Recuadro de la ventana fina en (lon, lat): (lonMin, latMin, lonMax, latMax); `z<=x` = sin
        /// ventana. Fuera de la ventana `lakeLevelFn` es el campo grueso, constante por texel de unos
        /// 78 km, y el filtro puede muestrear el nodo con una rejilla 3x3 en vez del 9x9; solo dentro
        /// o sobre la ventana (62 m/texel) hace falta el 9x9 (un lago de 100 m entre 9 puntos se
        /// perdería, ver `v5.water.filtro`). Lo pone el planeta (junto a `lakeEpoch`).
        glm::vec4 lakeWindowRect{0.0f, 0.0f, -1.0f, -1.0f};
        /// El PARCHE de agua interior (lluvia, charcas, lagos sembrados) se dibuja sobre estos mismos
        /// nodos (`inlandSSBO`), y no esta en el mapa de lagos: sin esto el filtro lo dejaba fuera y
        /// el lago del spawn salia como arena. Centro relativo al ojo + radio; 0 = no hay parche.
        glm::vec3 inlandRelEye{0.0f};
        float     inlandRadiusM = 0.0f;
        /// ── EL AGUA CON SU PROPIA ZANCADA ─────────────────────────────────────────────────────
        /// El agua reusaba la zancada del TERRENO, que cerca del jugador la fija la colision (celda
        /// fina de 0,5 m) y en la costa la particion somera: quads de 0,5-2 m para una lamina cuyo
        /// tren mas corto mide 8,7 m. Medido (20-09, `agua.costa_ms`): el 98 % del pase es vertice y
        /// el 62 % de eso es el numero de vertices a secas. Un nodo de agua no baja de este quad:
        /// se dibuja con `zancada = max(zancadaTerreno, la que da quad >= waveQuadMinM)`. La fisica
        /// no se entera de nada porque lee el quad DIBUJADO (`waterQuadAt`), y el desvanecido de
        /// Nyquist del shader ya recorta en `max(quad, 4 m)`: con 2 m el tren de 8,7 m conserva 4
        /// muestras por longitud; con 4 m (el piso de la fisica) se queda en 2 y se ve facetado.
        /// 0 = como antes (la zancada del terreno). `HARUKA_WATER_QUAD_MIN` lo cambia para medir.
        float     waveQuadMinM = 2.0f;
        /// Y SU PROPIA LEY DE PANTALLA. La zancada del terreno la fijan su error de relieve y la
        /// colision (`nodeStrideWant`: un tope CONSTANTE de 8/errorPx, la celda fina y el radio de
        /// zancada 1), y por eso dibuja quads de menos de un pixel a 3 km. La lamina no tiene
        /// relieve: solo olas, y un tren que en pantalla mide menos de `2 x waveVertexPx` pixeles no
        /// se puede dibujar se muestree como se muestree (Nyquist en pixeles). Asi que el agua pone
        /// un vertice cada `waveVertexPx` pixeles —nunca mas fino que el terreno, que ya lo dibuja—
        /// y con eso el tren mas largo (137 m) sigue vivo hasta donde mide 4 px. Medido en el banco:
        /// `agua.costa_ms` 4,96 -> ver linea base; con un tope FIJO de zancada 4 el test "la ola
        /// viaja" desde 5 km caia (137 m = 7 px alli, y un quad de 160 m se la comia).
        /// `HARUKA_WATER_VERTEX_PX` lo cambia para medir (0 = la zancada del terreno).
        /// ⚠️ 2 → 16 (22-09, A/B cerrado): 2 px/vertice era la malla mas densa de la escena —el 98 %
        /// del pase es vertice— y costaba 4,8 ms; con 16, 0,8 ms (frame total 25 → 18, ~54 FPS). El
        /// tren largo sigue vivo hasta 32 px en pantalla; si el mar lejano se ve liso, baja a 8.
        float     waveVertexPx = 16.0f;
        float     seaLevelM       = 0.0f;   ///< la cota del mar (marea incluida)
    };
    void setWater(const Water& w) { m_water = w; }

    /// Las cifras del último frame dibujado (nodos, triángulos, niveles…).
    const FrameStats& stats() const { return m_stats; }

    /// Huecos del pool. Si `selected` se acerca a esto, el selector deja de afinar (no abre agujeros).
    size_t capacity() const { return m_gpu.capacity(); }

    FrameStats prepare(RHI::Context* ctx, const glm::dvec3& camPos, const glm::dvec3& planetCenter,
                       double planetRadiusM, const glm::dvec3& viewDir,
                       double radPerPx, double coneHalfAngle,
                       double dtSeconds = 1.0 / 60.0) {
        FrameStats fs;
        m_stats = fs;
        if (!m_ready || !ctx) return fs;

        // ⚠️ EL RITMO DE CARGA DEPENDE DE LOS FPS, Y NO SE PUEDE COMPENSAR SUBIENDO EL PRESUPUESTO.
        // Es `capacity/24` nodos POR FRAME, asi que a 30 fps carga la mitad que a 60 — justo al reves
        // de lo que hace falta, porque a 30 fps la camara avanza el doble entre frames. Se probo a
        // repartirlo por SEGUNDO (`rate * dt`, tope 3x) y es peor: generar cuesta ~0,046 ms/nodo, asi
        // que la tanda alarga el frame, que alarga el dt, que sube la tanda. Medido con
        // `HARUKA_FRAMELOG=1`: media 35,9 -> 68,6 ms y el p95 clavado en el tope de 100 ms, sin que
        // mejorara ni una de las cifras del terreno. La palanca es hacer el FRAME mas rapido.
        // `dtSeconds` se queda como INSTRUMENTO: publica el ritmo real de nodos por segundo.

        // ── LAS RAÍCES SE FIJAN, Y SIN ESTO HAY AGUJEROS ────────────────────────────────────────
        //
        // ⚠️ SÍNTOMA REPORTADO: "dentro del clipmap correcto, fuera no hay terreno". La causa no era
        // el selector ni el recorte — era esto. El fallback por ancestro solo puede devolver algo si
        // hay un ancestro RESIDENTE, y con el pool saturado (1 024 huecos, y el campo cercano pide
        // ~1 010) los nodos lejanos no encontraban ninguno: `slot = -1`, no se dibujan, agujero.
        //
        // Las seis raíces se generan una vez y se marcan `pin`, así que el LRU no puede tocarlas.
        // Cuestan seis huecos de 1 024 y garantizan que SIEMPRE haya algo que dibujar en cualquier
        // dirección — la propiedad que el pool documenta y que el renderer no estaba cumpliendo.
        if (!m_rootsPinned) {
            m_pool.beginFrame();
            for (int f = 0; f < 6; ++f) m_pool.request(NodeId{ (Tools::PlanetFace)f, 0, 0, 0 });
            if (m_gpu.generatePending(ctx, m_pool, planetRadiusM) > 0) {
                for (int f = 0; f < 6; ++f) m_pool.pin(NodeId{ (Tools::PlanetFace)f, 0, 0, 0 });
                m_rootsPinned = true;
            }
        }

        m_pool.beginFrame();
        // ⚠️ EL SELECTOR NO PUEDE PEDIR TODO EL POOL: SI LO HACE, LA CACHE DEJA DE SER UNA CACHE.
        //
        // Medido en el juego a 1030 m: `sel 1008 · tope 1024 · residentes 1024/1024`. El selector iba
        // al 98 % de su tope y el pool al 100 %, así que NO quedaba un solo hueco para lo que se
        // acababa de dejar de ver — el LRU desaloja y regenera en bucle, y como el tope frena la
        // subdivisión, el terreno se queda en el nivel 14 (4,77 m/téxel) en vez de bajar al 17 (0,6).
        //
        // El pool es una CACHE: tiene que ser mayor que el conjunto visible, no igual. Se reserva un
        // 25 % para lo que sale de cuadro y va a volver (medido: al andar 48 m sobreviven el 89,3 %
        // de los nodos, así que ese margen se aprovecha de verdad).
        const size_t selBudget = m_gpu.capacity() - m_gpu.capacity() / 4;
        // El agua somera pide particion extra (`nodeShallowWantsSplit`), con el mismo presupuesto
        // de relieve que la zancada (`kWaterReliefFrac`) y con el alcance por defecto.
        { HARUKA_PROFILE("v5.select");
        nodeSelectVisible(planetRadiusM, camPos, planetCenter, radPerPx, m_sel,
                          selBudget, errorPx(), &viewDir, coneHalfAngle,
                          5000.0, &TerrainNodePool::rangeFnAdapter, &m_pool,
                          &fs.culledHorizon, &fs.culledFrustum,
                          (m_water.on && waterFixOn()) ? (double)m_water.seaMarginM : -1e30,
                          kWaterReliefFrac, TERRAIN_NODE_WATER_SPLIT_REACH, &fs.waterSplit);
        }
        fs.selected  = m_sel.size();
        fs.selBudget = selBudget;
        // El desglose lo cuenta el propio selector (ver `nodeSelectVisible`): aqui se hacia
        // re-ejecutandolo dos veces con los MISMOS argumentos y restando, o sea siempre 0 para el
        // horizonte, y costaba dos pasadas por frame.
        { HARUKA_PROFILE("v5.stats");
        for (const NodeId& n : m_sel) {
            fs.levelMin = std::min(fs.levelMin, n.level);
            fs.levelMax = std::max(fs.levelMax, n.level);
            const glm::dvec3 p = planetCenter + nodeTexelDir(n, TERRAIN_NODE_CELLS/2, TERRAIN_NODE_CELLS/2) * planetRadiusM;
            fs.farthestKm = std::max(fs.farthestKm, glm::length(p - camPos) / 1000.0);
        }
        }

        // Resolver ANTES de generar: así el frame dibuja lo que hay (con fallback por ancestro) y la
        // generación de lo que falta se paga en paralelo, no bloqueando el dibujo.
        { HARUKA_PROFILE("v5.resolve");
        m_resolved.clear(); m_resolved.reserve(m_sel.size());
        for (const NodeId& n : m_sel) m_resolved.push_back(m_pool.request(n));
        }
        // ── PRESUPUESTO ELÁSTICO: se gasta cuando hay cola, no siempre ──────────────────────────
        //
        // ⚠️ EL NÚMERO FIJO SE PAGA AL GIRAR. 85 nodos/frame son 4,7 ms y 170 son 9,4 (medido, ver
        // `init`), y se eligió 85 para no pagar los 9,4 SIEMPRE. La elección es correcta —en reposo
        // no hay nada que generar y ese gasto sería puro desperdicio— pero su factura es que girar
        // 90°, que pide 935 nodos nuevos, tarda 11 frames en resolverse en vez de 6. Durante esos
        // frames el terreno se dibuja por ANCESTRO, y medido en partida el 98 % de esas caídas son de
        // dos niveles o más (1 183 de 1 203), con la más honda en SIETE: más de un metro de escalón.
        //
        // Aquí el presupuesto sigue a la COLA. Sin cola vale lo de siempre y no cuesta nada extra
        // porque no hay nada que generar; con cola sube hasta el techo y la ráfaga dura la mitad.
        // El coste alto existe solo mientras dura la ráfaga, que es cuando compensa.
        //
        // El techo es 2× la base y no más: a 0,0555 ms/nodo, 170 son 9,4 ms de frame — ya el límite
        // de lo que cabe en 16,6 ms junto con el resto de la escena. Subirlo más cambiaría un
        // artefacto por un tirón, que es peor: el escalón se ve al girar y el tirón se SIENTE.
        // ── PRESUPUESTO DE GENERACION EN LAZO CERRADO SOBRE EL TIEMPO DE FRAME ──────────────────
        //
        // ⚠️ EL PROBLEMA QUE RESUELVE, Y EL QUE NO DEBE CREAR.
        //
        // Un nodo que no llega a tiempo se dibuja con el mapa de un ANCESTRO: la superficie de un
        // nivel mas basto sobre su propia huella, mientras la colision sigue siendo fina. Medido en
        // partida: al girar se piden 935 nodos nuevos de golpe, el 98 % de las caidas resultantes son
        // de dos niveles o mas y la mas honda de SIETE — o sea 0,339 m de escalon a dos niveles y
        // 1,372 m a cuatro. Eso es la disparidad render/colision que se ve al moverse, y NO aparece
        // con la camara quieta (por eso siete sondas estaticas no la vieron).
        //
        // El primer intento fue subir el presupuesto segun la COLA. Doblaba el ritmo (5081 -> 10163
        // nodos/s) y arreglaba la disparidad, pero costaba hasta 9,4 ms de frame y con eso el `dt` se
        // disparaba: el personaje se enganchaba en la geometria, las nubes salian cortadas y la
        // atmosfera desaparecia. Un arreglo que rompe tres cosas no es un arreglo.
        //
        // Aqui el presupuesto lo gobierna el TIEMPO DE FRAME MEDIDO, no la cola: crece mientras
        // sobre margen y se retira en cuanto no lo hay. Por construccion no puede provocar el tiron,
        // porque el propio tiron lo baja al frame siguiente. Gasta la capacidad libre y solo esa.
        //
        // `HARUKA_TERRAIN_V5_ELASTIC=0` lo fija en el presupuesto de siempre.
        static const bool s_elastic = [] {
            const char* e = std::getenv("HARUKA_TERRAIN_V5_ELASTIC");
            return !(e && e[0] == '0');
        }();
        if (s_elastic) {
            // ⚠️ TOPE ACOTADO EN TIEMPO, NO UN LAZO. Se probo un lazo cerrado sobre el tiempo de
            // frame y NO FUNCIONA en esta maquina: el frame va de 17 a 32 ms sin tocar nada, asi que
            // la varianza se come la senal y "hay margen" no se cumple nunca. El presupuesto se
            // quedaba en la base y la disparidad seguia (medido: dt 28,0 ms con el mejor en 20,0).
            //
            // Asi que el extra se declara en MILISEGUNDOS y punto: a 0,0555 ms por nodo (medido con
            // fence, ver `init`), 2 ms son 36 nodos. Sube el ritmo un 42 % durante la rafaga por un
            // coste conocido y pequeno — lejos de los 4,7 ms extra del intento anterior, que es lo
            // que disparaba el `dt` y enganchaba al personaje.
            // ⚠️ EL TECHO ES 2x LA BASE, y volvio a serlo por una razon medida: con 170 el terreno
            // se veia CORRECTO (Andoni lo confirmo mirando) y con 121 volvia la caida a ancestro. La
            // fidelidad SI depende de esta tasa, aunque suene a que no deberia.
            //
            // Se bajo a 121 porque 170 rompia el movimiento del personaje. Resulto no ser culpa del
            // coste sino de la fisica: corria con UN solo paso de colision y el `dt` crudo, o sea ya
            // fuera del rango que Jolt admite antes de tocar nada (el frame va de 17 a 32 ms).
            // Cualquier cosa que encareciera el frame la rompia. Arreglado con sub-pasos en
            // `PhysicsEngine.cpp`; con eso, el presupuesto puede ser el que la fidelidad pide.
            const size_t ceiling = m_genPerFrameBase * 2;
            // Solo mientras haya cola: sin nada pendiente el numero da igual y no se gasta nada.
            m_genAdaptive = m_pool.pendingCount() > 0 ? ceiling : m_genPerFrameBase;
            m_pool.setGenPerFrame(m_genAdaptive);
            fs.genBudget = m_genAdaptive;
            fs.dtSeen = dtSeconds; fs.dtBest = m_dtBest;
        } else {
            m_pool.setGenPerFrame(m_genPerFrameBase);
            fs.genBudget = m_genPerFrameBase;
        }
        // ⚠️ ORDENAR ANTES DE GENERAR. El presupuesto es el mismo; lo que cambia es CUÁLES entran.
        { HARUKA_PROFILE("v5.prioritise");
        m_pool.prioritisePending(camPos, planetCenter, planetRadiusM);
        }
        { HARUKA_PROFILE("v5.gen"); fs.generated = m_gpu.generatePending(ctx, m_pool, planetRadiusM); }
        fs.nodesPerSec = (dtSeconds > 0.0) ? (double)fs.generated / dtSeconds : 0.0;

        // ── VOLVER A RESOLVER CON LO QUE SE ACABA DE GENERAR ────────────────────────────────────
        //
        // Esto era el "aparece un segundo terreno encima al girar la cámara". La resolución de arriba
        // es ANTERIOR a la generación, así que una hoja que entra nueva por el borde del frustum se
        // resuelve contra un pool que todavía no la tiene, cae a un ancestro muy grueso, y **el
        // ancestro se dibuja ENTERO**: cubre a sus cuatro hijos, no solo al que falta, y a 7 niveles
        // eso es una sábana sobre toda la vista. Un frame después ya está generada y desaparece.
        // Medido con la cámara girando y el pool CALIENTE (`terrain_node_overlap_on_turn`):
        //
        //     giro f1  tapados  59  caida 4 niveles      giro f4  tapados 274  caida 7 niveles
        //     giro f2  tapados  18  caida 2 niveles      giro f5  tapados  35  caida 2 niveles
        //
        // El destello de un frame, cada dos frames, mientras giras. Y NO era falta de recursos: 0
        // desalojos, 364 residentes de 2048, y 8-20 fallos por frame contra un presupuesto de 170.
        // Lo que faltaba era usar lo que ya se había generado ANTES de dibujar.
        //
        //     girando, como estaba    499 emitidos · 457 tapados (91,6 %)
        //     girando, re-resolviendo 252 emitidos ·   0 tapados     <- igual que estando quieto
        //
        // De regalo, casi la mitad de instancias: los ancestros gordos ya no se emiten.
        { HARUKA_PROFILE("v5.reparse");
        if (fs.generated > 0) {
            m_resolved.clear();
            for (const NodeId& n : m_sel) m_resolved.push_back(m_pool.request(n));
        }

        // ── EL CONJUNTO DIBUJADO NO CUMPLE 2:1, Y EQUILIBRARLO AQUI NO ES LA SOLUCION ───────────
        //
        // El SELECTOR sale 2:1 (medido: 0 saltos de mas de un nivel a cualquier presupuesto). Lo que
        // se DIBUJA no: un nodo sin hueco cae a un ancestro y aparecen saltos de hasta 4 niveles —
        // 191 parejas de 11 304 con solo 23 nodos caidos. El cosido coloca bien la arista pero el
        // geomorph apunta al PADRE, y a 4 niveles el padre no es el vecino: quedan **1,372 m** de
        // escalon (0,339 m ya a dos niveles). Es una causa real de pinchos.
        //
        // ⚠️ SE PROBO A EQUILIBRARLO AQUI, BAJANDO DE NIVEL AL FINO, Y ES PEOR. Bajar un nodo lo
        // convierte en ancestro de otros que siguen dibujandose, asi que hay que quitar tambien sus
        // descendientes — y esa onda se propaga: medido, **2 902 nodos se quedan en 277**. Veintitres
        // nodos caidos arrastran al 90 % del terreno. `terrain_node_level_balance` guarda la medida
        // para que nadie lo vuelva a intentar por este lado.
        //
        // La direccion correcta es que no haya caidas profundas: que el pool garantice el PADRE de lo
        // que se selecciona. Eso es politica del pool, no del renderer, y esta sin hacer.
        // ── LA HUELLA ES LA DE LA HOJA, AUNQUE LOS DATOS VENGAN DE UN ANCESTRO ──────────────────
        //
        // ⚠️ ESTO ERA EL FALLO DE ARQUITECTURA. La identidad geometrica de un nodo estaba atada a su
        // slot de datos: si la hoja no estaba residente, el pool devolvia un ancestro y se dibujaba
        // **la huella del ancestro**, que cubre 4^k hojas. Medido con la camara girando y el pool
        // caliente (`terrain_node_fallback_footprint`): **DOS** hojas sin residencia rompian el
        // 101,66 % de lo visible, contra el 0,12 % que ocupan ellas — 820x su propia area.
        //
        // Y no habia salida decidiendo "dibujar o no": quitar el ancestro deja un agujero y dejarlo
        // tapa media pantalla. Las dos se probaron en el juego y las dos se vieron mal. Lo que hay que
        // cambiar es QUE SUPERFICIE OCUPA lo que se dibuja: la hoja se dibuja en SU sitio y lee el
        // sub-rectangulo que le corresponde dentro de la rejilla del ancestro (ver `terrain_node.vert`).
        //
        // Aqui el conjunto dibujado pasa a ser el de las HOJAS pedidas. De paso el cosido deja de ver
        // ancestros donde el selector pidio hojas, que era otra fuente de zancadas mal calculadas.
        m_drawn.clear(); m_drawn.reserve(m_resolved.size());
        for (size_t i = 0; i < m_resolved.size(); ++i)
            if (m_resolved[i].slot >= 0) m_drawn.push_back(m_sel[i]);
        }   // v5.reparse
        { HARUKA_PROFILE("v5.drawnIndex");
        auto index = nodeDrawnIndex(m_drawn);   // la huella dibujada: la usa el cosido y el stride
        m_index.swap(index);                     // y `draw` la vuelve a mirar (avoid re-alloc)
        }

        // ── STRIDE POR NODO ─────────────────────────────────────────────────────────────────────
        //
        // Era global, con el argumento de que el selector ya iguala el tamaño en pantalla de todos
        // los nodos. Cierto para la pantalla; falso para la disparidad ver↔pisar, que solo importa
        // donde pisas. Ver `nodeStrideIndex` para las cifras.
        //
        // ⚠️ CON HISTERESIS, Y POR ESO HACE FALTA MEMORIA. Sin ella el stride es funcion pura de la
        // distancia y un nodo parado en un umbral parpadea CADA FRAME con el micro-temblor del
        // personaje (medido: 119 de 120 frames), moviendo la superficie ~1 cm cada vez. Eso era el
        // "el terreno tiembla al moverse".
        //
        // ⚠️ Y el mapa se consulta TAMBIEN para el vecino al coser (ver `draw`). Recalcular alli el
        // stride del vecino daria el valor SIN historia, que puede no ser el que el vecino esta
        // usando de verdad — y coser contra una zancada que el otro lado no tiene es una grieta.
        { HARUKA_PROFILE("v5.stride");
        m_skOf.clear(); m_skOf.reserve(m_resolved.size());
        m_skNow.clear(); m_skNow.reserve(m_resolved.size() * 2);
        // Media del relieve del conjunto DIBUJADO: es la referencia que hace el reparto neutro (ver
        // `nodeStrideWant`). Una pasada barata sobre datos que el pool ya tiene.
        double reliefRef = 0.0;
        if (reliefStride()) {
            // ⚠️ MEDIA GEOMETRICA, NO ARITMETICA. El stride va en potencias de dos: bajar un escalon
            // CUADRUPLICA los triangulos de ese nodo. Con la media aritmetica el reparto no salia
            // neutro (medido: 2,4 -> 3,3 M) porque unos pocos nodos muy escarpados tiraban de la
            // media y afinaban a casi todos. En el espacio logaritmico —que es donde vive el stride—
            // la media deja tantos nodos por encima como por debajo, y el total se conserva.
            double sumLog = 0.0; size_t cnt = 0;
            for (size_t ri = 0; ri < m_resolved.size(); ++ri) {
                if (m_resolved[ri].slot < 0 || ri >= m_sel.size()) continue;
                const NodeRange rg = m_pool.rangeOf(m_sel[ri]);
                if (!rg.valid()) continue;
                sumLog += std::log(std::max((double)(rg.maxM - rg.minM), 1e-3)); ++cnt;
            }
            reliefRef = cnt ? std::exp(sumLog / (double)cnt) : 0.0;
        }
        m_kUpNow.clear(); m_kUpNow.reserve(m_resolved.size() * 2);
        for (size_t ri = 0; ri < m_resolved.size(); ++ri) {
            const auto& r = m_resolved[ri];
            if (r.slot < 0) { m_skOf.push_back(0); continue; }
            const NodeId leaf = m_sel[ri];          // la huella que se dibuja, no el slot que la surte
            double elevM = 0.0, reliefM = -1.0;
            { const NodeRange rg = m_pool.rangeOf(leaf);
              if (rg.valid()) { elevM = rg.maxM; if (reliefStride()) reliefM = (double)(rg.maxM - rg.minM); } }
            if (elevM == 0.0) ++fs.rangeMissing;
            const uint64_t key = nodeKey(leaf);
            const auto it = m_skPrev.find(key);
            const uint32_t prev = (it == m_skPrev.end()) ? kNoPrevStride : it->second;
            double want = nodeStrideWant(leaf, planetRadiusM, camPos, planetCenter,
                                               errorPx(), vertexPx(),
                                               TERRAIN_RING_FINE_CELL, elevM,
                                               m_strideMatchOverride >= 0.0
                                                   ? m_strideMatchOverride : strideMatchM(),
                                               reliefM, reliefRef,
                                               m_lastRadPerPx * errorLod());
            // ── ⚠️ BAJO EL AGUA SOMERA, LA ZANCADA SE ACOTA ────────────────────────────────────
            //
            // Al cruzar una banda de zancada, `quadM = texel x zancada` se DOBLA y `terrainDetail`
            // suelta una octava: el fondo dibujado salta 0,38 m (quad 4,8) a 1,15 m de media y 3,75
            // el peor (quad 19,1) — medido en CPU sobre 2 000 direcciones. En tierra no se ve; bajo
            // el agua SI, porque todo lo que la dibuja depende de la PROFUNDIDAD y es no lineal
            // cerca de cero (Green `d^-1/4`, rompiente `0,55·d`, espuma por `H/d`, absorcion). Y como
            // la zancada se elige por DISTANCIA, las bandas son circunferencias centradas en la
            // camara: los "circulos en la costa" que reporto Andoni.
            //
            // Aqui se acota la zancada para que el relieve que se pierde sea una fraccion de la
            // profundidad del nodo. ⚠️ NO se toca el corte del detalle: eso dibujaria menos relieve
            // del que hay y AÑADIRIA disparidad con lo que se pisa, que es lo que no se quiere.
            // Esto va al reves — afina la malla, o sea que ACERCA lo dibujado al campo.
            //
            // Un nodo de mar abierto (minM = −2 000 m) tiene un tope de 200 m: no le afecta. Uno de
            // costa (minM = −3 m) lo tiene en 0,75 m y baja a zancada fina. El coste va donde se mira.
            {
                const NodeRange rg = m_pool.rangeOf(leaf);
                const double waterLv = (double)m_water.seaMarginM;   // el mar, con su margen
                if (m_water.on && waterFixOn() && rg.valid() && (double)rg.minM < waterLv) {
                    const double depth = std::max(waterLv - (double)rg.minM, 1.0);
                    const double budget = kWaterReliefFrac * depth;
                    const double texelM = nodeTexelM(leaf, planetRadiusM);
                    double allowed = 1.0;
                    for (double s2 = 2.0; s2 <= 64.0; s2 *= 2.0) {
                        if (nodeMissingReliefM(texelM, texelM * s2) > budget) break;
                        allowed = s2;
                    }
                    if (allowed < want) { want = allowed; ++fs.waterStrideCapped; }
                }
            }
            uint32_t sk = nodeStrideQuantise(want, m_strideCount - 1, prev);
            if (const uint32_t f = forcedStride()) {          // biseccion: stride global, como antes
                sk = 0; while ((1u << sk) < f && sk + 1 < m_strideCount) ++sk;
            }
            m_skOf.push_back(sk);
            m_skNow[key] = sk;
            // ⚠️ CUANTOS NIVELES MAS BASTO SE DIBUJA ESTE NODO DE LO QUE DICE SU NIVEL. Un nodo caido
            // a ancestro tiene la geometria de su huella pero los DATOS del ancestro, asi que la
            // superficie que entrega es k niveles mas gruesa. El cosido de sus vecinos necesita ese
            // numero: sin el cose contra un nivel que este nodo no esta dibujando (ver el uso).
            m_kUpNow[key] = (uint32_t)((int)leaf.level - (int)r.node.level);
        }
        }   // v5.stride
        m_skPrev.swap(m_skNow);   // lo de este frame pasa a ser la historia del siguiente
        m_kUpPrev.swap(m_kUpNow);
        fs.stride    = m_skOf.empty() ? 1u : (1u << *std::max_element(m_skOf.begin(), m_skOf.end()));
        fs.strideMin = m_skOf.empty() ? 1u : (1u << *std::min_element(m_skOf.begin(), m_skOf.end()));
        m_lastRadPerPx = radPerPx;
        m_stats = fs;
        return fs;
    }

    /**
     * @brief Fase 2 — dibujar lo que `prepare` dejó resuelto. **DENTRO del render pass.**
     *
     * @param mvp  proyección·vista, con la vista SIN traslación (todo va relativo al ojo).
     */
    FrameStats draw(RHI::Context* ctx, const glm::dvec3& camPos, const glm::dvec3& planetCenter,
                    double planetRadiusM, const glm::mat4& mvp) {
        FrameStats fs = m_stats;
        if (!m_ready || !ctx) return fs;
        const auto& index = m_index;

        // ── UN SOLO DRAW INSTANCIADO. No es una optimización: es lo único correcto en Vulkan. ──
        //
        // ⚠️ Antes esto era un bucle de un draw por nodo con `m_dev->updateBuffer(m_ubo, ...)` entre
        // medias. En Vulkan `updateBuffer` sobre memoria mapeada es un `memcpy` inmediato, así que
        // los draws GRABADOS leen todos el ÚLTIMO valor: se dibuja N veces el mismo nodo. El test de
        // cobertura lo midió — OpenGL 100 %, Vulkan 0,2 % (un parche) con las MISMAS cifras de CPU:
        // 365 seleccionados, 365 dibujados, 747 520 triángulos emitidos y la pantalla negra.
        //
        // Los datos por nodo se suben de una vez a un SSBO y el shader los indexa por instancia.
        // ⚠️ AGRUPADO POR STRIDE. Cada stride tiene su propio index buffer, así que un draw
        // instanciado solo puede cubrir nodos que compartan stride. Se ordenan por grupo y se emite
        // un draw por grupo — como mucho `m_strideCount` (7), no uno por nodo.
        m_inst.clear(); m_inst.reserve(m_resolved.size());
        m_deepKeys.clear();
        m_group.assign(m_strideCount + 1, 0);
        { HARUKA_PROFILE("v5.inst.build");
        for (uint32_t pass = 0; pass < m_strideCount; ++pass) {
        for (size_t ri = 0; ri < m_resolved.size(); ++ri) {
            const auto& r = m_resolved[ri];
            const uint32_t skOwn = (ri < m_skOf.size()) ? m_skOf[ri] : 0u;
            if (skOwn != pass) continue;
            if (r.slot < 0) { if (pass == 0) ++fs.noSlot; continue; }
            if (!r.exact) ++fs.ancestors;
            const NodeId leaf = (ri < m_sel.size()) ? m_sel[ri] : r.node;
            // ── LA MESETA DEL HORIZONTE (ver `plateauSkipped`) ─────────────────────────────────
            // Mas alla del horizonte liso + un margen, un nodo caido DOS niveles o mas dibuja una
            // superficie casi plana a cota constante: un escalon rectangular contra el cielo. Se
            // salta hasta que tenga datos propios (o de su padre).
            if ((int)leaf.level - (int)r.node.level >= 2) {
                const double camAlt = glm::length(camPos - planetCenter) - planetRadiusM;
                if (camAlt > 0.0) {
                    const double horiz = std::sqrt(std::max(2.0 * planetRadiusM * camAlt, 0.0));
                    const glm::dvec3 c = planetCenter + nodeTexelDir(leaf, TERRAIN_NODE_CELLS / 2,
                                                                     TERRAIN_NODE_CELLS / 2) * planetRadiusM;
                    if (glm::length(c - camPos) > horiz * 1.2 + 2000.0) { ++fs.plateauSkipped; continue; }
                }
            }
            // ── TAPADO POR LO DIBUJADO (Hi-Z, el recorte único: `World::OcclusionMap`) ──────────────────────
            // Solo el DIBUJO: el nodo sigue seleccionado y residente (si deja de estar tapado, se dibuja al frame
            // siguiente sin regenerar nada). Su esfera con su rango de alturas de verdad.
            if (m_occ) {
                glm::dvec3 sc; double sr;
                nodeBoundingSphere(leaf, planetRadiusM, planetCenter, m_pool.rangeOf(r.node).boundM(), sc, sr);
                if (m_occ->sphereOccluded(sc, sr)) { ++fs.culledOccluded; continue; }
            }
            NodeInstGPU g{};
            g.node[0] = (int32_t)leaf.face; g.node[1] = (int32_t)leaf.level;
            g.node[2] = (int32_t)leaf.i;    g.node[3] = (int32_t)leaf.j;
            // ── COSIDO CON STRIDES DISTINTOS ────────────────────────────────────────────────────
            //
            // La zancada del cosido ya no la fija sola la diferencia de nivel: un vecino del MISMO
            // nivel pero con el doble de stride tiene la mitad de vértices en la arista, y eso abre
            // exactamente la misma grieta que un nivel de diferencia. La arista compartida tiene que
            // usar la MÁS GRUESA de las dos densidades, y el lado fino es el que cede.
            NodeId nb[4];
            nodeNeighbourLevels(leaf, index, g.edge, nb);
            const uint32_t sOwn = 1u << skOwn;
            int32_t fineMask = 0;
            for (int e = 0; e < 4; ++e) {
                // El stride que el vecino esta usando DE VERDAD este frame, historia incluida. Si no
                // esta en el mapa es que no se dibuja, y `nodeNeighbourLevels` ya devolvio `r.node`
                // como vecino: entonces vale el propio y no hay nada que coser.
                const auto itNb = m_skPrev.find(nodeKey(nb[e]));
                const uint32_t sNb = 1u << ((itNb == m_skPrev.end()) ? skOwn : itNb->second);
                // ⚠️ LA DIFERENCIA DE NIVEL VA CON SIGNO, Y AQUI ESTABA EL PINCHO.
                //
                // `nodeNeighbourLevels` recorta `outCoarser` a 0 cuando el vecino es MAS FINO —
                // correcto para el cosido por nivel, porque en ese caso cose el otro—. Pero la
                // zancada del stride necesita la diferencia REAL: un vecino un nivel mas fino tiene
                // texeles la mitad de grandes, asi que su stride en MIS unidades es `sNb/2`, no
                // `sNb`. Usando el 0 recortado se sobreestima la zancada y se cose una arista que no
                // habia que coser: yo mismo abro la T-junction que el cosido venia a cerrar.
                //
                // Y con stride por nodo el caso NO es raro, es el comun: el vecino mas fino esta mas
                // cerca, su `collWant` dobla y le toca `sNb = 2·sOwn` — que en mis unidades es
                // exactamente mi propia malla, o sea nada que coser.
                //
                // Con stride GLOBAL esto era invisible: `sNb == sOwn` siempre, y `sOwn << 0` da
                // `sOwn`, que no supera a `sOwn` y no cose. Por eso los pinchos aparecieron con el
                // stride por nodo y desaparecen con `HARUKA_TERRAIN_V5_STRIDE=4`.
                const int lvDiff = (int)leaf.level - (int)nb[e].level;
                const uint32_t sNbMine = (lvDiff >= 0) ? (sNb << (uint32_t)lvDiff)
                                                       : (sNb >> (uint32_t)(-lvDiff));
                const uint32_t step = std::max(sOwn, std::max(sNbMine, 1u));
                // ⚠️ DOS COSAS DISTINTAS QUE ANTES ERAN LA MISMA. La zancada del cosido y el
                // geomorph hacia el padre se leían los dos de `edge`, porque mientras `edge` era
                // "niveles más grueso" las dos preguntas tenían la misma respuesta. Con stride por
                // nodo ya no: un vecino del MISMO nivel y otro stride necesita cosido pero NO
                // morph —evalúa la misma escalera de octavas, no la del padre—, y morfear ahí
                // levanta mi arista hacia el padre mientras la suya se queda. Eso es una costura,
                // y la introduje yo al cambiar el significado de `edge`.
                // (la mascara de morph por arista se borro: no cerraba nada. Ver terrain_node.vert)
                // ⚠️ Y LA MASCARA ESPEJO: aristas donde el vecino es MAS FINO.
                //
                // El vecino fino morfea hacia la altura CRUDA de su padre —o sea la MIA—, pero yo
                // estoy a mi vez morfeando hacia el mio, asi que los dos lados apuntan a superficies
                // distintas. Medido en `terrain_node_edge_audit_all`: de los 2,75 m de escalon entre
                // niveles, **2,25 m son esto** (quitandome el morph aqui baja a 0,495 m).
                //
                // No se puede arreglar por el otro lado: el fino necesitaria `mix(padre, abuelo, ...)`
                // y su hueco solo guarda dos mapas. Asi que lo cede el GRUESO: junto a esa arista deja
                // de morfear y vuelve a su propia altura, que es justo a la que el fino apunta.
                // (la mascara de vecino FINO se calcula fuera del bucle: hay que mirar hacia
                //  ABAJO, y `nodeNeighbourLevels` solo sabe subir — ver `nodeNeighbourFinerMask`.)
                g.edge[e] = (step > sOwn) ? (int32_t)step : 0;
            }
            g.slot[0] = r.slot;
            // ⚠️ CUANTOS NIVELES POR ENCIMA DE LA HUELLA ESTAN LOS DATOS. Cero es el caso normal (el
            // slot es el de la propia hoja). Si es mayor, el slot es el de un ANCESTRO y el shader
            // tiene que leer solo el sub-rectangulo que le toca dentro de su rejilla: la hoja ocupa
            // el cuadrado `[i mod 2^k, +1] x [j mod 2^k, +1]` en coordenadas normalizadas del
            // ancestro. El shader lo deduce de `uNode` y de esta k, asi que no hace falta mandar el
            // desplazamiento. Ver `terrain_node.vert`.
            g.slot[1] = (int32_t)((int)leaf.level - (int)r.node.level);
            // Instrumento, no politica: se cuenta la profundidad para poder decir CUANTO escalon hay.
            if (g.slot[1] > 0) {
                fs.ancDepthMax = std::max(fs.ancDepthMax, (uint32_t)g.slot[1]);
                if (g.slot[1] >= 2) {
                    ++fs.ancDeep;
                    // Clave del ANCESTRO que se esta usando (no de la hoja): varias hojas caen en el
                    // mismo, y eso es justo lo que hay que contar una sola vez.
                    m_deepKeys.push_back(((uint64_t)r.node.face << 58)
                                       | ((uint64_t)r.node.level << 52)
                                       | ((uint64_t)r.node.i << 26) | (uint64_t)r.node.j);
                }
            }
            // Ver la nota larga de `terrain_node.vert`: probado, medido y revertido.
            fineMask = 0;
            (void)fineMask;            // aristas con vecino MAS FINO: ahi no morfeo (ver arriba); ya no viaja
            // `slot.w` lleva ahora los ancestros 5 y 6 (16 bits cada uno, 0xFFFF = no esta): los pide el
            // corte continuo en los nodos que la particion bajo agua somera baja dos niveles mas de lo
            // que la ley de pantalla pediria. Con 4 ancestros se recortaban en el 4 y dibujaban un
            // mapa mas fino que el vecino: una costura recta de una octava en la costa (Andoni, 20-09).
            g.slot[2] = (int32_t)skOwn;   // solo para la vista 4: color por STRIDE
            // ⚠️ EL MORPH POR DISTANCIA YA NO VIAJA POR AQUI. Era `nodeParentMorph`, un escalar por
            // NODO, y por eso mismo no podía casar en las aristas: dos vecinos a distancias distintas
            // evaluaban el mismo punto compartido con morphs distintos (medido: hasta 10,07 m). Ahora
            // el vértice lo calcula con SU distancia, a partir de `du.lod` — ver `terrain_node.vert`.
            // ── EL MORPH LEE EL HUECO DEL PADRE, NO UNA COPIA DENTRO DEL MIO ────────────────────
            //
            // ⚠️ Cada nodo guardaba TRES mapas de altura —el suyo, el del padre y el del abuelo— solo
            // para poder fundirse hacia arriba: 195 KB por nodo, o sea **390 MB para 2 048 huecos**
            // (lo dice el propio log de arranque). Y el pico medido de nodos VIVOS a la vez es
            // **2 445**, asi que no caben: de ahi salen las caidas por ancestro.
            //
            // Con el muestreo por sub-rectangulo ya no hace falta la copia: el padre esta en su
            // propio hueco y su superficie sobre MI huella es el sub-rectangulo `k = 1` de su rejilla
            // (el abuelo, `k = 2`). Se manda su indice de hueco y el shader lo lee ahi.
            //
            // ⚠️ Y SI EL PADRE NO ESTA RESIDENTE, NO HAY MORPH. Antes la copia estaba siempre; ahora
            // depende de la cadena. `-1` significa "no morfees", que el shader respeta.
            {
                // Padre, abuelo, bisabuelo y tatarabuelo: el corte continuo (`nodeStrideMapF`) lee
                // hasta 4 niveles arriba al final de cada banda de nivel. La cadena de ancestros los
                // mantiene residentes; `-1` = no esta, y el shader recorta el mapa a lo que hay.
                int anc[6] = { -1, -1, -1, -1, -1, -1 };
                NodeId a = leaf;
                for (int k = 0; k < 6 && a.level > 0; ++k) {
                    a = NodeId{ a.face, a.level - 1, a.i / 2, a.j / 2 };
                    anc[k] = m_pool.slotOf(a);
                }
                g.misc[0] = (float)anc[0];
                g.misc[1] = (float)anc[1];
                g.misc[2] = (float)anc[2];
                g.misc[3] = (float)anc[3];
                static_assert(true, "los huecos caben en 16 bits: el pool va de 64 a 4096");
                g.slot[3] = (int32_t)(((uint32_t)(anc[4] < 0 ? 0xFFFF : anc[4]) & 0xFFFFu)
                                    | (((uint32_t)(anc[5] < 0 ? 0xFFFF : anc[5]) & 0xFFFFu) << 16));
            }
            m_inst.push_back(g);
            ++fs.drawn;
        }
        m_group[pass + 1] = m_inst.size();       // fin del grupo `pass`, inicio del siguiente
        }
        }   // v5.inst.build
        // Ancestros distintos entre los nodos caidos >=2 niveles: `ancDeep - ancDeepCovers` es lo
        // que se dejaria de dibujar si se aplicara la regla "sin padre residente no se dibuja".
        std::sort(m_deepKeys.begin(), m_deepKeys.end());
        fs.ancDeepCovers = (size_t)(std::unique(m_deepKeys.begin(), m_deepKeys.end()) - m_deepKeys.begin());
        if (m_inst.empty()) { m_stats = fs; return fs; }

        // ⚠️ UN SSBO POR GRUPO, NO UNO CON DESPLAZAMIENTO. `drawIndexed` no tiene `baseInstance`, así
        // que cada draw empieza a contar instancias en 0 y necesita ver SOLO las suyas. Meter el
        // desplazamiento en el UBO y reescribirlo entre draws es exactamente el fallo que documenta
        // el bloque de arriba: en Vulkan los draws GRABADOS leerían todos el último valor. Cambiar
        // de HANDLE sí se graba bien — es una escritura de descriptor, no un memcpy.
        for (uint32_t k = 0; k < m_strideCount; ++k) {
            const size_t n = m_group[k + 1] - m_group[k];
            if (n == 0) continue;
            const size_t needB = n * sizeof(NodeInstGPU);
            if (needB > m_instCap[k]) {                // crece y no encoge: evita recrear cada frame
                if (RHI::valid(m_instSSBO[k])) m_dev->destroy(m_instSSBO[k]);
                m_instCap[k]  = needB * 2;
                m_instSSBO[k] = m_dev->createBuffer(RHI::BufferUsage::Storage, m_instCap[k],
                                                    nullptr, RHI::BufferMemory::Dynamic);
            }
            m_dev->updateBuffer(m_instSSBO[k], 0, needB, m_inst.data() + m_group[k]);
        }

        // ── EL SUBCONJUNTO CON AGUA ───────────────────────────────────────────────────────────
        // Un nodo entra si su suelo más bajo queda por debajo del agua que pueda tocarle: el mar
        // (0 + margen) o el lago más alto que el mapa conozca en su centro y sus cuatro esquinas.
        // Sin rango publicado (no debería pasar) se dibuja, por si acaso.
        m_instWater.clear();
        m_groupWater.assign(m_strideCount + 1, 0);
        { HARUKA_PROFILE("v5.water.inst");
        fs.waterNodes = 0;
        fs.waterCoarsened = 0;
        fs.waterNoView = fs.waterSlotFull = 0;
        // `HARUKA_WATER_ALLNODES=1`: sin filtro (A/B: si algo de agua falta, esto dice si es el filtro).
        static const bool s_allNodes = [] { const char* e = std::getenv("HARUKA_WATER_ALLNODES"); return e && e[0] == '1'; }();
        // El quad minimo del agua (ver `Water::waveQuadMinM`); el entorno gana para medir A/B.
        static const double s_quadMinEnv = [] { const char* e = std::getenv("HARUKA_WATER_QUAD_MIN"); return e ? std::atof(e) : -1.0; }();
        const double waterQuadMin = (s_quadMinEnv >= 0.0) ? s_quadMinEnv : (double)m_water.waveQuadMinM;
        // El agua no comparte grupo con el terreno: un nodo puede subir de zancada, asi que primero
        // se reparte por cubos y luego se concatena en el orden de los index buffers.
        std::array<std::vector<NodeInstGPU>, kStrides> waterBuckets;
        static const double s_vpxEnv = [] { const char* e = std::getenv("HARUKA_WATER_VERTEX_PX"); return e ? std::atof(e) : -1.0; }();
        const double waterVertexPx = (s_vpxEnv >= 0.0) ? s_vpxEnv : (double)m_water.waveVertexPx;
        // `surfM` = the top of the water this node holds (m): the sea's margin, a lake's level + margin.
        // The distance of the vertex law is measured TO THAT SURFACE. It was measured to the sea
        // (`R + seaMarginM`) for every node: over a lake at 400 m with the eye 60 m above it, the water
        // "was" 460 m away and took quads of ~30 m — one triangle across a whole 70 m view, and a lake
        // shore cut by its interpolation in straight lines (`testLakeShoreline`, eye at the band's end).
        auto pushWater = [&](const NodeInstGPU& g, uint32_t k, const NodeId& n, double surfM, int colSlot = -1) {
            uint32_t kW = k;
            const double texel = nodeTexelM(n, planetRadiusM);
            const double vertexPx = waterVertexPx;
            // El quad que el agua quiere: el mayor de "un vertice cada vertexPx pixeles" (a la
            // distancia del punto MAS CERCANO del nodo, como la ley del terreno) y el minimo en metros.
            double wantQuad = waterQuadMin;
            if (vertexPx > 0.0 && m_lastRadPerPx > 0.0) {
                double nearest = 1e300;
                for (uint32_t v = 0; v <= TERRAIN_NODE_CELLS; v += TERRAIN_NODE_CELLS / 2)
                    for (uint32_t u = 0; u <= TERRAIN_NODE_CELLS; u += TERRAIN_NODE_CELLS / 2)
                        nearest = std::min(nearest, glm::length(planetCenter + nodeTexelDir(n, u, v)
                                                                * (planetRadiusM + surfM) - camPos));
                wantQuad = std::max(wantQuad, vertexPx * std::max(nearest, 1.0) * m_lastRadPerPx);
            }
            // La zancada mas gruesa cuyo quad NO pasa del pedido (nunca mas fina que la del terreno)...
            while (kW + 1 < m_strideCount && texel * (double)(1u << (kW + 1)) <= wantQuad) ++kW;
            NodeInstGPU gw = g;
            gw.slot[2] = (int32_t)kW;   // la zancada del AGUA: la lee el shader y `waterQuadAt` (fisica)
            // El hueco de su vista de COLUMNAS, o −1. ⚠️ Siempre se escribe: el terreno lleva aquí un
            // ancestro (`misc[3]`) y el agua lo leería como hueco.
            gw.misc[3] = (float)colSlot;
            if (kW > k) ++fs.waterCoarsened;
            waterBuckets[kW].push_back(gw);
        };
        if (m_water.on) {
            ++m_colFrame; m_colUploads = 0;
            { HARUKA_PROFILE("v5.water.filtro");   // decidir que nodos llevan agua + repartirlos por zancada
            for (uint32_t k = 0; k < m_strideCount; ++k) {
                for (size_t ii = m_group[k]; ii < m_group[k + 1]; ++ii) {
                    const NodeInstGPU& g = m_inst[ii];
                    NodeId n; n.face = (Tools::PlanetFace)g.node[0]; n.level = (uint32_t)g.node[1];
                    n.i = (uint32_t)g.node[2]; n.j = (uint32_t)g.node[3];
                    const NodeRange r = m_pool.rangeOf(n);
                    if (s_allNodes) { pushWater(g, k, n, r.valid() ? (double)r.minM : (double)m_water.seaMarginM); continue; }
                    // ── EL AGUA DE COLUMNAS: su vista dice si hay agua y a qué cota ─────────────
                    if (m_water.columns) {
                        uint64_t ver = 0; bool wet = false; float maxS = 0.0f;
                        const uint32_t* cells = nullptr;
                        const float* v = m_water.columns->view((uint8_t)n.face, (uint8_t)n.level, n.i, n.j,
                                                               &ver, &wet, &maxS, &cells);
                        if (v) {
                            ++fs.waterColumnViews;
                            // Sin agua en la vista, o el suelo entero por encima: nada que dibujar.
                            if (!wet || (r.valid() && (double)r.minM > (double)maxS + (double)m_water.seaMarginM)) continue;
                            const int slot = columnSlot(nodeKey(n), ver, v, cells);
                            if (slot >= 0) {
                                pushWater(g, k, n, (double)maxS + (double)m_water.seaMarginM, slot);
                                continue;
                            }
                            ++fs.waterSlotFull;
                        } else ++fs.waterNoView;
                        // SIN VISTA (aún no hecha, o el atlas lleno): NADA hasta que llegue (Andoni 14-11). Antes se
                        // dibujaba el agua vieja (Gerstner sobre el estado viejo) y salían parches lisos en el mar.
                        continue;
                    }
                    bool keep = !r.valid();
                    double surfM = (double)m_water.seaMarginM;   // unknown range: the sea, as before
                    // Dentro del parche de agua interior (o tocandolo): se dibuja siempre.
                    if (!keep && m_water.inlandRadiusM > 0.0f) {
                        const double cells = (double)(1u << n.level);
                        const double lxC = -1.0 + 2.0 * (((double)n.i + 0.5) / cells);
                        const double lyC = -1.0 + 2.0 * (((double)n.j + 0.5) / cells);
                        const glm::dvec3 cW = planetCenter + cubeFaceToDir(n.face, lxC, lyC)
                                            * (planetRadiusM + 0.5 * (double)(r.minM + r.maxM));
                        const double halfDiag = planetRadiusM * 1.5707963 / cells * 0.71;
                        const double dist = glm::length(cW - (camPos + glm::dvec3(m_water.inlandRelEye)));
                        keep = dist < (double)m_water.inlandRadiusM + halfDiag;
                        if (keep) surfM = (double)r.minM;   // a puddle of the patch lies on the ground
                    }
                    if (!keep) {
                        float waterMax = m_water.seaMarginM;
                        if (m_water.lakeLevelFn) {
                            // CACHÉ del 9x9 por NODO. `waterMax` de un nodo es FUNCIÓN PURA de su huella
                            // y de lo que `lakeLevelFn` muestrea (ventana fina + campo global + margen),
                            // y eso solo cambia con la época de la ventana o un bake. Medido en
                            // `v5.water.inst`: 81 lecturas de trig doble × ~1000 nodos = 9,2 ms por frame
                            // que este `find` convierte en ~0. ⚠️ La época sale de `setWater`; si el
                            // planeta no la pasa, el renderer la ve en 0 la primera vez y la rellena.
                            if (m_waterCacheEpoch != m_water.lakeEpoch ||
                                m_waterCacheSea    != m_water.seaMarginM) {
                                m_waterMaxCache.clear();
                                m_waterMaxLru.clear();
                                m_waterCacheEpoch = m_water.lakeEpoch;
                                m_waterCacheSea   = m_water.seaMarginM;
                            }
                            const uint64_t wkey = nodeKey(n);
                            const auto wIt = m_waterMaxCache.find(wkey);
                            if (wIt != m_waterMaxCache.end()) {
                                waterMax = wIt->second.first;
                                m_waterMaxLru.splice(m_waterMaxLru.end(), m_waterMaxLru,
                                                     wIt->second.second);   // LRU: se re-ve → al final
                            } else {
                                const double cells = (double)(1u << n.level);
                                // ⚠️ FUERA DE LA VENTANA: rejilla 3x3 y NO el 9x9. `lakeLevelFn` fuera
                                // de la ventana fina es el campo grueso, CONSTANTE por texel de ~78 km y
                                // el nodo cabe en 1-2 texeles: centro + 3x3 (a,b ∈ {0,4,8}) lo agotan con
                                // ~5 µs en vez de ~45. Dentro o sobre la ventana, el campo varia a
                                // 62 m/texel y el 9x9 es obligatorio — con centro + esquinas un lago de
                                // 100 m dentro de un nodo de 300 m se quedaba sin muestrear: el agua del
                                // lago del spawn salia como ARENA en una de cada dos corridas.
                                bool outsideWin = m_water.lakeWindowRect.z <= m_water.lakeWindowRect.x;
                                if (!outsideWin) {
                                    const glm::vec4 wr = m_water.lakeWindowRect;
                                    const double lon0 = wr.x, lat0 = wr.y;
                                    const double kTwoPi = 6.28318530717958647692;
                                    double x0 = 1e300, x1 = -1e300, y0 = 1e300, y1 = -1e300;
                                    for (int c = 0; c < 4; ++c) {   // AABB de las 4 esquinas de la huella
                                        const double cc = (c & 1) ? 9.0 : 0.0;
                                        const double dd = (c & 2) ? 9.0 : 0.0;
                                        const glm::dvec3 cd = cubeFaceToDir(n.face,
                                            -1.0 + 2.0 * ((double)n.i + cc / 9.0) / cells,
                                            -1.0 + 2.0 * ((double)n.j + dd / 9.0) / cells);
                                        double lon = std::atan2((double)cd.z, (double)cd.x);
                                        const double lat = std::asin(glm::clamp((double)cd.y, -1.0, 1.0));
                                        lon -= kTwoPi * std::floor((lon - lon0) / kTwoPi); // desenvuelve
                                        x0 = std::min(x0, lon); x1 = std::max(x1, lon);
                                        y0 = std::min(y0, lat); y1 = std::max(y1, lat);
                                    }
                                    outsideWin = x1 < lon0 || x0 > (double)wr.z ||
                                                 y1 < lat0 || y0 > (double)wr.w;
                                }
                                // 9x9 dentro/sobre la ventana; 3x3 fuera (barato y exacto para texel).
                                for (int a = 0; a < 9; a += outsideWin ? 4 : 1)
                                for (int b = 0; b < 9; b += outsideWin ? 4 : 1) {
                                    const double lx = -1.0 + 2.0 * (((double)n.i + (a + 0.5) / 9.0) / cells);
                                    const double ly = -1.0 + 2.0 * (((double)n.j + (b + 0.5) / 9.0) / cells);
                                    const float lk = m_water.lakeLevelFn(cubeFaceToDir(n.face, lx, ly));
                                    if (lk > 0.0f) waterMax = std::max(waterMax, lk + m_water.seaMarginM);
                                }
                                // ⚠️ EVICCIÓN LRU, NO VACIAR. Vaciar entero al llegar a un tope
                                // re-pagaba el 9x9 del anillo actual en un frame (13 ms — el pico al
                                // cruzar: al caminar, el tope de 8192 se alcanzaba cada ~7 frames y el
                                // refill del ring completo volvia a caer). Con LRU se evicta UNO por
                                // insercion (el que mas lleva sin verse) y el coste se reparte; los
                                // nodos calientes del anillo actual se re-ven cada frame (splice en el
                                // hit), asi que NO se evictan — solo salen los que ya no se ven.
                                // `waterMax` de un nodo no cambia sin época; al cambiar la época
                                // (bake / ventana recentrada) se vacía ARRIBA, que es lo correcto.
                                if (m_waterMaxCache.size() >= 8192) {
                                    const uint64_t oldKey = m_waterMaxLru.front();
                                    m_waterMaxLru.pop_front();
                                    m_waterMaxCache.erase(oldKey);
                                }
                                const auto lruIt = m_waterMaxLru.insert(m_waterMaxLru.end(), wkey);
                                m_waterMaxCache.emplace(wkey, std::make_pair(waterMax, lruIt));
                            }
                        }
                        keep = r.minM <= waterMax;
                        // The TOP of the water that may touch it (level + margin): for the sea this is
                        // the old `R + seaMarginM` exactly — a test puts its sea at +2000 m only through
                        // `seaMarginM` — and for a lake its level + the margin, never farther than the water.
                        surfM = (double)waterMax;
                    }
                    if (keep) pushWater(g, k, n, surfM);
                }
            }
            }   // v5.water.filtro
            // ── EL COSIDO DEL AGUA (T-junctions) ─────────────────────────────────────────────────
            // Con el mar de verdad (HOS, Hs ~1 m) la sagita de la ola sobre un vano grueso ya no son milímetros: un
            // vecino con la mitad de vértices en la arista común dejaba una grieta por la que se veía el fondo (trazos
            // naranjas, Andoni 14-11). `edge[e]` = la zancada de la arista en MIS téxeles si el vecino de agua es más
            // grueso (la misma regla que el terreno, con las zancadas del AGUA, `slot[2]`), 0 si no; el shader pega
            // ahí los vértices que el grueso no tiene a su par anterior (`terrain_node_water.vert`).
            { HARUKA_PROFILE("v5.water.cosido");
            m_waterStride.clear();
            for (uint32_t k = 0; k < m_strideCount; ++k)
                for (const NodeInstGPU& gw : waterBuckets[k]) {
                    NodeId n; n.face = (Tools::PlanetFace)gw.node[0]; n.level = (uint32_t)gw.node[1];
                    n.i = (uint32_t)gw.node[2]; n.j = (uint32_t)gw.node[3];
                    m_waterStride[nodeKey(n)] = (uint32_t)gw.slot[2];
                }
            for (uint32_t k = 0; k < m_strideCount; ++k)
                for (NodeInstGPU& gw : waterBuckets[k]) {
                    NodeId n; n.face = (Tools::PlanetFace)gw.node[0]; n.level = (uint32_t)gw.node[1];
                    n.i = (uint32_t)gw.node[2]; n.j = (uint32_t)gw.node[3];
                    int lv[4]; NodeId nb[4];
                    nodeNeighbourLevels(n, index, lv, nb);
                    const uint32_t sOwn = 1u << (uint32_t)gw.slot[2];
                    for (int e = 0; e < 4; ++e) {
                        gw.edge[e] = 0;
                        const auto it = m_waterStride.find(nodeKey(nb[e]));
                        if (it == m_waterStride.end() || nodeKey(nb[e]) == nodeKey(n)) continue;   // sin agua al lado
                        const int lvDiff = (int)n.level - (int)nb[e].level;
                        const uint32_t sNb = 1u << it->second;
                        const uint32_t sNbMine = lvDiff >= 0 ? (sNb << (uint32_t)lvDiff) : (sNb >> (uint32_t)(-lvDiff));
                        const uint32_t step = std::min(std::max(sOwn, sNbMine), (uint32_t)TERRAIN_NODE_CELLS);
                        gw.edge[e] = step > sOwn ? (int32_t)step : 0;
                    }
                }
            }
            { HARUKA_PROFILE("v5.water.subir");   // concatenar buckets + subir SSBOs de agua
            for (uint32_t k = 0; k < m_strideCount; ++k) {
                m_instWater.insert(m_instWater.end(), waterBuckets[k].begin(), waterBuckets[k].end());
                m_groupWater[k + 1] = m_instWater.size();
            }
            fs.waterNodes = m_instWater.size();
            fs.waterColumnUploads = m_colUploads;
            for (uint32_t k = 0; k < m_strideCount; ++k) {
                const size_t n = m_groupWater[k + 1] - m_groupWater[k];
                if (n == 0) continue;
                const size_t needB = n * sizeof(NodeInstGPU);
                if (needB > m_instWaterCap[k]) {
                    if (RHI::valid(m_instWaterSSBO[k])) m_dev->destroy(m_instWaterSSBO[k]);
                    m_instWaterCap[k]  = needB * 2;
                    m_instWaterSSBO[k] = m_dev->createBuffer(RHI::BufferUsage::Storage, m_instWaterCap[k],
                                                             nullptr, RHI::BufferMemory::Dynamic);
                }
m_dev->updateBuffer(m_instWaterSSBO[k], 0, needB, m_instWater.data() + m_groupWater[k]);
            }
            }   // v5.water.subir
        }
        }   // v5.water.inst

        DrawUBO du{};
        du.mvp     = mvp;
        // ⚠️ PARTIDO EN DOS, y la resta en double antes de partir. Un float de 6,37e6 tiene un ulp de
        // 0,5 m, asi que meter esto entero en `vec4` hacia saltar el terreno medio metro cada vez que
        // la camara cruzaba un escalon — 0,53 m entre frames andando a 5 m/s, medido. El trozo gordo
        // se cuantiza a 64 m (exacto en float a esta magnitud) y el fino viaja aparte.
        const glm::dvec3 rel = planetCenter - camPos;
        const double kQ = 64.0;
        const glm::dvec3 hi(std::round(rel.x / kQ) * kQ, std::round(rel.y / kQ) * kQ,
                            std::round(rel.z / kQ) * kQ);
        du.center   = glm::vec4(glm::vec3(hi), 0.0f);
        du.centerLo = glm::vec4(glm::vec3(rel - hi), 0.0f);
        // ── LO QUE EL VERTICE NECESITA PARA SU PROPIO MORPH ─────────────────────────────────────
        // Antes esto se calculaba en CPU por nodo (`nodeParentMorph` -> `g.misc[0]`) y salia UN
        // escalar constante en toda su superficie: dos vecinos daban valores distintos sobre la
        // arista que comparten y eso abria hasta 10,07 m de grieta. Ahora se manda la REGLA y la
        // aplica cada vertice con su propia distancia, que es lo unico que los dos lados comparten.
        du.lod[0] = (float)m_lastRadPerPx;
        du.lod[1] = (float)errorPx();
        du.lod[2] = (float)(planetRadiusM * 1.5707963267948966);   // gemelo de `nodeSpanM` en nivel 0
        du.lod[3] = morphOn() ? 1.0f : 0.0f;
        du.grid[0] = (int32_t)TERRAIN_NODE_TEXELS;
        du.grid[1] = (int32_t)TERRAIN_NODE_CELLS;
        du.misc[0] = (float)planetRadiusM;
        du.misc[2] = (float)((m_debugOverride >= 0) ? m_debugOverride : debugView());
        du.misc[1] = m_gpu.hasHeightTex() ? 1.0f : 0.0f;      // ¿hay bake EQUIRECT? (el preferido)
        du.misc[3] = RHI::valid(m_baseField) ? 1.0f : 0.0f;   // ¿hay campo del cubo? (clima + respaldo)

        const bool shadeOn = m_shade.on && RHI::valid(m_shade.albedo) &&
                             RHI::valid(m_shade.materialUBO);
        du.shade[0] = m_shade.tiling;
        du.shade[1] = (float)m_shade.shoreLayer;
        du.shade[2] = (float)((RHI::valid(m_shade.macro) ? 1 : 0) |
                              (RHI::valid(m_shade.biome) ? 2 : 0) |
                              (RHI::valid(m_shade.zone)  ? 4 : 0));
        du.shade[3] = shadeOn ? 1.0f : 0.0f;
        du.texAnchor = glm::vec4(m_shade.texAnchor, 0.0f);
        du.lightDir  = glm::vec4(m_shade.lightDir, 0.0f);
        du.aerial    = m_shade.aerial;
        du.strideRamp = glm::vec4((float)(m_strideMatchOverride >= 0.0 ? m_strideMatchOverride : strideMatchM()),
                                  (float)(m_strideRampOverride >= 0.0 ? m_strideRampOverride : strideRamp()),
                                  (float)(vertexPx() / std::max(errorPx(), 1e-3)),
                                  (float)TERRAIN_RING_FINE_CELL);
        m_dev->updateBuffer(m_ubo, 0, sizeof(du), &du);   // UNA vez, antes de cualquier draw

        ctx->bindPipeline(m_pipe);
        ctx->bindUniformBuffer(0, m_ubo);
        ctx->bindStorageBuffer(1, m_gpu.heights());
        // La ranura 2 la reata cada grupo justo antes de su draw (abajo).
        // ⚠️ TODOS los samplers que el shader DECLARA se atan, se usen o no. En Vulkan un descriptor
        // sin escribir es INDEFINIDO —no ceros— y muestrearlo puede perder el dispositivo. Los flags
        // de `uShade.z` deciden si se LEEN; atarlos es obligatorio igual.
        // ⚠️ SIEMPRE, aunque `uMisc.w` diga que no se lee. En Vulkan un descriptor sin escribir es
        // INDEFINIDO; en OpenGL la unidad 15 conserva lo que dejara otro pase, y si lo que hay ahi
        // es de OTRO TIPO (un sampler2D donde el shader declara sampler2DArray) el draw entero pasa
        // a ser invalido. Costó dos tests del banco que no tenian nada que ver con esto.
        ctx->bindTexture(15, m_gpu.baseFieldOrDummy());
        ctx->bindTexture(16, m_gpu.heightTexOrDummy());
        // El recorte volumétrico: SIEMPRE atado (descriptor indefinido en Vulkan = pérdida del
        // dispositivo), y el UBO dice si vale. Sin campo, el dummy y `info.x = 0`.
        {
            VoxCutUBO vc{};
            const bool haveCut = RHI::valid(m_shade.cutTex);
            static bool s_saidCut = false;
            if (haveCut && !s_saidCut) { s_saidCut = true; HARUKA_LOGD("TerrenoV5", "recorte volumetrico ATADO (binding 17 + UBO 3)"); }
            vc.space = m_shade.cutSpace;
            static const float s_voxDbg = [] { const char* e = std::getenv("HARUKA_VOX_DEBUG"); return e ? (float)std::atoi(e) : 0.0f; }();
            vc.info  = glm::vec4(haveCut ? 1.0f : 0.0f, s_voxDbg, haveCut ? m_shade.cutFineR : 0.0f, 0.0f);
            vc.fine  = m_shade.cutFineSpace;
            vc.atlas = haveCut ? m_shade.cutAtlas : glm::vec4(0.0f);
            m_dev->updateBuffer(m_voxCutUBO, 0, sizeof(vc), &vc);
            ctx->bindUniformBuffer(3, m_voxCutUBO);
            ctx->bindTexture(17, haveCut ? m_shade.cutTex : m_lakeDummy);
        }
        // Los cráteres: SIEMPRE atado (mismo motivo); `info.x = 0` = ninguno.
        {
            CraterUBO cu{};
            const int n = (int)std::min<size_t>({ m_shade.craterC.size(), m_shade.craterU.size(), (size_t)kMaxCraters });
            cu.info[0] = n;
            for (int i = 0; i < n; ++i) { cu.c[i] = m_shade.craterC[i]; cu.u[i] = m_shade.craterU[i]; }
            m_dev->updateBuffer(m_craterUBO, 0, sizeof(cu), &cu);
            ctx->bindUniformBuffer(4, m_craterUBO);
        }
        if (shadeOn) {
            ctx->bindUniformBuffer(12, m_shade.materialUBO);
            ctx->bindTexture(12, m_shade.albedo);
            ctx->bindTexture(13, RHI::valid(m_shade.normal) ? m_shade.normal : m_shade.albedo);
            if (RHI::valid(m_shade.macro)) ctx->bindTexture(10, m_shade.macro);
            if (RHI::valid(m_shade.biome)) ctx->bindTexture(11, m_shade.biome);
            if (RHI::valid(m_shade.zone))  ctx->bindTexture(14, m_shade.zone);
        }
        ctx->bindVertexBuffer(m_vb);
        fs.tris = 0;
        HARUKA_GPU_SCOPE("v5.terreno");
        for (uint32_t k = 0; k < m_strideCount; ++k) {
            const size_t n = m_group[k + 1] - m_group[k];
            if (n == 0 || !RHI::valid(m_instSSBO[k])) continue;
            ctx->bindStorageBuffer(2, m_instSSBO[k]);
            ctx->bindIndexBuffer(m_ibs[k]);
            ctx->drawIndexed(m_indexCount[k], 0, (uint32_t)n);
            fs.tris += n * (size_t)(m_indexCount[k] / 3);
            if (k < 8) fs.trisByStride[k] = n * (size_t)(m_indexCount[k] / 3);
            ++fs.drawCalls;
        }

        // ── EL PASE DE AGUA: LOS MISMOS NODOS, OTRA COTA ────────────────────────────────────────
        //
        // Va DESPUES del terreno y sin escribir profundidad: el agua es translucida y tiene que
        // mezclarse con el lecho que el pase anterior acaba de dejar. Reusa las MISMAS instancias y
        // los MISMOS index buffers por grupo de stride, asi que no cuesta ni un buffer nuevo.
        //
        // ⚠️ TODOS los samplers y UBOs que el shader DECLARA se atan, se usen o no: en Vulkan un
        // descriptor sin escribir es INDEFINIDO y muestrearlo puede perder el dispositivo. Es la
        // misma nota que el pase de terreno tiene tres lineas mas arriba, y costo dos tests.
        if (m_water.on && RHI::valid(m_waterPipe)) {
            HARUKA_GPU_SCOPE("v5.agua");
            ctx->bindPipeline(m_waterPipe);
            ctx->bindUniformBuffer(0, m_ubo);
            ctx->bindTexture(16, RHI::valid(m_water.heightTex) ? m_water.heightTex
                                                               : m_gpu.heightTexOrDummy());
            ctx->bindTexture(18, RHI::valid(m_water.lakeTex) ? m_water.lakeTex : m_lakeDummy);
            // La ventana fina: textura 19 + su recuadro en el UBO 26. Incondicional, con dummies.
            ctx->bindTexture(19, RHI::valid(m_water.lakeWinTex) ? m_water.lakeWinTex : m_lakeDummy);
            // El recorte volumétrico, igual que en el pase de suelo (UBO 3 ya está relleno arriba).
            ctx->bindUniformBuffer(3, m_voxCutUBO);
            ctx->bindTexture(17, RHI::valid(m_shade.cutTex) ? m_shade.cutTex : m_lakeDummy);
            // Los cráteres (UBO 4, relleno arriba): el fondo del agua baja con el hoyo.
            ctx->bindUniformBuffer(4, m_craterUBO);
            ctx->bindUniformBuffer(26, RHI::valid(m_water.lakeWinUBO) ? m_water.lakeWinUBO
                                                                      : m_lakeWinDummyUBO);
            ctx->bindUniformBuffer(29, RHI::valid(m_water.oceanParams) ? m_water.oceanParams
                                                                       : m_oceanDummyUBO);
            ctx->bindUniformBuffer(24, RHI::valid(m_water.inlandUBO) ? m_water.inlandUBO
                                                                     : m_inlandDummyUBO);
            ctx->bindStorageBuffer(25, RHI::valid(m_water.inlandSSBO) ? m_water.inlandSSBO
                                                                      : m_inlandDummySSBO);
            {   // El mar abierto: los tres a la vez o ninguno.
                const bool sea = RHI::valid(m_water.openSeaUBO) && RHI::valid(m_water.openSeaSurface) && RHI::valid(m_water.openSeaWind);
                ctx->bindUniformBuffer(27, sea ? m_water.openSeaUBO : m_openSeaDummyUBO);
                ctx->bindStorageBuffer(22, sea ? m_water.openSeaSurface : m_openSeaDummySSBO);
                ctx->bindStorageBuffer(23, sea ? m_water.openSeaWind : m_openSeaDummySSBO);
            }
            // El atlas de vistas de columnas (binding 21). Siempre atado: sin columnas, el relleno.
            ensureColumnAtlas();
            ctx->bindStorageBuffer(21, m_colAtlas);
            {
                // x: libre (eran las olas escritas por píxel, que se fueron el 14-11) · y: ¿el ojo bajo el agua?
                const float wd[16] = { 0.0f, (float)m_water.eyeInWater, 0.0f, 0.0f,
                                       m_water.ownerOrigin.x, m_water.ownerOrigin.y, m_water.ownerOrigin.z, m_water.ownerOrigin.w,
                                       m_water.ownerX.x, m_water.ownerX.y, m_water.ownerX.z, m_water.ownerX.w,
                                       m_water.ownerZ.x, m_water.ownerZ.y, m_water.ownerZ.z, m_water.ownerZ.w };
                m_dev->updateBuffer(m_waterDrawUBO, 0, sizeof(wd), wd);
                ctx->bindUniformBuffer(30, m_waterDrawUBO);
            }
            ctx->bindVertexBuffer(m_vb);
            for (uint32_t k = 0; k < m_strideCount; ++k) {
                const size_t n = m_groupWater[k + 1] - m_groupWater[k];
                if (n == 0 || !RHI::valid(m_instWaterSSBO[k])) continue;
                ctx->bindStorageBuffer(2, m_instWaterSSBO[k]);
                ctx->bindIndexBuffer(m_ibs[k]);
                ctx->drawIndexed(m_indexCount[k], 0, (uint32_t)n);
                fs.waterTris += n * (size_t)(m_indexCount[k] / 3);
                if (k < 8) fs.waterByStride[k] = n;
                ++fs.drawCalls;
            }
            // Los FALDONES, después de todas las superficies (ver `init`).
            for (uint32_t k = 0; k < m_strideCount; ++k) {
                const size_t n = m_groupWater[k + 1] - m_groupWater[k];
                if (n == 0 || !RHI::valid(m_instWaterSSBO[k])) continue;
                ctx->bindStorageBuffer(2, m_instWaterSSBO[k]);
                ctx->bindIndexBuffer(m_ibsSkirt[k]);
                ctx->drawIndexed(m_indexCountSkirt[k], 0, (uint32_t)n);
                fs.waterTris += n * (size_t)(m_indexCountSkirt[k] / 3);
                ++fs.drawCalls;
            }
        }

        fs.resident = m_pool.residentCount();
        fs.live = m_pool.stats().live;
        m_stats = fs;
        return fs;
    }

    /// Gemelo de `NodeInst` de `terrain_node.vert`. std430: 4 ivec4/vec4 = 64 B, alineado a 16.
    /// `node` = cara/nivel/i/j · `edge` = zancada del cosido por arista (0 = no coser) ·
    /// `slot` = hueco / (libre) / índice de stride / (libre) · `misc` = (libre).
    double m_strideMatchOverride = -1.0;   ///< Ver `setStrideMatchOverride`.
    double m_strideRampOverride  = -1.0;   ///< Ver `setStrideRampOverride`.

    struct NodeInstGPU { int32_t node[4]; int32_t edge[4]; int32_t slot[4]; float misc[4]; };
    static_assert(sizeof(NodeInstGPU) == 64, "NodeInst std430 descuadrado");

    /**
     * @brief Lo que el pase ENVÍA de verdad este frame, para auditarlo.
     *
     * ⚠️ Es público a propósito. Durante la caza de grietas del 2026-08-25, SEIS modelos de CPU
     * dijeron "limpio" mientras el shader dejaba costura, y el último dato que nadie había leído del
     * motor era precisamente éste: la zancada de cosido que cada nodo recibe. Un test que la
     * reconstruye vuelve a ser un gemelo; uno que la LEE, no.
     *
     * Válido después de `draw()` y hasta el siguiente. No se copia: es el buffer que se subió.
     */
    const std::vector<NodeInstGPU>& instancesSent() const { return m_inst; }
    /// Lo que tapa la escena (`ViewCull::occ`), para no dibujar los nodos que quedan detrás (null = sin recorte).
    void setOcclusion(const World::OcclusionMap* occ) { m_occ = occ; }

    /**
     * @brief LADO DEL QUAD con el que se DIBUJA el agua bajo una dirección (m): téxel del nodo ×
     *        zancada, lo mismo que calcula `terrain_node_water.vert` (`quadM`). 0 si ningún nodo
     *        del pase de agua de este frame cubre esa dirección.
     *
     * ⚠️ EXISTE PARA QUE LA FÍSICA EVALÚE LA MISMA OLA QUE SE VE. `oceanShortWaveFade` apaga cada
     * tren cuando su longitud baja de dos quads; el shader lo hace con el quad del nodo y la CPU lo
     * hacía con el PISO de 4 m fijo — con zancada 4 (9,5 m de celda, lo habitual al lado del
     * jugador) el render tiene 3 de los 8 trenes y la física los 8: se nada una ola que no se ve.
     * Lo que se dibuja depende de la cámara, así que esto también: es inherente, no un defecto.
     * Válido después de `draw()` y hasta el siguiente.
     */
    /**
     * @brief NODO HOJA DIBUJADO, para quien tenga que apoyarse en el suelo que se VE (hierba, piedras, decals…).
     *
     * Es lo que `prepare` resolvio para este frame: la huella de la hoja pedida y el hueco de donde
     * salen sus datos (el suyo, o un ancestro `kUp` niveles arriba con el sub-rectangulo `sub`).
     * Con esto y `heightsBuffer()` un shader lee la MISMA altura que `terrain_node.vert`: no el
     * campo, que difiere en centimetros de lo dibujado (`terrain_node_drawn_vs_field`).
     * Gemelo de `NearNode` en el GLSL que lo lea (generico: lo usa cualquier cosa apoyada en el suelo).
     */
    /// node = cara/nivel/i/j · slot = hueco / (kUp | zancada << 8) / subI / subJ. La ZANCADA (log2) es
    /// con la que se dibuja el nodo este frame: quien se apoye en el suelo tiene que hacerlo en los
    /// triangulos de esa malla, no en el texel fino (ver `harukaGroundNodeAt`).
    struct NearNode { int32_t node[4]; int32_t slot[4]; };

    /** @brief Los nodos hoja dibujados cuyo cuadrado toca la esfera de `radiusM` alrededor de la camara.
     *  Valido despues de `prepare()`. Devuelve el texel (m) del nivel mas fino que entro (0 si ninguno). */
    double nearNodes(const glm::dvec3& camPos, const glm::dvec3& planetCenter, double planetRadiusM,
                     double radiusM, std::vector<NearNode>& out) const {
        out.clear();
        double finest = 0.0;
        const glm::dvec3 camRel = camPos - planetCenter;
        const double camR = glm::length(camRel);
        const glm::dvec3 camDir = (camR > 1e-9) ? camRel / camR : glm::dvec3(0, 1, 0);
        const double camAlt = camR - planetRadiusM;
        for (size_t ri = 0; ri < m_resolved.size() && ri < m_sel.size(); ++ri) {
            const auto& r = m_resolved[ri];
            if (r.slot < 0) continue;
            const NodeId leaf = m_sel[ri];
            const double texel = nodeTexelM(leaf, planetRadiusM);
            const double halfDiag = texel * (double)TERRAIN_NODE_CELLS * 0.7072;
            // Distancia a la CAJA del nodo, no a su centro: horizontal por el arco sobre la esfera
            // (menos la media diagonal) y vertical contra el rango publicado [minM, maxM]. Con el
            // centro a media altura, un nodo con 100 m de relieve quedaba "a 80 m" de una camara que
            // pisaba su suelo, y la tabla salia con un nodo de nueve.
            const NodeRange rg = m_pool.rangeOf(leaf);
            const glm::dvec3 nd = nodeTexelDir(leaf, TERRAIN_NODE_CELLS / 2, TERRAIN_NODE_CELLS / 2);
            const double ang = std::acos(std::clamp(glm::dot(nd, camDir), -1.0, 1.0));
            const double dH  = std::max(0.0, ang * planetRadiusM - halfDiag);
            const double dV  = rg.valid() ? std::max({ 0.0, camAlt - (double)rg.maxM, (double)rg.minM - camAlt }) : 0.0;
            if (dH * dH + dV * dV > radiusM * radiusM) continue;
            const int kUp = (int)leaf.level - (int)r.node.level;
            NearNode n;
            n.node[0] = (int32_t)leaf.face; n.node[1] = (int32_t)leaf.level;
            n.node[2] = (int32_t)leaf.i;    n.node[3] = (int32_t)leaf.j;
            const auto sk = m_skPrev.find(nodeKey(leaf));   // tras `prepare`, la de ESTE frame
            n.slot[0] = r.slot; n.slot[1] = kUp | ((int32_t)(sk != m_skPrev.end() ? sk->second : 0u) << 8);
            n.slot[2] = (kUp > 0) ? (int32_t)(leaf.i & ((1u << kUp) - 1u)) : 0;
            n.slot[3] = (kUp > 0) ? (int32_t)(leaf.j & ((1u << kUp) - 1u)) : 0;
            out.push_back(n);
            finest = (finest == 0.0) ? texel : std::min(finest, texel);
        }
        return finest;
    }
    RHI::BufferHandle  heightsBuffer()    const { return m_gpu.heights(); }

    double waterQuadAt(const glm::dvec3& dir, double planetRadiusM) const {
        Tools::PlanetFace face; double lx, ly;
        dirToCubeFaceClosed(dir, face, lx, ly);
        const double span0 = planetRadiusM * 1.5707963267948966;   // gemelo de `uLod.z`
        for (const NodeInstGPU& g : m_instWater) {
            if (g.node[0] != (int32_t)face) continue;
            const uint32_t level = (uint32_t)g.node[1];
            const double cells = (double)(1u << level);
            const double fi = (lx + 1.0) * 0.5 * cells, fj = (ly + 1.0) * 0.5 * cells;
            if ((int64_t)std::floor(fi) != (int64_t)g.node[2] || (int64_t)std::floor(fj) != (int64_t)g.node[3]) continue;
            const double stride = (double)(1 << g.slot[2]);
            return span0 / cells / (double)TERRAIN_NODE_CELLS * stride;
        }
        return 0.0;
    }

private:
    /// Gemelo del bloque `NodeDraw` de `terrain_node.vert`. std140: mat4 + 4 vec4 de 16 B.
    struct VoxCutUBO { glm::mat4 space{1.0f}; glm::vec4 info{0.0f}; glm::mat4 fine{1.0f}; glm::vec4 atlas{0.0f}; };   // = VoxCut in terrain_node.frag / _water.vert
    RHI::BufferHandle m_voxCutUBO{};
    /// Gemelo de `SurfaceBowls` (binding 4) de `lib/surface_bowls.glsl` (terreno y agua). std140.
    struct CraterUBO { int32_t info[4]{}; glm::vec4 c[kMaxCraters]{}; glm::vec4 u[kMaxCraters]{}; };
    RHI::BufferHandle m_craterUBO{};
    RHI::BufferHandle m_waterDrawUBO{};   ///< `WaterDraw` (binding 30): solo el pase de agua

    // ── EL ATLAS DE VISTAS DE COLUMNAS (binding 21) ─────────────────────────────────────────────
    // Un hueco por nodo de agua con vista: `kView`² floats. Se reutiliza el hueco mientras la vista
    // no cambie de versión; sin hueco libre, se recicla el que menos tiempo lleva sin dibujarse.
    // Detrás de las cotas de TODOS los huecos, la celda de columnas de cada muestra (medios floats de dos en dos,
    // `kColCellWords` por hueco): el reparto con el mar abierto por punto. En el mismo buffer: GL tiene 16 SSBO.
    // ⚠️ `HARUKA_VIEW_SLOTS` en lib/node_surface_view.glsl = kColSlots.
    static constexpr int kColSlots = 4096;
    static constexpr int kColViewFloats = ::Haruka::Physics::Fluid::WaterColumns::kView *
                                          ::Haruka::Physics::Fluid::WaterColumns::kView;
    static constexpr int kColCellWords = ::Haruka::World::Water::PlanetWater::kViewCellWords;
    struct ColSlot { int slot = -1; uint64_t ver = 0, frame = 0; };
    RHI::BufferHandle m_colAtlas{};
    std::unordered_map<uint64_t, ColSlot> m_colSlots;
    std::unordered_map<uint64_t, uint32_t> m_waterStride;   ///< zancada (log2) del agua de cada nodo este frame: el cosido
    std::vector<int> m_colFree;
    uint64_t m_colFrame = 0;
    size_t   m_colUploads = 0;
    void ensureColumnAtlas() {
        if (RHI::valid(m_colAtlas) || !m_dev) return;
        m_colAtlas = m_dev->createBuffer(RHI::BufferUsage::Storage,
                                         (size_t)kColSlots * (kColViewFloats + kColCellWords) * sizeof(float), nullptr,
                                         RHI::BufferMemory::Dynamic);
        m_colFree.clear();
        for (int i = kColSlots - 1; i >= 0; --i) m_colFree.push_back(i);
    }
    /// El hueco del nodo `key` con la vista `v` (versión `ver`), subiéndola si cambió. −1 si no cabe.
    int columnSlot(uint64_t key, uint64_t ver, const float* v, const uint32_t* cells) {
        ensureColumnAtlas();
        if (!RHI::valid(m_colAtlas)) return -1;
        auto it = m_colSlots.find(key);
        if (it == m_colSlots.end()) {
            if (m_colFree.empty()) {
                // Recicla el que más lleva sin dibujarse, si no es de este frame.
                auto old = m_colSlots.end();
                for (auto j = m_colSlots.begin(); j != m_colSlots.end(); ++j)
                    if (j->second.frame != m_colFrame && (old == m_colSlots.end() || j->second.frame < old->second.frame)) old = j;
                if (old == m_colSlots.end()) return -1;
                m_colFree.push_back(old->second.slot);
                m_colSlots.erase(old);
            }
            ColSlot cs; cs.slot = m_colFree.back(); m_colFree.pop_back(); cs.ver = ver - 1;   // fuerza la subida
            it = m_colSlots.emplace(key, cs).first;
        }
        ColSlot& cs = it->second;
        cs.frame = m_colFrame;
        if (cs.ver != ver) {
            m_dev->updateBuffer(m_colAtlas, (size_t)cs.slot * kColViewFloats * sizeof(float),
                                (size_t)kColViewFloats * sizeof(float), v);
            m_dev->updateBuffer(m_colAtlas, ((size_t)kColSlots * kColViewFloats + (size_t)cs.slot * kColCellWords) * sizeof(float),
                                (size_t)kColCellWords * sizeof(uint32_t), cells);
            cs.ver = ver;
            ++m_colUploads;
        }
        return cs.slot;
    }

    struct DrawUBO {
        glm::mat4 mvp{1.0f};
        glm::vec4 center{0.0f};      ///< parte GRUESA, multiplo de 64 m: exacta en float
        glm::vec4 centerLo{0.0f};    ///< el resto. Gemelo de `uCenterLo`; ver la nota del .vert
        /// x = radianes por píxel · y = errorPx · z = arco del nivel 0 (m) · w = ¿morph encendido?
        /// Es lo que el vértice necesita para decidir su PROPIO morph; ver `terrain_node.vert`.
        float   lod[4]{};
        int32_t grid[4]{}; int32_t edge[4]{};
        float   misc[4]{};
        float   shade[4]{};
        glm::vec4 texAnchor{0.0f};
        glm::vec4 lightDir{0.0f, 1.0f, 0.0f, 0.0f};
        glm::vec4 aerial{0.0f};      ///< x = 1/L (extinción por metro) · y = día — gemelo de `uAerial`
        /// La rampa del mapa por zancada (`TERRAIN_NODE_STRIDE_RAMP`, `nodeStrideMapF`):
        /// x = radio de zancada 1 (m) · y = fracción de rampa (0 = escalón) ·
        /// z = `vertexPx/errorPx` · w = celda fina de colisión (m). Gemelo de `uStrideRamp`.
        glm::vec4 strideRamp{0.0f};
    };


    Shade                    m_shade;
    Water                    m_water;
    RHI::PipelineHandle      m_waterPipe{};
    RHI::TextureHandle       m_lakeDummy{};
    RHI::BufferHandle        m_inlandDummyUBO{}, m_inlandDummySSBO{}, m_lakeWinDummyUBO{};
    RHI::BufferHandle        m_oceanDummyUBO{};   ///< relleno a ceros del binding 29 (ver su creación)
    RHI::BufferHandle        m_openSeaDummyUBO{}, m_openSeaDummySSBO{};   ///< rellenos del mar abierto (27, 22, 23)
    RHI::TextureHandle       m_baseField{};
    std::vector<NodeInstGPU> m_inst;      ///< ORDENADO por grupo de stride; `m_group` los delimita
    const World::OcclusionMap* m_occ = nullptr;   ///< ver `setOcclusion`
    std::vector<size_t>      m_group;     ///< `m_group[k]` = primera instancia del stride `k`
    std::vector<uint32_t>    m_skOf;      ///< stride de cada `m_resolved[i]`, de `prepare`
    /// Stride por nodo del frame ANTERIOR: es lo que da histeresis y quita el parpadeo. Tras el
    /// `swap` de `prepare` contiene el de ESTE frame, que es lo que `draw` consulta para el vecino.
    std::unordered_map<uint64_t, uint32_t> m_skPrev, m_skNow;
    /// Profundidad de caida a ancestro por hoja: la necesita el COSIDO de los vecinos (ver su uso).
    std::unordered_map<uint64_t, uint32_t> m_kUpPrev, m_kUpNow;

    // Estado que cruza de `prepare` a `draw` (ver la nota de arriba sobre por qué son dos).
    FrameStats                          m_stats;
    int                                 m_debugOverride = -1;   ///< ver setDebugViewOverride
    double                              m_lastRadPerPx = 1.0;   ///< de `prepare`, lo usa el morph
    std::unordered_map<uint64_t, uint32_t> m_index;

    RHI::Device*        m_dev = nullptr;
    RHI::PipelineHandle m_pipe{};
    static constexpr uint32_t kStrides = 7;   // 1,2,4,…,64 (129 téxeles -> hasta 3x3)
    RHI::BufferHandle   m_vb{}, m_ubo{};
    RHI::BufferHandle   m_ibs[kStrides]{};
    RHI::BufferHandle   m_ibsSkirt[kStrides]{};   ///< el FALDÓN del agua por zancada (ver `init`)
    uint32_t            m_indexCountSkirt[kStrides]{};
    /// Marca de un vértice de FALDÓN del agua en `aTexel.x` (= `HARUKA_SKIRT_FLAG` en terrain_node_water.vert).
    static constexpr uint32_t kSkirtFlag = 4096;
    /// Los vértices del borde, en orden: arista u=0 (v 0..N−2), v=N−1 (u 0..N−2), u=N−1 (v N−1..1), v=0 (u N−1..1).
    static glm::uvec2 skirtTexel(uint32_t i, uint32_t N) {
        const uint32_t L = N - 1, e = i / L, q = i % L;
        if (e == 0) return { 0u, q };
        if (e == 1) return { q, L };
        if (e == 2) return { L, L - q };
        return { L - q, 0u };
    }
    static uint32_t skirtIndex(uint32_t u, uint32_t v, uint32_t N) {
        const uint32_t L = N - 1;
        if (u == 0 && v < L) return v;
        if (v == L && u < L) return L + u;
        if (u == L && v > 0) return 2 * L + (L - v);
        return 3 * L + (L - u);   // v == 0, u > 0
    }
    uint32_t            m_indexCount[kStrides]{};
    RHI::BufferHandle   m_instSSBO[kStrides]{};   ///< uno por grupo: `drawIndexed` no tiene baseInstance
    size_t              m_instCap[kStrides]{};
    /// El subconjunto con agua, agrupado igual (ver Water::lakeLevelFn).
    std::vector<NodeInstGPU> m_instWater;
    std::vector<size_t>      m_groupWater;
    RHI::BufferHandle   m_instWaterSSBO[kStrides]{};
    size_t              m_instWaterCap[kStrides]{};
    /// Caché del 9x9 del filtro de agua: `waterMax` por clave de nodo. El resultado solo cambia con
    /// la época de la ventana (recentre) o del campo global (bake/rebuild) o con el margen, así que
    /// entre cambios se reutiliza — medido en `v5.water.inst`: 81 lecturas × ~1000 nodos = 9,2 ms de
    /// trig doble por frame, que la caché convierte en un `find` por nodo.
    std::unordered_map<uint64_t, std::pair<float, std::list<uint64_t>::iterator>> m_waterMaxCache;
    std::list<uint64_t> m_waterMaxLru;   ///< orden LRU de `m_waterMaxCache` (evicción 1-a-1 en el tope)
    uint64_t m_waterCacheEpoch = UINT64_MAX;   ///< época con que se llenó (invalida en el 1er frame)
    float    m_waterCacheSea  = 0.0f;          ///< margen con que se llenó
    uint32_t            m_strideCount = 0;
    bool                m_ready = false;
    bool                m_rootsPinned = false;
    TerrainNodeGpu      m_gpu;
    // ⚠️ SE REDIMENSIONA EN `init` CON LA MISMA CAPACIDAD QUE EL SSBO. Estaba a fuego en 1024
    // mientras `m_gpu` sí recibía el parámetro, así que subir la capacidad agrandaba el buffer y el
    // tope del selector pero NO los huecos: medido en el juego con 4096, `residentes 1024/4096` y
    // **2 035 de 3 053 nodos dibujados por ancestro** — dos de cada tres más gruesos de lo pedido.
    TerrainNodePool     m_pool{ 1024, 43 };
    std::vector<NodeId> m_sel, m_drawn;
    size_t m_genPerFrameBase = 85;
    /// Presupuesto vigente del lazo cerrado (ver `draw`). Arranca en la base y sube si sobra tiempo.
    size_t m_genAdaptive = 85;
    double m_dtBest = 0.0;      ///< mejor tiempo de frame visto: la referencia del lazo   ///< presupuesto nominal por frame a 60 fps (`capacity/24`)
    std::vector<TerrainNodePool::Resolved> m_resolved;
    /// Claves de los ancestros usados por nodos caidos >=2 niveles. Se limpia cada frame; solo sirve
    /// para contar cuantos DISTINTOS hay (ver FrameStats::ancDeepCovers).
    std::vector<uint64_t> m_deepKeys;

};

}} // namespace Haruka::World

