// ================================================================================================
// FORMACIÓN DE LA NUBE: el único test de "cómo se forma".
//
// Andoni: "la formación de nubes solo debería de tener un test de cómo se forma, no X" y "no
// deberían de mostrarse nubes por capas". Este test mide el MODELO (`CloudColumn.h`): dada una
// columna de aire —suelo, temperatura y humedad en superficie, hasta dónde llega la convección y
// cuánto vapor hay en altura— dónde condensa. Todo lo que el render hace después (campo 3D, marcha,
// luz) reparte ESTA fracción en nubes concretas; si esto está mal, ninguna imagen puede estar bien.
//
// Cada medida lleva su contraprueba: aire seco no forma nube, y cambiar la entrada mueve la salida
// en la dirección física (más seco = base más alta; más frío = cirro más bajo).
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/World/CloudColumn.h"
#include "Haruka/World/CloudMeso.h"
#include "Haruka/World/WeatherSystem.h"
#include "Haruka/World/Planet/SkyEphemeris.h"
#include "Haruka/World/SkySurfaceBake.h"

#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <vector>

void test_cloud_formation() {
    using namespace Haruka;
    std::printf("\n== nubes: FORMACION (una columna de aire, donde condensa) ==\n");

    // ── 1. LA BASE ES EL NIVEL DE CONDENSACIÓN ──────────────────────────────────────────────────
    // Espenshade: LCL ≈ 125 m por °C de depresión del punto de rocío. A 15 °C y 50 % de humedad el
    // punto de rocío es 4,65 °C → 10,35 °C → 1 294 m. Es el número de los libros, no uno elegido.
    {
        Haruka::World::AirColumn c; c.tSurfC = 15.0f; c.rhSurf = 0.5f; c.cover = 0.5f; c.blDepthM = 2500.0f;
        const float base = Haruka::World::condensationLevelM(c);
        std::printf("    base (15 C, 50 %%): %.0f m  (libro: ~1 300)\n", base);
        CHECK(std::fabs(base - 1294.0f) < 80.0f, "la base de la nube es el LCL de Espenshade (1 294 m a 15 C / 50 %, ±80)");

        Haruka::World::AirColumn seco = c; seco.rhSurf = 0.3f;
        Haruka::World::AirColumn humedo = c; humedo.rhSurf = 0.8f;
        std::printf("    base al 30 %%: %.0f m · al 80 %%: %.0f m\n", Haruka::World::condensationLevelM(seco), Haruka::World::condensationLevelM(humedo));
        CHECK(Haruka::World::condensationLevelM(seco) > base + 500.0f, "aire mas seco = base mas alta (contraprueba direccional)");
        CHECK(Haruka::World::condensationLevelM(humedo) < base - 500.0f, "aire mas humedo = base mas baja");

        Haruka::World::AirColumn niebla = c; niebla.rhSurf = 1.0f;
        CHECK(std::fabs(Haruka::World::condensationLevelM(niebla) - c.groundM) < 1.0f, "al 100 % el nivel de condensacion esta en el suelo (niebla)");
        CHECK(std::fabs(Haruka::World::cloudBaseM(niebla) - (c.groundM + Haruka::World::kMinBaseAglM)) < 1.0f, "...pero la BASE de la nube no baja de 600 m sobre el suelo (la niebla es otra cosa)");

        // ⚠️ El fallo que motivó esto: sobre una meseta la base iba sobre el nivel del MAR y la nube
        // quedaba dentro del terreno. Aquí la base va sobre el suelo.
        Haruka::World::AirColumn meseta = c; meseta.groundM = 1000.0f;
        CHECK(std::fabs(Haruka::World::condensationLevelM(meseta) - (base + 1000.0f)) < 1.0f, "sobre una meseta de 1 000 m la base sube 1 000 m (la nube nunca nace bajo tierra)");
    }

    // ── 2. LA NUBE CONVECTIVA VA DE LA BASE AL TECHO DE LA CAPA CONVECTIVA, Y NADA MÁS ──────────
    {
        Haruka::World::AirColumn c; c.tSurfC = 15.0f; c.rhSurf = 0.5f; c.cover = 0.6f; c.blDepthM = 2500.0f;
        const float base = Haruka::World::cloudBaseM(c), top = c.groundM + c.blDepthM;
        CHECK(Haruka::World::cloudFractionAt(c, base - 100.0f) == 0.0f,               "bajo la base no hay nube");
        CHECK(std::fabs(Haruka::World::cloudFractionAt(c, base + 300.0f) - 0.6f) < 1e-4f, "dentro, la fraccion es la cobertura que piden los frentes");
        CHECK(Haruka::World::cloudFractionAt(c, top + 2.0f * Haruka::World::kBlTopFadeM) < 1e-3f,    "por encima del techo (+2 escalas de desfleque) no hay nube");
        CHECK(Haruka::World::cloudFractionAt(c, top + 0.5f * Haruka::World::kBlTopFadeM) > 0.05f && Haruka::World::cloudFractionAt(c, top + 0.5f * Haruka::World::kBlTopFadeM) < 0.55f,
              "el techo se desfleca, no se corta (a media escala queda entre el 5 y el 55 %)");
        // Contraprueba: sin frentes no hay nube convectiva, este el aire como este.
        Haruka::World::AirColumn sinFrente = c; sinFrente.cover = 0.0f;
        float maxF = 0.0f; for (float z = 0.0f; z < 12000.0f; z += 50.0f) maxF = std::max(maxF, Haruka::World::cloudFractionAt(sinFrente, z));
        CHECK(maxF == 0.0f, "CONTRAPRUEBA: sin cobertura de frentes ni vapor en altura la columna esta limpia de 0 a 12 km");
        // La tormenta es la misma nube con la capa convectiva alta: una columna, no otra capa.
        Haruka::World::AirColumn tormenta = c; tormenta.blDepthM = 8000.0f; tormenta.cover = 1.0f;
        CHECK(Haruka::World::cloudFractionAt(tormenta, 6000.0f) > 0.99f, "una tormenta es la MISMA nube con la conveccion a 8 km: a 6 km sigue llena");
        CHECK(Haruka::World::cloudFractionAt(c, 6000.0f) == 0.0f,        "...y el cumulo de buen tiempo a 6 km no tiene nada");
    }

    // ── 3. EL VAPOR EN ALTURA CONDENSA A SU TEMPERATURA, NO A UNA COTA FIJA ─────────────────────
    {
        auto peakZ = [](const Haruka::World::AirColumn& c) {
            float best = 0.0f, bz = 0.0f;
            for (float z = 0.0f; z < 14000.0f; z += 25.0f) { const float f = Haruka::World::aloftFractionAt(c, z); if (f > best) { best = f; bz = z; } }
            return bz;
        };
        Haruka::World::AirColumn tropico; tropico.tSurfC = 28.0f; tropico.vaporHigh = 1.0f;
        Haruka::World::AirColumn polar;   polar.tSurfC   = -5.0f; polar.vaporHigh   = 1.0f;
        const float zT = peakZ(tropico), zP = peakZ(polar);
        std::printf("    cirro (hielo, -40 C): tropico %.0f m · polar %.0f m\n", zT, zP);
        CHECK(std::fabs(zT - Haruka::World::altitudeOfTempM(tropico, Haruka::World::kHighCloudC)) < 30.0f, "el cirro esta donde el aire tiene -40 C");
        CHECK(zT > zP + 3000.0f, "en el tropico el cirro esta mas de 3 km mas alto que en el polo (la cota sale de la temperatura)");
        CHECK(zT > 9500.0f && zT < 11500.0f, "tropico: cirro a 10-11 km (medido en la atmosfera real)");

        Haruka::World::AirColumn medio; medio.tSurfC = 15.0f; medio.vaporMid = 1.0f;
        const float zM = peakZ(medio);
        std::printf("    altocumulo (-10 C) a 15 C de superficie: %.0f m\n", zM);
        CHECK(zM > 3300.0f && zM < 4400.0f, "altocumulo a ~3,8 km con 15 C en superficie (donde el aire esta a -10 C)");
        CHECK(Haruka::World::aloftFractionAt(medio, zM) > 0.99f && Haruka::World::aloftFractionAt(medio, zM + 3000.0f) < 0.05f, "y es una banda de temperatura, no toda la columna");
        // Contraprueba: sin vapor en altura, nada en altura, aunque haya cumulo.
        Haruka::World::AirColumn soloCumulo; soloCumulo.cover = 1.0f; soloCumulo.blDepthM = 1500.0f;
        CHECK(Haruka::World::aloftFractionAt(soloCumulo, 8000.0f) == 0.0f && Haruka::World::cloudFractionAt(soloCumulo, 8000.0f) == 0.0f, "CONTRAPRUEBA: sin vapor en altura el cielo alto esta limpio");
    }

    // ── 4. EL ASPECTO SALE DE LA FASE DEL AGUA, NO DE "QUÉ CAPA ES" ─────────────────────────────
    {
        Haruka::World::AirColumn c; c.tSurfC = 15.0f;
        CHECK(Haruka::World::iceFractionAt(c, Haruka::World::condensationLevelM(c) + 500.0f) == 0.0f, "un cumulo de buen tiempo es agua (0 de hielo)");
        CHECK(Haruka::World::iceFractionAt(c, Haruka::World::altitudeOfTempM(c, -40.0f)) > 0.99f,     "a -40 C es hielo entero: el velo del cirro es la fase, no una capa");
        const float mixed = Haruka::World::iceFractionAt(c, Haruka::World::altitudeOfTempM(c, -26.0f));
        CHECK(mixed > 0.2f && mixed < 0.8f, "entre -15 y -38 esta mezclada (el altocumulo tiene de las dos)");
    }

    // ── 5. TEMPERATURA Y SATURACIÓN: la física de apoyo con sus números de tabla ───────────────
    {
        CHECK(std::fabs(Haruka::World::satVaporHPa(20.0f) - 23.4f) < 0.3f, "Magnus: 23,4 hPa a 20 C (tabla)");
        CHECK(std::fabs(Haruka::World::satVaporHPa(0.0f) - 6.11f) < 0.05f, "Magnus: 6,11 hPa a 0 C (tabla)");
        Haruka::World::AirColumn c; c.tSurfC = 15.0f;
        CHECK(std::fabs(Haruka::World::airTempC(c, 5000.0f) - (15.0f - 32.5f)) < 0.01f, "gradiente estandar: -17,5 C a 5 km con 15 C en el suelo");
    }

    // ── 6. FAIR WEATHER IS LITTLE CUMULUS; HIGH VAPOUR BELONGS TO FRONTS ──────────────────────────
    // Fair-weather cover (by humidity, no front) is `kFairWeatherCover·H`, all cumulus; without a front there
    // is NO mid-level vapour. What a front adds is all convective.
    {
        Haruka::World::WeatherSystem w; w.configure(1234u, 6371000.0); w.setTime(30.0);
        // Se buscan un punto SIN frente (cobertura == fondo) y el punto MAS cubierto (frente).
        const float hum = 0.5f, bg = Haruka::World::kFairWeatherCover * hum;
        Haruka::World::WeatherSample calm{}, storm{}; bool haveCalm = false; float bestCover = -1.0f;
        for (int i = 0; i < 4000 && !(haveCalm && bestCover > 0.9f); ++i) {
            const double a = i * 2.399963, z = 1.0 - 2.0 * ((i + 0.5) / 4000.0);
            const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
            const glm::dvec3 d(r * std::cos(a), z, r * std::sin(a));
            const Haruka::World::WeatherSample ws = w.sampleAt(d, 15.0f, hum);
            if (!haveCalm && std::fabs(ws.cloudCover - bg) < 1e-3f) { calm = ws; haveCalm = true; }
            if (ws.cloudCover > bestCover) { bestCover = ws.cloudCover; storm = ws; }
        }
        std::printf("    sin frente: cobertura %.3f -> cumulo %.3f · velo medio %.3f  |  frente: cobertura %.3f -> cumulo %.3f\n",
                    calm.cloudCover, calm.column.cover, calm.column.vaporMid, storm.cloudCover, storm.column.cover);
        CHECK(haveCalm, "hay un punto sin frente (cobertura = fondo por humedad)");
        CHECK(std::fabs(calm.column.cover - bg) < 1e-3f, "sin frente, el cumulo es el fondo entero");
        CHECK(calm.column.vaporMid < 1e-3f, "y sin frente no hay velo de nivel medio: el cielo puede estar despejado");
        CHECK(storm.column.cover >= storm.cloudCover - 1e-3f, "con frente, toda la cobertura es convectiva");
        CHECK(storm.column.cover > calm.column.cover + 0.2f, "CONTRAPRUEBA: el frente sigue teniendo mucho mas cumulo que el buen tiempo");
    }

    // ── 6. LA ORGANIZACIÓN MESOESCALAR (`CloudMeso.h`) ─────────────────────────────────────────────
    // "Desde órbita las nubes forman puntos aleatorios": entre la celda del cúmulo (1,4 km) y el texel del clima
    // (150 km) no había nada. Las células redistribuyen la cobertura del clima: (a) SIN CAMBIAR SU MEDIA, (b)
    // abiertas = centros despejados, cerradas = calles claras, (c) del tamaño que da la capa convectiva.
    {
        using namespace Haruka::World;
        uint32_t sd = 777u;
        auto rnd = [&]() { sd = sd * 1664525u + 1013904223u; return (float)(sd >> 8) / 16777216.0f; };
        auto sphere = [&]() {   // un punto uniforme de la esfera de 6 371 km (metros)
            const float z = 2.0f * rnd() - 1.0f, a = 6.2831853f * rnd(), r = std::sqrt(std::max(0.0f, 1.0f - z * z));
            return glm::vec3(r * std::cos(a), z, r * std::sin(a)) * 6371000.0f;
        };
        const int N = 40000;
        double worstMean = 0.0;
        const float Cs[] = { 0.10f, 0.20f, 0.30f, 0.45f, 0.60f, 0.75f, 0.90f };
        for (float D : { 800.0f, 2500.0f })
            for (float P : { 0.0f, 0.4f })
                for (float C : Cs) {
                    double m = 0.0;
                    for (int i = 0; i < N; ++i) m += cloudMesoCover(C, P, D, sphere(), 500.0f);
                    worstMean = std::max(worstMean, std::fabs(m / N - C));
                }
        std::printf("    organizacion: peor |media local - clima| en 28 climas = %.4f\n", worstMean);
        CHECK(worstMean < 0.01, "las celulas REDISTRIBUYEN la cobertura del clima: su media no cambia (< 0,01)");

        int clearO = 0, thickO = 0, laneC = 0, fullC = 0;
        for (int i = 0; i < N; ++i) {
            const glm::vec3 p = sphere();
            const float o = cloudMesoCover(0.25f, 0.0f, 1200.0f, p, 500.0f);
            const float c = cloudMesoCover(0.75f, 0.0f, 1200.0f, p, 500.0f);
            clearO += (o < 0.05f); thickO += (o > 0.5f);
            laneC  += (c < 0.45f); fullC  += (c > 0.95f);
        }
        std::printf("    abiertas (0,25): %.0f %% despejado · %.0f %% > 0,5  |  cerradas (0,75): %.0f %% calle < 0,45 · %.0f %% lleno\n",
                    100.0 * clearO / N, 100.0 * thickO / N, 100.0 * laneC / N, 100.0 * fullC / N);
        CHECK(clearO > N * 3 / 10 && thickO > N / 10, "celulas ABIERTAS (poca cobertura): centros despejados y paredes con el doble de nube");
        CHECK(laneC > N / 10 && fullC > N * 3 / 10, "celulas CERRADAS (mucha cobertura): interiores llenos y calles claras");
        CHECK(cloudMesoCover(0.03f, 0.0f, 1200.0f, sphere(), 500.0f) == 0.03f,
              "CONTRAPRUEBA: cumulos muy sueltos no se organizan (sale el clima tal cual)");
        CHECK(std::fabs(cloudMesoCover(0.25f, 0.0f, 1200.0f, sphere(), 2.0e6f) - 0.25f) < 0.01f,
              "LOD: con una huella mucho mayor que la celda sale la media (el clima): el ultimo mip es la media del patron");
        // El volumen horneado: sus medias son las constantes de la redistribución (si no, la media del clima se mueve),
        // y sus paredes no son rectas (la deformación las curva: "las celulas hacen que se vean rayas").
        {
            const MesoVolume& mv = mesoVolume();
            std::printf("    volumen horneado %d^3: media cerrada %.4f (constante %.4f) · abierta %.4f (constante %.4f)\n",
                        kMesoTexels, mv.meanClosed, kMesoMeanClosed, mv.meanOpen, kMesoMeanOpen);
            CHECK(std::fabs(mv.meanClosed - kMesoMeanClosed) < 0.003f && std::fabs(mv.meanOpen - kMesoMeanOpen) < 0.003f,
                  "las medias del volumen horneado son las constantes de la redistribucion (la media del clima no se mueve)");
            CHECK(mv.levels.size() == 8 && mv.levels.back().size() == 2, "el volumen trae su cadena de mips hasta 1x1x1");
            // RECTITUD de las paredes: a lo largo de una pared, cuánto se aparta de una recta. Se recorre la pared
            // del patrón abierto (G > 0,5) por cortes y se mide la curvatura media del borde: con Worley sin deformar,
            // los bordes son segmentos (curvatura ~0 salvo en los vértices).
            auto edgeTurn = [&](float warpScale) {
                // ángulo medio entre segmentos consecutivos del borde (iso 0,5 del patrón abierto) en un corte z
                const int R = 512; std::vector<float> g((size_t)R * R);
                for (int y = 0; y < R; ++y) for (int x = 0; x < R; ++x) {
                    const glm::vec3 c((x + 0.5f) * kMesoPeriod / R, (y + 0.5f) * kMesoPeriod / R, 2.37f);
                    g[(size_t)y * R + x] = (warpScale > 0.0f) ? mesoPatternsWarped(c).y
                                                              : 1.0f - mesoSmooth(0.02f, 0.18f, mesoWorleyEdgePeriodic(c));
                }
                // dirección del gradiente en los píxeles del borde; su variación entre vecinos del borde = curvatura
                double turn = 0.0; long nE = 0;
                auto dirAt = [&](int x, int y) {
                    const float gx = g[(size_t)y * R + (x + 1) % R] - g[(size_t)y * R + (x + R - 1) % R];
                    const float gy = g[(size_t)((y + 1) % R) * R + x] - g[(size_t)((y + R - 1) % R) * R + x];
                    return std::atan2(gy, gx);
                };
                for (int y = 1; y < R - 1; ++y) for (int x = 1; x < R - 1; ++x) {
                    const float v = g[(size_t)y * R + x];
                    if (std::fabs(v - 0.5f) > 0.08f) continue;
                    const float a0 = dirAt(x, y);
                    float best = 10.0f;
                    for (int dy = -2; dy <= 2; ++dy) for (int dx = -2; dx <= 2; ++dx) {
                        if (std::abs(dx) + std::abs(dy) < 2) continue;
                        const float w = g[(size_t)(y + dy < 0 || y + dy >= R ? y : y + dy) * R + ((x + dx + R) % R)];
                        if (std::fabs(w - 0.5f) > 0.08f) continue;
                        float d = std::fabs(dirAt((x + dx + R) % R, std::clamp(y + dy, 0, R - 1)) - a0);
                        if (d > 3.14159f) d = 6.28318f - d;
                        best = std::min(best, d);
                    }
                    if (best < 10.0f) { turn += best; ++nE; }
                }
                return nE ? turn / (double)nE : 0.0;
            };
            const double tw = edgeTurn(1.0f), ts = edgeTurn(0.0f);
            std::printf("    giro medio del borde de las paredes entre vecinos: deformadas %.3f rad · rectas (sin deformar) %.3f rad\n", tw, ts);
            CHECK(tw > 1.5 * ts, "las paredes de las celulas son CURVAS (giro del borde > 1,5x el de las rectas): no salen rayas");
        }

        // (c) EL TAMAÑO: la distancia a la que la cobertura local deja de parecerse a sí misma (autocorrelación
        // 0,5 por un círculo máximo), para una capa fina y una gruesa. Diámetro = aspecto × capa: ×2,1 de capa.
        auto corrLen = [&](float D) {
            const int M = 4000; const float ds = 500.0f;   // pasos de 500 m
            double lenSum = 0.0; int nPaths = 0;
            for (int path = 0; path < 24; ++path) {
                const glm::vec3 a = glm::normalize(sphere()), b0 = glm::normalize(sphere());
                const glm::vec3 b = glm::normalize(b0 - a * glm::dot(a, b0));
                std::vector<float> v(M);
                double mu = 0.0;
                for (int i = 0; i < M; ++i) {
                    const float th = i * ds / 6371000.0f;
                    v[i] = cloudMesoCover(0.25f, 0.0f, D, (a * std::cos(th) + b * std::sin(th)) * 6371000.0f, 500.0f);
                    mu += v[i];
                }
                mu /= M;
                double var = 0.0; for (float x : v) var += (x - mu) * (x - mu);
                if (var <= 1e-9) continue;
                for (int lag = 1; lag < 400; ++lag) {
                    double c = 0.0; for (int i = 0; i + lag < M; ++i) c += (v[i] - mu) * (v[i + lag] - mu);
                    if (c / var * M / (M - lag) < 0.5) { lenSum += lag * ds; ++nPaths; break; }
                }
            }
            return nPaths ? lenSum / nPaths : 0.0;
        };
        const double lThin = corrLen(800.0f), lThick = corrLen(2400.0f), lThin2 = corrLen(800.0f);
        std::printf("    tamano de celula (autocorrelacion 0,5): capa 800 m -> %.1f km · capa 2400 m -> %.1f km (x%.2f; la capa x2,14)\n",
                    lThin / 1000.0, lThick / 1000.0, lThin > 0.0 ? lThick / lThin : 0.0);
        CHECK(lThin > 2000.0, "la organizacion es MESOESCALAR: se parece a si misma mas de 2 km (los cumulos sueltos, < 1,5)");
        CHECK(lThin > 0.0 && lThick / lThin > 1.5 && lThick / lThin < 3.2, "la celda crece con la capa convectiva (aspecto x profundidad)");
        CHECK(lThin > 0.0 && std::fabs(lThin2 / lThin - 1.0) < 0.35, "CONTRAPRUEBA: la misma capa da el mismo tamano (la medida no es ruido)");

        CHECK(cumulusScaleLog2(800.0f) == 0.0f && std::fabs(cumulusScaleLog2(2000.0f) - 1.0f) < 1e-5f && cumulusScaleLog2(9000.0f) == 2.0f,
              "el cumulo se ensancha con su espesor: x1 hasta 1 km, x2 a 2 km, tope x4");
    }

    // ── 7. LA CONVECCIÓN QUE ENCIENDE EL SOL (`convectionAt`): la ALTURA sale de la física ──────────
    // Andoni (12-12): "nubes por altura pero sin hardcodear", "con calentamiento solar y tierra/mar". Lo que tiene
    // que salir, con números de libro: la capa límite de tierra crece de día (1-2 km a media tarde en verano
    // húmedo, 3+ km en el desierto) y se hunde de noche; la del mar ~1 km de día y de noche; el trópico húmedo
    // hace torres de 10+ km por la tarde, el aire polar cúmulos bajos; el desierto, con la capa más honda, apenas
    // condensa (la base está más alta todavía).
    {
        using namespace Haruka::World;
        // EL ÁNGULO HORARIO, contra las efemérides del juego: una hora después, 15° más (el Sol va hacia el oeste).
        {
            const Planet::SkyClock clk{};
            const glm::dvec3 s0 = Planet::skyAt(clk, 0.0).sunDir, s1 = Planet::skyAt(clk, 3600.0).sunDir;
            const glm::vec3 d = glm::normalize(glm::vec3(s0.x, 0.3f, s0.z));   // un punto con el Sol a mediodía
            const float h0 = hourAngle(d, glm::vec3(s0)), h1 = hourAngle(d, glm::vec3(s1));
            std::printf("    angulo horario a mediodia %.2f° · una hora despues %.2f°\n", h0 * 57.2958f, h1 * 57.2958f);
            CHECK(std::fabs(h0) < 0.5f / 57.3f && std::fabs(h1 * 57.2958f - 15.0f) < 0.5f,
                  "el angulo horario es 0 a mediodia y +15° una hora despues (la tarde es positiva)");
        }
        // Un punto a 40° N en pleno verano (declinación 23,4°), a la hora `hDeg` (0 = mediodía).
        auto geo = [](float latDeg, float decDeg, float hDeg) {
            SunGeometry g; const float la = latDeg / 57.2958f, de = decDeg / 57.2958f;
            g.A = std::sin(la) * std::sin(de); g.B = std::cos(la) * std::cos(de); g.h = hDeg / 57.2958f; return g;
        };
        auto col = [](float t, float rh, float cover) { AirColumn c; c.tSurfC = t; c.rhSurf = rh; c.cover = cover; return c; };
        const float sin40 = std::sin(40.0f / 57.2958f), sin5 = std::sin(5.0f / 57.2958f), sin75 = std::sin(75.0f / 57.2958f);
        // (a) TIERRA templada húmeda: 9 h · 15 h · 23 h
        const AirColumn tem = col(24.0f, 0.65f, 0.1f);
        const Convection m9  = convectionAt(tem, geo(40, 23.4f, -45), 0.0f, 0.6f, 4.0f, sin40);
        const Convection m15 = convectionAt(tem, geo(40, 23.4f,  45), 0.0f, 0.6f, 4.0f, sin40);
        const Convection m23 = convectionAt(tem, geo(40, 23.4f, 165), 0.0f, 0.6f, 4.0f, sin40);
        std::printf("    TIERRA 40°N verano 24 °C 65 %%: capa 9 h %.0f m · 15 h %.0f m · 23 h %.0f m · base %.0f m · termicas que condensan 15 h %.2f / 23 h %.2f · techo 15 h %.0f m · H 15 h %.0f W/m2\n",
                    m9.ziM, m15.ziM, m23.ziM, m15.lclAglM, m15.cuFrac, m23.cuFrac, m15.topM, m15.sensibleW);
        CHECK(m15.ziM > 1000.0f && m15.ziM < 3000.0f, "tierra humeda de verano: la capa limite a media tarde mide 1-3 km");
        CHECK(m15.ziM > m9.ziM * 1.3f && m23.ziM < 0.6f * m15.ziM, "la capa CRECE por el dia y se HUNDE de noche");
        CHECK(m15.cuFrac > 0.5f && m23.cuFrac < 0.2f, "los cumulos de buen tiempo salen por la tarde y no de noche");
        // (b) MAR a la misma latitud: casi igual de día y de noche, ~1 km.
        const Convection s15 = convectionAt(tem, geo(40, 23.4f, 45), 1.0f, 1.0f, 6.0f, sin40);
        const Convection s3  = convectionAt(tem, geo(40, 23.4f, -135), 1.0f, 1.0f, 6.0f, sin40);
        std::printf("    MAR 40°N verano: capa 15 h %.0f m · 3 h %.0f m · H %.1f W/m2\n", s15.ziM, s3.ziM, s15.sensibleW);
        CHECK(s15.ziM > 400.0f && s15.ziM < 2000.0f && std::fabs(s15.ziM - s3.ziM) < 0.05f * s15.ziM,
              "la capa del MAR mide 0,4-2 km y no tiene ciclo diario (su capacidad calorifica se lo traga)");
        // (c) DESIERTO: la capa más honda y, aun así, pocas térmicas condensan.
        const Convection d15 = convectionAt(col(35.0f, 0.15f, 0.0f), geo(25, 20.0f, 45), 0.0f, 0.05f, 4.0f, std::sin(25.0f / 57.2958f));
        std::printf("    DESIERTO 35 °C 15 %%: capa 15 h %.0f m · base %.0f m · termicas que condensan %.2f · H %.0f W/m2\n",
                    d15.ziM, d15.lclAglM, d15.cuFrac, d15.sensibleW);
        CHECK(d15.ziM > 2500.0f && d15.ziM > m15.ziM * 1.3f, "el desierto tiene la capa limite MAS HONDA (calienta el aire, no evapora)");
        CHECK(d15.cuFrac < 0.3f, "y casi no condensa: su base (aire seco) esta mas alta todavia");
        // (d) TRÓPICO húmedo: torre por la tarde, lluvia; (contraprueba) de noche no.
        const AirColumn tro = col(29.0f, 0.80f, 0.2f);
        // Con una PERTURBACIÓN (troposfera libre húmeda, `freeTropRH(·, 1)`): la torre. Sin ella (la climatológica),
        // los alisios: cúmulos bajos aunque abajo esté igual de húmedo.
        const Convection t15 = convectionAt(tro, geo(5, 0.0f, 45), 0.0f, 0.9f, 3.0f, sin5, false, freeTropRH(tro.rhSurf, 1.0f), 0.0f);
        const Convection t3  = convectionAt(tro, geo(5, 0.0f, -135), 0.0f, 0.9f, 3.0f, sin5, false, freeTropRH(tro.rhSurf, 1.0f), 0.0f);
        const Convection t15c = convectionAt(tro, geo(5, 0.0f, 45), 0.0f, 0.9f, 3.0f, sin5);
        const float pTro = convectivePrecip(airTempC(tro, cloudBaseM(tro)), airTempC(tro, t15.topM), tro.rhSurf);
        std::printf("    TROPICO 29 °C 80 %%: techo 15 h %.0f m (3 h %.0f m) · base %.0f m · lluvia convectiva %.2f\n",
                    t15.topM, t3.topM, cloudBaseM(tro), pTro);
        CHECK(t15.topM > 8000.0f, "el tropico humedo hace TORRES de mas de 8 km por la tarde (adiabatica humeda < la del entorno)");
        CHECK(pTro > 0.3f, "y esa torre llueve (enfriamiento base-cima de cumulonimbo)");
        CHECK(t3.topM < 0.5f * t15.topM, "CONTRAPRUEBA: de noche, sin Sol, no hay torre");
        std::printf("    TROPICO sin perturbacion (troposfera libre %.0f %%): techo %.0f m\n", 100.0f * freeTropRH(tro.rhSurf, 0.0f), t15c.topM);
        CHECK(t15c.topM - cloudBaseM(tro) < 4000.0f && t15c.topM < 0.5f * t15.topM,
              "sin perturbacion (troposfera libre seca por la subsidencia) el tropico hace cumulos de alisio, no torres");
        // (e) POLAR: cúmulo bajo, sin lluvia convectiva.
        const AirColumn pol = col(-8.0f, 0.75f, 0.2f);
        const Convection p13 = convectionAt(pol, geo(75, 15.0f, 15), 0.0f, 0.7f, 5.0f, sin75);
        const float pPol = convectivePrecip(airTempC(pol, cloudBaseM(pol)), airTempC(pol, p13.topM), pol.rhSurf);
        std::printf("    POLAR -8 °C: capa %.0f m · techo − base %.0f m · lluvia convectiva %.2f\n", p13.ziM, p13.topM - cloudBaseM(pol), pPol);
        // (Los cúmulos polares de 1,5-2 km con chubascos de NIEVE por el hielo existen: no se exige "sin lluvia".)
        CHECK(p13.topM - cloudBaseM(pol) < 2200.0f && p13.topM - cloudBaseM(pol) < 0.4f * (t15.topM - cloudBaseM(tro)) && pPol < 0.3f,
              "el aire polar hace cumulos BAJOS (< 2,2 km y < 0,4 de la torre tropical) con, como mucho, chubascos ligeros");
        // (e2) LA BANQUISA: el mar polar bajo −1,8 °C es hielo y no convecta como agua; el mismo mar a +2 °C sí calienta el aire.
        {
            const AirColumn frio = col(-10.0f, 0.8f, 0.2f), abierto = col(2.0f, 0.8f, 0.2f);
            const Convection ice  = convectionAt(frio, geo(75, 15.0f, 15), 1.0f, 1.0f, 6.0f, sin75);
            const Convection ice3 = convectionAt(frio, geo(75, -15.0f, 15), 1.0f, 1.0f, 6.0f, sin75);   // invierno: noche polar
            const Convection agua = convectionAt(abierto, geo(75, 15.0f, 15), 1.0f, 1.0f, 6.0f, sin75);
            std::printf("    BANQUISA -10 °C: H %.1f W/m2 · capa %.0f m · termicas %.2f (noche polar H %.1f) · MAR ABIERTO +2 °C: H %.1f W/m2 · capa %.0f m\n",
                        ice.sensibleW, ice.ziM, ice.cuFrac, ice3.sensibleW, agua.sensibleW, agua.ziM);
            // (Que condense una lámina sobre el hielo en verano es lo real: el estrato bajo del Ártico. Lo que no hace es CRECER.)
            CHECK(ice.sensibleW < 0.6f * agua.sensibleW && ice.ziM < 0.5f * agua.ziM && ice.topM - cloudBaseM(frio) < 300.0f,
                  "la BANQUISA (mar bajo -1,8 °C) no convecta como el agua abierta: menos calor, capa baja, a lo sumo un estrato");
            CHECK(ice3.sensibleW <= 0.0f && ice3.cuFrac == 0.0f, "en la noche polar el hielo enfria el aire (estable, sin termicas)");
        }
        // (f) SECO por encima: el mismo trópico con la troposfera seca (la mezcla diluye la parcela) sube menos.
        const Convection t15s = convectionAt(col(29.0f, 0.35f, 0.2f), geo(5, 0.0f, 45), 0.0f, 0.9f, 3.0f, sin5, false, freeTropRH(0.35f, 1.0f), 0.0f);
        std::printf("    TROPICO con aire seco (35 %%): techo %.0f m (humedo %.0f m)\n", t15s.topM, t15.topM);
        CHECK(t15s.topM < t15.topM, "con el aire de alrededor SECO la torre sube menos (la mezcla la diluye)");

        // (g) EL CLIMA DEL JUEGO (`WeatherSystem::sampleAt`) con el reloj del cielo: un punto del trópico FUERA de todo
        // frente, por la tarde y de madrugada, en tierra y en mar. Es el camino que hornea `CloudPass::bakeSky`.
        {
            WeatherSystem W; W.configure(4242u, 6371000.0);
            const Planet::SkyClock clk{};
            W.setSkyClock(clk); W.setTime(0.0);
            // Busca una hora de la tarde con el punto fuera de frentes (la cobertura = el fondo de humedad).
            glm::dvec3 dTarde(0.0); bool found = false;
            const float H = 0.8f;
            for (int k = 0; k < 360 && !found; ++k) {
                const float hDeg = 40.0f + (k % 10);
                W.setTime(k * 86400.0 * 0.37);
                const glm::vec3 sk = W.sunDir();
                const glm::vec3 m = glm::normalize(glm::vec3(sk.x, 0.0f, sk.z));
                const float a = hDeg / 57.2958f;
                const glm::vec3 r(std::cos(a) * m.x + std::sin(a) * m.z, 0.0f, -std::sin(a) * m.x + std::cos(a) * m.z);
                const glm::dvec3 dd = glm::dvec3(glm::normalize(r * std::cos(5.0f / 57.2958f) + glm::vec3(0, std::sin(5.0f / 57.2958f), 0)));
                if (std::fabs(W.cloudCoverAt(dd, H) - kFairWeatherCover * H) < 1e-4f) { dTarde = dd; found = true; }
            }
            CHECK(found, "hay un punto del tropico fuera de todo frente (el test no pasa por vacio)");
            if (found) {
                const float hT = hourAngle(glm::vec3(dTarde), W.sunDir()) * 57.2958f;
                const WeatherSample land = W.sampleAt(dTarde, 29.0f, H, 0.0f, 0.0f);
                const WeatherSample sea  = W.sampleAt(dTarde, 27.0f, H, 0.0f, 1.0f);
                // SOLO EL SOL se mueve: el mismo instante del clima (frentes, viento, vapor quietos) con el planeta media vuelta
                // más girado. ⚠️ Con `setTime(+12 h)` se movían también los frentes, y el mar cambiaba 1,5 km por ellos.
                const double t0 = W.time();
                W.setSkyClock(clk, Planet::planetSpinAt(clk, t0) + 3.14159265358979);
                const float hN = hourAngle(glm::vec3(dTarde), W.sunDir()) * 57.2958f;
                const WeatherSample landN = W.sampleAt(dTarde, 29.0f, H, 0.0f, 0.0f);
                const WeatherSample seaN  = W.sampleAt(dTarde, 27.0f, H, 0.0f, 1.0f);
                W.setSkyClock(clk);
                std::printf("    CLIMA tropico fuera de frentes (h %.0f° / %.0f°): TIERRA techo %.0f / %.0f m, cobertura %.2f / %.2f, lluvia %.2f / %.2f · MAR techo %.0f / %.0f m, cobertura %.2f / %.2f\n",
                            hT, hN, land.cloudTopM, landN.cloudTopM, land.cloudCover, landN.cloudCover, land.precip, landN.precip,
                            sea.cloudTopM, seaN.cloudTopM, sea.cloudCover, seaN.cloudCover);
                CHECK(land.cloudTopM > 2.0f * landN.cloudTopM, "en TIERRA la tarde levanta la nube (torre) y la noche la deja baja");
                CHECK(land.cloudCover > landN.cloudCover + 0.1f, "en TIERRA los cumulos salen de dia y se deshacen de noche");
                CHECK(landN.precip == 0.0f, "de madrugada, fuera de frentes, no llueve en tierra");
                CHECK(std::fabs(sea.cloudTopM - seaN.cloudTopM) < 0.05f * sea.cloudTopM && std::fabs(sea.cloudCover - seaN.cloudCover) < 0.02f,
                      "en el MAR la nube no tiene ciclo diario");
                CHECK(land.precip <= 0.0f || land.cloudCover >= WeatherSystem::kPrecipCover, "nunca llueve sin el cielo cerrado encima");

                // §8 LA COSTA NO SALE EN ESCALONES DE TEXEL (Andoni 12-12: desde órbita, manchas azules de bordes
                // rectos). Un mar REDONDO de 6° de radio en el punto de la tarde, horneado con el camino del juego
                // (`bakeSurfaceFields` + `bakeSky`, 256 x 128 como CloudPass) y leído con la bilineal del shader. Lo
                // que el mar le quita a la nube (horneado todo-tierra − horneado con el mar: los frentes se cancelan)
                // tiene que ser IGUAL a lo largo de toda la costa redonda; los escalones lo hacen oscilar.
                {
                    const int CW = 256, CH = 128;
                    const double rSea = 6.0 / 57.29578;
                    // A centre whose WHOLE disc (7°) is outside every front: the land's cloud the same all round, so the
                    // only thing that can vary along the coast is how the coast is drawn.
                    glm::dvec3 c0(0.0); bool discFree = false;
                    const double tKeep = W.time();
                    for (int k = 0; k < 2000 && !discFree; ++k) {
                        W.setTime(k * 86400.0 * 0.173);
                        const glm::vec3 sk = W.sunDir();
                        const glm::vec3 m = glm::normalize(glm::vec3(sk.x, 0.0f, sk.z));
                        const float a = (35.0f + (k % 15)) / 57.2958f;
                        const glm::vec3 r(std::cos(a) * m.x + std::sin(a) * m.z, 0.0f, -std::sin(a) * m.x + std::cos(a) * m.z);
                        const glm::dvec3 cc = glm::dvec3(glm::normalize(r * std::cos(8.0f / 57.2958f) + glm::vec3(0, std::sin(8.0f / 57.2958f), 0)));
                        const glm::dvec3 a1 = glm::normalize(glm::cross(cc, glm::dvec3(0, 1, 0))), a2 = glm::cross(cc, a1);
                        bool ok = std::fabs(W.cloudCoverAt(cc, H) - kFairWeatherCover * H) < 1e-4f;
                        for (int j = 0; j < 32 && ok; ++j) {
                            const double rr = (j < 16 ? 7.0 : 3.5) / 57.29578, aa = j * 6.283185307 / 16.0;
                            const glm::dvec3 d = glm::normalize(cc * std::cos(rr) + (a1 * std::cos(aa) + a2 * std::sin(aa)) * std::sin(rr));
                            ok = std::fabs(W.cloudCoverAt(d, H) - kFairWeatherCover * H) < 1e-4f
                              && std::fabs(W.cloudCoverAt(d, 0.28f + 0.14f * H) - kFairWeatherCover * (0.28f + 0.14f * H)) < 1e-4f;
                        }
                        if (ok) { c0 = cc; discFree = true; }
                    }
                    CHECK(discFree, "hay un disco de 7° de tarde fuera de todo frente (el test de la costa no pasa por vacio)");
                    if (!discFree) c0 = dTarde;
                    auto surf = [&](bool withSea) {
                        return [&, withSea](const glm::dvec3& d) {
                            SurfacePoint p; p.humidity = H; p.tempC = 28.0f;
                            p.sea = withSea && std::acos(std::clamp(glm::dot(glm::normalize(d), c0), -1.0, 1.0)) < rSea;
                            return p;
                        };
                    };
                    auto bake = [&](int sub, bool withSea, std::vector<float>& rgba) {
                        std::vector<float> hu, te, wa, gr;
                        const int nc = bakeSurfaceFields(CW, CH, sub, surf(withSea), hu, te, wa, gr);
                        rgba.assign((size_t)CW * CH * 4, 0.0f);
                        std::vector<float> hi((size_t)CW * CH * 4, 0.0f);
                        W.bakeSky(te.data(), hu.data(), CW, CH, rgba.data(), nullptr, nullptr, wa.data(), hi.data(), gr.data());
                        return nc;
                    };
                    auto bilinear = [&](const std::vector<float>& rgba, const glm::dvec3& d) {   // the shader's equirect + Linear
                        const double u = 0.5 + std::atan2(d.z, d.x) * 0.15915494, v = 0.5 - std::asin(std::clamp(d.y, -1.0, 1.0)) * 0.31830989;
                        const double tx = u * CW - 0.5, ty = std::clamp(v * CH - 0.5, 0.0, CH - 1.0);
                        const int x0 = (int)std::floor(tx), y0 = std::min((int)std::floor(ty), CH - 2);
                        const double fx = tx - x0, fy = ty - y0;
                        auto at = [&](int x, int y) { return (double)rgba[((size_t)y * CW + (size_t)((x % CW + CW) % CW)) * 4]; };
                        return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
                    };
                    std::vector<float> allLand;
                    bake(1, false, allLand);
                    // The coast circle: 120 points at the sea's radius around c0.
                    glm::dvec3 e1 = glm::normalize(glm::cross(c0, glm::dvec3(0, 1, 0))), e2 = glm::cross(c0, e1);
                    // THE SHAPE OF THE COAST IN THE CLOUD: along each of 120 azimuths, the radius where the sea has taken
                    // HALF of what it takes deep inside (bisection on the radial line). A drawn circle keeps that radius;
                    // texel steps move it back and forth by up to a texel (~156 km).
                    auto contour = [&](const std::vector<float>& rgba, double& devKm, double& deepV) {
                        auto diffAt = [&](double r, double a) {
                            const glm::dvec3 d = glm::normalize(c0 * std::cos(r) + (e1 * std::cos(a) + e2 * std::sin(a)) * std::sin(r));
                            return bilinear(allLand, d) - bilinear(rgba, d);
                        };
                        deepV = 0.0;
                        for (int k = 0; k < 16; ++k) deepV += diffAt(0.2 * rSea, k * 6.283185307 / 16.0) / 16.0;
                        double lo = 1e9, hi = -1e9;
                        for (int k = 0; k < 120; ++k) {
                            const double a = k * 6.283185307 / 120.0;
                            double r0 = 0.3 * rSea, r1 = 1.8 * rSea;   // inside: > half · outside: ~0
                            for (int it = 0; it < 40; ++it) {
                                const double rm = 0.5 * (r0 + r1);
                                if (diffAt(rm, a) > 0.5 * deepV) r0 = rm; else r1 = rm;
                            }
                            lo = std::min(lo, r0); hi = std::max(hi, r0);
                        }
                        devKm = (hi - lo) * 6371.0;
                    };
                    double dev[3] = { 0, 0, 0 }, deep[3] = { 0, 0, 0 }; int nCoast[3] = { 0, 0, 0 };
                    for (int m = 0; m < 3; ++m) {
                        std::vector<float> withSea;
                        nCoast[m] = bake(m == 0 ? 1 : m == 1 ? 4 : 16, true, withSea);
                        contour(withSea, dev[m], deep[m]);
                    }
                    const double texKm = 6371.0 * 6.283185307 / CW;
                    std::printf("    COSTA REDONDA de 6° (texel %.0f km): el mar quita %.3f de nube dentro · el contorno de la nube se aparta del circulo (max − min del radio): un punto por texel %.0f km · fraccion 4x4 (%d texels de costa) %.0f km · fraccion 16x16 %.0f km\n",
                                texKm, deep[1], dev[0], nCoast[1], dev[1], dev[2]);
                    CHECK(deep[1] > 0.05, "el mar de la tarde quita nube (si no, la costa no mide nada)");
                    CHECK(dev[0] > 0.6 * texKm, "CONTRAPRUEBA: con un punto por texel el contorno sale en escalones (se aparta mas de 0,6 texel)");
                    // What is left (~0.45 texel even with the exact share, 16x16) is the bilinear reading of a 156 km grid
                    // and the cloud's non-linear answer to the sea share: only a finer sky bake would take it further.
                    CHECK(dev[1] < 0.7 * dev[0] && dev[1] < 1.3 * dev[2],
                          "con la fraccion de mar el contorno sigue la costa: bastante menos escalon que un punto por texel y casi lo de la fraccion exacta");
                    W.setTime(tKeep);
                }
            }
        }
    }
}

// Registro: el grupo sale de la carpeta de este archivo (ver Common/TestCommon.h).
HARUKA_REGISTER_TESTS(
    { "cloud_formation", test_cloud_formation });
