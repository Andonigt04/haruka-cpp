#pragma once
/**
 * @file PistonEngine.h
 * @brief MOTOR DE PISTONES ANALÍTICO, montado desde su LISTA DE PIEZAS.
 *
 * Andoni (2026-11-13): "simulado (analítico) primero con lista de piezas como partes que componen el
 * motor desde spark-plug hasta pistones, cabezales, chasis por piezas" y "después se pasa a físico 3D".
 *
 * Esto es la fase ANALÍTICA, y también el ORÁCULO de la 3D: cuando el cigüeñal, las bielas y los
 * pistones sean cuerpos con juntas en Jolt, sus tests comparan contra lo que da este modelo con la
 * MISMA lista de piezas.
 *
 * Qué es de verdad y qué no:
 *  · Cinemática biela-manivela EXACTA: s(θ) = r(1−cos θ) + l − √(l² − r² sin² θ). Nada de serie.
 *  · Gas de cada cilindro por el PRIMER PRINCIPIO en sistema cerrado, gas ideal de γ constante:
 *      dp = −γ·p·dV/V + (γ−1)·(dQ_comb − dQ_pared)/V
 *    El tramo de volumen se integra EXACTO (p·V^γ = cte), así que arrastrar el motor sin combustible
 *    devuelve la presión de partida al cerrar el ciclo, sin deriva.
 *  · Combustión de WIEBE (x = 1 − e^{−a·u^{m+1}}) a partir de la CHISPA (encendido por bujía) o de la
 *    INYECCIÓN (diésel). Sin bujía sana no hay chispa y ese cilindro no quema: no es un flag de
 *    "fallo", es que falta la pieza que enciende.
 *  · Calor a la pared por la correlación de WOSCHNI (medida; la del libro de Heywood, cap. 12).
 *  · Fricción mecánica por FMEP de Heywood (1988, ec. 13.14) — ajuste medido, coeficientes en la spec.
 *  · Intercambio de gases SIMPLIFICADO: con la válvula (o la lumbrera) abierta la presión es la del
 *    colector. Es lo único "de modelo" que hay: las ondas en los colectores no existen. El bombeo SÍ
 *    sale (admisión a p_colector < escape a p_escape = trabajo negativo).
 *  · Inercia de las masas alternativas (pistón + segmentos + bulón + ~1/3 de biela) por su aceleración
 *    exacta; la parte giratoria de la biela va al cigüeñal.
 *
 * GL-free, sin Jolt, determinista. Coste: O(cilindros) por subpaso de ≤ `maxStepDeg` de cigüeñal.
 */
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Haruka::Physics::Machine {

enum class Cycle : uint8_t { FourStroke, TwoStroke };
enum class Ignition : uint8_t { Spark, Compression };

/** @brief Una PIEZA de la lista. `kind` es vocabulario MECÁNICO (pistón, biela…), no del juego. */
struct EnginePart {
    std::string id;          ///< único: "piston_3", "spark_plug_3", "crankshaft"
    std::string kind;        ///< ver `assembleEngine` para los que lee el modelo
    int         cylinder = -1;   ///< a qué cilindro pertenece (-1 = al motor entero)
    double      massKg   = 0.0;
    bool        ok       = true; ///< false = rota / ausente: el modelo actúa como si no estuviera
    std::string material;
    /// Medidas propias de la pieza (m, grados, kg·m²…). Las que lee el modelo:
    ///  piston: bore · crankshaft: stroke, inertia · connecting_rod: length · cylinder_head: chamberVolume
    ///  head_gasket: thickness · camshaft: ivcAfterBDC, evoBeforeBDC · flywheel: inertia
    ///  spark_plug / injector: advanceDeg (chispa o inyección antes del PMS)
    std::vector<std::pair<std::string, double>> dims;
    double dim(const std::string& k, double def = 0.0) const {
        for (const auto& d : dims) if (d.first == k) return d.second;
        return def;
    }
};

/** @brief Combustible: poder calorífico inferior y dosado estequiométrico (aire/combustible, masa). */
struct Fuel {
    double lhvJkg     = 43.4e6;   ///< gasolina
    double stoichAFR  = 14.7;
    static Fuel gasoline() { return { 43.4e6, 14.7 }; }
    static Fuel diesel()   { return { 42.8e6, 14.5 }; }
    /// (28-11) EL ACEITE DE MANÁ de la magitecnia: un aceite pesado destilado con maná — arde como un gasóleo (la misma química de
    /// la llama), con algo más de energía por kilo (el maná ligado). Lo quema cualquier motor de compresión o de chispa.
    static Fuel manaOil()  { return { 45.5e6, 14.3 }; }
};

/** @brief Lo que el modelo necesita, YA DEDUCIDO de las piezas (o escrito a mano en un test). */
struct EngineSpec {
    Cycle    cycle    = Cycle::FourStroke;
    Ignition ignition = Ignition::Spark;
    int      cylinders = 1;
    double   boreM = 0.1, strokeM = 0.09, rodM = 0.15;
    double   compressionRatio = 10.0;
    /// PMS de encendido de cada cilindro, en grados de cigüeñal desde el del cilindro 0. Sale del
    /// ORDEN DE ENCENDIDO y del calado del cigüeñal; tamaño = cylinders.
    std::vector<double> firingDeg;

    // ── masas e inercias ──
    std::vector<double> reciprocatingKg;   ///< por cilindro: pistón + segmentos + bulón + rod·(1−bigEnd)
    double   rotatingInertia = 0.2;        ///< kg·m²: cigüeñal + volante + cabezas de biela
    double   rodBigEndFraction = 2.0 / 3.0; ///< parte de la biela que GIRA (el resto alterna)

    // ── gases ──
    double   gamma = 1.3;
    double   gasR  = 287.0;               ///< J/(kg·K) aire
    double   intakeT = 310.0;             ///< K en el cierre de admisión
    double   exhaustP = 1.05e5;           ///< Pa
    double   wallT    = 420.0;            ///< K
    bool     wallHeat = true;             ///< Woschni (false = adiabático, para el test del ciclo ideal)
    double   ivcAfterBDCDeg = 40.0;       ///< 4T: cierre de admisión tras PMI
    double   evoBeforeBDCDeg = 45.0;      ///< 4T: apertura de escape antes de PMI
    double   portDeg = 60.0;              ///< 2T: lumbreras abiertas ±portDeg alrededor del PMI

    // ── admisión: la presión del colector NO se fija, sale del caudal ──
    /// m³ del colector (pieza `intake_manifold`, `volume`). 0 = COLECTOR INFINITO: la presión es la que
    /// manda el mando (sólo para bancos ideales; un motor real nunca).
    double   manifoldVolume = 0.0;
    double   throttleBoreM  = 0.075;      ///< `throttle_body.bore`
    double   throttleCd     = 0.8;        ///< coeficiente de descarga de la mariposa
    double   idleAirM2      = 0.0;        ///< `idle_air_valve.area`: paso de aire con la mariposa cerrada
    double   intakeGamma    = 1.4;        ///< aire fresco

    // ── combustión ──
    Fuel     fuel;
    double   advanceDeg = 25.0;           ///< chispa / inyección antes del PMS
    double   burnDeg    = 50.0;           ///< duración de Wiebe
    double   wiebeA = 5.0, wiebeM = 2.0;
    double   combustionEff = 0.95;
    std::vector<uint8_t> igniterOk;       ///< por CÁMARA: bujía (Spark) o inyector (Compression) sano
    std::vector<uint8_t> sealOk;          ///< por CÁMARA: válvulas/segmentos cierran (si no, no comprime)
                                          ///< (cámaras 0..n−1 las de arriba; n..2n−1 las de abajo)

    // ── fricción (Heywood 1988 ec. 13.14, bar con N en rpm: c0 + c1·N/1000 + c2·(N/1000)²) ──
    double   fmepC0 = 0.97, fmepC1 = 0.15, fmepC2 = 0.05;
    bool     friction = true;

    // ── DOBLE EFECTO: el pistón quema por arriba Y por abajo ──
    /// Cada cilindro tiene DOS cámaras: la de arriba (culata) y la de abajo (tapa inferior), por la que
    /// pasa el VÁSTAGO hasta la cruceta. La de abajo barre (A − A_vástago)·carrera y enciende cuando el
    /// pistón está en su PMI (180° después). Es el diésel de 2T grande de buque.
    bool     doubleActing = false;
    double   rodDiameterM = 0.0;          ///< vástago (pieza `piston_rod`, `diameter`)

    // ── diésel: la carga la manda la CREMALLERA, no una mariposa ──
    double   lambdaMin = 2.0;             ///< exceso de aire a cremallera llena (límite de humos)
    /// (29-11) ENTREGA MÁXIMA de la bomba por cilindro y ciclo (kg; 0 = sin tope): lo que el fabricante calibra para no pasar de la
    /// presión de pico ni del par del tren. Con solo el límite de humos, a plena presión de turbo la entrega crecía con el aire (un
    /// 12,9 L daba 650 kW, 30 bar de presión media). Dato de la pieza `fuel_pump` (dims maxFuelMg, mg por embolada).
    double   maxFuelPerCycle = 0.0;
    /// Presión de barrido/sobrealimentación que da el SOPLANTE (pieza `scavenge_blower`, `boost`, Pa).
    /// 0 = la del mando (`EngineControl::boostP`). Soplante roto: atmosférica.
    double   boostP = 0.0;
    double   idleRack  = 0.06;            ///< combustible al ralentí (fracción de la cremallera)
    /// LIMITADOR / REGULADOR de vueltas (pieza `rev_limiter` o `governor`, `rpm`): por encima no hay
    /// chispa ni inyección en ese ciclo. 0 = sin limitador (el motor se embala si la carga cae).
    double   revLimitRpm = 0.0;
    /// REGULADOR DE VELOCIDAD de un diésel (pieza `governor` con `idleRpm`/`ratedRpm`/`droop`): la palanca
    /// pide RPM (ralentí → nominal) y el regulador pone la cremallera, proporcional al error con su
    /// caída (droop). Sin carga no se embala; con carga baja un poco del objetivo. 0 = sin regulador
    /// (la palanca ES la cremallera).
    double   governorIdleRpm = 0.0, governorRatedRpm = 0.0, governorDroop = 0.05;

    double   pistonArea() const { return 0.25 * 3.14159265358979323846 * boreM * boreM; }
    double   lowerArea() const { return pistonArea() - 0.25 * 3.14159265358979323846 * rodDiameterM * rodDiameterM; }
    double   sweptPerCyl() const { return pistonArea() * strokeM; }
    double   displacement() const { return sweptPerCyl() * cylinders; }   ///< cilindrada (cámaras de arriba)
    /// Lo que barren TODAS las cámaras (con doble efecto, también las de abajo): la fricción va con esto.
    double   chamberDisplacement() const { return displacement() + (doubleActing ? lowerArea() * strokeM * cylinders : 0.0); }
    int      chambers() const { return doubleActing ? 2 * cylinders : cylinders; }
    double   cycleDeg() const { return cycle == Cycle::FourStroke ? 720.0 : 360.0; }
};

/** @brief Los mandos. Mariposa (gasolina) o cremallera (diésel), encendido y motor de arranque. */
struct EngineControl {
    /// 0..1 = ángulo de la mariposa (0 cerrada, 1 a 90°). Con colector real abre el ORIFICIO; con el
    /// infinito (banco ideal) reparte la presión entre `idleManifoldP` y `boostP`.
    /// En un DIÉSEL es la cremallera: 0 = ralentí (`idleRack`), 1 = llena; el aire no se estrangula.
    double throttle = 1.0;
    double idleManifoldP = 0.30e5;
    double boostP = 1.0e5;        ///< presión ANTES de la mariposa (1 atm = atmosférico; >1 = soplante)
    double lambda = 1.0;          ///< exceso de aire: gasolina ≈1; diésel lo da la cremallera (>1.3)
    bool   ignitionOn = true;
    double starterTorque = 0.0;   ///< N·m que da el motor de arranque mientras se pide
};

/** @brief Lo que se puede MIRAR de cada cilindro (y lo que la fase 3D tendrá que reproducir). */
struct CylinderState {
    double p = 1.0e5;          ///< Pa
    double V = 0.0;            ///< m³
    double massTrapped = 0.0;  ///< kg de carga atrapada
    double qTotal = 0.0;       ///< J a liberar en este ciclo
    double burned = 0.0;       ///< fracción quemada (Wiebe)
    bool   closed = false;
    double pistonForce = 0.0;  ///< N sobre el pistón (gas + inercia), + hacia el cigüeñal
    double rodForce = 0.0;     ///< N a lo largo de la biela (+ compresión)
    double sideForce = 0.0;    ///< N contra la camisa
    double torque = 0.0;       ///< N·m que este cilindro da al cigüeñal
    double peakP = 0.0;        ///< Pa, máximo del ciclo en curso
};

/** @brief Medidas del último `step` (promedios sobre el paso). */
struct EngineReadout {
    double rpm = 0.0;
    double manifoldP = 0.0;        ///< Pa, al final del paso
    double airKgPerS = 0.0;        ///< por la mariposa
    double indicatedTorque = 0.0;  ///< media de Σ torque de gas+inercia en el paso
    double frictionTorque  = 0.0;
    double loadTorque      = 0.0;
    double brakeTorque     = 0.0;  ///< indicado − fricción (lo que sale por el volante)
    double fuelKgPerS      = 0.0;
    double heatInW         = 0.0;  ///< potencia química liberada en el paso
};

/**
 * @brief Monta la `EngineSpec` desde la LISTA DE PIEZAS.
 *
 * Lo que sale de cada pieza (kind):
 *  · `piston` (por cilindro): diámetro `bore`, masa → alternativa.
 *  · `piston_ring`, `wrist_pin`: masa → alternativa de su cilindro.
 *  · `connecting_rod`: `length`; masa repartida (rodBigEndFraction gira, el resto alterna).
 *  · `crankshaft`: `stroke`, `inertia`; `flywheel`, `damper`: `inertia`.
 *  · `cylinder_head` (`chamberVolume` m³ por cilindro), `head_gasket` (`thickness`), pistón `dome`
 *    (m³, + resta) y `deck` (m) del bloque → **relación de compresión** = (Vd + Vc)/Vc. No se declara:
 *    sale de las piezas, así que cambiar la junta de culata la cambia.
 *  · `camshaft`: `ivcAfterBDC`, `evoBeforeBDC` (4T).
 *  · `spark_plug` (Spark) / `injector` (Compression) por cilindro: `advanceDeg`; si `ok=false` o falta,
 *    ese cilindro NO enciende.
 *  · `intake_valve`/`exhaust_valve` por cilindro: si alguna `ok=false`, el cilindro NO comprime.
 *  · `crankshaft` `firingOrder` no cabe en dims numéricos: va en `firingDeg` aparte.
 *  · DOBLE EFECTO: si hay `lower_cylinder_cover`, cada cilindro tiene cámara de abajo; `piston_rod`
 *    (`diameter`) le quita área. Inyectores, segmentos y válvulas con `lower = 1` son de la de abajo;
 *    una tapa inferior rota deja esa cámara sin comprimir. `cylinder_liner` roto: ninguna comprime.
 *
 * @param base       lo que no son piezas (ciclo, combustible, gas, fricción, orden de encendido…)
 * @param issues     (opcional) qué faltó o no cuadra, legible
 */
EngineSpec assembleEngine(const std::vector<EnginePart>& parts, const EngineSpec& base,
                          std::vector<std::string>* issues = nullptr);

/** @brief Cinemática biela-manivela EXACTA. θ en rad desde el PMS. */
struct SliderCrank {
    double r, l;
    double s(double th) const;          ///< desplazamiento del pistón desde el PMS (m)
    double dsdth(double th) const;      ///< m/rad
    double d2sdth2(double th) const;    ///< m/rad²
    double rodAngle(double th) const;   ///< β (rad), sin β = r·sin θ / l
};

class PistonEngine {
public:
    explicit PistonEngine(const EngineSpec& spec);

    const EngineSpec& spec() const { return m_spec; }
    EngineSpec&       specMut()    { return m_spec; }   ///< romper una bujía en caliente, etc.

    /** @brief Par RESISTENTE en el cigüeñal (N·m) en función de ω (rad/s): lo que arrastra (caja+hélice). */
    using LoadFn = std::function<double(double omega)>;

    /** @brief Avanza `dt` s en subpasos de ≤ `maxStepDeg` de cigüeñal. */
    void step(double dt, const EngineControl& ctl, const LoadFn& load);

    double crankDeg() const;              ///< 0..cycleDeg
    double omega() const { return m_omega; }
    void   setOmega(double w) { m_omega = w; }
    void   setCrankDeg(double deg);
    double rpm() const { return m_omega * 60.0 / (2.0 * 3.14159265358979323846); }

    /// Por CÁMARA (0..n−1 arriba, n..2n−1 abajo con doble efecto). Las fuerzas del pistón, en la de arriba.
    const std::vector<CylinderState>& cylinders() const { return m_cyl; }
    const EngineReadout& readout() const { return m_out; }
    /** @brief Trabajo indicado (J) acumulado desde el último `resetWork` (∫ Σ torque dθ). */
    double indicatedWork() const { return m_work; }
    double heatReleased() const { return m_heat; }
    void   resetWork() { m_work = 0.0; m_heat = 0.0; }

    /** @brief Ángulo local del cilindro i en su ciclo, grados en [−cyc/2, cyc/2); 0 = PMS de encendido. */
    double localDeg(int i) const;
    /// Ángulo local de la CÁMARA j para sus lumbreras y su combustión (la de abajo, 180° detrás).
    double chamberLocalDeg(int j) const;

    /// Subpaso máximo de cigüeñal. 1° (medido: la potencia cambia 0,02 % en el diésel y 0,2 % en el V8
    /// frente a 0,5°, a mitad de coste; 2° ya mueve el V8 un 0,5 %).
    double maxStepDeg = 1.0;

private:
    void   substep(double dth, double dt, const EngineControl& ctl, double& torqueSum);
    double frictionTorque(double omega) const;
    double reciprocating(int i) const;
    double chamberVolume(int j, double pistonDeg) const;   ///< volumen de la cámara j con el pistón a ese ángulo
    double throttleFlow(double pUp, double pDown, double area) const;   ///< kg/s, + hacia el colector

    EngineSpec m_spec;
    SliderCrank m_kin;
    double m_pMan = 1.0e5;      ///< presión del colector (colector real)
    double m_air = 0.0;         ///< kg que han entrado por la mariposa (para la lectura)
    double m_theta = 0.0;   ///< rad, cigüeñal del cilindro 0, acumulado (sin envolver)
    double m_omega = 0.0;
    double m_work = 0.0, m_heat = 0.0;
    double m_lastLoad = 0.0;
    std::vector<CylinderState> m_cyl;
    std::vector<double> m_sCache;
    double m_rack = -1.0;   ///< cremallera que pone el regulador en este paso (−1 = la de la palanca)   ///< desplazamiento de cada pistón en el subpaso (lo comparten sus dos cámaras)
    EngineReadout m_out;
};

} // namespace Haruka::Physics::Machine
