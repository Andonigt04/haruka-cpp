#pragma once
/**
 * @file World/Materials/GroundField.h
 * @brief EL CAMPO DE SUELO: lo que hay ENCIMA del terreno en cada sitio (nieve, ceniza, hojas…), como una PILA
 *        DINÁMICA de capas de la tabla de materiales, más la humedad y la temperatura del suelo. Diseño:
 *        `docs/guides/MATERIALES.md` (paso 3).
 *
 * ── REPRODUCIBLE EN EL DGS ──────────────────────────────────────────────────────────────────────
 * Vive en `haruka_simbase`: lo corre el cliente y el módulo de reglas del dgs con el MISMO código.
 *   · ESTADO EN ENTEROS: espesor en micras, temperatura en centésimas de °C, humedad en 1/65535. Las reglas
 *     cuantizan cada paso a entero, así que dos máquinas con las mismas entradas dan el mismo bit.
 *   · PASO FIJO alineado al reloj del mundo (`stepS`): el paso n es el instante n·stepS. Cada celda guarda en qué paso
 *     va y avanza paso a paso; el cielo se consulta EN EL INSTANTE DE ESE PASO (`Sky`), nunca "el de ahora": el número
 *     de frames o en qué frame se procese una celda no cambia el resultado.
 *   · QUIÉN MANDA: el nodo dueño de la zona. Una celda se MATERIALIZA (`touch`) en quien manda —con una estimación
 *     de partida que sale solo del clima fijo del sitio y del paso— y los demás reciben su estado (`serialize` /
 *     `merge`) y la avanzan igual; `hash` dice si alguien se ha desviado. Jugando solo, manda el propio cliente.
 *
 * ── QUÉ NO SABE ─────────────────────────────────────────────────────────────────────────────────
 * Nada de "nieve": qué cae del cielo (`Config::snowMaterial`) y las cifras son datos del juego, y fundirse es una
 * transición de la tabla como cualquier otra. El cielo y el clima fijo del sitio los da quien lo monta (`Sky`,
 * `Climate`): el motor con su `WeatherSystem` y su muestreador del terreno, los tests con lo que quieran.
 */

#include <algorithm>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>

#include "Haruka/World/Materials/MaterialTable.h"

namespace Haruka::World::Materials {

class GroundField {
public:
    /// Una capa de la pila: material y espesor en micras.
    struct Layer { MaterialId material = kNone; int32_t thick = 0; };
    /// 1 unidad de espesor = 1 µm (hasta 2 km en 32 bits). Con 0,1 mm un paso de 60 s de nevada (0,83 décimas) se
    /// redondeaba a 0,8 y perdía un 4 % en cada paso; con micras el error es de una parte en mil.
    static constexpr double kThickUnitM = 1e-6;
    static constexpr int    kMaxLayers  = 8;        ///< límite de MEMORIA, no de diseño: por encima se compactan las de abajo

    struct Cell {
        int64_t step = 0;                 ///< último paso aplicado
        int16_t tempC100 = 0;             ///< temperatura del suelo, centésimas de °C (la del último paso)
        uint16_t wet = 0;                 ///< humedad del suelo, 0..65535
        int16_t climateTempC100 = 0;      ///< clima FIJO del sitio (de `Climate`), para la estimación de partida
        uint16_t climateHumid = 0;
        int32_t heatC100 = 0;             ///< calor POR ENCIMA del aire (centésimas de °C): lo que deja el fuego. T = aire + calor
        int32_t groundCm = 0;             ///< cota del terreno (cm, fija, del clima): de ella sale la pendiente para deslizar
        int32_t flameC100 = 0;            ///< calor que soltó lo que ARDIÓ en el último paso: lo único que llega a las vecinas
        int64_t changed = 0;              ///< LOCAL (no viaja ni entra en el hash): último paso en que cambió lo que se ve o se pisa
        std::vector<Layer> layers;        ///< de abajo arriba
    };

    /// El clima FIJO de un sitio (no cambia con el tiempo): temperatura media y humedad del bioma.
    struct ClimateSample { float tempC = 15.0f, humidity = 0.5f, groundM = 0.0f, water = 0.0f; };
    using Climate = std::function<ClimateSample(const glm::dvec3& dir)>;

    /// El cielo en un sitio y un instante: temperatura del aire y lo que cae (0..1). Tiene que ser una función PURA de
    /// (dir, instante, clima fijo) para que cliente y nodo coincidan.
    /// `wind`: viento TANGENTE en el marco del planeta (m/s), como `WeatherSample::wind`.
    struct SkySample { float tempC = 15.0f, snow = 0.0f, rain = 0.0f; glm::vec3 wind{0.0f}; };
    using Sky = std::function<SkySample(const glm::dvec3& dir, double timeS, const ClimateSample& climate)>;

    struct Config {
        int    cellLevel = 15;              ///< celdas por lado de cara = 2^cellLevel (15 → ~300 m en la Tierra)
        double stepS = 60.0;                ///< paso fijo, en segundos del reloj del mundo
        double timeScale = 1.0;             ///< acelera nevar/fundir/mojar respecto al reloj (escala de juego, como la lluvia)
        MaterialId snowMaterial = kNone;    ///< lo que deja la precipitación sólida (kNone = no se acumula nada)
        double snowfallMPerHour = 0.05;     ///< espesor que deja nevar a intensidad 1 (nieve fuerte real: 2,5-7,5 cm/h)
        double wetPerHour = 2.0;            ///< cuánto moja una lluvia de intensidad 1 (fracción por hora)
        double dryPerHour = 0.25;           ///< cuánto se seca sin lluvia (fracción por hora)
        double meltWetPerM = 2.0;           ///< humedad que aporta 1 m de lo que se funde a líquido
        // Estimación de partida de una celda nueva: manto donde el clima fijo está bajo cero.
        double startColdC = -2.0;           ///< por debajo de esto hay manto de partida
        double startMPerDegC = 0.1;         ///< metros por grado por debajo de `startColdC`
        double startMaxM = 2.0;
        double fullCoverM = 0.2;            ///< espesor a partir del cual la capa cubre del todo (`Cover::amount` = 1)
        // ── Reacciones entre vecinas (docs/guides/MATERIALES.md, "Reacciones"). Qué arde o vuela lo dice la TABLA.
        double planetRadiusM = 0.0;         ///< para el tamaño de celda (pendientes); 0 = sin planeta aún: no está configurado
        double heatCapJm2K = 1.0e5;         ///< J que suben 1 °C un m² de suelo: cuánto calienta lo que arde
        double coolPerHour = 3.0;           ///< ritmo de enfriado: cada paso, calor / (1 + coolPerHour·horas)
        double spreadPerHour = 1.0;         ///< fracción (por hora, hasta 1) de la LLAMA de una celda que recibe CADA vecina
        double windSpreadPerMs = 0.15;      ///< cuánto inclina el viento ese calor hacia sotavento (por m/s)
        double fireWetMax = 0.4;            ///< más húmedo que esto no arde
        double dryPerDegCHour = 0.0005;     ///< humedad que seca 1 °C de calor en una hora (la lluvia fuerte le gana)
        /// Lo que arrastra el viento: kg por METRO DE FRENTE y segundo, por m/s por encima del umbral (ventisca y arena: ~0,01-0,02 a 3-6 m/s).
        /// ⚠️ Es un caudal por el borde: el espesor que pierde la celda sale de repartirlo en su ancho. Escrito como espesor por hora,
        /// una celda de 305 m se vaciaba 170 veces más deprisa: 9 cm de nieve en minutos (23-12, «no veo la nieve»).
        double blowKgPerMPerSPerMs = 0.003;
        double blowWetGain = 4.0;           ///< el umbral del viento sube (1 + gain·humedad): lo mojado no vuela

        /// Lee el bloque `ground` de materials.json (nombres de material resueltos con `table`). Errores a `errors`.
        static Config fromJson(const nlohmann::json& j, const MaterialTable& table, std::vector<std::string>& errors);
    };

    /// Lo que hay encima en un punto, para quien lo pisa o lo pinta.
    struct Cover {
        MaterialId material = kNone;   ///< el de arriba
        float thicknessM = 0.0f;       ///< espesor del de arriba (interpolado entre celdas vecinas)
        float amount = 0.0f;           ///< 0..1: cuánto cubre (espesor / fullCoverM)
        float wet = 0.0f;              ///< 0..1
        float tempC = 0.0f;
    };

    void configure(const Config& c, const MaterialTable* table, Sky sky, Climate climate);
    bool configured() const { return m_table && m_sky && m_climate && m_cfg.planetRadiusM > 0.0; }
    const Config& config() const { return m_cfg; }

    // ── Celdas ────────────────────────────────────────────────────────────────────────────────────
    /// La celda de una dirección (unitaria desde el centro del planeta).
    uint64_t cellOf(const glm::dvec3& dir) const;
    glm::dvec3 centerOf(uint64_t cell) const;
    int64_t stepAt(double timeS) const { return (int64_t)std::floor(timeS / m_cfg.stepS); }

    /** @brief QUIEN MANDA: asegura que la celda existe, creándola con la estimación de partida en el paso `step`.
     *  La estimación depende solo de (clima fijo, paso): crearla antes o después da lo mismo. */
    Cell& touch(uint64_t cell, int64_t step);
    const Cell* find(uint64_t cell) const;
    size_t size() const { return m_cells.size(); }
    /// Las celdas que existen (sin orden).
    std::vector<uint64_t> cellIds() const { std::vector<uint64_t> v; v.reserve(m_cells.size()); for (const auto& [id, _] : m_cells) v.push_back(id); return v; }
    /// Sube cada vez que algo cambia (celda nueva, paso, merge): quien empaqueta para la GPU solo lo rehace entonces.
    uint64_t version() const { return m_version; }
    /// Quita una celda. Si había un paso a medias, vuelve a empezar (lo enviado a ella no se pierde a medias).
    void forget(uint64_t cell) { m_cells.erase(cell); restartStep(); }
    /// Olvida TODAS las celdas (la tabla y la configuración se quedan). Al conectarse a una zona: lo simulado offline no
    /// es lo de la zona, y como `merge` nunca vuelve atrás, una celda local "más nueva" taparía para siempre la buena.
    void clearCells() { m_cells.clear(); m_events.clear(); restartStep(); ++m_version; }

    /** @brief Avanza las celdas hasta el paso de `timeS`. Gasta como mucho `maxCellSteps` pasos-de-celda (presupuesto:
     *  lo decide quien llama según sus ms); las que no lleguen siguen la próxima vez desde donde se quedaron.
     *  Devuelve cuántos pasos-de-celda quedan pendientes. */
    size_t advance(double timeS, size_t maxCellSteps = SIZE_MAX);
    /// Avanza UNA celda un paso (lo que hace `advance`). Público para los tests.
    void stepCell(uint64_t id, Cell& c);
    /// El último paso que ha dado TODO el campo (−1: aún ninguno).
    int64_t fieldStep() const { return m_step; }

    // ── Eventos (lo que hace un jugador; en red, lo que viaja) ─────────────────────────────────────
    // Se aplican al EMPEZAR el siguiente paso del campo, en orden fijo: dos máquinas con los mismos eventos dan lo mismo.
    /// Calor en una celda (°C por encima del aire): una antorcha, una explosión, un rayo. Así se prende un fuego.
    void addHeat(uint64_t cell, double degC);
    /// Material encima de una celda (lo que se tira o se vierte).
    void deposit(uint64_t cell, MaterialId material, double thickM);
    /// Cuántos eventos esperan al siguiente paso.
    size_t pendingEvents() const { return m_events.size(); }

    // ── Alrededor de un punto (el servidor crea las celdas de cerca de cada jugador) ──────────────
    /// Las celdas cuyo centro cae a menos de `radiusM` de `dir` sobre la superficie, de cerca a lejos. Cruza caras.
    std::vector<uint64_t> cellsAround(const glm::dvec3& dir, double radiusM) const;
    /// Crea las que falten de `cellsAround` (al paso del campo, o a `step` si aún no dio ninguno), las de cerca
    /// primero, como mucho `maxNew`. Devuelve cuántas creó.
    size_t materializeAround(const glm::dvec3& dir, double radiusM, int64_t step, size_t maxNew = SIZE_MAX);
    /// Último paso en que cambió lo que se ve o se pisa de una celda (capas, humedad, calor); −1 si no existe.
    int64_t changedAt(uint64_t cell) const { const Cell* c = find(cell); return c ? c->changed : -1; }
    /// `serialize` troceado: blobs de como mucho `maxBytes`, cada uno COMPLETO (cabecera propia). Así cada uno
    /// cabe en un datagrama y se aplica aunque otro se pierda.
    std::vector<std::vector<uint8_t>> serializeChunks(const std::vector<uint64_t>& cells, size_t maxBytes) const;
    /// Lo que se ve donde no hay celda: la estimación de partida con el clima de ese punto (la del shader).
    Cover estimateAt(const glm::dvec3& dir) const;

    /** @brief Lo que hay encima en `dir`: el material de arriba de la celda y su espesor interpolado entre vecinas.
     *  Solo lee: una celda que no existe no tiene nada encima. */
    Cover coverAt(const glm::dvec3& dir) const;

    // ── GPU ───────────────────────────────────────────────────────────────────────────────────────
    /**
     * @brief Las celdas, empaquetadas para el shader (`assets/shaders/lib/ground_cover.glsl`, SSBO 9). Todo `uint`:
     *   [0] capacidad de la tabla hash (potencia de 2; 0 = vacía) · [1] cellLevel · [2] nº de materiales+1 ·
     *   [3] dónde empiezan los materiales · [4..7] startColdC, startMPerDegC, startMaxM, fullCoverM (float) ·
     *   [8] material de partida (snowMaterial) · [9] dónde empieza la fertilidad · [10..15] libres ·
     *   [16..] la tabla: 4 uint por hueco = {hi, lo, material | wet << 16, espesor en µm}; hueco vacío: hi = 0xFFFFFFFF ·
     *   materiales (por id, el 0 vacío): 4 float = {tint r, g, b, reposeDeg} ·
     *   fertilidad (por id; el 0 = el terreno, 1): 1 float (`harukaMaterialFertility`: lo que deja crecer una plataforma).
     * ⚠️ CUALQUIER CAMBIO VA TAMBIÉN EN EL .GLSL y en `coverFromPacked`, su gemelo de CPU.
     */
    void packGpu(std::vector<uint32_t>& out) const;
    /// GEMELO de CPU de `harukaGroundCover` (lib/ground_cover.glsl), sobre lo que dio `packGpu`. `climTempC/climHumid`
    /// = clima del punto, para la estimación de una celda que no está. Lo usan los tests para fijar shader = campo.
    static Cover coverFromPacked(const std::vector<uint32_t>& data, const glm::dvec3& dir, float climTempC, float climHumid);
    static constexpr int kGpuHeader = 16, kGpuMaxProbe = 32;
    static uint32_t gpuHash(uint32_t hi, uint32_t lo, uint32_t capacity) {
        uint32_t h = (lo * 0x9E3779B1u) ^ (hi * 0x85EBCA77u);
        h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
        return h & (capacity - 1u);
    }

    // ── Red ───────────────────────────────────────────────────────────────────────────────────────
    /// Huella del estado de unas celdas (todas si `cells` está vacío), con la de la tabla dentro.
    uint64_t hash(const std::vector<uint64_t>& cells = {}) const;
    /// Las celdas a bytes (formato versionado) y de vuelta. `merge` sustituye las que ya hubiera.
    std::vector<uint8_t> serialize(const std::vector<uint64_t>& cells) const;
    bool merge(const uint8_t* data, size_t n);

    // ── Reglas de la pila (públicas para los tests) ──────────────────────────────────────────────
    /// Pone `thick` de `m` encima (se funde con la de arriba si es el mismo material).
    static void push(std::vector<Layer>& s, MaterialId m, int32_t thick);
    /// Quita capas vacías, junta vecinas iguales y compacta si pasa de `kMaxLayers`.
    static void tidy(std::vector<Layer>& s);

private:
    /// El cielo de un paso, CUANTIZADO: lo único que entra en las reglas. Viento en las direcciones de la rejilla.
    struct SkyQ { int16_t tempC100 = 0; uint16_t snow = 0, rain = 0; int16_t windI = 0, windJ = 0; /* dm/s hacia +i, +j */ };
    struct Incoming { int32_t heatC100 = 0; std::vector<Layer> layers; };
    struct Event { uint64_t cell; int kind; MaterialId material; int32_t amount; };

    void start(uint64_t id, Cell& c, int64_t step);
    ClimateSample climateOf(const Cell& c) const;
    SkyQ skyOf(uint64_t id, const Cell& c, int64_t n) const;
    void local(Cell& c, const SkyQ& q, int64_t n, int32_t heatInC100);
    void beginStep();
    void exchange(size_t k);
    void apply(size_t k);
    void restartStep() { m_phase = 0; m_cursor = 0; m_order.clear(); m_skyq.clear(); m_out.clear(); m_in.clear(); }
    bool inStep(uint64_t id) const { return std::binary_search(m_order.begin(), m_order.end(), id); }
    double cellM() const;
    double reposeSlope(MaterialId m) const;

    Config m_cfg;
    const MaterialTable* m_table = nullptr;
    Sky m_sky;
    Climate m_climate;
    std::unordered_map<uint64_t, Cell> m_cells;
    uint64_t m_version = 0;
    // El paso CONJUNTO: fase 1 (intercambios, leyendo solo el estado del principio del paso) y fase 2 (aplicarlos). El
    // presupuesto corta entre celdas y sigue desde `m_cursor`: el resultado no depende de cuánto se haga por frame.
    int64_t m_step = -1;
    int     m_phase = 0;            ///< 0 = sin empezar · 1 = intercambios · 2 = aplicar
    size_t  m_cursor = 0;
    std::vector<uint64_t> m_order;  ///< las celdas del paso, por id
    std::vector<SkyQ>     m_skyq;   ///< su cielo (se calcula una vez por paso)
    std::vector<int32_t>  m_out;    ///< lo que cada una pierde por arriba (viento, deslizamiento)
    std::unordered_map<uint64_t, Incoming> m_in;
    std::vector<Event>    m_events;
    std::vector<double>   m_slope;  ///< tan(reposo) por material, redondeada a 1e-4 (ver `reposeSlope`)
};

} // namespace Haruka::World::Materials
