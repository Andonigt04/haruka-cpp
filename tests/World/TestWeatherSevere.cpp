// ================================================================================================
// TIEMPO ADVERSO: la severidad sale de las CONDICIONES, y el embudo sale de la severidad.
//
// El problema que resuelve
// -----------------------
// Un tornado es la cosa más fácil de falsear de un motor: un temporizador, una partícula girando y
// un empujón al jugador. Eso se cae por tres sitios a la vez —no es determinista (y el DGS no puede
// validar a un jugador arrastrado por él), no responde al clima (sale con el cielo despejado, que es
// EXACTAMENTE el bug que este sistema nació para arreglar con la lluvia) y no es un campo (no se
// puede consultar desde el agua, ni desde un prop suelto, ni a media altura).
//
// Lo que este banco fija
// ----------------------
//  1. EL VIENTO DE FONDO ESTÁ ACOTADO. Medido en el juego valía 968,9 m/s. Con contraprueba: el
//     techo no puede estar haciendo todo el trabajo — si casi todas las muestras salen pegadas al
//     tope, el campo es degenerado y el test lo dice.
//  2. EL EMBUDO ES CONDICIONAL. Con aire frío y seco NO sale ni uno en todo el planeta y todas las
//     horas; con aire cálido y húmedo sí. CON CONTRAPRUEBA en los dos sentidos: un sistema "siempre"
//     pasa la segunda mitad y revienta la primera, y un `return 0` al revés.
//  3. ES RARO. Que pueda haber tornado no significa que haya siempre: se mide la fracción de tiempo.
//  4. EL CAMPO ES DE RANKINE, no un empujón. Máximo EN el núcleo (no en el eje, no en el infinito),
//     caída 1/r fuera, cero exacto más allá del alcance y por encima de la nube madre.
//     CON CONTRAPRUEBA: un campo lineal (el que sale de "empuja más cuanto más cerca del centro")
//     falla las tres.
//  5. SUCCIONA Y LEVANTA. La componente radial apunta HACIA DENTRO cerca del suelo y la vertical es
//     positiva en el núcleo. Sin esto un vórtice es un tiovivo: todo orbita y nada entra.
//  6. ES DETERMINISTA. Misma seed y mismo reloj ⇒ los mismos tornados, con el mismo id. Es el
//     requisito de multijugador y sale gratis por ser función pura. Con contraprueba: otra seed da
//     otros tornados (si no, el determinismo sería el de una constante).
//  7. LA TROMBA MARINA NO ES UN TORNADO PINTADO DE AZUL: se forma con menos energía y es más
//     pequeña y más débil. Las dos mitades se comprueban, porque sólo la primera sería un regalo.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/World/WeatherSystem.h"
#include "Haruka/World/Lightning.h"
#include "Haruka/Game/Character.h"
#include "Haruka/Physics/PhysicsEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using Haruka::World::WeatherSample;
using Haruka::World::WeatherSystem;
using Vortex = WeatherSystem::Vortex;

namespace {

constexpr double kEarthR = 6371000.0;
/// Paso de muestreo "disperso" para medir frecuencias sobre muchos frentes (~60 días en 2000 tomas). Primo con
/// el ciclo del hueco del embudo (`kVortexCycleS` 10 800 s) y con la vida (420 s): no cae siempre en la misma fase.
constexpr double kSparseS = 2591.0;

/// Direcciones repartidas por la esfera (espiral áurea: uniforme de verdad, no amontona en polos).
std::vector<glm::dvec3> sphereDirs(int n) {
    std::vector<glm::dvec3> out;
    out.reserve((size_t)n);
    for (int i = 0; i < n; ++i) {
        const double z   = 1.0 - 2.0 * (i + 0.5) / (double)n;
        const double r   = std::sqrt(std::max(0.0, 1.0 - z * z));
        const double phi = 2.39996322972865332 * i;
        out.push_back(glm::dvec3(r * std::cos(phi), r * std::sin(phi), z));
    }
    return out;
}

/// Un punto a `rM` metros del eje del vórtice, sobre el planeta. Se desplaza por un círculo máximo
/// en una dirección tangente cualquiera: la distancia al eje es exactamente el ángulo por el radio.
glm::dvec3 offsetFromAxis(const glm::dvec3& axisDir, double rM) {
    glm::dvec3 t = glm::cross(axisDir, glm::dvec3(0, 1, 0));
    if (glm::length(t) < 1e-6) t = glm::cross(axisDir, glm::dvec3(1, 0, 0));
    t = glm::normalize(t);
    const double a = rM / kEarthR;
    return glm::normalize(axisDir * std::cos(a) + t * std::sin(a));
}

/// Una muestra de tormenta fabricada a mano, para poder probar el CAMPO sin depender de que el
/// planeta tenga hoy una tormenta. No sustituye a las pruebas sobre el clima real (abajo): fija el
/// contrato de `vortexWindAt`, que es pura geometría del vórtice.
Vortex makeVortex(double coreM, float windMS, float topM, float spin) {
    Vortex v;
    v.dir = glm::normalize(glm::dvec3(0.3, 0.7, 0.2));
    v.coreRadiusM = coreM;
    v.windMS = windMS;
    v.topM = topM;
    v.spin = spin;
    v.age01 = 0.5f;
    return v;
}

} // namespace

void test_weather_severe() {
    beginTest("weather_severe");

    WeatherSystem W;
    W.configure(4242u, 6371000.0);
    const std::vector<glm::dvec3> dirs = sphereDirs(600);

    // ── 1. EL VIENTO DE FONDO ESTÁ ACOTADO ──────────────────────────────────────────────────────
    //
    // ⚠️ Este número se midió EN EL JUEGO antes de existir este test: `[Mar] viento 968.9 m/s`. La
    // causa era que el arrastre de cada frente valía `ω·R·0.35`, o sea su velocidad de avance sobre
    // el suelo — que con un frente que cruza el planeta en media hora son kilómetros por segundo. El
    // mar no se enteraba porque `oceanStateFromWind` topa la entrada a 22 m/s: el clamp de OTRO
    // sistema tapaba el bug, y por eso duró.
    {
        double maxWind = 0.0, sumWind = 0.0;
        int pinned = 0, samples = 0;
        for (int ti = 0; ti < 60; ++ti) {
            W.setTime(ti * 61.0);
            for (size_t i = 0; i < dirs.size(); ++i) {
                const float humid = 0.15f + 0.80f * ((i * 37) % 100) / 100.0f;
                const float tempC = -12.0f + 40.0f * ((i * 53) % 100) / 100.0f;
                const WeatherSample s = W.sampleAt(dirs[i], tempC, humid);
                const double sp = glm::length(s.wind);
                maxWind = std::max(maxWind, sp);
                sumWind += sp;
                if (sp > WeatherSystem::kMaxWindMS * 0.999) ++pinned;
                ++samples;
            }
        }
        const double pctPinned = 100.0 * pinned / samples;
        std::printf("    viento de fondo: max %.1f m/s · media %.1f m/s · %.2f%% pegadas al techo (%.0f m/s)\n",
                    maxWind, sumWind / samples, pctPinned, (double)WeatherSystem::kMaxWindMS);
        CHECK(maxWind <= (double)WeatherSystem::kMaxWindMS + 1e-6,
              "el viento de fondo NUNCA pasa del techo (eran 968,9 m/s medidos en el juego)");
        // CONTRAPRUEBA del techo: si casi todo sale pegado al tope, acotar habría APLANADO el campo
        // —un planeta entero soplando exactamente igual— y el punto 1 pasaría por degeneración.
        CHECK(pctPinned < 2.0, "el techo NO es el que manda: casi ninguna muestra llega a saturarlo");
        CHECK(maxWind > 20.0, "y sigue habiendo vendavales de verdad (el techo no ha matado el viento)");
    }

    // ── CUÁNTO DA DE SÍ EL PLANETA ──────────────────────────────────────────────────────────────
    //
    // Diagnóstico, no aserción, y está aquí porque sin él «no salen tornados» y «no puede haber
    // tornados» se ven igual desde fuera — que es el mismo par de síntomas indistinguibles que ya
    // costó una sesión con el mar. Si la torre máxima del planeta no llega al umbral, el problema
    // no está en el disparo sino en la nube.
    {
        auto techo = [&](const char* etiqueta, float tempC, float humid) {
            double maxThick = 0.0, maxPot = 0.0, maxPotW = 0.0, maxPrecip = 0.0, maxCover = 0.0;
            for (int ti = 0; ti < 120; ++ti) {
                W.setTime(ti * 37.0);
                for (const glm::dvec3& d : dirs) {
                    const WeatherSample s = W.sampleAt(d, tempC, humid);
                    maxThick  = std::max(maxThick, (double)s.cloudThicknessM());
                    maxPrecip = std::max(maxPrecip, (double)s.precip);
                    maxCover  = std::max(maxCover, (double)s.cloudCover);
                    maxPot    = std::max(maxPot, (double)WeatherSystem::vortexPotential(s, false));
                    maxPotW   = std::max(maxPotW, (double)WeatherSystem::vortexPotential(s, true));
                }
            }
            std::printf("    techo %-22s cobertura %.2f · precip %.2f · torre %5.0f m · potencial "
                        "tierra %.2f / agua %.2f\n",
                        etiqueta, maxCover, maxPrecip, maxThick, maxPot, maxPotW);
            return maxPot;
        };
        std::printf("    (umbral de torre %.0f m · torre plena %.0f m · disparo %.2f)\n",
                    (double)WeatherSystem::kVortexMinTowerM,
                    (double)WeatherSystem::kVortexFullTowerM,
                    (double)WeatherSystem::kVortexTrigger);
        const double potMax = techo("aire perfecto 28C/0.90:", 28.0f, 0.90f);
        const double potTrop = techo("cinturon humedo 26C/0.70:", 26.0f, 0.70f);
        techo("media del mundo 18C/0.29:", 18.0f, 0.286f);
        techo("desierto 30C/0.10:", 30.0f, 0.10f);
        CHECK(potMax > WeatherSystem::kVortexTrigger,
              "el planeta PUEDE hacer un embudo en su peor tormenta (si no, el disparo es inalcanzable)");
        CHECK(potTrop > WeatherSystem::kVortexTrigger,
              "y el cinturon humedo REAL del mundo tambien llega (si no, no habria tornados jamas)");
    }

    // ── 2/3. EL EMBUDO ES CONDICIONAL Y ES RARO ─────────────────────────────────────────────────
    //
    // Las dos mitades a la vez: en aire frío y seco no puede salir NI UNO, y en aire cálido y húmedo
    // tiene que salir alguno. Cualquiera de las dos sola se pasa con una implementación tonta
    // (`return 0` pasa la primera; "siempre uno" pasa la segunda).
    //
    // ⚠️ Y OJO CON LA PREGUNTA: los embudos se consultan POR VECINDAD (ver `kVortexCellRad`), así que
    // no existe «los del planeta». Para saber si el modelo PUEDE hacer uno se barre un puñado de
    // observadores repartidos por la esfera; para saber si te va a pasar por encima —que es otra
    // cosa completamente distinta— está el bloque de más abajo, desde un punto fijo.
    {
        Vortex buf[WeatherSystem::kMaxVortices];
        const double kBarrido = 400000.0;    // 400 km alrededor de cada observador
        const std::vector<glm::dvec3> obs = sphereDirs(40);
        auto contar = [&](float tC, float hu, bool water) {
            int n = 0;
            for (const glm::dvec3& o : obs)
                n += W.activeVortices(o, kBarrido, kEarthR, buf, WeatherSystem::kMaxVortices, tC, hu, water);
            return n;
        };

        int frio = 0, tornados = 0, trombas = 0, ticksConEmbudo = 0;
        const int ticks = 400;
        float maxViento = 0.0f; double maxCore = 0.0;

        for (int ti = 0; ti < ticks; ++ti) {
            W.setTime(ti * 37.0);
            frio += contar(-6.0f, 0.10f, false);

            // Mismo barrido, aire cálido y húmedo: sobre tierra (tornados) y sobre mar (trombas).
            int n = 0;
            for (const glm::dvec3& o : obs) {
                const int m = W.activeVortices(o, kBarrido, kEarthR, buf,
                                               WeatherSystem::kMaxVortices, 28.0f, 0.90f, false);
                n += m;
                for (int i = 0; i < m; ++i) {
                    maxViento = std::max(maxViento, buf[i].windMS);
                    maxCore   = std::max(maxCore, buf[i].coreRadiusM);
                    CHECK(buf[i].age01 >= 0.0f && buf[i].age01 <= 1.0f, "la edad del embudo esta en [0,1]");
                    CHECK(buf[i].topM > 100.0f, "la columna llega hasta su nube madre");
                    CHECK(std::fabs(glm::length(buf[i].dir) - 1.0) < 1e-9, "el eje es unitario");
                }
            }
            tornados += n;
            if (n > 0) ++ticksConEmbudo;
            trombas += contar(28.0f, 0.90f, true);
        }
        std::printf("    embudos (barrido de 40 observadores x 400 km): aire frio/seco %d · "
                    "aire calido/humedo %d en %d ticks (%.1f%% de los ticks con alguno) · "
                    "viento max %.0f m/s · nucleo max %.0f m\n",
                    frio, tornados, ticks, 100.0f * ticksConEmbudo / ticks, maxViento, maxCore);
        std::printf("    sobre agua %d vs sobre tierra %d en las mismas condiciones\n",
                    trombas, tornados);

        const int calido = tornados;
        CHECK(frio == 0, "con aire frio y seco NO se forma ni un embudo en ninguna parte");
        CHECK(calido > 0, "con aire calido y humedo SI se forman (el test no pasa por vacuidad)");
        // ⚠️ AQUI NO SE EXIGE QUE SEAN RAROS, y es a propósito: estas condiciones son las del aire
        // MAS favorable que admite el modelo, aplicadas al planeta ENTERO y a todas horas. Que en
        // ese mundo imposible haya casi siempre un embudo en alguna parte no dice nada malo. La
        // rareza se mide abajo, con la humedad que este mundo tiene de verdad.
        CHECK(maxViento > 60.0f, "un tornado sopla como un tornado");
        CHECK(maxViento <= 115.0f, "y no como un chiste (acotado por arriba)");
        // 7. La tromba se forma MÁS FÁCIL...
        CHECK(trombas >= tornados, "sobre agua el embudo se forma con menos energia (mas frecuente)");
    }

    // ── 3. CON LA HUMEDAD DE ESTE MUNDO, ¿CADA CUÁNTO? ──────────────────────────────────────────
    //
    // La medida que de verdad importa para jugar. La humedad MEDIA del planeta es 0,286 (la imprime
    // el motor al cargar el mundo: `clima del planeta: humedad [0.059, 0.882] media 0.286`), no el
    // 0,90 de arriba. Con ese aire el embudo tiene que ser un EVENTO: algo que se ve un par de veces
    // y se recuerda, no el tiempo de los martes.
    //
    // ⚠️ Y es una cota SUPERIOR de la frecuencia real, no una estimación: se aplica la misma humedad
    // a todo el planeta, cuando en el mundo la selva y el desierto no coexisten en cada punto.
    //
    // ⚠️ ES LA MEDIDA QUE MANDA SOBRE EL TAMAÑO DE CELDA Y LA VIDA DEL HUECO. Con la colocación vieja
    // (2 huecos por frente, 28 en todo el planeta) esta tabla salía **0,00 % a las tres distancias,
    // incluida la de 300 km**: el planeta casi siempre tenía tres embudos y ningún jugador iba a ver
    // uno jamás. «Hay un embudo en el planeta» y «hay un embudo cerca de mí» no son la misma cifra ni
    // se parecen, y confundirlas es como mirar la cobertura media del planeta para saber si llueve en
    // tu tejado.
    {
        Vortex buf[WeatherSystem::kMaxVortices];
        // ⚠️ La VENTANA es de clima, no de reloj: con los frentes a su velocidad real (04-11, días en pasar) 20 h
        // seguidas desde un punto ven como mucho UN frente, y la frecuencia sale 0 o mucho según cuál. 2000 tomas
        // a saltos de kSparseS (≈ 60 días, que no casa con el ciclo del hueco) = la fracción de tiempo de verdad.
        const int ticks = 2000;
        const glm::dvec3 obs = glm::normalize(glm::dvec3(0.4, 0.35, 0.85));

        auto desdeAqui = [&](float tC, float hu, double radioM) {
            int conEmbudo = 0;
            for (int ti = 0; ti < ticks; ++ti) {
                W.setTime(ti * kSparseS);
                if (W.activeVortices(obs, radioM, kEarthR, buf,
                                     WeatherSystem::kMaxVortices, tC, hu, false) > 0) ++conEmbudo;
            }
            return 100.0 * conEmbudo / ticks;
        };

        const double cercaTrop = desdeAqui(26.0f, 0.70f, 2000.0);
        const double medioTrop = desdeAqui(26.0f, 0.70f, 30000.0);
        const double lejosTrop = desdeAqui(26.0f, 0.70f, 300000.0);
        const double medioMedia = desdeAqui(18.0f, 0.286f, 30000.0);

        std::printf("    DESDE UN PUNTO FIJO (2000 tomas en ~60 dias de clima) · cinturon humedo: embudo a < 2 km el "
                    "%.2f%% del tiempo · a < 30 km el %.2f%% · a < 300 km el %.2f%%\n",
                    cercaTrop, medioTrop, lejosTrop);
        std::printf("    el mismo punto con la humedad MEDIA del mundo (0.286): a < 30 km el %.2f%%\n",
                    medioMedia);

        CHECK(lejosTrop > 0.5, "en el cinturon humedo SE VEN: alguno a 300 km mas del 0,5 % del tiempo");
        CHECK(cercaTrop * 8.0 < 100.0, "pero que te pase uno POR ENCIMA sigue siendo raro (< 12,5 %)");
        CHECK(medioMedia < medioTrop,
              "y se concentran donde hay energia: menos con la humedad media que en el cinturon");
    }

    // ── 7. …Y ES MÁS PEQUEÑA Y MÁS DÉBIL ────────────────────────────────────────────────────────
    //
    // La otra mitad. Sólo con "más frecuente" habríamos hecho del mar el sitio más peligroso del
    // planeta, que es justo lo contrario de lo que pasa.
    {
        Vortex bufT[WeatherSystem::kMaxVortices], bufW[WeatherSystem::kMaxVortices];
        const std::vector<glm::dvec3> obs = sphereDirs(40);
        float pkT = 0.0f, pkW = 0.0f; double coreT = 0.0, coreW = 0.0;
        for (int ti = 0; ti < 400; ++ti) {
            W.setTime(ti * 37.0);
            for (const glm::dvec3& o : obs) {
                const int nt = W.activeVortices(o, 400000.0, kEarthR, bufT, WeatherSystem::kMaxVortices, 28.0f, 0.90f, false);
                const int nw = W.activeVortices(o, 400000.0, kEarthR, bufW, WeatherSystem::kMaxVortices, 28.0f, 0.90f, true);
                for (int i = 0; i < nt; ++i) { pkT = std::max(pkT, bufT[i].windMS); coreT = std::max(coreT, bufT[i].coreRadiusM); }
                for (int i = 0; i < nw; ++i) { pkW = std::max(pkW, bufW[i].windMS); coreW = std::max(coreW, bufW[i].coreRadiusM); }
            }
        }
        std::printf("    tornado: %.0f m/s / nucleo %.0f m   ·   tromba: %.0f m/s / nucleo %.0f m\n",
                    pkT, coreT, pkW, coreW);
        CHECK(pkW < pkT,     "la tromba marina sopla MENOS que el tornado");
        CHECK(coreW < coreT, "y su nucleo es MAS ESTRECHO");
    }

    // ── 6. DETERMINISMO ─────────────────────────────────────────────────────────────────────────
    {
        Vortex a[WeatherSystem::kMaxVortices], b[WeatherSystem::kMaxVortices];
        WeatherSystem W2; W2.configure(4242u, 6371000.0);
        WeatherSystem W3; W3.configure(777u, 6371000.0);
        // Dos observadores DISTINTOS mirando la misma zona: tienen que ver el mismo embudo. Es lo que
        // de verdad exige el multijugador —dos jugadores separados 20 km en la misma tormenta— y no
        // lo comprobaría un test que preguntara siempre desde el mismo sitio.
        const glm::dvec3 o1 = glm::normalize(glm::dvec3(0.4, 0.35, 0.85));
        const glm::dvec3 o2 = glm::normalize(o1 + glm::dvec3(0.0015, 0.0, 0.0));   // ~10 km al lado
        int comparados = 0, iguales = 0, distintosPorSeed = 0, vistosPorLosDos = 0;
        const std::vector<glm::dvec3> obs = sphereDirs(40);
        for (int ti = 0; ti < 200; ++ti) {
            const double t = ti * kSparseS;   // muchos frentes distintos (ver la ventana de arriba)
            W.setTime(t); W2.setTime(t); W3.setTime(t);
            for (const glm::dvec3& o : obs) {
                const int na = W.activeVortices(o, 400000.0, kEarthR, a, WeatherSystem::kMaxVortices, 28.0f, 0.90f, false);
                const int nb = W2.activeVortices(o, 400000.0, kEarthR, b, WeatherSystem::kMaxVortices, 28.0f, 0.90f, false);
                CHECK(na == nb, "misma seed y mismo reloj ⇒ el MISMO numero de embudos");
                for (int i = 0; i < na && i < nb; ++i) {
                    ++comparados;
                    if (a[i].id == b[i].id && glm::length(a[i].dir - b[i].dir) < 1e-12
                        && a[i].windMS == b[i].windMS) ++iguales;
                }
                const int nc = W3.activeVortices(o, 400000.0, kEarthR, b, WeatherSystem::kMaxVortices, 28.0f, 0.90f, false);
                if (nc != na) ++distintosPorSeed;
                else for (int i = 0; i < nc; ++i)
                    if (glm::length(a[i].dir - b[i].dir) > 1e-6) { ++distintosPorSeed; break; }
            }
            // Dos vecinos, el mismo instante: los embudos que caen en el solape han de ser LOS MISMOS.
            const int n1 = W.activeVortices(o1, 200000.0, kEarthR, a, WeatherSystem::kMaxVortices, 26.0f, 0.70f, false);
            const int n2 = W.activeVortices(o2, 200000.0, kEarthR, b, WeatherSystem::kMaxVortices, 26.0f, 0.70f, false);
            for (int i = 0; i < n1; ++i)
                for (int j = 0; j < n2; ++j)
                    if (a[i].id == b[j].id) {
                        ++vistosPorLosDos;
                        CHECK(glm::length(a[i].dir - b[j].dir) < 1e-12 && a[i].windMS == b[j].windMS,
                              "dos observadores vecinos ven EL MISMO embudo, no uno parecido");
                    }
        }
        std::printf("    determinismo: %d embudos comparados, %d identicos · otra seed difiere en %d "
                    "consultas · %d vistos por DOS observadores a la vez\n",
                    comparados, iguales, distintosPorSeed, vistosPorLosDos);
        CHECK(comparados > 0 && iguales == comparados,
              "dos clientes con el mismo reloj ven EL MISMO tornado (id, eje y fuerza)");
        // CONTRAPRUEBA: si el determinismo fuera el de una constante, otra seed daría lo mismo.
        CHECK(distintosPorSeed > 100, "otra seed da OTROS tornados (no es determinismo por constante)");
        CHECK(vistosPorLosDos > 0,
              "y el solape entre dos observadores no esta vacio (si no, la comprobacion es vacua)");
    }

    // ── 4/5. EL CAMPO ES DE RANKINE, SUCCIONA Y LEVANTA ─────────────────────────────────────────
    {
        const Vortex v = makeVortex(80.0, 90.0f, 1400.0f, +1.0f);
        const float alt = 2.0f;   // a ras de suelo, que es donde importa

        auto speedAt = [&](double rM) {
            return glm::length(WeatherSystem::vortexWindAt(v, offsetFromAxis(v.dir, rM), kEarthR, alt));
        };

        const double vEje  = speedAt(0.0);
        const double vCore = speedAt(v.coreRadiusM);
        const double v2    = speedAt(v.coreRadiusM * 2.0);
        const double v4    = speedAt(v.coreRadiusM * 4.0);
        const double vOut  = speedAt(v.coreRadiusM * WeatherSystem::kVortexReachCores * 1.01);

        // Barrido fino: ¿dónde está de verdad el máximo horizontal?
        double bestR = 0.0, bestH = 0.0;
        for (int i = 1; i <= 400; ++i) {
            const double r = v.coreRadiusM * WeatherSystem::kVortexReachCores * i / 400.0;
            const glm::dvec3 p = offsetFromAxis(v.dir, r);
            const glm::dvec3 w = WeatherSystem::vortexWindAt(v, p, kEarthR, alt);
            const double h = glm::length(w - p * glm::dot(w, p));   // sólo la parte horizontal
            if (h > bestH) { bestH = h; bestR = r; }
        }
        std::printf("    Rankine: |v| eje %.1f · nucleo %.1f · 2R %.1f · 4R %.1f · fuera %.1f m/s"
                    "  | max horizontal a %.0f m (nucleo %.0f m)\n",
                    vEje, vCore, v2, v4, vOut, bestR, v.coreRadiusM);

        CHECK(vOut == 0.0, "mas alla del alcance el campo es CERO EXACTO (no un 1/r infinito)");
        CHECK(std::fabs(bestR - v.coreRadiusM) < v.coreRadiusM * 0.20,
              "el viento horizontal es MAXIMO en el nucleo (el daño es un anillo, no un disco)");
        // CONTRAPRUEBA del perfil: un campo lineal ("empuja mas cuanto mas cerca") tendría el máximo
        // en el eje y no caería nunca. Las dos cosas se niegan aquí.
        CHECK(v2 < vCore && v4 < v2, "fuera del nucleo el viento CAE (1/r), no crece ni se queda");
        CHECK(v4 < vCore * 0.5, "y cae deprisa: a 4 nucleos queda menos de la mitad");

        // Por encima de la nube madre no hay vórtice: se puede volar por encima.
        const glm::dvec3 arriba = WeatherSystem::vortexWindAt(v, offsetFromAxis(v.dir, v.coreRadiusM),
                                                             kEarthR, v.topM + 1.0f);
        CHECK(glm::length(arriba) == 0.0, "por encima de su nube madre el vortice no existe");

        // 5. SUCCIÓN: la componente radial apunta HACIA DENTRO cerca del suelo.
        {
            const double r = v.coreRadiusM * 2.0;
            const glm::dvec3 p = offsetFromAxis(v.dir, r);
            const glm::dvec3 w = WeatherSystem::vortexWindAt(v, p, kEarthR, 2.0f);
            glm::dvec3 haciaEje = v.dir - p * glm::dot(p, v.dir);
            haciaEje = glm::normalize(haciaEje);
            const double radial = glm::dot(w, haciaEje);
            // 5. LEVANTA: la vertical es positiva en el núcleo.
            const glm::dvec3 wc = WeatherSystem::vortexWindAt(v, offsetFromAxis(v.dir, 5.0), kEarthR, 40.0f);
            const double vert = glm::dot(wc, glm::normalize(offsetFromAxis(v.dir, 5.0)));
            std::printf("    succion: radial %.1f m/s hacia el eje a 2R · ascendente %.1f m/s en el nucleo\n",
                        radial, vert);
            CHECK(radial > 1.0, "cerca del suelo el aire ENTRA hacia el eje (arrastra, no orbita)");
            CHECK(vert > 5.0,   "y en el nucleo SUBE (es lo que levanta la tromba de agua)");
        }

        // El giro tiene signo: el mismo vórtice al revés da el tangencial opuesto.
        const Vortex vN = makeVortex(80.0, 90.0f, 1400.0f, -1.0f);
        const glm::dvec3 p = offsetFromAxis(v.dir, v.coreRadiusM);
        const glm::dvec3 wA = WeatherSystem::vortexWindAt(v,  p, kEarthR, alt);
        const glm::dvec3 wB = WeatherSystem::vortexWindAt(vN, p, kEarthR, alt);
        glm::dvec3 haciaEje = glm::normalize(v.dir - p * glm::dot(p, v.dir));
        const glm::dvec3 tang = glm::cross(p, -haciaEje);
        CHECK(glm::dot(wA, tang) * glm::dot(wB, tang) < 0.0, "el signo del giro cambia el tangencial");
    }

    // ── SEVERIDAD: escalones ordenados y derivados de las condiciones ────────────────────────────
    {
        int hist[6] = {0, 0, 0, 0, 0, 0};
        int total = 0;
        for (int ti = 0; ti < 60; ++ti) {
            W.setTime(ti * 61.0);
            for (size_t i = 0; i < dirs.size(); ++i) {
                const float humid = 0.15f + 0.80f * ((i * 37) % 100) / 100.0f;
                const float tempC = -12.0f + 40.0f * ((i * 53) % 100) / 100.0f;
                const WeatherSample s = W.sampleAt(dirs[i], tempC, humid);
                const float sev = WeatherSystem::severityAt(s);
                CHECK(sev >= 0.0f && sev <= 1.0f, "la severidad esta acotada a [0,1]");
                ++hist[(int)WeatherSystem::severityClass(sev)];
                ++total;
            }
        }
        std::printf("    severidad:");
        for (int i = 0; i < 6; ++i)
            std::printf(" %s %.1f%% ·", WeatherSystem::severityName((WeatherSystem::Severity)i),
                        100.0f * hist[i] / total);
        std::printf("\n");
        CHECK(hist[0] > 0, "hay tiempo en calma");
        CHECK(hist[(int)WeatherSystem::Severity::Storm] + hist[(int)WeatherSystem::Severity::Severe] > 0,
              "y hay tormentas (el escalon alto es alcanzable)");
        CHECK(hist[(int)WeatherSystem::Severity::Severe] < total / 10,
              "pero la tormenta severa es RARA (menos del 10 % del planeta-hora)");

        // Monotonía: peor cielo ⇒ no menos severidad. Contra un umbral suelto, esto es lo que
        // impide que la escala se invierta en algún tramo por un signo cambiado.
        WeatherSample a; a.cloudCover = 0.1f; a.precip = 0.0f; a.cloudBaseM = 1200; a.cloudTopM = 1700;
        WeatherSample b = a; b.cloudCover = 0.95f; b.precip = 0.9f; b.cloudTopM = 10000; b.wind = glm::vec3(30, 0, 0);
        CHECK(WeatherSystem::severityAt(b) > WeatherSystem::severityAt(a),
              "la tormenta es MAS severa que el buen tiempo");
        CHECK(WeatherSystem::vortexPotential(a, false) == 0.0f,
              "sin torre no hay potencial de embudo, ni sobre tierra ni sobre agua");
    }
}

// ================================================================================================
// EL VIENTO EMPUJA AL PERSONAJE (Game/Character.cpp).
//
// El problema que resuelve
// -----------------------
// Un campo de velocidades perfecto que no consulta nadie es exactamente igual de útil que no tener
// tornados. Y hay dos formas silenciosas de que no llegue a notarse, las dos reales en este código:
//   · `Character::move()` REESCRIBE la velocidad tangencial cada frame con tecla pulsada → andar
//     borraría el empujón justo cuando el jugador intenta escapar;
//   · sin rozamiento, CUALQUIER brisa desplaza al personaje sin parar, porque nada frena la deriva.
//
// Lo que este banco fija
//  1. Sin viento no se mueve nada (si no, todo lo demás pasa por accidente).
//  2. Una brisa NO te mueve estando de pie: el rozamiento le gana. CONTRAPRUEBA del punto 3.
//  3. Un tornado SÍ, y con la aceleración que dice la fórmula del arrastre.
//  4. ANDAR NO CANCELA EL VIENTO: con `move()` llamado cada frame, la deriva sobrevive.
// ================================================================================================
void test_wind_pushes_character() {
    beginTest("wind_pushes_character");

    // Personaje a 100 m del centro de un "planeta" en el origen: el "arriba" es radial, como en el
    // juego. Da igual el radio para lo que se mide (arrastre y rozamiento son locales).
    auto hacerJugador = [](const glm::dvec3& vAire, bool enSuelo) {
        auto ch = std::make_unique<Haruka::Game::Character>(glm::dvec3(0, 100, 0), "");
        auto body = std::make_shared<Haruka::Physics::RigidBody>();
        body->radius = 0.4; body->mass = 70.0;
        body->position = glm::dvec3(0, 100.4, 0);
        body->isCharacter = true;
        ch->setPhysicsDriven(true);
        ch->setPhysicsBody(body);
        ch->setUpDirection(glm::dvec3(0, 1, 0));
        ch->setGrounded(enSuelo);
        ch->setWindProvider([vAire](const glm::dvec3&) { return vAire; });
        return std::make_pair(std::move(ch), body);
    };

    const float dt = 1.0f / 60.0f;
    auto correr = [&](const glm::dvec3& vAire, bool enSuelo, int frames, bool andando) {
        auto [ch, body] = hacerJugador(vAire, enSuelo);
        for (int i = 0; i < frames; ++i) {
            if (andando) ch->move(glm::vec2(0, 1), dt);   // "hacia delante", como una tecla pulsada
            ch->setGrounded(enSuelo);                      // el juego lo fija cada frame
            ch->update(dt);
        }
        return glm::length(ch->getWindDrift());
    };

    const double sinViento = correr(glm::dvec3(0.0), true, 120, false);
    const double brisa     = correr(glm::dvec3(8.0, 0, 0), true, 120, false);   // 8 m/s = brisa fuerte
    const double vendaval  = correr(glm::dvec3(35.0, 0, 0), true, 120, false);  // 35 m/s = temporal
    const double tornado   = correr(glm::dvec3(90.0, 0, 0), true, 120, false);  // 90 m/s = núcleo
    const double tornadoAnd= correr(glm::dvec3(90.0, 0, 0), true, 120, true);   // …y andando

    std::printf("    deriva tras 2 s de pie: sin viento %.2f · brisa 8 m/s %.2f · temporal 35 m/s %.2f "
                "· tornado 90 m/s %.2f m/s\n", sinViento, brisa, vendaval, tornado);
    std::printf("    con el tornado ANDANDO a la vez: %.2f m/s (si fuera 0, andar cancelaria el viento)\n",
                tornadoAnd);

    CHECK(sinViento == 0.0, "sin viento el personaje no deriva (el test no mide su propio ruido)");
    // 2. CONTRAPRUEBA del arrastre: si bastara con "hay viento", esto saldría distinto de cero.
    CHECK(brisa == 0.0, "una brisa de 8 m/s NO te arrastra de pie: el rozamiento le gana");
    CHECK(vendaval > 0.5, "un temporal de 35 m/s SI empieza a moverte");
    CHECK(tornado > 10.0, "y el nucleo de un tornado te arrastra de verdad");
    CHECK(tornado > vendaval * 2.0, "el arrastre va con el CUADRADO: el salto no es proporcional");
    CHECK(tornadoAnd > 10.0, "ANDAR NO CANCELA EL VIENTO (move() reescribe la tangencial cada frame)");

    // En el AIRE no hay rozamiento que valga: la misma brisa sí acaba llevándote.
    const double brisaAire = correr(glm::dvec3(8.0, 0, 0), false, 120, false);
    std::printf("    la misma brisa de 8 m/s EN EL AIRE: %.2f m/s\n", brisaAire);
    CHECK(brisaAire > 0.3, "en el aire no hay rozamiento: la misma brisa si te lleva");

    // CORRER MUY RÁPIDO SIN VIENTO Y PARARSE (Andoni, 12-12: "si tiene 100 de velocidad y camina en una dirección y
    // deja de moverse le mueve hasta el spawn"). El arrastre se calculaba contra la velocidad ENTERA del cuerpo, la de
    // andar incluida: a 100 m/s, 52 m/s² hacia atrás acumulados en la deriva; al pararse, la deriva lo llevaba de
    // vuelta. De pie las PIERNAS sostienen el paso contra el aire: el viento solo mueve lo que no es andar.
    {
        auto [ch, body] = hacerJugador(glm::dvec3(0.0), true);
        ch->setMoveSpeeds(100.0f, 100.0f, 100.0f);
        for (int i = 0; i < 300; ++i) { ch->move(glm::vec2(0, 1), dt); ch->setGrounded(true); ch->update(dt); }
        const double derivaCorriendo = glm::length(ch->getWindDrift());
        for (int i = 0; i < 120; ++i) { ch->move(glm::vec2(0, 0), dt); ch->setGrounded(true); ch->update(dt); }
        const glm::dvec3 v = glm::dvec3(body->velocity);
        const double vTan = glm::length(v - glm::dvec3(0, 1, 0) * glm::dot(v, glm::dvec3(0, 1, 0)));
        std::printf("    corriendo a 100 m/s SIN viento 5 s: deriva %.2f m/s · parado 2 s despues: velocidad tangencial %.2f m/s\n",
                    derivaCorriendo, vTan);
        CHECK(derivaCorriendo < 0.01, "correr de pie SIN viento no acumula deriva (las piernas sostienen el paso)");
        CHECK(vTan < 0.1, "al pararse el personaje se QUEDA quieto (no lo lleva de vuelta hacia donde venia)");
    }
    // Y EN EL AIRE sí: saltar a 100 m/s es volar contra un viento de 360 km/h y frena de verdad.
    {
        auto [ch, body] = hacerJugador(glm::dvec3(0.0), false);
        body->velocity = glm::dvec3(100.0, 0.0, 0.0);
        for (int i = 0; i < 30; ++i) { ch->setGrounded(false); ch->update(dt); }
        std::printf("    lanzado a 100 m/s por el aire 0,5 s: deriva %.1f m/s (el aire lo frena)\n", glm::length(ch->getWindDrift()));
        CHECK(glm::length(ch->getWindDrift()) > 5.0, "CONTRAPRUEBA: en el AIRE el arrastre sobre la velocidad entera sigue frenando");
    }
}

// ================================================================================================
// EL CIELO HORNEADO NO ES UNA LOSA (WeatherSystem::bakeSky).
//
// El pase de nubes recibia la cobertura por direccion pero base, techo y lluvia de UN punto: el de
// la camara. Todo el planeta con la misma losa, y las capas altas a alturas fijas para disimularlo.
// Aqui se fija que el horneado lleve la nube DE CADA PUNTO: la base y el techo varian por el planeta
// y la torre es mas alta donde llueve. CONTRAPRUEBA: la losa vieja (una muestra para todo) tiene
// varianza exactamente cero, asi que el punto 1 no puede pasar por accidente.
// ================================================================================================
void test_sky_bake() {
    beginTest("sky_bake");
    WeatherSystem W;
    W.configure(4242u, 6371000.0);
    W.setTime(9137.5);

    const int CW = 128, CH = 64;
    std::vector<float> temp((size_t)CW * CH), hum((size_t)CW * CH), sky((size_t)CW * CH * 4);
    for (int y = 0; y < CH; ++y)
        for (int x = 0; x < CW; ++x) {
            const size_t i = (size_t)y * CW + x;
            const double lat = (0.5 - (y + 0.5) / (double)CH) * 3.14159265358979;
            temp[i] = (float)(28.0 - 40.0 * std::fabs(lat) / 1.5708);   // tropico calido, polos helados
            hum[i]  = 0.15f + 0.75f * (float)((x * 37 + y * 11) % 100) / 100.0f;
        }
    float baseMin = 0, topMax = 0;
    const float cmax = W.bakeSky(temp.data(), hum.data(), CW, CH, sky.data(), &baseMin, &topMax);

    double sumB = 0, sumB2 = 0, sumT = 0, sumT2 = 0;
    double towerWet = 0, towerDry = 0; int nWet = 0, nDry = 0;
    int nan = 0;
    for (size_t i = 0; i < (size_t)CW * CH; ++i) {
        const float c = sky[i * 4], b = sky[i * 4 + 1], t = sky[i * 4 + 2], p = sky[i * 4 + 3];
        if (!(c == c && b == b && t == t && p == p)) ++nan;
        sumB += b; sumB2 += (double)b * b; sumT += t; sumT2 += (double)t * t;
        if (p > 0.3f) { towerWet += t - b; ++nWet; } else if (p == 0.0f) { towerDry += t - b; ++nDry; }
        CHECK(t > b, "el techo esta por encima de la base en todo texel");
        CHECK(c >= 0.0f && c <= 1.0f, "cobertura en [0,1]");
    }
    const double N = (double)CW * CH;
    const double sdB = std::sqrt(std::max(0.0, sumB2 / N - (sumB / N) * (sumB / N)));
    const double sdT = std::sqrt(std::max(0.0, sumT2 / N - (sumT / N) * (sumT / N)));
    std::printf("    cielo %dx%d: cobertura max %.2f · base %.0f..(sd %.0f) m · techo ..%.0f (sd %.0f) m "
                "· torre con lluvia %.0f m (n=%d) vs sin lluvia %.0f m (n=%d)\n",
                CW, CH, cmax, baseMin, sdB, topMax, sdT,
                nWet ? towerWet / nWet : 0.0, nWet, nDry ? towerDry / nDry : 0.0, nDry);
    CHECK(nan == 0, "ningun NaN en el horneado");
    CHECK(sdB > 100.0, "la BASE varia por el planeta (no es una losa: la vieja tenia sd = 0)");
    CHECK(sdT > 500.0, "y el TECHO tambien");
    CHECK(nWet > 0 && nDry > 0, "hay texeles con y sin lluvia (si no, la comparacion es vacua)");
    CHECK(towerWet / std::max(nWet, 1) > 2.0 * towerDry / std::max(nDry, 1),
          "donde llueve la torre es al menos el DOBLE de alta: la tormenta se distingue del claro");
    CHECK(topMax > baseMin + 3000.0f, "la banda global tiene sitio para una torre");


    // ── EL MAR NO SALE CUBIERTO, Y LAS CAPAS ALTAS SON OTRO CAMPO ───────────────────────────────
    //
    // "El mar totalmente cubierto de nubes y solo existen en una capa". Dos medidas:
    //  (a) el MISMO planeta con humedad 1,0 (la que tiene el mar en el campo) como TIERRA sale
    //      cerrado; como MAR (`skyHumidity`) tiene que quedar con claros. CONTRAPRUEBA: sin la
    //      correccion las dos medias son iguales por construccion.
    //  (b) el cirro no es una fraccion de la cobertura del cumulo: es otro campo (frentes
    //      adelantados). Si fuera una copia, la correlacion punto a punto seria 1.
    {
        std::vector<float> hum1((size_t)CW * CH, 1.0f), land((size_t)CW * CH, 0.0f), sea((size_t)CW * CH, 1.0f);
        std::vector<float> skyL((size_t)CW * CH * 4), skyS((size_t)CW * CH * 4), hi((size_t)CW * CH * 4);
        W.bakeSky(temp.data(), hum1.data(), CW, CH, skyL.data(), nullptr, nullptr, land.data(), nullptr);
        W.bakeSky(temp.data(), hum1.data(), CW, CH, skyS.data(), nullptr, nullptr, sea.data(), hi.data());
        double mL = 0, mS = 0, clearS = 0, rainL = 0, rainS = 0;
        double sxy = 0, sx = 0, sy = 0, sxx = 0, syy = 0, cirMax = 0, cirMean = 0;
        for (size_t i = 0; i < (size_t)CW * CH; ++i) {
            mL += skyL[i * 4]; mS += skyS[i * 4];
            if (skyS[i * 4] < 0.35f) clearS += 1.0;
            if (skyL[i * 4 + 3] > 0.0f) rainL += 1.0;
            if (skyS[i * 4 + 3] > 0.0f) rainS += 1.0;
            const double x = skyS[i * 4], yv = hi[i * 4];
            sxy += x * yv; sx += x; sy += yv; sxx += x * x; syy += yv * yv;
            cirMax = std::max(cirMax, yv); cirMean += yv;
        }
        mL /= N; mS /= N; clearS /= N; rainL /= N; rainS /= N; cirMean /= N;
        const double corr = (sxy - sx * sy / N) / std::sqrt(std::max(1e-12, (sxx - sx * sx / N) * (syy - sy * sy / N)));
        std::printf("    humedad 1.0 como TIERRA: cobertura media %.3f, llueve en %.1f%% · como MAR: %.3f, "
                    "claros (<0.35) %.1f%%, llueve en %.1f%%\n", mL, 100 * rainL, mS, 100 * clearS, 100 * rainS);
        std::printf("    cirro: media %.3f · max %.3f · correlacion con el cumulo %.3f\n", cirMean, cirMax, corr);
        // (Era `mL > 0,8`, con el fondo de buen tiempo a 0,73·H. Desde el 18-10 el fondo es solo cúmulo,
        //  `kFairWeatherCover`·H, y la tierra empapada ya no cierra el cielo sola: lo que se protege es
        //  que el mar NO se trate como tierra, o sea que la tierra quede claramente por encima.)
        CHECK(mL > mS + 0.15, "con humedad 1.0 tratada como tierra hay bastante más nube que como mar (es el sintoma)");
        CHECK(mS < 0.75, "tratada como MAR queda por debajo de 0.75 de media");
        CHECK(clearS > 0.10, "y con claros de verdad (mas del 10 % del mar por debajo de 0.35)");
        CHECK(rainS < rainL, "y llueve MENOS sobre el mar que con la humedad cruda");
        CHECK(cirMax > 0.3 && cirMean > 0.01, "hay cirro en alguna parte (si no, la capa no existe)");
        CHECK(corr < 0.85, "el cirro NO es una copia del cumulo: va por delante del frente");
    }
}

// ---------------------------------------------- TEST: el ciclo del agua en el CLIMA
// El vapor sube donde hay agua y sol, la lluvia lo consume, el suelo mojado evapora después de
// llover, y la humedad efectiva que ve el clima cambia. Contraprueba: con frío no evapora nada.
void test_weather_water_cycle() {
    beginTest("clima: ciclo del agua (vapor sube con agua+sol, la lluvia lo consume, el frio no evapora)");
    Haruka::World::WeatherSystem w;
    w.configure(7u, 6371000.0);
    const int W = 32, H = 16;
    std::vector<float> temp((size_t)W * H, 25.0f), water((size_t)W * H, 0.0f);
    // Un "mar" en las columnas 0-7 de las filas 6-9; tierra en el resto. Filas 0-2 heladas.
    for (int y = 6; y <= 9; ++y) for (int x = 0; x < 8; ++x) water[(size_t)y * W + x] = 1.0f;
    for (int y = 0; y <= 2; ++y) for (int x = 0; x < W; ++x) temp[(size_t)y * W + x] = -10.0f;
    w.setMoistureFields(temp.data(), water.data(), W, H);
    auto dirOf = [&](int x, int y) {
        const double lat = (0.5 - ((double)y + 0.5) / H) * 3.14159265358979, lon = (((double)x + 0.5) / W - 0.5) * 6.283185307179586;
        return glm::dvec3(std::cos(lat) * std::cos(lon), std::sin(lat), std::cos(lat) * std::sin(lon));
    };
    const glm::dvec3 mar = dirOf(3, 7), tierraLejos = dirOf(24, 7), hielo = dirOf(3, 1);
    // (1) Una hora de sol sin lluvia.
    for (int i = 0; i < 60; ++i) w.stepMoisture(60.0, nullptr);
    const float vMar = w.moistureAt(mar), vTierra = w.moistureAt(tierraLejos), vHielo = w.moistureAt(hielo);
    std::printf("    1 h de sol: vapor sobre el mar %.3f · tierra seca lejos %.3f · humedad efectiva mar %.3f (estatica 0,30)\n",
                vMar, vTierra, w.effectiveHumidity(mar, 0.30f));
    CHECK(vMar > 0.5f, "sobre el agua con sol el vapor sube");
    CHECK(vTierra < 0.05f, "sobre tierra seca lejos, casi nada (la difusion es lenta)");
    CHECK(w.effectiveHumidity(mar, 0.30f) > 0.55f, "y el clima ve mas humedad ahi");
    CHECK(vHielo < 0.05f, "CONTRAPRUEBA: a -10 C sobre agua no evapora");
    // (2) Llueve a tope 30 min sobre el mar: el vapor se agota.
    std::vector<float> sky((size_t)W * H * 4, 0.0f);
    for (int y = 6; y <= 9; ++y) for (int x = 0; x < 8; ++x) { sky[((size_t)y * W + x) * 4 + 0] = 1.0f; sky[((size_t)y * W + x) * 4 + 3] = 1.0f; }
    for (int i = 0; i < 30; ++i) w.stepMoisture(60.0, sky.data());
    const float trasLluvia = w.moistureAt(mar);
    std::printf("    30 min de lluvia plena: vapor sobre el mar %.3f -> %.3f\n", vMar, trasLluvia);
    CHECK(trasLluvia < vMar * 0.3f, "la lluvia consume el vapor (despues del temporal viene el claro)");
    // (3) Tierra: llueve 20 min sobre tierra y luego sol 2 h: el suelo mojado evapora y el vapor sube.
    Haruka::World::WeatherSystem w2; w2.configure(7u, 6371000.0);
    std::vector<float> noWater((size_t)W * H, 0.0f);
    w2.setMoistureFields(temp.data(), noWater.data(), W, H);
    std::vector<float> rainLand((size_t)W * H * 4, 0.0f);
    rainLand[((size_t)7 * W + 24) * 4 + 0] = 1.0f; rainLand[((size_t)7 * W + 24) * 4 + 3] = 1.0f;
    for (int i = 0; i < 20; ++i) w2.stepMoisture(60.0, rainLand.data());
    const double justoDespues = w2.moistureStats().meanM;
    for (int i = 0; i < 120; ++i) w2.stepMoisture(60.0, nullptr);
    const double tras2h = w2.moistureStats().meanM;
    // Media del planeta: la difusion reparte el vapor de una celda sola a sus vecinas, asi que el
    // punto no lo mide; la media si (nada mas lo genera).
    std::printf("    tierra: tras 20 min de lluvia en UNA celda, vapor medio %.5f · tras 2 h de sol %.5f (el suelo mojado evapora) · en la celda %.3f\n",
                justoDespues, tras2h, w2.moistureAt(tierraLejos));
    CHECK(tras2h > justoDespues * 1.5 + 1e-5, "el suelo mojado devuelve vapor al aire despues de llover");
    CHECK(w2.moistureAt(hielo) < 0.01f, "CONTRAPRUEBA: donde nunca llovio ni hay agua, nada");
}

// LIGHTNING comes from the storm and is pure (`WeatherSystem::lightningStrikes`).
void test_weather_lightning() {
    beginTest("weather_lightning");
    WeatherSystem W;
    W.configure(4242u, 6371000.0);
    const std::vector<glm::dvec3> obs = sphereDirs(80);
    struct Fixed { float t, h; };
    auto probe = [](const glm::dvec3&, void* u, float& t, float& h, bool& w) { const Fixed* f = (const Fixed*)u; t = f->t; h = f->h; w = false; };
    auto sweep = [&](Fixed fx, std::vector<WeatherSystem::Strike>& all, double& km2s) {
        all.clear(); km2s = 0.0;
        const double radius = 150000.0;
        for (int ti = 0; ti < 40; ++ti) {
            W.setTime(600.0 + ti * 523.0);
            for (const auto& d : obs) {
                WeatherSystem::Strike buf[64];
                const int n = W.lightningStrikes(d, radius, kEarthR, W.time() - 30.0, W.time(), buf, 64, probe, &fx);
                for (int i = 0; i < n; ++i) all.push_back(buf[i]);
                km2s += 3.141592653589793 * (radius * 1e-3) * (radius * 1e-3) * 30.0;
            }
        }
    };
    std::vector<WeatherSystem::Strike> wet, dry;
    double km2sWet = 0.0, km2sDry = 0.0;
    sweep(Fixed{ 26.0f, 0.70f }, wet, km2sWet);
    sweep(Fixed{ 30.0f, 0.10f }, dry, km2sDry);
    // Bajo el cielo de cada rayo, en su instante, hay tormenta: el potencial de su punto > 0.
    int clearSky = 0; double sumKA = 0.0; int ground = 0;
    std::vector<float> ka;
    {
        Fixed fx{ 26.0f, 0.70f };
        for (int ti = 0; ti < 40; ++ti) {   // (se recorre igual que el barrido: el clima del instante de la consulta)
            W.setTime(600.0 + ti * 523.0);
            for (const auto& d : obs) {
                WeatherSystem::Strike buf[64];
                const int n = W.lightningStrikes(d, 150000.0, kEarthR, W.time() - 30.0, W.time(), buf, 64, probe, &fx);
                for (int i = 0; i < n; ++i) {
                    if (WeatherSystem::strikePotential(W.sampleAt(buf[i].dir, fx.t, fx.h)) <= 0.0f) ++clearSky;
                    ka.push_back(buf[i].peakKA); sumKA += buf[i].peakKA; if (buf[i].ground) ++ground;
                }
            }
        }
    }
    std::sort(ka.begin(), ka.end());
    const double median = ka.empty() ? 0.0 : ka[ka.size() / 2];
    const double rateWet = (double)wet.size() / std::max(km2sWet, 1.0);
    // Puros: la misma consulta, los mismos rayos.
    bool same = true;
    {
        Fixed fx{ 26.0f, 0.70f };
        W.setTime(600.0 + 7 * 523.0);
        WeatherSystem::Strike a[64], b[64];
        int na = 0, nb = 0;
        for (const auto& d : obs) {
            na = W.lightningStrikes(d, 150000.0, kEarthR, W.time() - 30.0, W.time(), a, 64, probe, &fx);
            nb = W.lightningStrikes(d, 150000.0, kEarthR, W.time() - 30.0, W.time(), b, 64, probe, &fx);
            if (na != nb) same = false;
            for (int i = 0; i < std::min(na, nb); ++i) if (a[i].id != b[i].id || a[i].timeS != b[i].timeS || a[i].dir != b[i].dir) same = false;
        }
    }
    std::printf("    rayos: cinturon humedo %zu (%.2e por km2 y s; techo %.2e) · desierto %zu · bajo cielo sin tormenta %d · corriente mediana %.1f kA · nube-tierra %.0f %%\n",
                wet.size(), rateWet, WeatherSystem::kStrikeRatePerKm2S, dry.size(), clearSky, median,
                ka.empty() ? 0.0 : 100.0 * ground / (double)ka.size());
    CHECK(!wet.empty(), "en el cinturon humedo caen rayos");
    CHECK(dry.empty(), "en el desierto no cae ni uno (sin torre ni lluvia no hay carga)");
    CHECK(clearSky == 0, "ningun rayo sin tormenta en su punto");
    CHECK(rateWet <= WeatherSystem::kStrikeRatePerKm2S, "el ritmo nunca pasa del de una tormenta plena");
    CHECK(median > 20.0 && median < 45.0, "la corriente de pico tiene la mediana de los rayos medidos (~30 kA)");
    CHECK(ka.size() < 40 || std::abs(100.0 * ground / (double)ka.size() - 25.0) < 12.0, "uno de cada cuatro llega al suelo");
    CHECK(same, "puros: la misma consulta da los mismos rayos");
}

// A lightning bolt's CHANNEL AND THUNDER (`World::Lightning`): the channel comes down from the cloud and TOUCHES the ground, it is the same for the same
// tiene la tortuosidad de un rayo (más largo que la recta); el trueno llega a d/343 del tramo más cercano, dura lo que tarda en llegar el más
// lejano, y de lejos es más flojo y más grave.
void test_lightning_channel_thunder() {
    beginTest("lightning_channel_thunder");
    using Haruka::World::Lightning;
    WeatherSystem::Strike s; s.id = 12345u; s.ground = true; s.peakKA = 30.0f;
    const glm::dvec3 up(0, 1, 0), ground(0, 0, 0), top(150, 1500, 0);
    const auto ch = Lightning::channel(s, top, ground, up);
    const auto ch2 = Lightning::channel(s, top, ground, up);
    double mainLen = 0.0; bool touches = false; int branches = 0;
    for (const auto& g : ch) { if (g.weight > 0.9f) mainLen += glm::length(g.b - g.a); else ++branches; if (glm::length(g.b - ground) < 1e-6) touches = true; }
    bool same = ch.size() == ch2.size();
    for (size_t i = 0; same && i < ch.size(); ++i) same = ch[i].a == ch2[i].a && ch[i].b == ch2[i].b;
    const double straight = glm::length(top - ground);
    // El trueno, oído a 1 km y a 8 km del pie del rayo.
    double f1 = 0.0, f8 = 0.0;
    const auto p1 = Lightning::thunder(ch, glm::dvec3(1000, 2, 0), 30.0f, 22050, f1);
    const auto p8 = Lightning::thunder(ch, glm::dvec3(8000, 2, 0), 30.0f, 22050, f8);
    auto rms = [](const std::vector<int16_t>& v) { double s2 = 0.0; for (auto x : v) s2 += (double)x * x; return v.empty() ? 0.0 : std::sqrt(s2 / v.size()); };
    // Lo agudo frente a lo grave: la energía de la derivada frente a la de la señal (más alta = más agudos).
    auto bright = [](const std::vector<int16_t>& v) {
        double e = 0.0, d = 0.0;
        for (size_t i = 1; i < v.size(); ++i) { e += (double)v[i] * v[i]; const double q = (double)v[i] - v[i - 1]; d += q * q; }
        return e > 0.0 ? std::sqrt(d / e) : 0.0;
    };
    double dMin1 = 1e30; for (const auto& g : ch) dMin1 = std::min(dMin1, glm::length(g.a - glm::dvec3(1000, 2, 0)));
    std::printf("    canal: %zu tramos, %d de ramas · principal %.0f m frente a %.0f m en recta (%.2fx) · toca el suelo %s · el mismo %s\n",
                ch.size(), branches, mainLen, straight, mainLen / straight, touches ? "si" : "NO", same ? "si" : "NO");
    std::printf("    trueno a 1 km: llega a %.2f s (el tramo mas cercano a %.0f m: %.2f s), dura %.1f s, rms %.0f, agudos %.3f · a 8 km: llega a %.1f s, dura %.1f s, rms %.0f, agudos %.3f\n",
                f1, dMin1, dMin1 / 343.0, p1.size() / 22050.0, rms(p1), bright(p1), f8, p8.size() / 22050.0, rms(p8), bright(p8));
    CHECK(touches, "el canal de un rayo nube-tierra toca el suelo");
    CHECK(same, "el canal es el mismo para el mismo rayo (todos los clientes ven el mismo)");
    CHECK(mainLen > 1.2 * straight && mainLen < 3.0 * straight, "tortuoso como un rayo: mas largo que la recta, sin dar vueltas");
    CHECK(branches > 0, "tiene ramas");
    CHECK(std::abs(f1 - dMin1 / 343.0) < 0.15, "el trueno llega cuando llega la onda del tramo mas cercano (d/343)");
    CHECK(rms(p8) < rms(p1), "de lejos suena mas flojo");
    CHECK(bright(p8) < bright(p1), "y mas grave (el aire se come los agudos)");
    CHECK(p1.size() / 22050.0 > 2.0, "retumba: dura lo que tardan en llegar los tramos lejanos");
}

// Registro: el grupo sale de la carpeta de este archivo (ver Common/TestCommon.h).
HARUKA_REGISTER_TESTS(
    { "weather_severe", test_weather_severe },
    { "weather_water_cycle", test_weather_water_cycle },
    { "wind_pushes_character", test_wind_pushes_character },
    { "sky_bake", test_sky_bake },
    { "weather_lightning", test_weather_lightning },
    { "lightning_channel_thunder", test_lightning_channel_thunder });
