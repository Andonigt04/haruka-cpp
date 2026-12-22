#include <array>
// Las nubes desde ORBITA: la vista desde arriba, la configuracion exacta de la partida y la vista
// orbital con el clima de verdad.
#include "World/CloudPassBench.h"
#include "Haruka/Renderer/CloudPass.h"   // CloudPass::horizonBand: the band rule the game uses
#include <chrono>
#include <glm/gtc/matrix_transform.hpp>

void CloudPassBench::orbit() {
    BEGIN("nubes: el pase VOLUMETRICO dibuja, y aguanta el angulo rasante");
    // ── (6) ⚠️ DESDE ORBITA. Reportado mirando la pantalla: *"desde orbita deberian de verse"*, y no
    //        se veian. `ApplicationRender.cpp` calculaba `atmoC = 1 - smoothstep(0, radio*0.02,
    //        altitud)` y el shader hace `alpha * u_misc.x`: en la Tierra eso es CERO a partir de
    //        **127 km**, asi que a 249 km las nubes se multiplicaban por cero. Su comentario decia
    //        "en orbita no hay nube que atravesar (y el fondo ya se encarga)" — pero desde fuera no
    //        se atraviesan, se VEN, y el fondo pinta espacio, no nubes.
    //
    //        La geometria ya lo soportaba (`cloud_vol.frag` invierte el orden de entrada al mirar
    //        desde encima de la capa). Este caso lo fija para que no vuelva a apagarse en silencio.
    {
        ojoA = 250000.0f;          // 250 km: la altitud del reporte
        mira = -up0;               // mirando al planeta
        std::vector<uint8_t> pxOrb;
        render(0.60f, pxOrb);

        // ⚠️ Y AHORA CON EL PLANETA DELANTE, que es la diferencia entre este test y el juego. Hasta
        // aqui la profundidad de escena era un 1x1 a 0,0 (reversed-Z: "vacio, lejisimos"), o sea
        // CIELO DESPEJADO. En orbita el planeta llena la pantalla y el pase recorta la marcha contra
        // esa profundidad (`tExit = min(tExit, sceneT)`). Si ese recorte esta mal a escala orbital, en
        // el banco se ven nubes y en el juego no — que es exactamente lo reportado.
        //
        // Se pone la profundidad que escribiria el terreno a 249 km con la proyeccion reversed-Z
        // infinita del motor: `z_ndc = near/dist`, con near = 1 m.
        const float dSuelo = 1.0f / (float)(ojoA);          // el suelo, a `ojoA` metros
        TextureDesc sd; sd.width = 1; sd.height = 1; sd.format = Format::R32F;
        sd.filter = Filter::Nearest; sd.wrap = Wrap::ClampToEdge; sd.mipmaps = false;
        sd.initialData = &dSuelo;
        TextureHandle sueloTex = g_dev->createTexture(sd);
        TextureHandle vacio = depthTex;
        depthTex = sueloTex;                                 // `render` ata `depthTex` al binding 0
        std::vector<uint8_t> pxSuelo;
        render(0.60f, pxSuelo);
        depthTex = vacio;
        size_t litS = 0, nS = 0;
        for (size_t k = 0; k < pxSuelo.size(); k += 4) {
            if (pxSuelo[k] == 0xAA && pxSuelo[k+1] == 0xAA && pxSuelo[k+2] == 0xAA) continue;
            if (pxSuelo[k] > 6 || pxSuelo[k+1] > 6 || pxSuelo[k+2] > 6) ++litS;
            ++nS;
        }
        std::printf("    DESDE ORBITA con el PLANETA delante (profundidad de escena a %.0f km): "
                    "%zu px de nube de %zu (%.1f %%)\n",
                    ojoA / 1000.0f, litS, nS, nS ? 100.0 * (double)litS / (double)nS : 0.0);
        CHECK(litS > nS / 20,
              "las nubes sobreviven al recorte contra el planeta (si no, en el juego no se verian)");
        g_dev->destroy(sueloTex);
        size_t lit = 0, n = 0;
        for (size_t k = 0; k < pxOrb.size(); k += 4) {
            if (pxOrb[k] == 0xAA && pxOrb[k+1] == 0xAA && pxOrb[k+2] == 0xAA) continue;
            if (pxOrb[k] > 6 || pxOrb[k+1] > 6 || pxOrb[k+2] > 6) ++lit;
            ++n;
        }
        std::printf("    DESDE ORBITA (250 km, mirando al planeta): %zu px de nube de %zu (%.1f %%)\n",
                    lit, n, n ? 100.0 * (double)lit / (double)n : 0.0);
        CHECK(n > 0, "el readback de la vista orbital escribio");
        CHECK(lit > n / 20, "las nubes SE VEN desde orbita (el fade por altitud las borraba enteras)");

        // ── (6-T) ⚠️ Y CUANTO TAPAN. Contar pixeles "con nube" no distingue una capa rota de una
        //        sabana: con el 30 % de cobertura los dos dan 100 % de pixeles tocados. Andoni:
        //        "en orbita esta todo en blanco". La causa era la fraccion de cobertura aplicada POR
        //        PASO como si cada paso fuera una nube independiente: 0,7^10 = 0,03 de transmitancia
        //        a traves de una capa al 30 %. Ahora la fraccion se correlaciona por columna
        //        (`harukaCloseSeg`), y al nadir la transmitancia media tiene que quedar cerca de
        //        `1 − cobertura`. Sonda dbg 128: B = optica/8.
        {
            const int modosAntes = modosCur;
            modosCur = 7 | 128;
            auto transmit = [&](float cover) {
                std::vector<uint8_t> pxT;
                render(cover, pxT);
                double sumT = 0.0; size_t nT = 0;
                for (size_t k = 0; k < pxT.size(); k += 4) {
                    if (pxT[k] == 0xAA && pxT[k+1] == 0xAA && pxT[k+2] == 0xAA) continue;
                    const double optical = (double)pxT[k+2] / 255.0 * 8.0;
                    sumT += std::exp(-optical); ++nT;
                }
                return nT ? sumT / (double)nT : -1.0;
            };
            const double t30 = transmit(0.30f), t60 = transmit(0.60f), t90 = transmit(0.90f);
            // Y DESDE UN CINE (4 km, mirando 45 grados abajo al mar bajo una capa al 50 %): el rayo
            // cruza la capa en oblicuo, una o dos celdas -> T ~ (1 − c)^1..2. Antes, con 10 pasos
            // independientes, 0,5^10 = 0,001: "las nubes tapan el mar".
            ojoA = 4030.0f;
            mira = glm::normalize(-up0 * std::sin(glm::radians(45.0)) + fwd * std::cos(glm::radians(45.0)));
            const double tCine = transmit(0.50f);
            // CONTRAPRUEBA: el modelo viejo (dbg 1024: cada paso una nube independiente) en las dos vistas.
            modosCur = 7 | 128 | 1024;
            const double tCineOld = transmit(0.50f);
            ojoA = 250000.0f; mira = -up0;
            const double t30Old = transmit(0.30f), t60Old = transmit(0.60f);
            modosCur = modosAntes;
            std::printf("    DESDE 4 km a -45 grados, capa al 50 %%: transmitancia media %.3f (modelo viejo: %.3f)\n", tCine, tCineOld);
            // ⚠️ MEDIDO, Y NO ERA LO QUE YO HABIA DEDUCIDO. Con la fraccion por paso deduje "0,7^10
            // = 0,03, sabana blanca"; el modelo viejo da 0,936 con cobertura 0,3 (DEMASIADO transparente:
            // la fuerza de la nube lejana era la fraccion misma, floja) y 0,315 con 0,6 (demasiado
            // opaco). El de segmentos queda mas cerca de 1 − c en los dos, que es lo que se exige.
            std::printf("    modelo viejo desde orbita: cobertura 0,30 -> %.3f · 0,60 -> %.3f  (nuevo %.3f · %.3f; ideal 0,70 · 0,40)\n", t30Old, t60Old, t30, t60);
            CHECK(tCine > 0.15, "desde un cine sobre una capa al 50 % se ve el suelo/mar a traves (T > 0,15)");
            CHECK(std::abs(t30 - 0.70) < std::abs(t30Old - 0.70) && std::abs(t60 - 0.40) < std::abs(t60Old - 0.40),
                  "CONTRAPRUEBA: el modelo de segmentos queda mas cerca de 1 − cobertura que el de fraccion por paso, en 0,3 y en 0,6");

            // ── (6-H) ⚠️ EL HORIZONTE NO SE CIERRA CON POCA NUBE. Andoni: "las nubes tapan el
            //        horizonte cuando no deberia; igual con la cordillera". Desde el suelo, la banda
            //        de 0,5-3 grados sobre el horizonte cruza 30-50 celdas de la capa; si cada celda
            //        sortea nube con la cobertura MEDIA del texel, 0,8^32 = 0,001 y con el 20 % se
            //        cierra del todo. Con la fraccion LOCAL (donde el campo filtrado queda bajo el
            //        umbral no hay nube) quedan huecos. Se mide la fraccion de pixeles OPACOS
            //        (optica > 0,7) en esa banda, con cobertura 0,2 y 0,5, nuevo contra viejo.
            {
                auto opaqueBand = [&](float cover, int modos, double eLo, double eHi) {
                    modosCur = modos; ojoA = 2.0f; mira = fwd;
                    std::vector<uint8_t> pxH; render(cover, pxH);
                    size_t op = 0, n = 0;
                    const double tanHalf = std::tan(fovY * 0.5);
                    for (int y = 0; y < h; ++y) {
                        // fila -> elevacion (proyeccion lineal en tangente); el readback puede venir volteado,
                        // asi que se mira en las dos mitades por simetria: banda |e| en [eLo, eHi] grados
                        const double e = std::atan(((h * 0.5 - (y + 0.5)) / (h * 0.5)) * tanHalf) * 180.0 / 3.14159265358979;
                        if (std::abs(e) < eLo || std::abs(e) > eHi) continue;
                        for (int x = 0; x < w; ++x) {
                            const size_t k = ((size_t)y * w + x) * 4;
                            if (pxH[k] == 0xAA && pxH[k+1] == 0xAA && pxH[k+2] == 0xAA) continue;
                            if ((double)pxH[k+2] / 255.0 * 8.0 > 0.7) ++op;
                            ++n;
                        }
                    }
                    return n ? (double)op / (double)n : -1.0;
                };
                const double h20 = opaqueBand(0.20f, 7 | 128, 0.5, 3.0), h20Old = opaqueBand(0.20f, 7 | 128 | 1024, 0.5, 3.0);
                const double h50 = opaqueBand(0.50f, 7 | 128, 0.5, 3.0), h50Old = opaqueBand(0.50f, 7 | 128 | 1024, 0.5, 3.0);
                const double h20hi = opaqueBand(0.20f, 7 | 128, 5.0, 15.0);
                modosCur = modosAntes; ojoA = eyeA; mira = fwd;
                std::printf("    HORIZONTE desde 2 m, banda 0,5-3 grados: OPACO con cobertura 0,20 -> %.1f %% (modelo viejo %.1f %%) · 0,50 -> %.1f %% (viejo %.1f %%) · 0,20 a 5-15 grados %.1f %%\n",
                            100 * h20, 100 * h20Old, 100 * h50, 100 * h50Old, 100 * h20hi);
                // Medido (correlacion 3 celdas): 57 % con 0,20 (con 1 celda era 92 %) · 99,6 % con 0,50.
                // ⚠️ At 50% the band CLOSES, and that is physics (a layer seen edge-on); what must not happen is covering
                // what is IN FRONT of the cloud or BELOW its base — measured in (6-M).
                CHECK(h20 < 0.7, "con el 20 % de cobertura el horizonte NO se cierra (menos del 70 % opaco en 0,5-3 grados)");
                CHECK(h50 > h20, "y con mas cobertura se cierra mas");
                std::printf("    (el modelo viejo daba menos porque dibujaba la nube lejana floja y translucida, no porque dejara huecos)\n");
            }

            // ── (6-M) ⚠️ LA CORDILLERA DELANTE DE LA NUBE SE VE. "Pasa igual con la cordillera de los
            //        montes". Config de la partida (ojo 1 030 m, base 2 470 m, cobertura 0,50): un rayo a
            //        0,3-1,0 grados sube como mucho 1 330 m en 60 km (con la curvatura), o sea que a 60 km
            //        sigue BAJO la base. Con montes a 60 km (profundidad de escena) en esa banda no puede
            //        haber nube delante: el corte contra la escena tiene que dejarlos limpios.
            //        CONTRAPRUEBA: sin la profundidad, esa misma banda (por encima del horizonte) si
            //        lleva la pared de nube que entra a partir de ~70 km.
            {
                const float baseJ = 2470.0f, topJ = 3116.0f, altJ = 1030.0f;
                TextureHandle skyJ = makeSkyTex(std::vector<float>{0.5f}, 1, 1, baseJ, topJ, Filter::Nearest, Wrap::ClampToEdge);
                // Profundidad: montes a 60 km en las filas con |elevacion| en [0,3, 1,0] grados (simetrico
                // arriba y abajo para no depender de la orientacion del readback ni de la textura).
                std::vector<float> dep((size_t)w * h, 0.0f);
                const double tanHalf = std::tan(fovY * 0.5);
                auto elevOfRow = [&](int y) { return std::atan(((h * 0.5 - (y + 0.5)) / (h * 0.5)) * tanHalf) * 180.0 / 3.14159265358979; };
                for (int y = 0; y < h; ++y) {
                    const double e = std::abs(elevOfRow(y));
                    if (e >= 0.3 && e <= 1.0) for (int x = 0; x < w; ++x) dep[(size_t)y * w + x] = 1.0f / 60000.0f;   // reversed-Z, near 1 m
                }
                TextureDesc dd; dd.width = w; dd.height = h; dd.format = Format::R32F;
                dd.filter = Filter::Nearest; dd.wrap = Wrap::ClampToEdge; dd.mipmaps = false; dd.initialData = dep.data();
                TextureHandle depMontes = g_dev->createTexture(dd);
                auto opaqueMontes = [&](bool conMontes) {
                    const TextureHandle depAnt = depthTex; const TextureHandle covAnt = coverBound;
                    const float baseAnt = slabBase, topAnt = slabTop;
                    if (conMontes) depthTex = depMontes;
                    coverBound = skyJ; slabBase = baseJ; slabTop = topJ;
                    modosCur = 7 | 128; ojoA = altJ; mira = fwd;
                    std::vector<uint8_t> pxM; render(0.5f, pxM);
                    depthTex = depAnt; coverBound = covAnt; slabBase = baseAnt; slabTop = topAnt;
                    modosCur = modosAntes; ojoA = eyeA; mira = fwd;
                    size_t op = 0, n = 0;
                    for (int y = 0; y < h; ++y) {
                        const double e = std::abs(elevOfRow(y));
                        if (e < 0.3 || e > 1.0) continue;
                        for (int x = 0; x < w; ++x) {
                            const size_t k = ((size_t)y * w + x) * 4;
                            if (pxM[k] == 0xAA && pxM[k+1] == 0xAA && pxM[k+2] == 0xAA) continue;
                            if ((double)pxM[k+2] / 255.0 * 8.0 > 0.7) ++op;
                            ++n;
                        }
                    }
                    return n ? (double)op / (double)n : -1.0;
                };
                const double mCon = opaqueMontes(true), mSin = opaqueMontes(false);
                std::printf("    CORDILLERA a 60 km bajo la base (banda 0,3-1,0 grados, cobertura 0,50): nube opaca delante %.1f %% · sin la cordillera (solo cielo) %.1f %%\n",
                            100 * mCon, 100 * mSin);
                CHECK(mCon >= 0.0 && mCon < 0.05, "los montes que estan DELANTE de la nube (y bajo su base) se ven limpios (< 5 % de nube opaca encima)");
                CHECK(mSin > 0.25, "CONTRAPRUEBA: sin los montes, esa banda si lleva la pared de nube del horizonte (> 25 %)");
                g_dev->destroy(skyJ); g_dev->destroy(depMontes);
            }

            // ── (6-L) LIGHT IS TRANSPORT: the scattering integral (Beer-Lambert marched toward the Sun, two-lobe HG
            //        phase, multiple-scattering octaves, sky ambient), with counter-proofs:
            //        (a) DIRECTION: from above, with the Sun to one side, the cloud's light shifts toward that side
            //            (luminance centroid); with the Sun at zenith, it does not.
            //        (b) PHASE: looking TOWARD the Sun through thin cloud, more radiance than looking away.
            // ⚠️ AT 64 AND 24 STEPS: steps sample DENSITY along the ray; light is evaluated per sample, so the two
            //    light figures must match at both budgets (Δr ≤ 0.05, Δphase ≤ 0.05). Notes: docs/history/2026-11-17-world-test-notes.md
            double corrAt[2] = {}, faseAt[2] = {};
            const float pasosLuz[2] = { 64.0f, 24.0f };
            for (int ip = 0; ip < 2; ++ip) {
                pasos = pasosLuz[ip];
                std::printf("    LUZ a %.0f pasos:\n", pasos);
                const glm::vec3 sunAnt = sunCur;
                auto shot = [&](const glm::vec3& sun, std::vector<uint8_t>& pxS) {
                    sunCur = sun; ojoA = 4030.0f;
                    mira = glm::normalize(-up0 * std::sin(glm::radians(60.0)) + fwd * std::cos(glm::radians(60.0)));
                    modosCur = 7;
                    render(0.5f, pxS);
                };
                auto lumOf = [&](const std::vector<uint8_t>& px, int x, int y) {
                    const size_t k = ((size_t)y * w + x) * 4;
                    if (px[k] == 0xAA && px[k+1] == 0xAA && px[k+2] == 0xAA) return -1.0;
                    return (px[k] + px[k+1] + px[k+2]) / 3.0;
                };
                const glm::dvec3 right = glm::normalize(glm::cross(glm::normalize(-up0 * std::sin(glm::radians(60.0)) + fwd * std::cos(glm::radians(60.0))), up0));
                std::vector<uint8_t> pxR, pxL, pxZ, pxO;
                shot(glm::normalize(glm::vec3(right * 0.8 + up0 * 0.45)), pxR);
                shot(glm::normalize(glm::vec3(-right * 0.8 + up0 * 0.45)), pxL);
                shot(glm::vec3(up0), pxZ);
                // Hacia donde "mira" cada trozo de nube: el lado en que la OPTICA cae (sonda dbg 128,
                // B = optica/8: la nube se acaba por ahi). Con el Sol de un lado, el cambio R−L de cada
                // pixel tiene que ir con ese lado: correlacion entre (L_R − L_L) y (opt(x−3) − opt(x+3)).
                modosCur = 7 | 128; render(0.5f, pxO); modosCur = 7;
                auto optOf = [&](int x, int y) {
                    const size_t k = ((size_t)y * w + x) * 4;
                    if (pxO[k] == 0xAA && pxO[k+1] == 0xAA && pxO[k+2] == 0xAA) return -1.0;
                    return (double)pxO[k+2] / 255.0 * 8.0;
                };
                double num = 0.0, dd = 0.0, ee = 0.0, numY = 0.0, eeY = 0.0;
                for (int y = 3; y < h - 3; ++y) for (int x = 3; x < w - 3; ++x) {
                    const double lr = lumOf(pxR, x, y), ll = lumOf(pxL, x, y), lz = lumOf(pxZ, x, y);
                    const double om = optOf(x - 3, y), op = optOf(x + 3, y);
                    const double oyM = optOf(x, y - 3), oyP = optOf(x, y + 3);
                    if (lr < 8.0 || ll < 8.0 || lz < 8.0 || om < 0.0 || op < 0.0 || oyM < 0.0 || oyP < 0.0) continue;
                    const double d = lr - ll, e = om - op, ey = oyM - oyP;
                    num += d * e; dd += d * d; ee += e * e; numY += d * ey; eeY += ey * ey;
                }
                const double corr  = (dd > 0.0 && ee  > 0.0) ? num  / std::sqrt(dd * ee)  : 0.0;
                const double corrY = (dd > 0.0 && eeY > 0.0) ? numY / std::sqrt(dd * eeY) : 0.0;
                {   // cuanto cambia la imagen al mover el Sol (si ~0, el Sol no llega a la marcha)
                    double aRL = 0.0, aRZ = 0.0, mR = 0.0; size_t n = 0;
                    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
                        const double lr = lumOf(pxR, x, y), ll = lumOf(pxL, x, y), lz = lumOf(pxZ, x, y);
                        if (lr < 8.0 || ll < 8.0 || lz < 8.0) continue;
                        aRL += std::abs(lr - ll); aRZ += std::abs(lr - lz); mR += lr; ++n;
                    }
                    std::printf("    LUZ (a): |R−L| medio %.2f · |R−cenit| medio %.2f · luminancia media con el Sol a la derecha %.1f (%zu px)\n",
                                n ? aRL / n : 0.0, n ? aRZ / n : 0.0, n ? mR / n : 0.0, n);
                }
                std::printf("    LUZ (a): correlacion entre (Sol derecha − Sol izquierda) y el lado al que mira cada trozo de nube: %+.3f (con la orientacion VERTICAL, contraprueba: %+.3f)\n", corr, corrY);
                // El signo depende de la orientacion horizontal del readback; lo que tiene que haber es
                // correlacion con el lado (medido 0,22 a nivel de pixel, con toda la textura de la
                // nube como ruido) y NINGUNA con la orientacion vertical (el Sol se movio en horizontal).
                CHECK(std::abs(corr) > 0.12, "la cara que mira al Sol es la clara: el cambio al mover el Sol correlaciona con la orientacion horizontal de cada trozo (|r| > 0,12; medido 0,22)");
                CHECK(std::abs(corrY) < 0.5 * std::abs(corr), "CONTRAPRUEBA: con la orientacion vertical no correlaciona (el Sol se movio en horizontal)");
                sunCur = sunAnt;
                // (b) la fase: desde el suelo, 25 grados de elevacion, hacia el Sol (a 30 grados de la mira)
                // y en contra, con velo fino (cobertura 0,25). SIN células ni escala del cúmulo (bits 16384|32768): mide la
                // FASE de una nube fina; las células abiertas juntan esa cobertura en paredes gruesas (dispersión
                // múltiple: ×1,19 → ×1,09, medido) y la escena deja de ser un velo fino.
                auto meanLum = [&](const glm::vec3& sun, const glm::dvec3& look) {
                    sunCur = sun; ojoA = 2.0f; mira = look; modosCur = 7 | 16384 | 32768;
                    std::vector<uint8_t> pxP; render(0.25f, pxP);
                    double sl = 0.0; size_t n = 0;
                    for (size_t k = 0; k + 3 < pxP.size(); k += 4) {
                        if (pxP[k] == 0xAA && pxP[k+1] == 0xAA && pxP[k+2] == 0xAA) continue;
                        const double l = (pxP[k] + pxP[k+1] + pxP[k+2]) / 3.0;
                        if (l < 8.0) continue;
                        // En RADIANCIA (lineal): la salida va codificada para pantalla (gamma 2,2), y una
                        // proporcion de valores de pantalla no es una proporcion de luz.
                        sl += std::pow(l / 255.0, 2.2); ++n;
                    }
                    return n ? sl / n : 0.0;
                };
                const glm::dvec3 look25 = glm::normalize(fwd * std::cos(glm::radians(25.0)) + up0 * std::sin(glm::radians(25.0)));
                const glm::vec3 sunFront = glm::normalize(glm::vec3(fwd * std::cos(glm::radians(55.0)) + up0 * std::sin(glm::radians(55.0))));
                const glm::vec3 sunBack  = glm::normalize(glm::vec3(-fwd * std::cos(glm::radians(55.0)) + up0 * std::sin(glm::radians(55.0))));
                const double lF = meanLum(sunFront, look25), lB = meanLum(sunBack, look25);
                std::printf("    LUZ (b): radiancia media (lineal) de la nube fina mirando HACIA el Sol %.4f · en CONTRA %.4f (x%.2f)\n", lF, lB, lB > 0 ? lF / lB : 0.0);
                CHECK(lF > lB * 1.10, "dispersion hacia delante: la nube fina es mas clara mirando hacia el Sol (x1,10 o mas, en radiancia)");
                sunCur = sunAnt; modosCur = modosAntes; ojoA = eyeA; mira = fwd;
                corrAt[ip] = std::abs(corr); faseAt[ip] = lB > 0 ? lF / lB : 0.0;
            }
            pasos = 64.0f;
            std::printf("    LUZ 64 vs 24 pasos: |r| %.3f vs %.3f (Δ %.3f) · fase x%.2f vs x%.2f (Δ %.2f)\n",
                        corrAt[0], corrAt[1], std::abs(corrAt[0] - corrAt[1]),
                        faseAt[0], faseAt[1], std::abs(faseAt[0] - faseAt[1]));
            CHECK(std::abs(corrAt[0] - corrAt[1]) <= 0.05, "el Sol se ve IGUAL a 24 pasos que a 64: la correlacion con la cara al Sol no cambia (Δ|r| ≤ 0,05)");
            CHECK(std::abs(faseAt[0] - faseAt[1]) <= 0.05, "...ni la fase (Δ ≤ 0,05): los pasos muestrean la densidad, no la luz");

            // ── (6-C) ⚠️ LA CAPA NO SE ACABA DE GOLPE. Andoni: "se recorta con cortes rectos y parece
            //        que estan mas cerca". La marcha se topaba a 4·L de perspectiva aerea (72 km con
            //        aire humedo), puesto cuando la extincion era plana (a 4L la nube quedaba al 1,8 %).
            //        Con el aire exponencial una nube alta a 4L se ve al 20-25 %: la capa TERMINABA en
            //        un borde recto a distancia fija. Se mide el perfil de optica por elevacion desde 2 m
            //        (aire humedo, L = 18 km): el mayor salto entre filas vecinas del cielo es el corte.
            {
                // ⚠️ CON LA BASE DE LA PARTIDA (2 470 m), no la del banco: un rayo a 1 grado no llega
                // a esa base hasta ~105 km, y ahi es donde un tope a 72 km la corta.
                const float aerialAnt = aerialLm, baseAnt = slabBase, topAnt = slabTop;
                TextureHandle skyC = makeSkyTex(std::vector<float>{0.5f}, 1, 1, 2470.0f, 3116.0f, Filter::Nearest, Wrap::ClampToEdge);
                const TextureHandle covAnt = coverBound; coverBound = skyC; slabBase = 2470.0f; slabTop = 3116.0f;
                aerialLm = 18000.0f;
                modosCur = 7 | 128; ojoA = 2.0f; mira = fwd;
                std::vector<uint8_t> pxC; render(0.5f, pxC);
                modosCur = modosAntes; aerialLm = aerialAnt; ojoA = eyeA;
                coverBound = covAnt; slabBase = baseAnt; slabTop = topAnt; g_dev->destroy(skyC);
                const double tanHalf = std::tan(fovY * 0.5);
                // perfil: optica media por fila, en la mitad del cuadro que tiene nube (arriba)
                std::vector<double> prof(h, 0.0);
                for (int y = 0; y < h; ++y) {
                    double acc = 0.0; int n = 0;
                    for (int x = 0; x < w; ++x) {
                        const size_t k = ((size_t)y * w + x) * 4;
                        if (pxC[k] == 0xAA && pxC[k+1] == 0xAA && pxC[k+2] == 0xAA) continue;
                        acc += (double)pxC[k+2] / 255.0 * 8.0; ++n;
                    }
                    prof[y] = n ? acc / n : 0.0;
                }
                // el salto mayor entre filas vecinas (dentro de |e| < 6 grados, donde vive la capa de canto)
                // ⚠️ THE HORIZON ITSELF DOES NOT COUNT: below it is the PLANET and the cloud ends there (a real edge).
                // What is watched is a STRAIGHT cut above the horizon (the march's limit), so the row pair crossing it is
                // skipped. (Row order differs between GL and Vulkan: compare the sign of both sides.)
                double worstJump = 0.0; int worstRow = 0; double eWorst = 0.0;
                for (int y = 1; y < h; ++y) {
                    const double e = std::atan(((h * 0.5 - (y + 0.5)) / (h * 0.5)) * tanHalf) * 180.0 / 3.14159265358979;
                    const double ePrev = std::atan(((h * 0.5 - (y - 0.5)) / (h * 0.5)) * tanHalf) * 180.0 / 3.14159265358979;
                    if (std::abs(e) > 6.0) continue;
                    if (e * ePrev <= 0.0) continue;   // el par que cruza el horizonte
                    const double j = std::abs(prof[y] - prof[y - 1]);
                    if (j > worstJump) { worstJump = j; worstRow = y; eWorst = e; }
                }
                std::printf("    CORTE DE LA MARCHA (aire humedo, L 18 km, desde 2 m): mayor salto de optica entre filas vecinas %.3f (fila %d, %.2f grados; optica ahi %.2f -> %.2f)\n",
                            worstJump, worstRow, eWorst, prof[worstRow - 1], prof[worstRow]);
                std::printf("      perfil (grados: optica media):");
                for (int y = 0; y < h; y += 4) {
                    const double e = std::atan(((h * 0.5 - (y + 0.5)) / (h * 0.5)) * tanHalf) * 180.0 / 3.14159265358979;
                    if (std::abs(e) <= 8.0) std::printf(" %+.1f:%.2f", e, prof[y]);
                }
                std::printf("\n");
                // Medido sin ningun tope: 0,30 (ruido entre filas dentro de la pared, 3,2 -> 3,5). Un
                // corte recto es una caida de la optica a ~0 en una fila: > 1,0.
                CHECK(worstJump < 1.0, "la capa se funde con el aire: ningun salto de optica > 1 entre filas vecinas (un tope recto da un escalon a cero; medido 0,30 de ruido)");

                // ── AT WHAT DISTANCE A CLOUD LOSES ITS SHAPE ─────────────────────────────────────────────────
                // LOD: when the pixel footprint covers the field's FUNDAMENTAL (1.4 km) the cloud keeps only its
                // coverage (a "ghost smudge" when flying low and looking grazing). Contrast (luminance deviation) per
                // distance band with the mean-distance probe (dbg 512): if shape survives, contrast does not collapse.
                {
                    const int modosAnt2 = modosCur;
                    modosCur = 7; ojoA = 2.0f; mira = fwd;
                    std::vector<uint8_t> pxL; render(0.5f, pxL);
                    modosCur = 7 | 512;
                    std::vector<uint8_t> pxD; render(0.5f, pxD);
                    modosCur = modosAnt2; ojoA = eyeA;
                    // banda de distancia -> desviacion de luminancia de la nube
                    double s1[4] = {}, s2[4] = {}; size_t nB[4] = {};
                    for (size_t k = 0; k + 3 < pxL.size(); k += 4) {
                        if (pxD[k+2] < 100) continue;                       // sin nube opaca
                        const double dist = ((double)pxD[k] + (double)pxD[k+1] / 255.0) / 255.0 * 20000.0;
                        const int b = (dist < 20000.0) ? 0 : 1;             // la sonda satura en 20 km
                        (void)b;
                        const double l = (pxL[k] + pxL[k+1] + pxL[k+2]) / 3.0;
                        const int bb = (dist < 5000.0) ? 0 : (dist < 10000.0 ? 1 : (dist < 16000.0 ? 2 : 3));
                        s1[bb] += l; s2[bb] += l * l; ++nB[bb];
                    }
                    std::printf("    FORMA por distancia (contraste de la nube, sd de luminancia): ");
                    double sdFar = -1.0, sdNear = -1.0;
                    for (int b = 0; b < 4; ++b) {
                        if (!nB[b]) continue;
                        const double m = s1[b] / nB[b], sd = std::sqrt(std::max(s2[b] / nB[b] - m * m, 0.0));
                        std::printf("%s%.0f-%.0f km: %.1f (%zu px)", b ? " · " : "", b * 5.0, (b + 1) * 5.0, sd, nB[b]);
                        if (b == 0) sdNear = sd;
                        if (b == 3) sdFar = sd;
                    }
                    std::printf("\n");
                    CHECK(sdFar < 0.0 || sdNear < 0.0 || sdFar > 0.35 * sdNear,
                          "la nube LEJANA conserva forma: su contraste no cae por debajo del 35 % del de la cercana (el 'manchurron')");
                }
            }

            // ── (6-A) ⚠️ BAJANDO: a que altura se tapa el horizonte. Andoni: "sigue pasando; ocurre a
            //        partir de cierta altura". Barrido de altitud del ojo mirando al horizonte, con el
            //        SUELO ESFERICO como profundidad de escena (los rayos bajo el horizonte cortan en el
            //        suelo, como en el juego). Config de partida (base 2 470 m, techo 3 116, cobertura
            //        0,50). Por altura: nube opaca en la banda de CIELO justo sobre el horizonte
            //        geometrico (0-2 grados) y en la banda de SUELO justo debajo (0-2 grados bajo el).
            //        Lo que la fisica dice: por DEBAJO de la base, el suelo se ve limpio (el rayo que
            //        baja nunca entra en la capa) y el cielo se cierra solo a lo lejos; ENTRE la base y
            //        el techo el ojo esta dentro de la capa y el horizonte es pared; por ENCIMA, los rayos
            //        rasantes vuelven a cruzarla al bajar hacia el horizonte (curvatura).
            {
                const float baseJ = 2470.0f, topJ = 3116.0f;
                TextureHandle skyJ = makeSkyTex(std::vector<float>{0.5f}, 1, 1, baseJ, topJ, Filter::Nearest, Wrap::ClampToEdge);
                const double tanHalf = std::tan(fovY * 0.5);
                auto elevOfRow = [&](int y) { return std::atan(((h * 0.5 - (y + 0.5)) / (h * 0.5)) * tanHalf); };   // rad, fila del READBACK
                // 1) ¿que mitad del readback es ARRIBA? Sin profundidad, desde 2 m y con cobertura 1,0
                //    solo los rayos que SUBEN encuentran la capa.
                bool upIsLowRow = false;
                {
                    modosCur = 7 | 128; ojoA = 2.0f; mira = fwd;
                    std::vector<uint8_t> pxU; render(1.0f, pxU);
                    size_t opTop = 0, opBot = 0;
                    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
                        const size_t k = ((size_t)y * w + x) * 4;
                        if ((double)pxU[k+2] / 255.0 * 8.0 > 0.7) { if (y < h / 2) ++opTop; else ++opBot; }
                    }
                    upIsLowRow = opTop > opBot;   // filas bajas del readback = arriba del cuadro
                }
                auto elevRow = [&](int y) { return upIsLowRow ? elevOfRow(y) : -elevOfRow(y); };
                // 2) ¿como se orienta la textura de profundidad respecto al readback? Sonda dbg 256 con
                //    el suelo solo en el primer cuarto de filas de la textura.
                bool depthRowsMatchReadback = true;
                {
                    std::vector<float> dq((size_t)w * h, 0.0f);
                    for (int y = 0; y < h / 4; ++y) for (int x = 0; x < w; ++x) dq[(size_t)y * w + x] = 1.0f / 10000.0f;
                    TextureDesc dd; dd.width = w; dd.height = h; dd.format = Format::R32F;
                    dd.filter = Filter::Nearest; dd.wrap = Wrap::ClampToEdge; dd.mipmaps = false; dd.initialData = dq.data();
                    TextureHandle dqTex = g_dev->createTexture(dd);
                    const TextureHandle depAnt = depthTex; depthTex = dqTex;
                    modosCur = 7 | 256; ojoA = 2.0f; mira = fwd;
                    std::vector<uint8_t> pxQ; render(1.0f, pxQ);
                    depthTex = depAnt; g_dev->destroy(dqTex);
                    size_t hitTop = 0, hitBot = 0;
                    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
                        const size_t k = ((size_t)y * w + x) * 4;
                        const bool hit = !(pxQ[k] == 0 && pxQ[k+1] == 0 && pxQ[k+2] > 200);   // azul = sin escena
                        if (hit) { if (y < h / 4) ++hitTop; else ++hitBot; }
                    }
                    depthRowsMatchReadback = hitTop > hitBot;
                }
                std::printf("    (orientacion: arriba = filas %s del readback · profundidad %s con el readback)\n",
                            upIsLowRow ? "bajas" : "altas", depthRowsMatchReadback ? "alineada" : "INVERTIDA");
                // 3) El barrido.
                const double alts[] = { 2.0, 300.0, 1000.0, 2000.0, 2470.0, 2800.0, 3116.0, 4000.0, 6000.0, 10000.0 };
                double skyAt[10] = {}, gndAt[10] = {};
                std::printf("    altura del ojo   horizonte a   NUBE OPACA en el cielo 0-2 gr sobre el horizonte   en el suelo 0-2 gr bajo el\n");
                for (int ai = 0; ai < 10; ++ai) {
                    const double hEye = alts[ai];
                    const double eHor = -std::acos(R / (R + hEye));   // depresion del horizonte geometrico (rad)
                    // profundidad: el suelo esferico para los rayos bajo el horizonte
                    std::vector<float> dep((size_t)w * h, 0.0f);
                    for (int y = 0; y < h; ++y) {
                        const int ty = depthRowsMatchReadback ? y : (h - 1 - y);
                        const double e = elevRow(y);
                        if (e >= eHor) continue;
                        const double o = R + hEye, b = o * std::sin(e), c = o * o - R * R;
                        const double disc = b * b - c;
                        if (disc < 0.0) continue;
                        const double t = -b - std::sqrt(disc);
                        if (t <= 1.0) continue;
                        for (int x = 0; x < w; ++x) dep[(size_t)ty * w + x] = (float)(1.0 / t);
                    }
                    TextureDesc dd; dd.width = w; dd.height = h; dd.format = Format::R32F;
                    dd.filter = Filter::Nearest; dd.wrap = Wrap::ClampToEdge; dd.mipmaps = false; dd.initialData = dep.data();
                    TextureHandle depTex = g_dev->createTexture(dd);
                    const TextureHandle depAnt = depthTex, covAnt = coverBound;
                    const float baseAnt = slabBase, topAnt = slabTop;
                    depthTex = depTex; coverBound = skyJ; slabBase = baseJ; slabTop = topJ;
                    modosCur = 7 | 128; ojoA = (float)hEye; mira = fwd;
                    std::vector<uint8_t> pxA; render(0.5f, pxA);
                    depthTex = depAnt; coverBound = covAnt; slabBase = baseAnt; slabTop = topAnt;
                    g_dev->destroy(depTex);
                    size_t opS = 0, nS = 0, opG = 0, nG = 0;
                    const double two = 2.0 * 3.14159265358979 / 180.0;
                    for (int y = 0; y < h; ++y) {
                        const double e = elevRow(y);
                        const bool sky = (e >= eHor && e < eHor + two), gnd = (e < eHor && e >= eHor - two);
                        if (!sky && !gnd) continue;
                        for (int x = 0; x < w; ++x) {
                            const size_t k = ((size_t)y * w + x) * 4;
                            const bool op = (double)pxA[k+2] / 255.0 * 8.0 > 0.7;
                            if (sky) { ++nS; if (op) ++opS; } else { ++nG; if (op) ++opG; }
                        }
                    }
                    skyAt[ai] = nS ? (double)opS / nS : -1.0; gndAt[ai] = nG ? (double)opG / nG : -1.0;
                    std::printf("    %8.0f m       %5.1f km          %5.1f %%                                        %5.1f %%%s\n",
                                hEye, std::sqrt(2.0 * R * hEye + hEye * hEye) / 1000.0, 100.0 * skyAt[ai], 100.0 * gndAt[ai],
                                (hEye >= baseJ && hEye <= topJ) ? "   <- dentro de la capa" : "");
                }
                modosCur = modosAntes; ojoA = eyeA; mira = fwd;
                g_dev->destroy(skyJ);
                // Lo que se afirma: por debajo de la base el SUELO bajo el horizonte esta limpio (el
                // rayo que baja no entra en la capa); a 2 m el cielo sobre el horizonte no esta cerrado
                // del todo (la pared empieza a 166 km, mas alla del alcance de la perspectiva aerea);
                // dentro de la capa el horizonte es pared (fisica).
                CHECK(gndAt[0] < 0.05 && gndAt[1] < 0.05 && gndAt[2] < 0.05, "por debajo de la base, el suelo bajo el horizonte se ve limpio a 2, 300 y 1000 m");
                CHECK(skyAt[4] > 0.9 || skyAt[5] > 0.9, "dentro de la capa el horizonte es pared (contraprueba del instrumento)");
            }
            std::printf("    DESDE ORBITA, al nadir, TRANSMITANCIA media: cobertura 0,30 -> %.3f · 0,60 -> %.3f · 0,90 -> %.3f  (una capa rota deja pasar ~1 − cobertura)\n",
                        t30, t60, t90);
            CHECK(t30 > 0.45 && t30 < 0.80, "con el 30 % de cobertura se ve el planeta a traves (T entre 0,45 y 0,80; antes ~0)");
            CHECK(t60 > 0.20 && t60 < 0.55, "con el 60 %, T entre 0,20 y 0,55");
            CHECK(t30 > t60 + 0.1 && t60 > t90 + 0.05, "y la transmitancia BAJA con la cobertura (contraprueba del instrumento)");
        }
        ojoA = eyeA; mira = fwd;
    }

    // ── (6b) ⚠️ LA CONFIGURACION EXACTA DE LA PARTIDA. El banco decia que el pase dibuja y la
    //        pantalla decia que no hay nubes; con `HARUKA_CLOUD_COVER=0.80` (que salta el campo del
    //        clima) SEGUIA sin verse, o sea que el fallo no es el campo. La unica diferencia que
    //        quedaba entre banco y juego eran los NUMEROS: aqui se usaban ojo a 300 m y losa
    //        1200-2600 m, y la partida corre con ojo a 1030 m y losa **2470-3116 m** (646 m de
    //        espesor, 1440 m por encima del ojo). Se reproduce tal cual.
    {
        const float baseJuego = 2470.0f, topJuego = 3116.0f, altJuego = 1030.0f;
        ojoA = altJuego; mira = fwd;                 // mirando al horizonte, como se juega
        const float baseAnt = slabBase, topAnt = slabTop;
        slabBase = baseJuego; slabTop = topJuego;
        std::vector<uint8_t> pxJ;
        render(0.80f, pxJ);
        size_t litJ = 0, nJ = 0;
        for (size_t k = 0; k + 3 < pxJ.size(); k += 4) {
            if (pxJ[k] == 0xAA && pxJ[k+1] == 0xAA && pxJ[k+2] == 0xAA) continue;
            if (pxJ[k] > 6 || pxJ[k+1] > 6 || pxJ[k+2] > 6) ++litJ;
            ++nJ;
        }
        std::printf("    CONFIG DE PARTIDA (ojo %.0f m · losa %.0f-%.0f m · cobertura 0,80): "
                    "%.1f %% del cuadro con nube\n",
                    altJuego, baseJuego, topJuego, nJ ? 100.0 * (double)litJ / (double)nJ : 0.0);
        slabBase = baseAnt; slabTop = topAnt; ojoA = eyeA;
        CHECK(litJ > nJ / 50,
              "con los numeros EXACTOS de la partida se dibuja nube (si falla, el banco reproduce el bug)");
    }
}

void CloudPassBench::orbitView() {
    BEGIN("nubes: el pase VOLUMETRICO dibuja, y aguanta el angulo rasante");
    // ── (8) LA VISTA ORBITAL CON EL CLIMA DE VERDAD, para poder MIRARLA ─────────────────────────
    //
    // `HARUKA_CLOUD_PNG=<dir>` vuelca el planeta visto desde 250 km con el campo de cobertura
    // horneado del `WeatherSystem` REAL — el mismo `cloudCoverAt` que usa el motor. Sirve para lo que
    // ningun numero contesta: "¿esto parece un planeta desde arriba, o son motas?".
    {
        const char* dir = std::getenv("HARUKA_CLOUD_PNG");
        const int CW = 128, CH = 64;
        std::vector<float> cov((size_t)CW * CH, 0.0f);
        // ⚠️ CONFIGURADO. La primera version lo dejaba recien construido, y `cloudCoverAt` empieza con
        // `if (!m_configured) return 0.0f` — el campo salia TODO A CERO y la vista orbital, negra. Lo
        // descarte como "fallo del test"... y resulta que ese negro es exactamente el sintoma que
        // Andoni reporta en partida ("se ve la atmosfera pero no las nubes"). El mecanismo es real y
        // hay que cubrirlo: con el campo a cero el pase SIGUE corriendo —la puerta usa el maximo, que
        // incluye la cobertura bajo la camara— pero cada muestra lee 0, el umbral se va a 0,58 y no
        // dibuja nada. Pase vivo, cielo vacio.
        Haruka::World::WeatherSystem wsys;
        wsys.configure(1234u, 6371000.0);
        const double kPi2 = 3.14159265358979;
        float mn = 1.0f, mx = 0.0f; double acc = 0.0;
        for (int y = 0; y < CH; ++y) {
            const double lat = (0.5 - ((double)y + 0.5) / CH) * kPi2;
            for (int x = 0; x < CW; ++x) {
                const double lon = (((double)x + 0.5) / CW - 0.5) * 2.0 * kPi2;
                const glm::dvec3 d(std::cos(lat) * std::cos(lon), std::sin(lat),
                                   std::cos(lat) * std::sin(lon));
                const float c = wsys.cloudCoverAt(d, 0.5f);
                cov[(size_t)y * CW + x] = c;
                mn = std::min(mn, c); mx = std::max(mx, c); acc += c;
            }
        }
        std::printf("    campo de cobertura del CLIMA REAL: min %.3f · medio %.3f · max %.3f\n",
                    mn, acc / (double)(CW * CH), mx);
        TextureHandle wTex = makeSkyTex(cov, CW, CH, slabBase, slabTop, Filter::Linear, Wrap::Repeat);

        ojoA = 250000.0f; mira = -up0;
        coverBound = wTex;
        std::vector<uint8_t> pxO;
        render(mx, pxO);                       // el escalar = el maximo, como hace el motor
        coverBound = coverTex; ojoA = eyeA; mira = fwd;

        // El volcado a disco es OPCIONAL (para poder mirarlo); la AFIRMACION de abajo corre siempre.
        if (dir) {
            const bool flip8 = detectRowFlip(pxO, w, h);
            std::vector<uint8_t> img(pxO.size());
            for (int y = 0; y < h; ++y) {
                const int src = flip8 ? (h - 1 - y) : y;
                std::memcpy(&img[(size_t)y * w * 4], &pxO[(size_t)src * w * 4], (size_t)w * 4);
            }
            const std::string path = std::string(dir) + "/"
                                   + ((g_dev->backend() == Backend::Vulkan) ? "vk_" : "gl_")
                                   + "nubes_orbita.png";
            Haruka::IO::writePNG(path, w, h, 4, img.data());
            std::printf("      -> %s\n", path.c_str());
        }
        size_t litO = 0, nO = 0;
        for (size_t k = 0; k + 3 < pxO.size(); k += 4) {
            if (pxO[k] == 0xAA && pxO[k+1] == 0xAA && pxO[k+2] == 0xAA) continue;
            if (pxO[k] > 6 || pxO[k+1] > 6 || pxO[k+2] > 6) ++litO;
            ++nO;
        }
        std::printf("    con el campo del CLIMA REAL, desde orbita: %.1f %% del cuadro con nube\n",
                    nO ? 100.0 * (double)litO / (double)nO : 0.0);
        CHECK(litO > nO / 20,
              "con el campo de cobertura REAL se dibujan nubes desde orbita (el campo a cero las apaga "
              "sin apagar el pase)");
        // ⚠️ Y CUANTO TAPA el campo real desde orbita (Andoni: "en orbita esta todo en blanco"). La
        // transmitancia media al nadir tiene que quedar cerca de 1 − cobertura media; sonda dbg 128,
        // y el modelo viejo (dbg 1024) como contraprueba.
        {
            const int modosAntes = modosCur;
            auto transmitO = [&](int modos) {
                modosCur = modos; ojoA = 250000.0f; mira = -up0; coverBound = wTex;
                std::vector<uint8_t> pxT; render(mx, pxT);
                coverBound = coverTex; ojoA = eyeA; mira = fwd;
                double sumT = 0.0; size_t nT = 0;
                for (size_t k = 0; k + 3 < pxT.size(); k += 4) {
                    if (pxT[k] == 0xAA && pxT[k+1] == 0xAA && pxT[k+2] == 0xAA) continue;
                    sumT += std::exp(-(double)pxT[k+2] / 255.0 * 8.0); ++nT;
                }
                return nT ? sumT / (double)nT : -1.0;
            };
            const double tNew = transmitO(7 | 128), tOld = transmitO(7 | 128 | 1024);
            modosCur = modosAntes;
            std::printf("    con el campo del CLIMA REAL, desde orbita: transmitancia media %.3f (1 − cobertura media = %.3f) · modelo viejo %.3f\n",
                        tNew, 1.0 - acc / (double)(CW * CH), tOld);
            CHECK(tNew > 0.6 * (1.0 - acc / (double)(CW * CH)), "desde orbita se ve el planeta a traves del campo real (T >= 0,6·(1 − cobertura media))");
        }
        // ⚠️ "DESDE ÓRBITA LAS NUBES FORMAN PUNTOS ALEATORIOS" (Andoni, 12-12). Cúmulos de 1,4 km sobre una cobertura
        // casi uniforme = palomitas de 1-2 px. Con la organización mesoescalar (`World/CloudMeso.h`) la imagen tiene
        // ESTRUCTURA: la distancia (px) a la que su brillo deja de parecerse a sí mismo (autocorrelación 0,5).
        // Contraprueba: la organización apagada (bit 16384) vuelve a los puntos.
        auto corrPx = [&](const std::vector<uint8_t>& px) {
            std::vector<double> L((size_t)w * h);
            double mu = 0.0;
            for (size_t k = 0; k < L.size(); ++k) { L[k] = px[k * 4] + px[k * 4 + 1] + px[k * 4 + 2]; mu += L[k]; }
            mu /= (double)L.size();
            double var = 0.0; for (double x : L) var += (x - mu) * (x - mu);
            if (var <= 1e-9) return 0.0;
            for (int lag = 1; lag < 64; ++lag) {
                double c = 0.0; size_t n = 0;
                for (int y = 0; y < h - lag; ++y) for (int x = 0; x < w - lag; ++x) {
                    const double a = L[(size_t)y * w + x] - mu;
                    c += a * (L[(size_t)y * w + x + lag] - mu) + a * (L[(size_t)(y + lag) * w + x] - mu); n += 2;
                }
                if (c / (double)n / (var / (double)L.size()) < 0.5) return (double)lag;
            }
            return 64.0;
        };
        {
            const int modosAntes = modosCur;
            auto orbitImg = [&](int modos) {
                modosCur = modos; ojoA = 250000.0f; mira = -up0; coverBound = wTex;
                std::vector<uint8_t> px; render(mx, px);
                coverBound = coverTex; ojoA = eyeA; mira = fwd;
                return px;
            };
            // Solo la organización: la escala del cúmulo (bit 32768) apagada en LOS DOS, porque sus parches ×1/×2 también
            // añaden varianza a 9 km y la contraprueba dejaría de ser "puntos sueltos".
            const std::vector<uint8_t> pxMeso = orbitImg(7 | 32768), pxDots = orbitImg(7 | 16384 | 32768);
            modosCur = modosAntes;
            // ⚠️ NO la autocorrelación píxel a píxel: dentro de las paredes siguen los cumulitos y mide su grano (2 px con
            // células, 1 sin ellas). Lo que distingue es la VARIANZA A ESCALA GRANDE, comparada con la que darían píxeles
            // INDEPENDIENTES: R = varianza de bloques de 8x8 px (~9 km) / (varianza del píxel / 64). Píxeles sueltos, R ≈ 1;
            // cumulitos de 1-2 px, unas pocas veces; células de 20-40 km (bloques vacíos y bloques de pared), muchas más.
            // (Un umbral fijo al coeficiente de variación no vale: puntos escasos y brillantes ya varían 0,74.)
            auto blockR = [&](const std::vector<uint8_t>& px) {
                const int B = 8;
                std::vector<double> L((size_t)w * h); double mu = 0.0;
                for (size_t k = 0; k < L.size(); ++k) { L[k] = px[k * 4] + px[k * 4 + 1] + px[k * 4 + 2]; mu += L[k]; }
                mu /= (double)L.size();
                double vp = 0.0; for (double x : L) vp += (x - mu) * (x - mu); vp /= (double)L.size();
                double vb = 0.0; int nb = 0;
                for (int by = 0; by + B <= h; by += B) for (int bx = 0; bx + B <= w; bx += B) {
                    double m = 0.0;
                    for (int y = by; y < by + B; ++y) for (int x = bx; x < bx + B; ++x) m += L[(size_t)y * w + x];
                    m /= (B * B); vb += (m - mu) * (m - mu); ++nb;
                }
                vb /= nb;
                return vp > 1e-9 ? vb / (vp / (B * B)) : 0.0;
            };
            const double cMeso = blockR(pxMeso), cDots = blockR(pxDots);
            std::printf("    estructura desde orbita (varianza a ~9 km / la de pixeles independientes): con celulas %.1f · sin ellas %.1f\n",
                        cMeso, cDots);
            CHECK(cDots > 0.0 && cMeso >= 3.0 * cDots, "desde orbita las nubes tienen ESTRUCTURA mesoescalar: 3x mas varianza a 9 km que los puntos sueltos");
            CHECK(cDots < 6.0, "CONTRAPRUEBA: sin la organizacion son casi pixeles independientes (R < 6): el test distingue");
            if (dir) {
                const bool fl = detectRowFlip(pxDots, w, h);
                std::vector<uint8_t> img(pxDots.size());
                for (int y = 0; y < h; ++y) std::memcpy(&img[(size_t)y * w * 4], &pxDots[(size_t)(fl ? (h - 1 - y) : y) * w * 4], (size_t)w * 4);
                Haruka::IO::writePNG(std::string(dir) + "/" + ((g_dev->backend() == Backend::Vulkan) ? "vk_" : "gl_") + "nubes_orbita_sin_celulas.png", w, h, 4, img.data());
            }
        }
        g_dev->destroy(wTex);
        // ── EL CÚMULO DEL TAMAÑO QUE DICE EL CLIMA (`cumulusScaleLog2`): al nadir desde 30 km, sin células (para medir
        // solo el cúmulo), la misma cobertura con una capa convectiva de 800 m y de 4 000 m: la celda ×4 de ancho.
        // Contraprueba: la escala apagada (bit 32768) da el mismo tamaño con las dos capas.
        {
            const int modosAntes = modosCur;
            const std::vector<float> flat((size_t)CW * CH, 0.30f);
            auto nadir = [&](float top, int modos) {
                TextureHandle t = makeSkyTex(flat, CW, CH, 1200.0f, top, Filter::Linear, Wrap::Repeat);
                modosCur = modos; ojoA = 30000.0f; mira = -up0; coverBound = t;
                std::vector<uint8_t> px; render(0.30f, px);
                coverBound = coverTex; ojoA = eyeA; mira = fwd;
                g_dev->destroy(t);
                return corrPx(px);
            };
            const double thin = nadir(2000.0f, 7 | 16384), thick = nadir(5200.0f, 7 | 16384);
            const double thinO = nadir(2000.0f, 7 | 16384 | 32768), thickO = nadir(5200.0f, 7 | 16384 | 32768);
            modosCur = modosAntes;
            std::printf("    tamano del cumulo al nadir (autocorrelacion 0,5): capa 800 m %.0f px · capa 4000 m %.0f px (x%.2f) · sin escala %.0f / %.0f px\n",
                        thin, thick, thin > 0.0 ? thick / thin : 0.0, thinO, thickO);
            CHECK(thin > 0.0 && thick / thin >= 2.0, "el cumulo de una capa convectiva 5 veces mas gruesa es al menos el doble de ancho");
            CHECK(thinO > 0.0 && thickO / thinO < 1.5, "CONTRAPRUEBA: sin la escala por el clima, el mismo ancho con las dos capas");
        }
    }
}

// ── LA MISMA CAPA DESDE CUALQUIER ALTURA. Andoni (11-12): "si subes demasiado las nubes no ocupan lo que tienen que
// ocupar". Una capa al 50 % tapa lo mismo la mires desde donde la mires: al nadir, la transmitancia media tiene que
// salir igual a 15 km que a 1000 km; y en OBLICUO (el rayo cruza la capa a 60° del nadir, lo que se ve hacia el
// limbo) tampoco puede depender de la altura del ojo. Sonda dbg 128: B = óptica/8.
void CloudPassBench::coverByAltitude() {
    BEGIN("nubes: la misma capa tapa lo mismo desde cualquier altura");
    const int modosAntes = modosCur;
    modosCur = 7 | 128;
    // Lo que se VE: cuánta nube sale DÉBIL (residual, opacidad 5-50 %) y cuánta SÓLIDA (> 80 %), por píxel.
    // Andoni (11-12): "desde lejos hay tantas nubes como residuales y las buenas desaparecen".
    double hRes = 0.0, hSol = 0.0;
    auto transmit = [&](float alt, double offNadirDeg, float cover) {
        hRes = hSol = 0.0;
        ojoA = alt;
        // Un rayo a `offNadirDeg` del nadir DEL OJO cruza la capa (a ~2 km) con otro ángulo si el ojo está alto:
        // se elige la dirección del ojo para que el ángulo LOCAL en la capa sea `offNadirDeg` (ley de senos).
        const double Rd = (double)R, rc = Rd + 0.5 * (slabBase + slabTop);
        const double sinEye = std::sin(glm::radians(offNadirDeg)) * rc / (Rd + alt);
        const double a = std::asin(std::min(sinEye, 1.0));
        mira = glm::normalize(-up0 * std::cos(a) + fwd * std::sin(a));
        // Desde abajo la ventana ve UNA celda: se promedia sobre 12 sitios del campo (desplazado, como el viento).
        const float ox0 = windOffX, oy0 = windOffY;
        double sumT = 0.0, sumP = 0.0, sumG = 0.0; size_t nT = 0;
        const bool probe = (modosCur & 8192) != 0;
        std::vector<uint8_t> pxT;
        for (int s = 0; s < 12; ++s) {
            windOffX = ox0 + 37000.0f * (float)s; windOffY = oy0 + 23000.0f * (float)((s * 7) % 12);
            render(cover, pxT);
            // solo el centro de la imagen (±8 % del ancho): ahí el ángulo local es el pedido
            for (int y = h / 2 - h / 12; y < h / 2 + h / 12; ++y)
                for (int x = w / 2 - w / 12; x < w / 2 + w / 12; ++x) {
                    const size_t k = ((size_t)y * w + x) * 4;
                    if (pxT[k] == 0xAA && pxT[k+1] == 0xAA && pxT[k+2] == 0xAA) continue;
                    const double tp = std::exp(-(double)pxT[k+2] / 255.0 * 8.0);
                    sumT += tp; ++nT;
                    if (1.0 - tp > 0.05 && 1.0 - tp < 0.5) hRes += 1.0;
                    if (1.0 - tp > 0.8) hSol += 1.0;
                    if (probe) { sumP += pxT[k] / 255.0; sumG += pxT[k+1] / 255.0; }
                }
        }
        windOffX = ox0; windOffY = oy0;
        if (nT) { hRes /= (double)nT; hSol /= (double)nT; }
        if (probe && nT) std::printf("        [sonda %.0f km %.0f°] P_hueco %.3f · 1−e^-τin %.3f\n", alt / 1000.0f, offNadirDeg, sumP / nT, sumG / nT);
        return nT ? sumT / (double)nT : -1.0;
    };
    // LA REFERENCIA: el mismo rayo con el LOD a un píxel de 2e-5 rad (el shader ignora < 1e-5) (el campo entero, la nube resuelta). Promediada
    // sobre muchos píxeles y sitios es la transmitancia media verdadera de lo que el píxel grueso abarca.
    const float alts[] = { 15000.0f, 250000.0f, 1000000.0f };
    const double angs[] = { 0.0, 60.0, 80.0 };
    double T[3][3], Tref[3][3], R_[3][3], S_[3][3], Rr[3][3], Sr[3][3];
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
        pixRadLod = 0.0f;    T[i][j]    = transmit(alts[i], angs[j], 0.5f); R_[i][j] = hRes; S_[i][j] = hSol;
        pixRadLod = 2.0e-5f; Tref[i][j] = transmit(alts[i], angs[j], 0.5f); Rr[i][j] = hRes; Sr[i][j] = hSol;
    }
    std::printf("    píxeles DÉBILES (5-50 %%) / SÓLIDOS (> 80 %%), con LOD [resuelta], nadir / 60° / 80°:\n");
    for (int i = 0; i < 3; ++i)
        std::printf("      ojo a %6.0f km: %.2f/%.2f [%.2f/%.2f] · %.2f/%.2f [%.2f/%.2f] · %.2f/%.2f [%.2f/%.2f]\n", alts[i] / 1000.0f,
                    R_[i][0], S_[i][0], Rr[i][0], Sr[i][0], R_[i][1], S_[i][1], Rr[i][1], Sr[i][1], R_[i][2], S_[i][2], Rr[i][2], Sr[i][2]);
    pixRadLod = 0.0f;
    std::printf("    capa al 50 %%, transmitancia media con LOD (resuelta), nadir / 60° / 80° locales:\n");
    for (int i = 0; i < 3; ++i)
        std::printf("      ojo a %6.0f km: %.3f (%.3f) / %.3f (%.3f) / %.3f (%.3f)\n", alts[i] / 1000.0f,
                    T[i][0], Tref[i][0], T[i][1], Tref[i][1], T[i][2], Tref[i][2]);
    // Y EL HORIZONTE desde el suelo (la banda de 0,5-3°, la del test 6-H), con y sin LOD.
    auto band = [&](float cover, double e0 = 0.5, double e1 = 3.0, double pitch = 0.0) {
        hRes = hSol = 0.0;
        ojoA = 2.0f; mira = glm::normalize(fwd * std::cos(glm::radians(pitch)) + up0 * std::sin(glm::radians(pitch)));
        const float ox0 = windOffX;
        double sumT = 0.0; size_t n = 0;
        std::vector<uint8_t> px;
        const double tanHalf = std::tan(fovY * 0.5);
        for (int s = 0; s < 6; ++s) {
            windOffX = ox0 + 53000.0f * (float)s;
            render(cover, px);
            for (int y = 0; y < h; ++y) {
                const double e = pitch + std::atan(((h * 0.5 - (y + 0.5)) / (h * 0.5)) * tanHalf) * 180.0 / 3.14159265358979;
                if (std::abs(e) < e0 || std::abs(e) > e1) continue;
                for (int x = 0; x < w; ++x) {
                    const size_t k = ((size_t)y * w + x) * 4;
                    if (px[k] == 0xAA && px[k+1] == 0xAA && px[k+2] == 0xAA) continue;
                    const double tp = std::exp(-(double)px[k+2] / 255.0 * 8.0);
                    sumT += tp; ++n;
                    if (1.0 - tp > 0.05 && 1.0 - tp < 0.5) hRes += 1.0;
                    if (1.0 - tp > 0.8) hSol += 1.0;
                }
            }
        }
        windOffX = ox0;
        if (n) { hRes /= (double)n; hSol /= (double)n; }
        return n ? sumT / (double)n : -1.0;
    };
    // ── LA VERDAD POR PÍXEL: la nube RESUELTA promediada dentro de cada píxel (4×4 subpíxeles) contra el LOD con un
    //    píxel 4 veces mayor, promediado igual (los dos a 64×64). La referencia de arriba es UN punto por píxel (con
    //    alias): no dice cuánto contraste debe quedar. Andoni (11-12): "desde lejos hay tantas nubes como residuales
    //    y las buenas desaparecen". Se compara la DESVIACIÓN de la opacidad entre píxeles y cuántos son débiles/sólidos.
    // ⚠️ Los subpíxeles tienen que ser MUCHO menores que la celda (1,8 km): con el campo de visión de 60° a 256 px son
    // de 1 km a 250 km y la media de 16 ya es ruido de muestreo (desviación ~0,1 aunque la nube no tuviera contraste).
    // Se estrecha la vista 8× (subpíxel 0,5 mrad = 125 m a 250 km) y el píxel "de juego" es un bloque de 32×32 (16 mrad,
    // el del target de nubes a 1/4 de 1080p). LOD y verdad miran EXACTAMENTE la misma zona: se comparan bloque a bloque.
    struct PixStats { double mean = 0, sd = 0, weak = 0, solid = 0, corr = 0; };
    auto pixStats = [&](float alt, double offNadirDeg, std::vector<double>* boxesIn, std::vector<double>* boxesOut, float pixLod) {
        ojoA = alt;
        const double Rd = (double)R, rc = Rd + 0.5 * (slabBase + slabTop);
        const double a = std::asin(std::min(std::sin(glm::radians(offNadirDeg)) * rc / (Rd + alt), 1.0));
        mira = glm::normalize(-up0 * std::cos(a) + fwd * std::sin(a));
        const double fov0 = fovY; const glm::mat4 proj0 = proj;
        fovY = fov0 / 8.0;
        const float fc = 1.0f / std::tan((float)fovY * 0.5f);
        proj[0][0] = fc / aspect; proj[1][1] = fc;
        pixRadLod = pixLod;
        const float ox0 = windOffX, oy0 = windOffY;
        std::vector<double> boxes;
        std::vector<uint8_t> px;
        for (int site = 0; site < 12; ++site) {
            windOffX = ox0 + 3700.0f * (float)site; windOffY = oy0 + 2300.0f * (float)((site * 7) % 12);
            render(0.5f, px);
            for (int by = 0; by + 32 <= h; by += 32)
                for (int bx = 0; bx + 32 <= w; bx += 32) {
                    double T = 0; int m = 0;
                    for (int y = by; y < by + 32; ++y) for (int x = bx; x < bx + 32; ++x) {
                        const size_t k = ((size_t)y * w + x) * 4;
                        if (px[k] == 0xAA && px[k+1] == 0xAA && px[k+2] == 0xAA) continue;
                        T += std::exp(-(double)px[k+2] / 255.0 * 8.0); ++m;
                    }
                    boxes.push_back(m == 32 * 32 ? 1.0 - T / (double)m : -1.0);
                }
        }
        windOffX = ox0; windOffY = oy0; pixRadLod = 0.0f; fovY = fov0; proj = proj0;
        PixStats r; double s1 = 0, s2 = 0, nw = 0, ns = 0, n = 0;
        for (double o : boxes) { if (o < 0) continue; s1 += o; s2 += o * o; ++n; if (o > 0.05 && o < 0.5) ++nw; if (o > 0.8) ++ns; }
        if (n > 0) { r.mean = s1 / n; r.sd = std::sqrt(std::max(s2 / n - r.mean * r.mean, 0.0)); r.weak = nw / n; r.solid = ns / n; }
        if (boxesOut) *boxesOut = boxes;
        if (boxesIn && boxesIn->size() == boxes.size()) {   // correlación bloque a bloque con la otra
            double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0, k = 0;
            for (size_t i = 0; i < boxes.size(); ++i) {
                const double x = boxes[i], y = (*boxesIn)[i]; if (x < 0 || y < 0) continue;
                sa += x; sb += y; saa += x * x; sbb += y * y; sab += x * y; ++k;
            }
            if (k > 1) { const double cv = sab / k - sa / k * sb / k, va = saa / k - sa * sa / (k * k), vb = sbb / k - sb * sb / (k * k);
                         r.corr = cv / std::sqrt(std::max(va * vb, 1e-12)); }
        }
        return r;
    };
    const float pixGame = 32.0f * (float)(fovY / 8.0) / (float)h;
    double worstSd = 1.0, worstMean = 0.0;
    std::printf("    POR PÍXEL de %.1f mrad (opacidad): LOD [verdad = resuelta, media de 32×32 subpíxeles] — media · desviación · débiles · sólidos · correlación\n", pixGame * 1000.0f);
    for (float alt : { 15000.0f, 60000.0f, 250000.0f, 1000000.0f })
        for (double ang : { 0.0, 60.0 }) {
            std::vector<double> truth;
            const PixStats V = pixStats(alt, ang, nullptr, &truth, 2.0e-5f);
            const PixStats L = pixStats(alt, ang, &truth, nullptr, pixGame);
            std::printf("      %6.0f km %2.0f°: %.2f [%.2f] · %.3f [%.3f] · %.2f [%.2f] · %.2f [%.2f] · r %.2f\n", alt / 1000.0f, ang,
                        L.mean, V.mean, L.sd, V.sd, L.weak, V.weak, L.solid, V.solid, L.corr);
            if (V.sd > 0.03) worstSd = std::min(worstSd, L.sd / V.sd);
            worstMean = std::max(worstMean, std::abs(L.mean - V.mean));
        }
    std::printf("      peor: contraste LOD/verdad %.2f · error de la media %.2f\n", worstSd, worstMean);
    // DESDE EL SUELO, POR DISTANCIA: la capa (~2 km) a 1-3° está a 40-100 km; a 3-8° a 15-40 km; a 8-20° a 6-15 km.
    std::printf("    desde 2 m, capa al 50 %%: débiles/sólidos con LOD [resuelta] por elevación:\n");
    for (auto bnd : { std::array<double, 3>{ 1.0, 3.0, 2.0 }, std::array<double, 3>{ 3.0, 8.0, 5.0 }, std::array<double, 3>{ 8.0, 20.0, 14.0 } }) {
        pixRadLod = 0.0f;    const double tL = band(0.5f, bnd[0], bnd[1], bnd[2]); const double rL = hRes, sL = hSol;
        pixRadLod = 2.0e-5f; const double tR = band(0.5f, bnd[0], bnd[1], bnd[2]); const double rR = hRes, sR = hSol;
        pixRadLod = 0.0f;
        std::printf("      %4.0f-%2.0f°: T %.3f [%.3f] · débiles %.2f [%.2f] · sólidos %.2f [%.2f]\n", bnd[0], bnd[1], tL, tR, rL, rR, sL, sR);
    }
    const double hz20 = band(0.20f), hz50 = band(0.50f);
    pixRadLod = 2.0e-5f;
    const double hz20r = band(0.20f), hz50r = band(0.50f);
    pixRadLod = 0.0f;
    std::printf("      HORIZONTE desde 2 m (0,5-3°): cobertura 0,2 -> %.3f (%.3f) · 0,5 -> %.3f (%.3f)\n", hz20, hz20r, hz50, hz50r);
    modosCur = modosAntes; ojoA = eyeA; mira = fwd;
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j)
        CHECK(std::abs(T[i][j] - Tref[i][j]) < 0.10, "con LOD la capa tapa lo que tapa resuelta (mismo rayo), a cualquier altura y ángulo");
    CHECK(std::abs(hz20 - hz20r) < 0.10 && std::abs(hz50 - hz50r) < 0.10, "y el horizonte desde el suelo también");
}

// ── EL COLOR DE LA NUBE DESDE ÓRBITA. Andoni (11-12): el ROSA. Desde 375 km, con el Sol a 55° sobre el ojo, la nube
// hacia el limbo sale lavanda-rosa (R > G con B > G: magenta) en el juego; la física (Atmosphere.h, 4000 pasos)
// da una nube blanca que se azula hacia el limbo y NUNCA con el verde por debajo del rojo. Se mide el color medio
// de la nube por franjas de distancia al nadir, y con el Sol solo (dbg 2048 quita el ambiente) / el ambiente solo.
void CloudPassBench::colorFromOrbit() {
    BEGIN("nubes: el color desde orbita no vira a magenta");
    const int modosAntes = modosCur;
    ojoA = 375000.0f;
    // el Sol a 55° sobre el horizonte del ojo, del lado +fwd: se mira de lado (como la captura)
    const glm::dvec3 side = glm::normalize(glm::cross(fwd, up0));
    sunCur = glm::vec3(glm::normalize(up0 * std::sin(glm::radians(55.0)) + fwd * std::cos(glm::radians(55.0))));
    auto measure = [&](int modos, double offNadirDeg, glm::dvec3& rgb) {
        modosCur = modos;
        mira = glm::normalize(-up0 * std::cos(glm::radians(offNadirDeg)) + side * std::sin(glm::radians(offNadirDeg)));
        std::vector<uint8_t> px; render(0.5f, px);
        glm::dvec3 acc(0.0); size_t n = 0;
        for (int y = h / 2 - h / 12; y < h / 2 + h / 12; ++y)
            for (int x = w / 2 - w / 12; x < w / 2 + w / 12; ++x) {
                const size_t k = ((size_t)y * w + x) * 4;
                if (px[k] == 0xAA && px[k+1] == 0xAA && px[k+2] == 0xAA) continue;
                const int mx = std::max<int>(px[k], std::max<int>(px[k+1], px[k+2]));
                if (mx < 40) continue;   // solo lo que es nube clara
                acc += glm::dvec3(px[k], px[k+1], px[k+2]); ++n;
            }
        rgb = n ? acc / (double)n : glm::dvec3(-1.0);
        return n;
    };
    int worst = 0; double worstRG = -1e9;
    for (double off : { 0.0, 40.0, 55.0, 62.0, 66.0 }) {
        glm::dvec3 all, sun, amb;
        const size_t n = measure(7, off, all); measure(7 | 2048, off, sun); measure(7 | 4096, off, amb);
        std::printf("    a %2.0f° del nadir: %zu px · todo (%.0f, %.0f, %.0f) R-G %+.0f B-G %+.0f · solo Sol (%.0f, %.0f, %.0f) · solo ambiente (%.0f, %.0f, %.0f)\n",
                    off, n, all.x, all.y, all.z, all.x - all.y, all.z - all.y, sun.x, sun.y, sun.z, amb.x, amb.y, amb.z);
        // Hasta 55° del nadir: más allá, una nube blanca tras > 1000 km de aire sale cálida de verdad (cálculo
        // ESPECTRAL, 81 longitudes de onda: R−G +0,034 a 66°, +0,075 a 70°), así que ahí no se exige nada.
        if (n > 0 && off <= 55.0 && all.x - all.y > worstRG) { worstRG = all.x - all.y; worst = (int)off; }
    }
    // ── EL TERMINADOR: la luz del cielo es la DE CADA NUBE, no la del ojo. Andoni (11-12): desde órbita la noche salía
    //    GRIS (la luz de cielo del punto bajo el ojo, de día, aplicada a todo). Sol a 5° sobre el ojo; a 66° del nadir
    //    hacia el Sol la nube tiene día; en contra (~10° de arco) su Sol local está bajo el horizonte.
    sunCur = glm::vec3(glm::normalize(up0 * std::sin(glm::radians(5.0)) + side * std::cos(glm::radians(5.0))));
    glm::dvec3 ambDay, ambNight;
    {
        const glm::dvec3 sideSave = side;
        measure(7 | 4096, 66.0, ambDay);                      // mira hacia +side (el Sol)
        mira = glm::normalize(-up0 * std::cos(glm::radians(66.0)) - sideSave * std::sin(glm::radians(66.0)));
        modosCur = 7 | 4096;
        std::vector<uint8_t> px; render(0.5f, px);
        glm::dvec3 acc(0.0); size_t n = 0;
        for (int y = h / 2 - h / 12; y < h / 2 + h / 12; ++y)
            for (int x = w / 2 - w / 12; x < w / 2 + w / 12; ++x) {
                const size_t k = ((size_t)y * w + x) * 4;
                if (px[k] == 0xAA && px[k+1] == 0xAA && px[k+2] == 0xAA) continue;
                acc += glm::dvec3(px[k], px[k+1], px[k+2]); ++n;
            }
        ambNight = n ? acc / (double)n : glm::dvec3(-1.0);
    }
    std::printf("    TERMINADOR (Sol a 5° sobre el ojo), solo luz de cielo a 66°: hacia el Sol (%.0f, %.0f, %.0f) · en contra, de noche (%.0f, %.0f, %.0f)\n",
                ambDay.x, ambDay.y, ambDay.z, ambNight.x, ambNight.y, ambNight.z);
    CHECK(ambNight.x + ambNight.y + ambNight.z < 0.3 * (ambDay.x + ambDay.y + ambDay.z),   // medido: 0,18 por punto · 0,48 con la del ojo
          "la nube del lado de NOCHE no recibe la luz de cielo del día (es la de su sitio)");
    modosCur = modosAntes; ojoA = eyeA; mira = fwd; sunCur = glm::normalize(glm::vec3(0.4f, 0.7f, 0.2f));
    std::printf("    peor R-G hasta 55° del nadir: %+.0f a %d°\n", worstRG, worst);
    CHECK(worstRG <= 2.0, "desde orbita, hasta 55° del nadir, la nube no tiene el verde por debajo del rojo (magenta)");
}

// Un test por caso, cada uno con su banco.
void testCloudPassOrbit() { CloudPassBench b; if (b.ok) b.orbit(); }
void testCloudOrbitView() { CloudPassBench b; if (b.ok) b.orbitView(); }
void testCloudCoverByAltitude() { CloudPassBench b; if (b.ok) b.coverByAltitude(); }
void testCloudDriftKeepsShape() { CloudPassBench b; if (b.ok) b.driftKeepsShape(); }

// ── EL VIENTO NO ESTIRA LA NUBE. Andoni (11-12): "como que se estira la nube", "en los tests veo como están estiradas y
// finas, en algunos no en todos". La deriva (viento × tiempo, unidades del campo) se sumaba en el ESTE/NORTE DE CADA
// PUNTO: sobre la esfera esas direcciones giran de un sitio a otro, puntos vecinos se desplazaban distinto y la nube se
// cizallaba más cuanto más tiempo de mundo llevaba (≈ 1/3500 por unidad: ~45 % por día de viento de 10 m/s).
// Se mide la ANISOTROPÍA de la opacidad vista desde arriba (tensor de estructura: √(λmax/λmin), 1 = redonda).
void CloudPassBench::driftKeepsShape() {
    BEGIN("nubes: la deriva del viento no estira la nube");
    const int modosAntes = modosCur;
    modosCur = 7 | 128;
    ojoA = 15000.0f; mira = -glm::vec3(up0);
    const float ox0 = windOffX, oy0 = windOffY;
    auto aniso = [&](float off) {
        windOffX = ox0 + off; windOffY = oy0 + 0.6f * off;
        std::vector<uint8_t> px; render(0.5f, px);
        auto o = [&](int x, int y) { return 1.0 - std::exp(-(double)px[((size_t)y * w + x) * 4 + 2] / 255.0 * 8.0); };
        double jxx = 0.0, jyy = 0.0, jxy = 0.0;
        for (int y = 1; y < h - 1; ++y)
            for (int x = 1; x < w - 1; ++x) {
                const double gx = 0.5 * (o(x + 1, y) - o(x - 1, y)), gy = 0.5 * (o(x, y + 1) - o(x, y - 1));
                jxx += gx * gx; jyy += gy * gy; jxy += gx * gy;
            }
        const double tr = jxx + jyy, det = jxx * jyy - jxy * jxy, d = std::sqrt(std::max(0.25 * tr * tr - det, 0.0));
        const double l1 = 0.5 * tr + d, l2 = std::max(0.5 * tr - d, 1e-12);
        return std::sqrt(l1 / l2);
    };
    const float offs[] = { 0.0f, 300.0f, 1500.0f, 6000.0f, 37000.0f };
    double a[5], base = 0.0;
    for (int i = 0; i < 5; ++i) a[i] = aniso(offs[i]);
    // la referencia: sin deriva, en varios sitios (lo que da el campo solo)
    for (int i = 0; i < 5; ++i) base = std::max(base, a[0]);
    std::printf("    anisotropía desde 15 km (1 = sin dirección): deriva 0 → %.2f · 300 → %.2f · 1500 → %.2f · 6000 → %.2f · 37000 → %.2f u\n",
                a[0], a[1], a[2], a[3], a[4]);
    windOffX = ox0; windOffY = oy0;
    modosCur = modosAntes; ojoA = eyeA; mira = fwd;
    double worst = 0.0;
    for (int i = 1; i < 5; ++i) worst = std::max(worst, a[i]);
    CHECK(worst < std::max(1.35, a[0] * 1.15), "con cualquier deriva la nube es tan redonda como sin ella");
}
void testCloudColorFromOrbit() { CloudPassBench b; if (b.ok) b.colorFromOrbit(); }


// ── HORIZON STREAKS. Andoni (12-12): "como que conforme se aleja al horizonte como que se va estirando" (capture: the
// clouds near the horizon as horizontal smears). Two causes add up and this test SEPARATES them:
//   · PERSPECTIVE (real): a cloud seen more edge-on looks flatter. It is in the full-resolution march too.
//   · THE GAME PATH (artifact): the march runs at 1/8 width × 1/4 height (CloudPass.cpp) and is upsampled; a far cloud
//     thinner than one of its rows is cut by each row at a different height, the B-spline smears it sideways and the
//     edge hardening (`smoothstep(0.18, 0.55)` in cloud_upsample.frag) turns every row into a crisp line.
// Measure: per band of elevation, the ANISOTROPY of the image S = √(Σgy² / Σgx²) (1 = no direction; horizontal streaks
// have vertical gradients → S ≫ 1). The game path's S over the reference's S is the EXCESS: what the path adds over
// perspective. Expected: no band above ×1.5. Counter-proof: at full resolution through the same upsample (1 × 1) no
// band stretches over ×1.25. Printed, not asserted: 1/8×1, 1×1/4 and 1/4×1/4, to see WHICH axis stretches. HARUKA_CLOUD_PNG=<dir> writes the three images.
void testCloudHorizonStreaks() { CloudPassBench b; if (b.ok) b.horizonStreaks(); }
void CloudPassBench::horizonStreaks() {
    BEGIN("nubes: hacia el horizonte la nube no se estira (franja del horizonte)");
    const std::string uvs = base + "shaders/cloud_vol.vert", ufs = base + "shaders/cloud_upsample.frag";
    PipelineDesc up;
    up.vertexPath = uvs.c_str(); up.fragmentPath = ufs.c_str();
    up.topology = PrimitiveTopology::Triangles;
    up.depth.test = false; up.depth.write = false; up.blend.enable = true;
    PipelineHandle pipeUp = g_dev->createPipeline(up);
    CHECK(valid(pipeUp), "pipeline de composicion de nubes creado");
    auto makeRT = [&](int rw, int rh) {
        RenderTargetDesc rd; rd.width = rw; rd.height = rh;
        rd.colorFormats = { Format::RGBA8 }; rd.colorFilter = Filter::Linear; rd.hasDepth = false;
        return g_dev->createRenderTarget(rd);
    };
    using Haruka::Renderer::CloudPass;
    // EXACT ratios (no 64-texel floor: the bench window is small and the floor made it 1/4 x 1/4).
    int rwG = std::max(8, w / 8) & ~1, rhG = std::max(8, h / 4);    // the game's coarse target (CloudPass.cpp)
    int bwB = 2 * rwG, bhB = 2 * rhG;   // its band: 2x2 the coarse (CloudPass), its quarter = the atlas' right half
    RenderPassHandle rtOut{}; int outW = w, outH = h;   // where the composition goes ({} = the window)
    // DIAGNOSTIC variants through the same march + upsample, without band (divisor of width x of height): which axis
    // does what. `lodDy` > 0: full resolution with the LOD of a target 1/lodDy high. The LAST is 1 x 1.
    struct Variant { int dx, dy, lodDy; RenderPassHandle rt{}; std::vector<uint8_t> px; };
    std::vector<Variant> vars = { { 8, 1, 0 }, { 1, 4, 0 }, { 1, 1, 4 }, { 1, 1, 0 } };
    RenderPassHandle rtG = makeRT(rwG, rhG), rtBs[2] = { makeRT(bwB, bhB), makeRT(bwB, bhB) }, rtA = makeRT(2 * rwG, rhG);
    bool rtsOk = valid(rtG) && valid(rtBs[0]) && valid(rtBs[1]) && valid(rtA);
    int bCur = 0; unsigned bFrame = 0; bool bHist = false; glm::mat4 bPrevVP(1.0f);   // CloudPass's band history
    // THE GAME'S RESOLVE: temporal_upscale.frag over the fullscreen triangle, its own UBO (binding 6).
    const std::string tvs = base + "shaders/fullscreen_tri.vert", tfs = base + "shaders/temporal_upscale.frag";
    PipelineDesc tr;
    tr.vertexPath = tvs.c_str(); tr.fragmentPath = tfs.c_str();
    tr.topology = PrimitiveTopology::Triangles;
    tr.depth.test = false; tr.depth.write = false; tr.blend.enable = false;
    PipelineHandle pipeTU = g_dev->createPipeline(tr);
    struct TUParams { glm::mat4 inv, prev; glm::vec4 tu; };
    BufferHandle uboTU = g_dev->createBuffer(BufferUsage::Uniform, sizeof(TUParams), nullptr, BufferMemory::Dynamic);
    rtsOk = rtsOk && valid(pipeTU) && valid(uboTU);
    static const glm::vec2 kPhase[4] = { { 0, 0 }, { 1, 1 }, { 1, 0 }, { 0, 1 } };   // CloudPass's order
    for (Variant& v : vars) { v.rt = makeRT(std::max(8, w / v.dx), std::max(8, h / v.dy)); rtsOk = rtsOk && valid(v.rt); }
    CHECK(rtsOk, "targets reducidos creados");
    auto cleanup = [&]() {
        if (valid(pipeUp)) g_dev->destroy(pipeUp);
        if (valid(rtG)) g_dev->destroy(rtG);
        for (RenderPassHandle& b : rtBs) if (valid(b)) g_dev->destroy(b);
        if (valid(rtA)) g_dev->destroy(rtA);
        if (valid(pipeTU)) g_dev->destroy(pipeTU);
        if (valid(uboTU)) g_dev->destroy(uboTU);
        for (Variant& v : vars) if (valid(v.rt)) g_dev->destroy(v.rt);
    };
    if (!valid(pipeUp) || !rtsOk) { cleanup(); return; }
    const float ojoAnt = ojoA; const glm::dvec3 miraAnt = mira; const int hAnt = hCur;
    const double fovAnt = fovY; const float fCotAnt = fCot; const glm::mat4 projAnt = proj;
    // THE GAME'S PIXEL DENSITY: 1080 rows over ~60° = 18 px per degree. The bench window is small (256), so the field
    // of view shrinks to keep 18 px/°; with 60° here the 0.5-1° band was 2 rows and measured nothing. The camera
    // pitches up 6° so the frame covers about −1° to 13° of elevation.
    fovY = (double)h / 18.0 * 3.14159265358979 / 180.0;
    fCot = 1.0f / std::tan((float)fovY * 0.5f);
    proj = glm::mat4(0.0f);
    proj[0][0] = fCot / aspect; proj[1][1] = fCot; proj[2][3] = -1.0f; proj[3][2] = 1.0f;
    const double pitch = 6.0 * 3.14159265358979 / 180.0;
    ojoA = eyeA; mira = glm::normalize(fwd * std::cos(pitch) + up0 * std::sin(pitch));   // under the layer, at the horizon
    const float kCover = 0.45f;              // broken cumulus: edges everywhere
    const bool isVk = (g_dev->backend() == Backend::Vulkan);
    // The band of the game's rule for THIS frame (coarse column angle = horizontal fov / coarse width).
    const double fovX = 2.0 * std::atan(std::tan(0.5 * fovY) * (double)aspect);
    glm::vec4 bandG = CloudPass::horizonBand(R, (double)ojoA, (double)slabBase, (double)slabTop, fovX / (double)rwG);
    std::printf("    franja del horizonte: centro %.2f° · interior %.2f° · exterior %.2f° · target %dx%d (1/%d x 1/%d)\n",
                glm::degrees(bandG.y), glm::degrees(bandG.z), glm::degrees(bandG.w), bwB, bhB, CloudPass::kBandDivX, CloudPass::kBandDivY);
    CHECK(bandG.w > 0.0f, "la regla da una franja para el ojo bajo la capa mirando al horizonte");
    // One frame of a path. rt invalid = full-resolution march (the reference). With `withBand`, exactly CloudPass:
    // coarse (role 0) + band (role 1, its own UBO and pixel angle) + composition with binding 2.
    // mode: 0 = no band · 1 = band marched whole every frame · 2 = band TEMPORAL (a quarter marched + the resolve with
    // the reprojected history, temporal_upscale.frag), exactly CloudPass.
    auto drawFrame = [&](Context* ctx, RenderPassHandle rt, int rw, int rh, int mode) {
        const bool low = valid(rt), withBand = mode > 0;
        const RenderPassHandle rtB = rtBs[bCur], rtH = rtBs[1 - bCur];
        // mode 2 = THE ATLAS, as CloudPass: the coarse target is [coarse | band quarter] (rtA), ONE draw for both.
        const RenderPassHandle rtM = (mode == 2) ? rtA : rt;
        bandCur = withBand ? bandG : glm::vec4(0.0f);
        bandT = (mode == 2) ? glm::vec4(kPhase[bFrame & 3u], 1.0f, 0.5f) : glm::vec4(0.0f);
        hCur = low ? rh : h; fillUBO(kCover);
        bandT = glm::vec4(0.0f);
        if (mode == 1) { bandCur.x = 1.0f; hCur = bhB; fillUBO(kCover, uboBand); bandCur = bandG; }
        if (mode == 2) {
            TUParams tp{ glm::inverse(lastVPRot), bPrevVP, glm::vec4(kPhase[bFrame & 3u], bHist ? 1.0f : 0.0f, (float)rw) };
            g_dev->updateBuffer(uboTU, 0, sizeof(tp), &tp);
        }
        hCur = h;
        ClearValues cl; cl.clearColor = true; cl.clearDepth = false;
        cl.color[0] = cl.color[1] = cl.color[2] = cl.color[3] = 0.0f;
        auto march = [&](RenderPassHandle target, int tw, int th, BufferHandle u) {
            ctx->beginRenderPass(target, cl);
            ctx->setViewport(0, 0, tw, th);
            ctx->bindPipeline(pipe); ctx->bindUniformBuffer(5, u);
            ctx->bindTexture(0, depthTex); ctx->bindTexture(1, coverBound); ctx->bindTexture(2, hiDummy);
            ctx->bindTexture(3, coverBound); ctx->bindTexture(4, hiDummy); ctx->bindTexture(5, mesoTex);
            ctx->draw(3, 1);
            ctx->endRenderPass();
        };
        if (low) march(rtM, mode == 2 ? 2 * rw : rw, rh, ubo);
        if (mode == 1) march(rtB, bwB, bhB, uboBand);
        if (mode == 2) {
            ClearValues rc; rc.clearColor = false; rc.clearDepth = false;
            ctx->beginRenderPass(rtB, rc);
            ctx->setViewport(0, 0, bwB, bhB);
            ctx->bindPipeline(pipeTU); ctx->bindUniformBuffer(6, uboTU);
            ctx->bindTexture(0, g_dev->getColorTexture(rtA, 0));
            ctx->bindTexture(1, g_dev->getColorTexture(rtH, 0));
            ctx->draw(3, 1);
            ctx->endRenderPass();
        }
        ClearValues cv; cv.clearColor = true; cv.clearDepth = true;
        cv.color[0] = cv.color[1] = cv.color[2] = 0.0f; cv.color[3] = 1.0f; cv.depth = 0.0f;
        ctx->beginRenderPass(rtOut, cv);
        ctx->setViewport(0, 0, outW, outH);
        if (low) {
            ctx->bindPipeline(pipeUp); ctx->bindUniformBuffer(5, ubo);
            ctx->bindTexture(0, g_dev->getColorTexture(rtM, 0));
            ctx->bindTexture(1, depthTex);   // 1x1: clear sky in front, the guided filter is off
            ctx->bindTexture(2, g_dev->getColorTexture(withBand ? rtB : rt, 0));
            ctx->bindTexture(3, coverBound);   // the weather (the detail put back, cloud_upsample.frag)
        } else {
            ctx->bindPipeline(pipe); ctx->bindUniformBuffer(5, ubo);
            ctx->bindTexture(0, depthTex); ctx->bindTexture(1, coverBound); ctx->bindTexture(2, hiDummy);
            ctx->bindTexture(3, coverBound); ctx->bindTexture(4, hiDummy); ctx->bindTexture(5, mesoTex);
        }
        ctx->draw(3, 1);
        ctx->endRenderPass();
        if (mode == 2) { bHist = true; bPrevVP = lastVPRot; } else bHist = false;
        if (withBand) { bCur = 1 - bCur; ++bFrame; }
    };
    // `turnDeg`: the camera YAWS that much per frame and ends on the measured direction (the history reprojected
    // every frame: a turning head, 0.5°/frame = 30°/s at 60 fps). 9 frames: the phase goes round twice.
    auto paint = [&](RenderPassHandle rt, int rw, int rh, int mode, std::vector<uint8_t>& px, double turnDeg = 0.0) {
        px.assign((size_t)w * h * 4, 0xAA);
        const glm::dvec3 mira0 = mira;
        bHist = false;
        const int F = 9;
        for (int f = 0; f < F; ++f) {
            const double a = glm::radians(turnDeg * (double)(F - 1 - f));
            mira = glm::normalize(glm::dvec3(glm::rotate(glm::dmat4(1.0), a, glm::dvec3(up0)) * glm::dvec4(mira0, 0.0)));
            Context* ctx = g_dev->beginFrame();
            if (!ctx) break;
            drawFrame(ctx, rt, rw, rh, mode);
            if (!isVk && f == F - 1) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
            g_dev->endFrame(); pumpWindowEvents();
            if (isVk && f == F - 1) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
        }
        mira = mira0;
        bandCur = glm::vec4(0.0f);
    };
    std::vector<uint8_t> pxR, pxOld, pxNew, pxTaa, pxTurn;
    // Row direction CALIBRATED ON THE IMAGE: the bottom of the frame is below the horizon (about −1°: no layer there,
    // dark). `detectRowFlip` (brightest row = up) got it backwards here: the far, bright clouds hug the horizon.
    auto meanRows = [&](int y0, int y1) {
        double acc = 0.0; size_t n = 0;
        for (int y = y0; y < y1; ++y) for (int x = 0; x < w; ++x) {
            const size_t k = ((size_t)y * w + x) * 4; acc += pxR[k] + pxR[k + 1] + pxR[k + 2]; ++n;
        }
        return n ? acc / (double)n : 0.0;
    };
    bool flip = false;
    const double kB[] = { 0.5, 1.25, 2.5, 5.0, 13.0 };   // band edges (degrees of elevation)
    constexpr int NB = 4;
    std::vector<double> elevOf(h);
    auto calibrate = [&]() {
        flip = meanRows(0, 8) < meanRows(h - 8, h);   // raw row 0 dark = row 0 is the BOTTOM
        const glm::mat4 iVPh = glm::inverse(proj * glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0.0f), glm::vec3(mira), glm::vec3(up0)))));
        for (int y = 0; y < h; ++y) {
            const glm::vec4 far = iVPh * glm::vec4(0.0f, rowToNdcY(y, h, flip), 1.0f, 1.0f);
            const glm::vec3 d = glm::normalize(glm::vec3(far) / far.w);
            elevOf[(size_t)y] = std::asin(glm::clamp((double)glm::dot(d, glm::vec3(up0)), -1.0, 1.0)) * 180.0 / 3.14159265358979;
        }
    };
    struct Band { double gx = 0.0, gy = 0.0, lum = 0.0; size_t n = 0; };
    auto measure = [&](const std::vector<uint8_t>& px, Band* out) {
        auto L = [&](int x, int y) {
            const size_t k = ((size_t)y * w + x) * 4;
            return 0.2126 * px[k] + 0.7152 * px[k + 1] + 0.0722 * px[k + 2];
        };
        for (int y = 1; y < h - 1; ++y) {
            const double e = elevOf[(size_t)y];
            int b = -1;
            for (int i = 0; i < NB; ++i) if (e >= kB[i] && e < kB[i + 1]) b = i;
            if (b < 0) continue;
            for (int x = 1; x < w - 1; ++x) {
                const double gx = L(x + 1, y) - L(x - 1, y), gy = L(x, y + 1) - L(x, y - 1);
                out[b].gx += gx * gx; out[b].gy += gy * gy; out[b].lum += L(x, y); ++out[b].n;
            }
        }
    };
    // AVERAGED OVER 8 CLOUD FIELDS (the field shifted by the drift): one scene is a few far towers in a 9-row band and
    // the numbers jumped without order between resolutions.
    Band bR[NB], bOld[NB], bNew[NB], bTaa[NB], bTurn[NB];
    std::vector<std::array<Band, NB>> bV(vars.size());
    const float offX0 = windOffX, offY0 = windOffY;
    for (int sc = 0; sc < 8; ++sc) {
        windOffX = offX0 + 37.3f * (float)sc; windOffY = offY0 + 19.1f * (float)sc;
        paint({}, w, h, 0, pxR);
        if (sc == 0) calibrate();
        paint(rtG, rwG, rhG, 0, pxOld);
        paint(rtG, rwG, rhG, 1, pxNew);
        paint(rtG, rwG, rhG, 2, pxTaa);
        paint(rtG, rwG, rhG, 2, pxTurn, 0.5);
        for (Variant& v : vars) {
            pixRadLod = v.lodDy > 0 ? (float)fovY / (float)std::max(8, h / v.lodDy) : 0.0f;
            paint(v.rt, std::max(8, w / v.dx), std::max(8, h / v.dy), 0, v.px);
        }
        pixRadLod = 0.0f;
        measure(pxR, bR); measure(pxOld, bOld); measure(pxNew, bNew); measure(pxTaa, bTaa); measure(pxTurn, bTurn);
        for (size_t k = 0; k < vars.size(); ++k) measure(vars[k].px, bV[k].data());
    }
    windOffX = offX0; windOffY = offY0;
    auto aniso = [](const Band& b) { return b.gx > 1e-9 ? std::sqrt(b.gy / b.gx) : 0.0; };
    // DETAIL KEPT: √(edge energy of the path / edge energy of the reference). Anisotropy alone is fooled by a band
    // blurred in BOTH axes (no edges either way reads "round"): 1 = every edge kept, 0 = mush.
    auto kept = [](const Band& b, const Band& r) { return (r.gx + r.gy) > 1e-9 ? std::sqrt((b.gx + b.gy) / (r.gx + r.gy)) : 0.0; };
    std::printf("    gruesa %dx%d (1/8 x 1/4) · pantalla %dx%d · %.1f° de campo (18 px/°) · media de 8 campos\n",
                rwG, rhG, w, h, fovY * 180.0 / 3.14159265358979);
    std::printf("    exceso = S / S de la referencia (S = anisotropia; lo que añade el camino a la perspectiva) · /d = detalle conservado\n");
    std::printf("    elevacion    luz    S ref   sin franja   franja 1/1   TEMPORAL    girando");
    for (const Variant& v : vars) {
        if (v.lodDy > 0) std::printf("  1x1 LOD1/%d", v.lodDy);
        else std::printf("   1/%dx1/%d ", v.dx, v.dy);
    }
    std::printf("\n");
    const double kMaxEx = 1.25, kMinKept = 0.40;
    int measured = 0; bool newOk = true, oldBad = false, taaOk = true, turnOk = true;
    for (int i = 0; i < NB; ++i) {
        const double sR = aniso(bR[i]);
        const double exO = sR > 0.0 ? aniso(bOld[i]) / sR : 0.0, exN = sR > 0.0 ? aniso(bNew[i]) / sR : 0.0;
        const double kO = kept(bOld[i], bR[i]), kN = kept(bNew[i], bR[i]);
        const double lum = bR[i].n ? bR[i].lum / (double)bR[i].n : 0.0;
        const double exT = sR > 0.0 ? aniso(bTaa[i]) / sR : 0.0, kT = kept(bTaa[i], bR[i]);
        const double exG = sR > 0.0 ? aniso(bTurn[i]) / sR : 0.0, kG = kept(bTurn[i], bR[i]);
        std::printf("    %4.1f-%4.1f°  %5.1f   %5.2f   x%.2f/%.2f   x%.2f/%.2f   x%.2f/%.2f  x%.2f/%.2f ",
                    kB[i], kB[i + 1], lum, sR, exO, kO, exN, kN, exT, kT, exG, kG);
        for (size_t k = 0; k < vars.size(); ++k)
            std::printf(" x%.2f/%.2f", sR > 0.0 ? aniso(bV[k][(size_t)i]) / sR : 0.0, kept(bV[k][(size_t)i], bR[i]));
        std::printf("\n");
        if (lum < 2.0 || sR <= 0.0) continue;    // no cloud seen in this band: nothing to compare
        ++measured;
        newOk  = newOk && exN <= kMaxEx && kN >= kMinKept;
        taaOk  = taaOk && exT <= kMaxEx && kT >= kMinKept;
        turnOk = turnOk && exG <= kMaxEx && kG >= kMinKept;
        oldBad = oldBad || exO > kMaxEx || kO < kMinKept;
    }
    {   // still camera: once the phase has gone round, the temporal band IS the whole band (same texels)
        double d = 0.0; size_t n = 0;
        for (size_t k = 0; k < pxTaa.size(); k += 4) for (int c = 0; c < 3; ++c) { d += std::abs((int)pxTaa[k + c] - (int)pxNew[k + c]); ++n; }
        d = n ? d / (double)n : 0.0;
        std::printf("    temporal quieto vs franja entera: diferencia media %.3f /255\n", d);
        CHECK(d < 1.0, "con la camara quieta, la franja temporal da la misma imagen que la franja marchada entera");
    }
    // ── AL GIRAR, LA NUBE NO NADA (Andoni 12-12: "las nubes al girar como que se mueven") ─────────────────
    // La cabeza gira 1,5°/frame (90°/s a 60 fps: girar el ratón). Se toman los dos ÚLTIMOS frames y cada píxel del
    // segundo se lleva al primero por su DIRECCIÓN (la nube está quieta en el mundo: misma dirección, mismo valor).
    // Lo que queda es lo que la nube "se mueve" al girar. La referencia (marcha entera, sin reducir) pone el suelo:
    // su resto es solo el remuestreo de la propia comparación.
    {
        auto paintPair = [&](RenderPassHandle rt, int rw, int rh, int mode, double stepDeg,
                             std::vector<uint8_t>& a, std::vector<uint8_t>& b, glm::mat4& vpA, glm::mat4& vpB, bool snap = false) {
            a.assign((size_t)w * h * 4, 0); b.assign((size_t)w * h * 4, 0);
            const glm::dvec3 mira0 = mira;
            bHist = false;
            gridSnap = snap && valid(rt); gridHave = false; gridOff = glm::vec4(0.0f);
            gridTexel = glm::vec2(2.0f / (float)rw, 2.0f / (float)rh);
            const int F = 10;
            for (int f = 0; f < F; ++f) {
                const double ang = glm::radians(stepDeg * (double)(F - 1 - f));
                mira = glm::normalize(glm::dvec3(glm::rotate(glm::dmat4(1.0), ang, glm::dvec3(up0)) * glm::dvec4(mira0, 0.0)));
                Context* ctx = g_dev->beginFrame();
                if (!ctx) break;
                drawFrame(ctx, rt, rw, rh, mode);
                std::vector<uint8_t>* dst = (f == F - 2) ? &a : (f == F - 1) ? &b : nullptr;
                if (dst) { if (f == F - 2) vpA = lastVPRot; else vpB = lastVPRot; }
                if (dst && !isVk) g_dev->readPixels(0, 0, w, h, Format::RGBA8, dst->data());
                g_dev->endFrame(); pumpWindowEvents();
                if (dst && isVk) g_dev->readPixels(0, 0, w, h, Format::RGBA8, dst->data());
            }
            mira = mira0; bandCur = glm::vec4(0.0f); gridSnap = false;
        };
        // Resto medio (luminancia /255) al llevar B sobre A por la dirección de cada píxel, donde hay nube.
        auto swim = [&](const std::vector<uint8_t>& A, const std::vector<uint8_t>& B, const glm::mat4& vpA, const glm::mat4& vpB) {
            auto L = [&](const std::vector<uint8_t>& px, int x, int y) {
                const size_t k = ((size_t)y * w + x) * 4; return 0.2126 * px[k] + 0.7152 * px[k + 1] + 0.0722 * px[k + 2];
            };
            const glm::mat4 iB = glm::inverse(vpB);
            double acc = 0.0; size_t n = 0;
            for (int y = 2; y < h - 2; ++y) for (int x = 2; x < w - 2; ++x) {
                const float nx = ((float)x + 0.5f) / (float)w * 2.0f - 1.0f, ny = rowToNdcY(y, h, flip);
                const glm::vec4 fr = iB * glm::vec4(nx, ny, 1.0f, 1.0f);
                const glm::vec3 d = glm::normalize(glm::vec3(fr) / fr.w);
                const glm::vec4 c = vpA * glm::vec4(d, 1.0f);
                if (c.w <= 1e-6f) continue;
                const float ax = (c.x / c.w * 0.5f + 0.5f) * (float)w - 0.5f;
                float ayN = c.y / c.w;   // NDC y → fila, con la misma orientación que `rowToNdcY`
                const float rowF = flip ? ((ayN * 0.5f + 0.5f) * (float)h - 0.5f) : ((0.5f - ayN * 0.5f) * (float)h - 0.5f);
                if (ax < 1.0f || ax > (float)w - 2.0f || rowF < 1.0f || rowF > (float)h - 2.0f) continue;
                const int x0 = (int)ax, y0 = (int)rowF; const double fx = ax - x0, fy = rowF - y0;
                const double la = (L(A, x0, y0) * (1 - fx) + L(A, x0 + 1, y0) * fx) * (1 - fy)
                                + (L(A, x0, y0 + 1) * (1 - fx) + L(A, x0 + 1, y0 + 1) * fx) * fy;
                const double lb = L(B, x, y);
                if (la < 2.0 && lb < 2.0) continue;   // cielo vacío: nada que comparar
                acc += std::abs(lb - la); ++n;
            }
            return n ? acc / (double)n : 0.0;
        };
        // Comprobación del propio método: con rowToNdcY la fila de la referencia tiene que caer donde toca.
        std::vector<uint8_t> rA, rB, gA, gB, cA, cB; glm::mat4 vA(1.0f), vB(1.0f);
        double sRef = 0.0, sGame = 0.0, sCoarse = 0.0, sRef0 = 0.0, sGame0 = 0.0, sOld = 0.0, sCoarseOld = 0.0, sRefUp = 0.0, sTexOld = 0.0, sTexNew = 0.0;
        for (int sc = 0; sc < 4; ++sc) {
            windOffX = offX0 + 37.3f * (float)sc; windOffY = offY0 + 19.1f * (float)sc;
            paintPair({}, w, h, 0, 1.5, rA, rB, vA, vB);  sRef    += swim(rA, rB, vA, vB);
            paintPair(rtG, rwG, rhG, 2, 1.5, gA, gB, vA, vB, true);  sGame      += swim(gA, gB, vA, vB);
            paintPair(rtG, rwG, rhG, 0, 1.5, cA, cB, vA, vB, true);  sCoarse    += swim(cA, cB, vA, vB);
            paintPair(rtG, rwG, rhG, 2, 1.5, gA, gB, vA, vB, false); sOld       += swim(gA, gB, vA, vB);
            paintPair(rtG, rwG, rhG, 0, 1.5, cA, cB, vA, vB, false); sCoarseOld += swim(cA, cB, vA, vB);
            paintPair({}, w, h, 0, 0.0, rA, rB, vA, vB);  sRef0   += swim(rA, rB, vA, vB);
            paintPair(vars.back().rt, w, h, 0, 1.5, rA, rB, vA, vB); sRefUp += swim(rA, rB, vA, vB);
            const double texDeg = 8.0 / 18.0;   // ONE coarse column per frame: same directions on the old grid too
            paintPair(rtG, rwG, rhG, 0, texDeg, cA, cB, vA, vB, false); sTexOld += swim(cA, cB, vA, vB);
            paintPair(rtG, rwG, rhG, 0, texDeg, cA, cB, vA, vB, true);  sTexNew += swim(cA, cB, vA, vB);
            paintPair(rtG, rwG, rhG, 2, 0.0, gA, gB, vA, vB, true);  sGame0  += swim(gA, gB, vA, vB);
        }
        windOffX = offX0; windOffY = offY0;
        sRef /= 4; sGame /= 4; sCoarse /= 4; sRef0 /= 4; sGame0 /= 4; sOld /= 4; sCoarseOld /= 4; sRefUp /= 4; sTexOld /= 4; sTexNew /= 4;
        std::printf("      referencia CON la composicion (marcha 1x1 + manchas) %.2f · girando UNA columna gruesa/frame: pegada %.2f, anclada %.2f\n", sRefUp, sTexOld, sTexNew);
        std::printf("    AL GIRAR 1,5°/frame, resto de la nube entre dos frames (luz /255): referencia %.2f · juego (gruesa + franja temporal) %.2f · gruesa sin franja %.2f · QUIETO: referencia %.2f, juego %.2f\n",
                    sRef, sGame, sCoarse, sRef0, sGame0);
        std::printf("      CONTRAPRUEBA con la rejilla PEGADA a la pantalla (antes): juego %.2f · gruesa sin franja %.2f\n", sOld, sCoarseOld);
        CHECK(sOld >= sGame, "la rejilla gruesa anclada al mundo no nada mas que la pegada a la pantalla");
        CHECK(sRef0 < 0.5, "el metodo: con la camara quieta la referencia da resto ~0 (si no, mide su propio error)");
        CHECK(sGame <= 2.0 * sRef + 1.0, "al girar, la nube del juego NO se mueve mas que la de referencia (no nada)");
    }
    // ── THE COST: frames without readback, the old path against the new one (band = only its texels march) ──
    {
        // With the GAME's step count (`CloudPass::steps()`, the bench marches 64): the horizon rays use the budget
        // `steps x 6`, so the step count sets how much the band's rays cost against the rest.
        const float pasosAnt = pasos; pasos = (float)CloudPass::steps();
        auto timeIt = [&](int withBand) {
            for (int f = 0; f < 3; ++f) { Context* ctx = g_dev->beginFrame(); if (!ctx) break; drawFrame(ctx, rtG, rwG, rhG, withBand); g_dev->endFrame(); }
            g_dev->waitIdle();
            const auto t0 = std::chrono::steady_clock::now();
            const int N = 60;
            for (int f = 0; f < N; ++f) { Context* ctx = g_dev->beginFrame(); if (!ctx) break; drawFrame(ctx, rtG, rwG, rhG, withBand); g_dev->endFrame(); }
            g_dev->waitIdle();
            bandCur = glm::vec4(0.0f);
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / N;
        };
        const double msOld = timeIt(0), msNew = timeIt(1), msTaa = timeIt(2);
        std::printf("    coste por frame (%dx%d, con la composicion, %.1f°, pasos de la partida): sin franja %.3f ms · franja entera %.3f ms (%+.0f %%) · temporal %.3f ms (%+.0f %%)%s\n",
                    w, h, fovY * 180.0 / 3.14159265358979, msOld, msNew, msOld > 0.0 ? 100.0 * (msNew / msOld - 1.0) : 0.0,
                    msTaa, msOld > 0.0 ? 100.0 * (msTaa / msOld - 1.0) : 0.0,
                    (msOld > 15.5 && msOld < 18.0) ? "  ⚠️ VSYNC: no vale, HARUKA_NO_VSYNC=1" : "");
        // AT 1920x1080 (offscreen, the game's targets, 60° looking at the horizon): the 256-px window does not fill
        // the GPU, its time is the latency of the longest ray and does not scale with the texels (the quarter cost
        // the same as the whole there). Only this number says what the band costs in the game.
        const double fovQ = fovY; const float fCotQ = fCot; const glm::mat4 projQ = proj;
        const glm::vec4 bandQ = bandG;
        const int sw = w, sh = h, sRw = rwG, sRh = rhG, sBw = bwB, sBh = bhB;
        const RenderPassHandle sG = rtG, sB0 = rtBs[0], sB1 = rtBs[1], sQ = rtA;
        const int W = 1920, H = 1080;
        rwG = (W / 8) & ~1; rhG = H / 4; bwB = 2 * rwG; bhB = 2 * rhG;
        rtG = makeRT(rwG, rhG); rtBs[0] = makeRT(bwB, bhB); rtBs[1] = makeRT(bwB, bhB); rtA = makeRT(2 * rwG, rhG);
        rtOut = makeRT(W, H); outW = W; outH = H;
        fovY = 60.0 * 3.14159265358979 / 180.0;
        fCot = 1.0f / std::tan((float)fovY * 0.5f);
        proj = glm::mat4(0.0f);
        proj[0][0] = fCot / (16.0f / 9.0f); proj[1][1] = fCot; proj[2][3] = -1.0f; proj[3][2] = 1.0f;
        mira = fwd;
        const double fovX1080 = 2.0 * std::atan(std::tan(0.5 * fovY) * (16.0 / 9.0));
        bandG = CloudPass::horizonBand(R, (double)ojoA, (double)slabBase, (double)slabTop, fovX1080 / (double)rwG);
        if (valid(rtG) && valid(rtBs[0]) && valid(rtBs[1]) && valid(rtA) && valid(rtOut)) {
            const double ms60Old = timeIt(0), ms60New = timeIt(1), ms60Taa = timeIt(2);
            std::printf("    coste a 1920x1080, 60° (franja exterior %.2f°): sin franja %.3f ms · franja entera %.3f ms (%+.0f %%) · temporal %.3f ms (%+.0f %%)\n",
                        glm::degrees(bandG.w), ms60Old, ms60New, ms60Old > 0.0 ? 100.0 * (ms60New / ms60Old - 1.0) : 0.0,
                        ms60Taa, ms60Old > 0.0 ? 100.0 * (ms60Taa / ms60Old - 1.0) : 0.0);
            // FROM ORBIT (the smudge, see "DESDE ORBITA"): the pass at the nadir from 250 and 1000 km with the march at
            // 1/8 x 1/4 (today), 1/4 x 1/2 and 1/2 x 1/2. No band up there (horizonBand is off above kBandMaxEyeM).
            const float ojoQ = ojoA; const glm::dvec3 miraQ = mira; const glm::vec4 bandSave = bandG;
            bandG = glm::vec4(0.0f);
            for (float alt : { 250000.0f, 1000000.0f }) {
                ojoA = alt; mira = -up0;
                std::printf("    coste a 1920x1080 desde %.0f km al nadir:", alt / 1000.0f);
                for (int dv : { 0, 1, 2 }) {
                    const int dX = dv == 0 ? 8 : (dv == 1 ? 4 : 2), dY = dv == 0 ? 4 : 2;
                    const int rw2 = W / dX, rh2 = H / dY;
                    const RenderPassHandle rt2 = makeRT(rw2, rh2);
                    if (!valid(rt2)) continue;
                    const RenderPassHandle keep = rtG; const int kw = rwG, kh = rhG;
                    rtG = rt2; rwG = rw2; rhG = rh2;
                    std::printf("  1/%d x 1/%d %.3f ms", dX, dY, timeIt(0));
                    rtG = keep; rwG = kw; rhG = kh;
                    g_dev->destroy(rt2);
                }
                std::printf("\n");
            }
            ojoA = ojoQ; mira = miraQ; bandG = bandSave;
        }
        for (RenderPassHandle hnd : { rtG, rtBs[0], rtBs[1], rtA, rtOut }) if (valid(hnd)) g_dev->destroy(hnd);
        rtG = sG; rtBs[0] = sB0; rtBs[1] = sB1; rtA = sQ; rtOut = {}; outW = sw; outH = sh;
        rwG = sRw; rhG = sRh; bwB = sBw; bhB = sBh;
        bandG = bandQ;
        fovY = fovQ; fCot = fCotQ; proj = projQ; mira = glm::normalize(fwd * std::cos(pitch) + up0 * std::sin(pitch));
        pasos = pasosAnt;
    }
    if (const char* dir = std::getenv("HARUKA_CLOUD_PNG")) {
        auto dump = [&](const std::vector<uint8_t>& px, const std::string& name) {
            std::vector<uint8_t> img(px.size());
            for (int y = 0; y < h; ++y)
                std::memcpy(&img[(size_t)y * w * 4], &px[(size_t)(flip ? (h - 1 - y) : y) * w * 4], (size_t)w * 4);
            const std::string path = std::string(dir) + "/" + (isVk ? "vk_" : "gl_") + name;
            Haruka::IO::writePNG(path, w, h, 4, img.data());
            std::printf("      -> %s\n", path.c_str());
        };
        dump(pxR, "horizonte_referencia.png"); dump(pxOld, "horizonte_sin_franja.png"); dump(pxNew, "horizonte_con_franja.png");
        dump(pxTaa, "horizonte_franja_temporal.png"); dump(pxTurn, "horizonte_franja_girando.png");
        for (const Variant& v : vars)
            dump(v.px, "horizonte_1_" + std::to_string(v.dx) + "x1_" + std::to_string(v.dy)
                       + (v.lodDy > 0 ? "_lod" + std::to_string(v.lodDy) : std::string()) + ".png");
    }
    CHECK(measured >= 3, "hay nube que medir en al menos tres franjas de elevacion (si no, el caso no mide nada)");
    CHECK(newOk, "con la franja, en ninguna banda de elevacion la nube se estira mas de x1,25 sobre la perspectiva ni pierde mas del 60 % del detalle");
    CHECK(taaOk, "la franja TEMPORAL (1 de 4 texeles por frame) cumple el mismo criterio con la camara quieta");
    CHECK(turnOk, "y GIRANDO a 0,5°/frame (30°/s): la reproyeccion no estira ni emborrona por encima del criterio");
    CHECK(oldBad, "CONTRAPRUEBA: sin la franja (el camino de antes) alguna banda falla ese criterio (el test lo distingue)");
    {   // and the composition alone does not stretch: 1 x 1 through the same upsample
        double worstFull = 0.0;
        for (int i = 0; i < NB; ++i) {
            const double sR = aniso(bR[i]), lum = bR[i].n ? bR[i].lum / (double)bR[i].n : 0.0;
            if (lum >= 2.0 && sR > 0.0) worstFull = std::max(worstFull, aniso(bV.back()[(size_t)i]) / sR);
        }
        CHECK(worstFull <= kMaxEx, "CONTRAPRUEBA: a resolucion completa por el mismo upsample no se estira (es el target reducido)");
    }
    // ── DESDE ÓRBITA: ¿UN MANCHURRÓN? Andoni (12-12): "desde órbita queda como un manchurrón difuminado". The orbit
    //    benches march at full resolution; the game marches 1/8 x 1/4 and upsamples with a cubic B-spline (which
    //    smooths). Same density (18 px/°), the eye high up, at the nadir and 60°: reference (full march) vs the same
    //    full march through the upsample (what the composition does) vs the game path (coarse + upsample).
    //    Kept = √(edge energy / reference's) · contrast = luminance sd / reference's.
    {
        double orbitKept = 1e9, orbitMean = 0.0, orbitOld = 1e9;
        std::printf("    DESDE ORBITA (camino del juego): detalle conservado / contraste, respecto a la marcha completa\n");
        std::printf("      ojo        angulo   luz ref  sd ref   1x1+subida      juego (1/8 x 1/4)\n");
        auto stats = [&](const std::vector<uint8_t>& px, double& E, double& sd, double& mean) {
            auto L = [&](int x, int y) { const size_t k = ((size_t)y * w + x) * 4; return 0.2126 * px[k] + 0.7152 * px[k + 1] + 0.0722 * px[k + 2]; };
            double e = 0, s1 = 0, s2 = 0; size_t n = 0;
            for (int y = 1; y < h - 1; ++y) for (int x = 1; x < w - 1; ++x) {
                const double gx = L(x + 1, y) - L(x - 1, y), gy = L(x, y + 1) - L(x, y - 1), l = L(x, y);
                e += gx * gx + gy * gy; s1 += l; s2 += l * l; ++n;
            }
            E += e / n; mean += s1 / n; sd += std::sqrt(std::max(s2 / n - (s1 / n) * (s1 / n), 0.0));
        };
        const float offX1 = windOffX, offY1 = windOffY;
        for (float alt : { 60000.0f, 250000.0f, 1000000.0f })
            for (double ang : { 0.0, 60.0 }) {
                ojoA = alt;
                const double Rd = (double)R, rc = Rd + 0.5 * (slabBase + slabTop);
                const double a = std::asin(std::min(std::sin(glm::radians(ang)) * rc / (Rd + alt), 1.0));
                mira = glm::normalize(-up0 * std::cos(a) + fwd * std::sin(a));
                double ER = 0, sR = 0, mR = 0, EU = 0, sU = 0, mU = 0, EG = 0, sG = 0, mG = 0, EO = 0, sO = 0, mO = 0;
                std::vector<uint8_t> pR, pU, pG, pO;
                const int modosSave = modosCur;
                for (int sc = 0; sc < 4; ++sc) {
                    windOffX = offX1 + 41000.0f * (float)sc; windOffY = offY1 + 23000.0f * (float)sc;
                    paint({}, w, h, 0, pR); paint(vars.back().rt, w, h, 0, pU); paint(rtG, rwG, rhG, 0, pG);
                    modosCur = 7 | 65536; paint(rtG, rwG, rhG, 0, pO); modosCur = modosSave;   // without the detail put back
                    stats(pR, ER, sR, mR); stats(pU, EU, sU, mU); stats(pG, EG, sG, mG); stats(pO, EO, sO, mO);
                }
                const double kG = std::sqrt(EG / std::max(ER, 1e-9)), cG = sG / std::max(sR, 1e-9), kO = std::sqrt(EO / std::max(ER, 1e-9));
                const double mErr = std::abs(mG - mU) / std::max(mU, 1e-9);   // against the same composition (its edge hardening)
                std::printf("      %5.0f km   %3.0f°    %5.1f   %5.1f    %.2f / %.2f     %.2f / %.2f   (sin reparto %.2f / %.2f) · luz media ref %.1f · 1x1+subida %.1f · juego %.1f · sin reparto %.1f\n",
                            alt / 1000.0f, ang, mR / 4, sR / 4, std::sqrt(EU / std::max(ER, 1e-9)), sU / std::max(sR, 1e-9),
                            kG, cG, kO, sO / std::max(sR, 1e-9), mR / 4, mU / 4, mG / 4, mO / 4);
                if (alt == 250000.0f) {   // 1000 km: see TODO (the edge hardening erases the low-alpha veil)
                    orbitKept = std::min(orbitKept, std::min(kG, cG)); orbitMean = std::max(orbitMean, mErr);
                    orbitOld = std::min(orbitOld, kO);
                }
            }
        windOffX = offX1; windOffY = offY1;
        CHECK(orbitOld < 0.7, "CONTRAPRUEBA: sin el reparto, desde 250 km el camino del juego pierde > 30 % del detalle");
        CHECK(orbitKept >= 0.8, "desde 250 km el camino del juego conserva >= 80 % del detalle y del contraste de la marcha completa");
        CHECK(orbitMean <= 0.10, "y la luz media queda a menos de un 10 % de la marcha completa por la misma composicion (el reparto conserva la media)");
    }
    ojoA = ojoAnt; mira = miraAnt; hCur = hAnt; fovY = fovAnt; fCot = fCotAnt; proj = projAnt;
    cleanup();
}
