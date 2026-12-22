#pragma once
/**
 * @file World/Materials/MaterialTable.h
 * @brief LA TABLA DE MATERIALES: de qué está hecho todo lo que hay en el suelo (y los líquidos), con sus propiedades
 *        físicas, sus TRANSICIONES (nieve → agua al pasar de 0 °C) y sus REACCIONES (lo que arde, lo que vuela, lo que
 *        reacciona al tocarse). Diseño: `docs/guides/MATERIALES.md`.
 *
 * Es DATO del juego (`assets/data/materials.json`): el motor conoce el esquema, nunca los nombres. Nada aquí sabe qué
 * es "la nieve"; el campo de suelo y sus reglas aplican filas de esta tabla.
 *
 * Vive en `haruka_simbase` (sin GL) porque la simulación del campo la corre también el módulo de reglas del dgs
 * (`haruka_rules.so`): cliente y nodo cargan EL MISMO archivo y tienen que acabar con la MISMA tabla. Por eso:
 *   · los ids son estables: orden alfabético del nombre, 0 = nada (como el catálogo de piezas del dgs);
 *   · `fingerprint()` resume la tabla en 64 bits con números redondeados a enteros, para que cliente y nodo comprueben
 *     que simulan con la misma antes de comparar estados.
 */

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace Haruka::World::Materials {

using MaterialId = uint16_t;
constexpr MaterialId kNone = 0;

enum class Phase : uint8_t { Solid, Granular, Liquid, Gas };

/// Una variable del entorno de la celda que dispara una transición.
enum class EnvVar : uint8_t { TempC, Wet };

/** @brief Cambio de un material solo cuando una variable pasa un umbral: la nieve funde por encima de 0 °C, el agua
 *  se hiela por debajo, el barro se seca. `ratePerHour` = metros de espesor que cambian por hora y por unidad de
 *  exceso sobre el umbral (0 = instantáneo). */
struct Transition {
    EnvVar     var = EnvVar::TempC;
    bool       above = true;          ///< true: dispara si var > threshold; false: si var < threshold
    double     threshold = 0.0;
    MaterialId becomes = kNone;
    double     ratePerHour = 0.0;
};

/** @brief Lo que arde: se enciende si su temperatura pasa `ignitionC`, se consume a `rateMps` (m de espesor por s)
 *  soltando `energyJkg`, y deja `becomes` (la ceniza) con `yield` de su MASA. El calor pasa a las vecinas: así se
 *  propaga el fuego. */
struct Burn {
    double     ignitionC = 0.0;
    double     energyJkg = 0.0;
    double     rateMps = 0.0;
    MaterialId becomes = kNone;
    double     yield = 0.05;          ///< fracción de la masa quemada que queda como `becomes`
};

/** @brief Lo suelto que el viento levanta: a partir de `windMs` (seco) sale hacia sotavento. La humedad lo sube. */
struct Blow { double windMs = 0.0; };

/** @brief Aireación de un líquido (espuma y rociada): de cualquier líquido, no solo del agua. */
struct Foam { double shear = 0.0, gain = 0.0, spray = 0.0, life = 0.0, sprayV = 0.0, settleS = 0.0; };

/** @brief Lo que cuesta mover este material: J/m³ por impacto, y por herramienta (la que falta no puede). */
struct Dig {
    double impactJm3 = 0.0;
    std::map<std::string, double> toolsJm3;
};

struct Look {
    std::string albedo, normal;
    float tint[3] = { 1.0f, 1.0f, 1.0f };
    float roughness = 0.8f;
};

struct Material {
    std::string name;
    MaterialId  id = kNone;
    Phase       phase = Phase::Solid;
    double densityKgM3 = 0.0;
    double grainM = 0.0;          ///< tamaño de grano: rozamiento, sonido, huella, qué levanta el viento
    double cohesion = 1.0;        ///< 0 suelto (arena seca) .. 1 roca
    double reposeDeg = 90.0;      ///< ángulo de reposo: con más pendiente, desliza a la vecina más baja
    double friction = 0.6;
    double sinkM = 0.0;           ///< cuánto te hundes con la capa a espesor pleno
    double speed = 1.0;           ///< multiplicador de velocidad al andar por encima (1 = no estorba)
    double markLifeS = 0.0;       ///< cuánto dura una huella
    double fertility = 0.0;       ///< cuánto deja crecer plantas encima
    double absorbs = 0.0;         ///< fracción del agua que absorbe (lluvia → barro)
    double kgPerUnit = 0.0;       ///< masa de una unidad del objeto que se lleva al cavarlo
    /// Energía de GRIETA a golpes (J por m² de grieta nueva): lo que cuesta partir una pieza frágil por un plano (Fracture.h).
    /// 0 = no se parte así (la madera se corta por muesca, el barro no tiene piezas).
    double breakJm2 = 0.0;
    std::string item, sound;
    Dig  dig;
    Look look;
    bool burns = false; Burn burn;
    bool blows = false; Blow blow;
    bool foams = false; Foam foam;
    std::vector<Transition> transitions;
};

/** @brief Dos materiales que se tocan dan otros: lava + agua → basalto + vapor. */
struct Reaction {
    MaterialId a = kNone, b = kNone;
    std::vector<MaterialId> becomes;
};

class MaterialTable {
public:
    /** @brief Carga y valida. Si algo está mal, devuelve false, deja la tabla VACÍA y explica cada error en `errors`
     *  (una tabla a medias simularía cosas distintas en cliente y nodo). */
    bool load(const nlohmann::json& j, std::vector<std::string>& errors);
    bool loadFile(const std::string& path, std::vector<std::string>& errors);

    /// Por id; `kNone` y los ids fuera de rango dan nullptr.
    const Material* get(MaterialId id) const;
    /// Por nombre; kNone si no existe.
    MaterialId find(const std::string& name) const;
    const Material* byName(const std::string& name) const { return get(find(name)); }

    size_t size() const { return m_materials.size(); }
    const std::vector<Material>& materials() const { return m_materials; }
    const std::vector<Reaction>& reactions() const { return m_reactions; }

    /// La reacción entre dos (en cualquier orden), o nullptr.
    const Reaction* reaction(MaterialId a, MaterialId b) const;

    /** @brief Huella de 64 bits de la tabla entera (FNV-1a sobre una forma canónica: ids en orden, números
     *  redondeados a millonésimas como enteros). Misma tabla → mismo número en cualquier compilador. */
    uint64_t fingerprint() const { return m_fingerprint; }

private:
    std::vector<Material> m_materials;   // m_materials[i].id == i + 1
    std::vector<Reaction> m_reactions;
    uint64_t m_fingerprint = 0;
};

const char* phaseName(Phase p);

} // namespace Haruka::World::Materials
