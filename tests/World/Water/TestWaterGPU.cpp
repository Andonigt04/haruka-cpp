#include "Haruka/World/Water/DrawnWater.h"
#include "RHI/Common/RHITestCommon.h"
#include "Haruka/World/Terrain/TerrainPadObject.h"   // padsFromSceneFile: las plataformas reales de la capital (banco de coste)

// ────────────────────────────────────────────────────────────────────────────────────────────────
// ATRIBUTO DE VÉRTICE QUE NO ES LA POSICIÓN
//
// Los props sacan su color del COLOR POR VÉRTICE (`baseColor = Color` en prop_inst.frag), y en
// Vulkan salían casi BLANCOS con las texturas correctas y la máscara de material bien puesta. Si un
// atributo distinto de la posición no llega, el color por vértice sería (0,0,0) o basura y el
// resultado, blanco o negro. Esto lo aísla: un triángulo con color por vértice y lectura del píxel.
// ================================================================================================
// ¿INTERPOLA el RHI los atributos, o cada cara sale de un color?
//
// ⚠️ ESTE HUECO LLEVABA AHI DESDE QUE SE CREO EL RHI, y lo dice el propio `testVertexColor`: *"los
// tres vertices del MISMO color: asi el centro es ese color exacto y no hay que razonar sobre la
// interpolacion"*. Comprueba que el atributo LLEGA, pero con los tres iguales **un fallo de
// interpolacion pasa el test sin despeinarse**: si el triangulo entero saliera plano, el pixel
// central seria exactamente el mismo color y todo verde.
//
// Andoni: *"toda la cara/triangulo se dibuja con la misma iluminacion o color"* y *"es un error que
// ya existia desde la creacion del RHI"*. Esto es lo que faltaba para poder decirlo con un numero:
// UN triangulo con TRES colores distintos, y se leen cuatro puntos. Si interpola, cada esquina tira
// hacia su vertice y el centro es la mezcla; si no, los cuatro salen iguales.
/**
 * @brief Los shaders del ICONO DE INVENTARIO pintan, y pintan IGUAL en los dos backends.
 *
 * El preview de items vivia en OpenGL crudo (glCreateShader + FBO propio), asi que bajo Vulkan las
 * casillas salian sin icono. Al portarlo al RHI aparecen dos riesgos que NO se ven en pantalla hasta
 * que alguien abre el inventario:
 *
 *  1. Que el pipeline no pinte NADA. El icono usa una ortografica normal con test Less, mientras que
 *     todo el motor va en reversed-Z (limpia la profundidad a 0 y compara con Greater). Heredar ese
 *     0.0 deja la textura VACIA sin un solo error — y una textura vacia y una casilla sin objeto se
 *     ven exactamente igual. Ese fallo mudo ya ocurrio una vez en la version de GL.
 *  2. Que salga DEL REVES solo en Vulkan. La Y del clip de Vulkan va invertida y este motor la
 *     compensa en la PROYECCION (Camera.cpp), no en el viewport; el icono tiene proyeccion propia y
 *     por tanto necesita su propia compensacion.
 *
 * Por eso se dibuja una caja ALTA y DESCENTRADA (no simetrica): un objeto simetrico saldria igual del
 * derecho que del reves y el test no distinguiria nada. Se mide cuanta tinta cae en la mitad de
 * arriba frente a la de abajo. Si los dos backends dan el mismo reparto, ImGui mostrara lo mismo en
 * los dos: muestrea el texel (0,0) en ambos, asi que arrays de texeles iguales = imagen igual.
 */
// ── EL MAR SOBRE CUALQUIER FORMA, Y LA OLA QUE SE VE == LA OLA QUE SE NADA ──────────────────────
//
// La ola vive DOS VECES: `assets/shaders/lib/ocean_wave.glsl` (la que se dibuja) y
// `src/Haruka/Core/planet/ocean_wave.h` (la que usa la fisica para flotar y arrastrar). Estan escritas como
// gemelas, cada una con comentarios que apuntan a la otra, y NO HABIA NI UN TEST QUE LAS COMPARASE.
// Si divergen, lo que se ve y lo que se nada dejan de ser lo mismo — y esa es exactamente la clase de
// fallo que no da error, no rompe nada y solo se nota como "el agua esta rara".
//
// Se sube a la GPU el MISMO banco de trenes que usa la CPU (`oceanDefaultState`), asi que cualquier
// diferencia es de la formula y no de los datos.

/// Gemelo del bloque `OceanParams` de lib/ocean_params.glsl (binding 29): desde el 14-11 solo `misc` (la cota de la
/// lámina, "hay estado" y el reloj); los trenes se fueron con el Gerstner.
struct OceanParamsUBO { float misc[4]; };
static_assert(sizeof(OceanParamsUBO) == 16, "OceanParams del banco descuadrado del bloque GLSL");

static BufferHandle makeOceanStateUBO(const Haruka::World::Water::OceanState& st, float clockS = 0.0f)
{
    OceanParamsUBO u{};
    u.misc[0] = st.seaLevelM;
    u.misc[1] = 1.0f;     // "el bloque trae datos validos"
    u.misc[2] = clockS;   // gemelo de `TerrestrialPlanet::setOceanState`
    return g_dev->createBuffer(BufferUsage::Uniform, sizeof(u), &u, BufferMemory::Dynamic);
}



// ================================================================================================
// EL BAKE CONTRA LA CPU, NIVEL A NIVEL. ¿La divergencia entre GPUs escala con el nodo?
//
// ⚠️ EL BANCO MIRABA UN SOLO NODO, Y DEL NIVEL 17. Ahi la divergencia AMD/NVIDIA es de 2 cm
// (0,0204 contra 0,0001 m), y Andoni ve 0,4-1,5 m en partida — donde se dibujan niveles 9..17. Si el
// ruido diverge mas cuanto mayor es la coordenada, los nodos GRUESOS serian mucho peores y una sola
// muestra del 17 no lo veria. Esto barre el nivel para contestarlo.
//
// No dibuja nada: genera en GPU, lee el heightmap y lo compara con `nodeFillHeights`, que es el
// gemelo CPU. La referencia NO depende de la GPU, asi que la comparacion es honesta en las dos.
// ================================================================================================
// ================================================================================================
// ¿DA LA GPU EL MISMO NUMERO DE ONDA QUE LA CPU? El eslabon que `rhitest_waveprobe` no aisla.
//
// La sonda de la ola compara ALTURAS, o sea el final de la cadena: cuando dio 4,6 m de separacion al
// meter la dispersion de profundidad finita, no decia si el culpable era `k`, el desvanecido de onda
// corta, el tope de rompiente o la fase. Esto emite SOLO `harukaWaveNumber`.
//
// Y emite ademas el RESIDUO de la propia ecuacion de dispersion, que separa dos casos que a simple
// vista son el mismo: "las dos resuelven bien y difieren en el ultimo bit" (residuo ~0 en ambas) de
// "el solver de la GPU no converge" (residuo grande en una).
// ================================================================================================
// ================================================================================================
// EL CAMPO DE AGUA HORNEADO: ¿lee la GPU el mismo lago que la CPU?
//
// ⚠️ TODO ESTE CAMINO SE AÑADIÓ SIN UNA SOLA PRUEBA DE GPU. `bakeWaterMap` rellena las cuencas del
// planeta, sube el resultado como R32F (la cota) y el shader lo lee con
// `harukaBakedLakeAt`; la CPU tiene `lakeLevelAt`, declaradas
// gemelas y nunca comparadas. Si divergen, el agua que se DIBUJA no está donde la física dice.
//
// El campo NO se toma de un planeta: se construye aquí una altura sintética, se pasa por el MISMO
// `waterFillEquirect` que usa el motor y se sube. Así el test audita el par textura↔lector, que es
// lo que no estaba probado, sin depender de que haya un mundo horneado.
// ================================================================================================
void testWaterFieldParity()
{
    BEGIN("agua: el campo de lagos de la GPU == el de la CPU");

    // ── EL CAMPO: un continente con una cuenca cerrada, como el test de CPU ─────────────────────
    const int W = 128, H = 64;
    std::vector<float> land((size_t)W * H, 100.0f);
    auto at = [&](int x, int y) -> float& { return land[(size_t)y * W + x]; };
    for (int y = 0; y < H; ++y) for (int x = 0; x < 12; ++x) at(x, y) = -500.0f;   // océano
    for (int y = 24; y < 40; ++y) for (int x = 60; x < 76; ++x) at(x, y) = 10.0f;  // cuenca
    // ⚠️ RADIO PEQUENO A PROPOSITO. Con el radio terrestre, un lago de 16x16 texeles sobre un mapa
    // de 128x64 mide MILES de kilometros y su factor de fetch satura en 1,0 — o sea que el careo del
    // fetch compararia 1,0 contra 1,0 y no diria nada. Con un cuerpo pequeno el lago sale de cientos
    // de metros, el factor cae por debajo de 1 y la comparacion mide algo.
    const double kProbeRadius = 4000.0;
    const Haruka::World::Water::WaterFillResult fill =
        Haruka::World::Water::waterFillEquirect(land.data(), W, H, 0.0f);
    std::printf("    campo sintetico %dx%d: %zu texeles de mar · %zu de lago\n",
                W, H, fill.seaCells, fill.lakeCells);
    CHECK(fill.lakeCells > 0, "el campo de prueba TIENE lago (si no, el careo no compara nada)");

    // La cota, igual que `bakeWaterMap` (R32F).
    TextureDesc td;
    td.width = (uint32_t)W; td.height = (uint32_t)H;
    td.format = Format::R32F; td.filter = Filter::Nearest; td.wrap = Wrap::ClampToEdge;
    td.mipmaps = false; td.initialData = fill.levelM.data();
    TextureHandle lakeTex = g_dev->createTexture(td);
    CHECK(valid(lakeTex), "textura R32F del campo de agua creada");
    if (!valid(lakeTex)) return;

    // ── LAS DIRECCIONES A PROBAR: dentro del lago, en el mar y en tierra ────────────────────────
    //
    // El muestreo es NEAREST y la inversa de `equirectUV`, así que se eligen CENTROS DE TÉXEL: un
    // punto en el borde caería en un téxel u otro según el último bit y el careo mediría eso.
    auto dirOfTexel = [&](int x, int y) {
        const double u = ((double)x + 0.5) / W, v = ((double)y + 0.5) / H;
        const double lat = (0.5 - v) * 3.14159265358979323846;
        const double lon = (u - 0.5) * 2.0 * 3.14159265358979323846;
        const double cl = std::cos(lat);
        return glm::dvec3(cl * std::cos(lon), std::sin(lat), cl * std::sin(lon));
    };
    struct Probe { int x, y; const char* what; };
    const Probe probes[6] = { { 68, 32, "centro del lago" }, { 61, 25, "borde del lago" },
                              {  4, 32, "oceano" },          { 40, 10, "tierra seca" },
                              { 120, 50, "tierra, otra cara" }, { 75, 39, "esquina del lago" } };
    const int N = 6;
    const int kOut = 2;   // gemelo de `PROBE_OUT` en water_field_probe.comp
    std::vector<float> inBuf(1 + (size_t)N * 3);
    inBuf[0] = (float)N;
    for (int k = 0; k < N; ++k) {
        const glm::dvec3 d = dirOfTexel(probes[k].x, probes[k].y);
        inBuf[1 + k * 3 + 0] = (float)d.x;
        inBuf[1 + k * 3 + 1] = (float)d.y;
        inBuf[1 + k * 3 + 2] = (float)d.z;
    }

    // ── LA VENTANA FINA, tambien de verdad ──────────────────────────────────────────────────────
    //
    // ⚠️ Y NO ES OPCIONAL ATARLA. Desde que la sonda declara el binding 19 y el UBO 26, dejarlos
    // sueltos en Vulkan es comportamiento INDEFINIDO — no ceros. Es exactamente lo que ya dejo el
    // agua del pase de nodos sin dibujar un pixel.
    //
    // Se centra en el lago del campo grueso, para que el careo tenga la ventana MOJADA en unos puntos
    // y seca en otros.
    const glm::dvec3 dirLago = dirOfTexel(68, 32);
    double lonW = 0.0, latW = 0.0;
    Haruka::World::Water::waterDirToLonLat(dirLago, lonW, latW);
    const double halfLatW = 400.0 / kProbeRadius;                 // ±400 m en un cuerpo de 4 km
    const double halfLonW = halfLatW / std::max(std::cos(latW), 1e-6);
    const double invLonW = 1.0 / (2.0 * halfLonW), invLatW = 1.0 / (2.0 * halfLatW);
    auto dirOfLL = [](double lo, double la) {
        return glm::dvec3(std::cos(la) * std::cos(lo), std::sin(la), std::cos(la) * std::sin(lo));
    };
    // Terreno fino sintetico: un cuenco de 200 m dentro del lago grueso.
    auto terrenoW = [&](double lo, double la) -> float {
        const glm::dvec3 d = dirOfLL(lo, la);
        const double dM = std::acos(glm::clamp(glm::dot(d, dirLago), -1.0, 1.0)) * kProbeRadius;
        return (dM < 200.0) ? (float)(5.0 - 4.0 * (1.0 - (dM / 200.0) * (dM / 200.0))) : 5.0f;
    };
    auto contornoW = [&](double, double) -> float { return Haruka::World::Water::WATER_FILL_DRY; };
    const Haruka::World::Water::WaterWindowResult win =
        Haruka::World::Water::waterFillWindow(64, 64, lonW, latW, halfLonW, halfLatW, kProbeRadius,
                                        terrenoW, contornoW, 0.0f);
    std::printf("    ventana fina 64x64 (%.1f m/texel): %zu texeles de lago\n",
                win.texelM, win.lakeCells);
    CHECK(win.lakeCells > 0, "la ventana de prueba TIENE lago (si no, su careo no compara nada)");

    TextureDesc twd;
    twd.width = (uint32_t)win.w; twd.height = (uint32_t)win.h;
    twd.format = Format::R32F; twd.filter = Filter::Nearest; twd.wrap = Wrap::ClampToEdge;
    twd.mipmaps = false; twd.initialData = win.levelM.data();
    TextureHandle winTex = g_dev->createTexture(twd);
    const float rect[12] = { (float)lonW, (float)latW, (float)invLonW, (float)invLatW };
    BufferHandle winUBO = g_dev->createBuffer(BufferUsage::Uniform, sizeof(rect), rect,
                                              BufferMemory::Static);

    const std::string cs = Haruka::Renderer::Shader::baseDir() + "shaders/tests/water_field_probe.comp";
    PipelineDesc pd; pd.computePath = cs.c_str();
    PipelineHandle cp = g_dev->createPipeline(pd);
    CHECK(valid(cp), "pipeline de water_field_probe.comp creado");
    if (!valid(cp)) { g_dev->destroy(lakeTex); return; }

    BufferHandle out = g_dev->createBuffer(BufferUsage::Storage, (size_t)N * kOut * sizeof(float),
                                           nullptr, BufferMemory::Static);
    BufferHandle rb  = g_dev->createBuffer(BufferUsage::Storage, (size_t)N * kOut * sizeof(float),
                                           nullptr, BufferMemory::Readback);
    BufferHandle in  = g_dev->createBuffer(BufferUsage::Storage, inBuf.size() * sizeof(float),
                                           inBuf.data(), BufferMemory::Static);
    const Haruka::World::Water::OceanState st = Haruka::World::Water::oceanDefaultState();
    BufferHandle ocean = makeOceanStateUBO(st);
    if (Context* ctx = g_dev->beginFrame()) {
        ctx->bindPipeline(cp);
        ctx->bindStorageBuffer(0, out);
        ctx->bindStorageBuffer(1, in);
        ctx->bindTexture(18, lakeTex);
        ctx->bindTexture(19, winTex);
        ctx->bindUniformBuffer(26, winUBO);
        if (valid(ocean)) ctx->bindUniformBuffer(29, ocean);
        ctx->dispatch(1, 1, 1);
        ctx->memoryBarrier();
        g_dev->endFrame();
    }
    copyThenWait(out, rb, 0, (size_t)N * kOut * sizeof(float));
    const float* v = (const float*)g_dev->mappedData(rb);
    if (!v) { CHECK(false, "readback"); g_dev->destroy(rb); g_dev->destroy(out);
              g_dev->destroy(in); g_dev->destroy(cp); g_dev->destroy(lakeTex); return; }

    // (Sin el FETCH desde el 14-11: solo decidía cuánta ola escrita cabía en un lago, y las olas escritas se fueron.)
    std::printf("    punto                  cota GPU     cota CPU\n");
    double worstLvl = 0.0;
    bool sawLake = false, sawDry = false;
    for (int k = 0; k < N; ++k) {
        const size_t c = (size_t)probes[k].y * W + probes[k].x;
        // El gemelo de CPU: el MISMO muestreo NEAREST que `TerrestrialPlanet::lakeLevelAt`.
        const float lvlCpu = fill.levelM[c];
        // El shader devuelve su propio centinela donde no hay lago: se comparan como "no hay".
        const bool gpuDry = (v[k * kOut + 0] < -1.0e8f);
        const bool cpuDry = (lvlCpu <= Haruka::World::Water::WATER_FILL_DRY);
        if (!cpuDry) sawLake = true; else sawDry = true;
        std::printf("    %-20s %11.3f %12.3f\n", probes[k].what,
                    gpuDry ? 0.0 : (double)v[k * kOut + 0], cpuDry ? 0.0 : (double)lvlCpu);
        CHECK(gpuDry == cpuDry, "GPU y CPU coinciden en SI hay lago en ese punto");
        if (!cpuDry) worstLvl = std::max(worstLvl, std::fabs((double)v[k*kOut+0] - (double)lvlCpu));
    }
    std::printf("    peor diferencia: cota %.6f m\n", worstLvl);
    CHECK(sawLake && sawDry, "el careo mira puntos con lago Y sin el (si no, seria tautologico)");
    CHECK(worstLvl < 1e-3, "la COTA de la lamina es la misma en la GPU que en la CPU");

    // ── Y LA VENTANA FINA: el otro sitio donde CPU y GPU pueden separarse ───────────────────────
    //
    // Son dos convenciones distintas (equirect global contra recuadro lon/lat con desenvuelto de la
    // longitud), asi que casar el campo global NO dice nada de esta. `waterWindowLevelAt` de
    // `WaterFill.h` es la unica implementacion de CPU y `harukaLakeWinUV` su gemelo declarado.
    std::printf("    punto                  ventana GPU  ventana CPU\n");
    double worstWin = 0.0;
    int mojados = 0, secos = 0;
    for (int k = 0; k < N; ++k) {
        const glm::dvec3 d = dirOfTexel(probes[k].x, probes[k].y);
        const float winCpu = Haruka::World::Water::waterWindowLevelAt(win, d, lonW, latW, invLonW, invLatW);
        const bool cpuDry = (winCpu <= Haruka::World::Water::WATER_FILL_DRY);
        const bool gpuDry = (v[k * kOut + 1] < -1.0e8f);
        if (cpuDry) ++secos; else ++mojados;
        std::printf("    %-20s %12.3f %12.3f\n", probes[k].what,
                    gpuDry ? 0.0 : (double)v[k * kOut + 1], cpuDry ? 0.0 : (double)winCpu);
        CHECK(gpuDry == cpuDry, "GPU y CPU coinciden en si la VENTANA moja ese punto");
        if (!cpuDry) worstWin = std::max(worstWin, std::fabs((double)v[k*kOut+1] - (double)winCpu));
    }
    std::printf("    peor diferencia en la ventana: cota %.6f m\n", worstWin);
    CHECK(mojados > 0 && secos > 0,
          "el careo de la ventana mira puntos DENTRO y FUERA de ella (si no, seria tautologico)");
    CHECK(worstWin < 1e-3, "la cota de la VENTANA es la misma en la GPU que en la CPU");

    g_dev->destroy(rb); g_dev->destroy(out); g_dev->destroy(in);
    g_dev->destroy(cp); g_dev->destroy(lakeTex);
    g_dev->destroy(winTex); g_dev->destroy(winUBO);
}


void testNodeWaterDraws()
{
    BEGIN("agua: el pase de nodos DIBUJA agua (y la descarta en tierra)");

    using namespace Haruka::World::Terrain;
    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);

    Haruka::World::Terrain::TerrainNodeRenderer r;
    if (!r.init(g_dev, Haruka::Renderer::Shader::baseDir() + "shaders/", 256)) {
        CHECK(false, "init del pase"); return;
    }
    uint32_t uw = 0, uh = 0; g_dev->framebufferSize(uw, uh);
    const int w = (uw > 0) ? (int)uw : 256, h = (uh > 0) ? (int)uh : 256;
    const double fovY = 60.0 * 3.14159265358979 / 180.0;
    const double radPerPx = fovY / (double)h;
    const double cone = Haruka::World::Terrain::nodeFrustumConeHalfAngle(fovY, (double)w / (double)h);
    const glm::dvec3 up0 = glm::normalize(glm::dvec3(1.0, 0.05, 0.03));
    const bool isVk = (g_dev->backend() == Backend::Vulkan);

    // Un "bake" de altura sintetico de 4x2: constante, asi que la bilineal de `harukaSampleHeightField`
    // devuelve ese valor caiga donde caiga y la profundidad es la misma en toda la esfera.
    auto makeFloor = [&](float metres) {
        std::vector<float> d(8, metres);
        TextureDesc td; td.width = 4; td.height = 2; td.format = Format::R32F;
        td.filter = Filter::Linear; td.wrap = Wrap::ClampToEdge; td.mipmaps = false;
        td.initialData = d.data();
        return g_dev->createTexture(td);
    };
    // ⚠️ EL MAR, POR ENCIMA DEL RELIEVE. Con la cota 0 el agua queda al nivel MEDIO del terreno
    // procedural (+-900 m), y mirando desde arriba se ve siempre la superficie MAS ALTA de cada rayo
    // — que esta sesgada hacia los picos. El test daba 0,6 % y parecia que el pase no dibujaba;
    // apagando el test de profundidad salia 100 %, o sea que la geometria estaba bien y la escena
    // mal. Con la lamina a +2000 m el agua tapa el relieve y lo que se mide es lo que se queria medir.
    Haruka::World::Water::OceanState st = Haruka::World::Water::oceanDefaultState();
    st.seaLevelM = 2000.0f;
    BufferHandle oceanUBO = makeOceanStateUBO(st);

    // `owned`: −1 nadie más dibuja agua; 0..1 = otro dueño en toda la vista que dibuja en esa fracción de ella (por x).
    auto waterPixels = [&](float floorM, size_t& sentinelOut, float owned = -1.0f) {
        TextureHandle floorTex = makeFloor(floorM);
        Haruka::World::Terrain::TerrainNodeRenderer::Water wcfg;
        wcfg.heightTex   = floorTex;
        wcfg.oceanParams = oceanUBO;
        wcfg.on = true;
        wcfg.seaMarginM = 2000.0f + 15.0f;   // the sea is at +2000 m here: the renderer has to know (filter, LOD)
        BufferHandle drawn{};
        if (owned >= 0.0f) {
            const float cell = 122.0f; const int n = 160;   // 19,5 km: más que la vista desde 5 km
            std::vector<float> mask((size_t)n * n, 0.0f);
            for (int k = 0; k < n; ++k) for (int i = 0; i < (int)std::lround(owned * n); ++i) mask[(size_t)k * n + i] = 1.0f;
            Haruka::World::Water::DrawnWater d; d.add(0.5f * cell, 0.5f * cell, cell, n, n, 0.0f, mask);
            const glm::dvec3 ax = glm::normalize(glm::cross(up0, glm::dvec3(0, 1, 0))), az = glm::cross(ax, up0);
            const double half = 0.5 * n * cell;
            wcfg.ownerOrigin = glm::vec4(glm::vec3(up0 * (-3000.0) - ax * half - az * half), 1.0f);   // la lámina, 3 km bajo el ojo
            wcfg.ownerX = glm::vec4(glm::vec3(ax), (float)(2.0 * half)); wcfg.ownerZ = glm::vec4(glm::vec3(az), (float)(2.0 * half));
            const std::vector<uint32_t> words = d.packed();
            drawn = g_dev->createBuffer(BufferUsage::Storage, words.size() * sizeof(uint32_t), words.data(), BufferMemory::Static);
            wcfg.ownerDrawn = drawn;
        }
        r.setWater(wcfg);

        // ⚠️ AL NADIR Y DESDE ARRIBA, NO AL HORIZONTE. La primera version miraba a la tangente desde
        // 30 m: a esa altura el relieve procedural (+-900 m) TAPA el agua al nivel del mar en casi
        // toda la pantalla, y el test daba 0 px acusando al pase de no dibujar cuando lo que fallaba
        // era la camara. Mirando abajo desde 5 km se ven las depresiones, que es donde hay agua.
        const glm::dvec3 cam = pc + up0 * (R + 5000.0);
        const glm::dvec3 fwd = -up0;
        const glm::dvec3 vup = glm::normalize(glm::cross(fwd, glm::dvec3(0, 1, 0)));
        // ⚠️ REVERSED-Z, Y AQUI ESTABA EL FALLO — DEL TEST, NO DEL PASE. `glm::perspective` da una
        // proyeccion NORMAL (cerca->0, lejos->1) y el motor compara con `Greater`, que es la
        // convencion de reversed-Z: con la proyeccion normal, `Greater` se queda con lo MAS LEJANO.
        // El agua salia a 3 294 m y el terreno a 4 100-5 900, asi que ganaba el terreno y el test
        // daba 0 px acusando al pase de no dibujar. `testTerrainNodeCoverage` no lo nota porque solo
        // cuenta cobertura, y le da igual cual de las dos superficies gane.
        //
        // Reversed-Z con plano lejano infinito: z_ndc = near/dist, o sea 1 en el plano cercano y 0 en
        // el infinito. Es la que emite `Camera::getProjectionMatrix` en el motor.
        const float aspect = (float)w / (float)h;
        const float fCot   = 1.0f / std::tan((float)fovY * 0.5f);
        glm::mat4 proj(0.0f);
        proj[0][0] = fCot / aspect; proj[1][1] = fCot;
        proj[2][3] = -1.0f;         proj[3][2] = 1.0f;   // near = 1 m
        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(fwd), glm::vec3(vup));
        const glm::mat4 mvp  = proj * glm::mat4(glm::mat3(view));

        std::vector<uint8_t> px((size_t)w * h * 4, 0xAA);
        for (int f = 0; f < 12; ++f) {
            Context* ctx = g_dev->beginFrame();
            if (!ctx) break;
            r.prepare(ctx, cam, pc, R, fwd, radPerPx, cone);
            ClearValues cv; cv.clearColor = true; cv.clearDepth = true;
            cv.color[0] = cv.color[1] = cv.color[2] = 0.0f; cv.color[3] = 1.0f;
            cv.depth = 0.0f;
            ctx->beginRenderPass({}, cv);
            r.draw(ctx, cam, pc, R, mvp);
            ctx->endRenderPass();
            if (!isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
            g_dev->endFrame();
            pumpWindowEvents();
            if (isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
        }
        // AZUL: el agua sombrea con `harukaOceanShade`, cuyo canal B domina sobre R en toda su
        // paleta. El terreno del mismo pase no lo hace. Es el discriminante que separa "hay agua"
        // de "hay algo dibujado".
        // ⚠️ EL DISCRIMINANTE SE MIDE, NO SE ADIVINA. Este test ya fallo TRES veces por el
        // instrumento y no por el pase: contando magenta con una regla que exigia B > R, mirando al
        // horizonte donde el relieve tapa el agua, y con un umbral de azul elegido a ojo. Ahora se
        // imprime el color medio de lo dibujado, asi que si vuelve a dar 0 se ve POR QUE.
        size_t blue = 0, sentinel = 0, lit = 0;
        double sr = 0.0, sg = 0.0, sb = 0.0;
        for (size_t k = 0; k < px.size(); k += 4) {
            if (px[k] == 0xAA && px[k+1] == 0xAA && px[k+2] == 0xAA) { ++sentinel; continue; }
            if (px[k] || px[k+1] || px[k+2]) { ++lit; sr += px[k]; sg += px[k+1]; sb += px[k+2]; }
            if (px[k+2] > px[k] + 4 && px[k+2] > 8) ++blue;
        }
        std::printf("      (fondo %+.0f m) pixeles con color %zu · medio RGB %.0f/%.0f/%.0f\n",
                    (double)floorM, lit, lit ? sr / lit : 0.0, lit ? sg / lit : 0.0,
                    lit ? sb / lit : 0.0);
        sentinelOut = sentinel;
        g_dev->destroy(floorTex);
        if (valid(drawn)) { wcfg.ownerOrigin.w = 0.0f; wcfg.ownerDrawn = {}; r.setWater(wcfg); g_dev->destroy(drawn); }
        return blue;
    };

    // El fondo sintetico decide la PROFUNDIDAD, que es lo unico que separa agua de tierra:
    //   -500 m -> profundidad 2500 m: hay mar.
    //   +5000 m -> profundidad -3000 m: tierra seca, el fragmento descarta.
    // La lamina esta en los dos casos a la MISMA cota, asi que lo que cambia es el descarte y no la
    // oclusion — que es justo lo que la contraprueba tiene que aislar.
    size_t sSea = 0, sLand = 0;
    const size_t blueSea  = waterPixels(-500.0f,  sSea);
    const size_t blueLand = waterPixels(+5000.0f, sLand);
    const size_t total = (size_t)w * h;
    std::printf("    con MAR (fondo -500 m): %zu px de agua (%.1f %%) · centinela %zu\n",
                blueSea, 100.0 * (double)blueSea / (double)total, sSea);
    std::printf("    con TIERRA (fondo +5000 m): %zu px de agua (%.1f %%) · centinela %zu\n",
                blueLand, 100.0 * (double)blueLand / (double)total, sLand);

    // UN SOLO AGUA EN CADA SITIO, Y NINGUNO SIN ELLA (23-12, "el agua se corta"): el pase cede donde el otro dueño DIBUJA, no en toda su zona.
    {
        size_t s0 = 0;
        const size_t none = waterPixels(-500.0f, s0, 0.0f), part = waterPixels(-500.0f, s0, 0.5f), all = waterPixels(-500.0f, s0, 1.0f);
        std::printf("    con dueño: dibuja nada -> %zu px, media zona -> %zu, toda -> %zu (sin dueño %zu)\n", none, part, all, blueSea);
        CHECK(all < blueSea / 100, "donde el otro dueño dibuja, este pase no");
        CHECK(none == blueSea, "donde el otro dueño no dibuja, el agua sigue entera");
        CHECK(part > blueSea * 4 / 10 && part < blueSea * 6 / 10, "y con media zona dibujada, la otra media");
    }

    // ── ⚠️ STRIDE RINGS ON THE SEA ──────────────────────────────────────────────────────────────
    // Strides are CONCENTRIC bands around the camera, and the wave turns off each train below two quads
    // (`harukaShortWaveFade(k, quadM)`, `quadM = texel x STRIDE`), which doubles at each band: the sea
    // could change roughness on a circle. Measures ROUGHNESS (3x3 luminance deviation) per distance band,
    // from 200 m looking 35° down, and the largest jump between bands.
    {
        Haruka::World::Water::OceanState stR = Haruka::World::Water::oceanDefaultState();
        stR.seaLevelM = 0.0f;
        BufferHandle oceanR = makeOceanStateUBO(stR);
        // ⚠️ FONDO DE COSTA (20 m), no mar abierto. Con 2 500 m la absorcion satura y el mar sale
        // del mismo azul en todo el cuadro: cualquier salto de zancada es invisible. Andoni: "sobre
        // todo en COSTAS". El relieve procedural sobre ese fondo da la variacion de profundidad.
        TextureHandle floorR = makeFloor(-20.0f);
        Haruka::World::Terrain::TerrainNodeRenderer::Water wc; wc.heightTex = floorR; wc.oceanParams = oceanR; wc.on = true;
        r.setWater(wc);
        const glm::dvec3 cam = pc + up0 * (R + 200.0);
        const glm::dvec3 tan0 = glm::normalize(glm::cross(up0, glm::dvec3(0, 1, 0)));
        const glm::dvec3 fwd = glm::normalize(tan0 * std::cos(glm::radians(35.0)) - up0 * std::sin(glm::radians(35.0)));
        const glm::dvec3 vup = glm::normalize(glm::cross(fwd, tan0));
        const float aspect = (float)w / (float)h;
        const float fCot   = 1.0f / std::tan((float)fovY * 0.5f);
        glm::mat4 projR(0.0f);
        projR[0][0] = fCot / aspect; projR[1][1] = fCot; projR[2][3] = -1.0f; projR[3][2] = 1.0f;
        const glm::mat4 mvpR = projR * glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0.0f), glm::vec3(fwd), glm::vec3(vup))));
        std::vector<uint8_t> px((size_t)w * h * 4, 0xAA);
        for (int f = 0; f < 12; ++f) {
            Context* ctx = g_dev->beginFrame();
            if (!ctx) break;
            r.prepare(ctx, cam, pc, R, fwd, radPerPx, cone);
            ClearValues cv; cv.clearColor = true; cv.clearDepth = true;
            cv.color[0] = cv.color[1] = cv.color[2] = 0.0f; cv.color[3] = 1.0f; cv.depth = 0.0f;
            ctx->beginRenderPass({}, cv);
            r.draw(ctx, cam, pc, R, mvpR);
            ctx->endRenderPass();
            if (!isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
            g_dev->endFrame(); pumpWindowEvents();
            if (isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
        }
        if (const char* dirW = std::getenv("HARUKA_WATER_PNG")) {
            const bool flipW = detectRowFlip(px, w, h);
            std::vector<uint8_t> img(px.size());
            for (int y = 0; y < h; ++y) {
                const int src = flipW ? (h - 1 - y) : y;
                std::memcpy(&img[(size_t)y * w * 4], &px[(size_t)src * w * 4], (size_t)w * 4);
            }
            Haruka::IO::writePNG(std::string(dirW) + "/" + (isVk ? "vk_" : "gl_") + "mar_anillos.png", w, h, 4, img.data());
        }
        // Rugosidad por FILA (la fila es, a esta inclinacion, una banda de distancia).
        std::vector<double> rough(h, -1.0);
        for (int y = 1; y < h - 1; ++y) {
            double acc = 0.0; size_t n = 0;
            for (int x = 1; x < w - 1; ++x) {
                const size_t k = ((size_t)y * w + x) * 4;
                if (!(px[k+2] > px[k] + 4 && px[k+2] > 8)) continue;   // solo agua
                double m = 0.0; int c = 0;
                for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
                    const size_t q = ((size_t)(y + dy) * w + (x + dx)) * 4;
                    m += (px[q] + px[q+1] + px[q+2]) / 3.0; ++c;
                }
                m /= c;
                const double l = (px[k] + px[k+1] + px[k+2]) / 3.0;
                acc += std::abs(l - m); ++n;
            }
            if (n > (size_t)w / 8) rough[y] = acc / (double)n;
        }
        double jump = 0.0; int jumpRow = -1; double rMin = 1e9, rMax = -1.0;
        for (int y = 2; y < h - 2; ++y) {
            if (rough[y] < 0.0 || rough[y-1] < 0.0) continue;
            rMin = std::min(rMin, rough[y]); rMax = std::max(rMax, rough[y]);
            const double j = std::abs(rough[y] - rough[y-1]);
            if (j > jump) { jump = j; jumpRow = y; }
        }
        std::printf("    ANILLOS: rugosidad del mar por fila (desde 200 m, -35 grados): min %.2f · max %.2f"
                    " · mayor salto entre filas vecinas %.2f (fila %d)\n", rMin, rMax, jump, jumpRow);
        // ── ⚠️ LA ZANCADA BAJO EL AGUA SOMERA, Y LO QUE CUESTA ─────────────────────────────────
        // El salto de la banda de zancada (hasta 3,75 m de fondo) es invisible en mar abierto y se
        // ve como un CIRCULO en la costa, porque el regimen somero es no lineal en la profundidad.
        // El tope (`kWaterReliefFrac`) afina la malla donde el agua es poco profunda: eso ACERCA lo
        // dibujado al campo (menos disparidad, no mas) y cuesta triangulos. Se miden los dos.
        {
            // ⚠️ MIRANDO CASI AL HORIZONTE (−3 grados), no a −35: a 35 grados abajo todo cae a pocos
            // km y la zancada ya es la fina, asi que el tope no puede morder y el test mediria 0 por
            // construccion (paso una vez). Las bandas gruesas viven a decenas de km.
            const glm::dvec3 fwdH = glm::normalize(tan0 * std::cos(glm::radians(3.0)) - up0 * std::sin(glm::radians(3.0)));
            const glm::dvec3 vupH = glm::normalize(glm::cross(fwdH, tan0));
            const glm::mat4 mvpH = projR * glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0.0f), glm::vec3(fwdH), glm::vec3(vupH))));
            // ⚠️ Y CON MUESTREADOR DE ALTURA: sin el, el pool no sabe el rango de cada nodo
            // (`rangeOf` invalido) y el tope —que se apoya en la cota MINIMA del nodo— no puede
            // morder. Medido: 0 nodos acotados hasta que se puso esto.
            // ⚠️ Y SE VUELVE A PONER EN CADA TIRADA: el pool es una cache y los residentes guardan
            // el rango del muestreador con el que se generaron; `setHeightSampler` los re-acota
            // (`TerrainNodePool::rerange`). Sin eso las dos tiradas daban LO MISMO (45 acotados,
            // 14 particiones) porque el fondo de -2 000 m nunca llegaba al rango.
            static float s_fondo = -3.0f;
            auto tirada = [&](float fondo, size_t& capped, size_t& tris, uint32_t& strideMax,
                              size_t& splits, size_t& selected) {
                s_fondo = fondo;
                r.setHeightSampler([](const glm::dvec3&, void*) { return s_fondo; }, nullptr);
                TextureHandle fl = makeFloor(fondo);
                Haruka::World::Terrain::TerrainNodeRenderer::Water wcap; wcap.heightTex = fl; wcap.oceanParams = oceanR; wcap.on = true;
                r.setWater(wcap);
                Haruka::World::Terrain::TerrainNodeRenderer::FrameStats last{};
                for (int f = 0; f < 8; ++f) {
                    Context* ctx = g_dev->beginFrame();
                    if (!ctx) break;
                    r.prepare(ctx, cam, pc, R, fwdH, radPerPx, cone);
                    ClearValues cv; cv.clearColor = true; cv.clearDepth = true; cv.depth = 0.0f;
                    ctx->beginRenderPass({}, cv);
                    last = r.draw(ctx, cam, pc, R, mvpH);
                    ctx->endRenderPass();
                    g_dev->endFrame(); pumpWindowEvents();
                }
                capped = last.waterStrideCapped; tris = last.tris; strideMax = last.stride;
                splits = last.waterSplit; selected = last.selected;
                g_dev->destroy(fl);
            };
            size_t cS = 0, cD = 0, tS = 0, tD = 0, pS = 0, pD = 0, nS = 0, nD = 0; uint32_t sS = 0, sD = 0;
            tirada(-3.0f,    cS, tS, sS, pS, nS);     // costa: 3 m de fondo
            tirada(-2000.0f, cD, tD, sD, pD, nD);     // mar abierto
            std::printf("    ZANCADA bajo el agua: costa (3 m) %zu nodos acotados · %.2f M tris · zancada max %u"
                        "  |  mar abierto (2 000 m) %zu acotados · %.2f M tris · zancada max %u\n",
                        cS, tS / 1e6, sS, cD, tD / 1e6, sD);
            // Y la PARTICION extra por nivel (`nodeShallowWantsSplit`), sobre el rango REAL que
            // publica el pool: es la version por nivel del tope de zancada, y quita los anillos de
            // la frontera entre niveles hasta 2x la distancia de particion. Coste en nodos.
            std::printf("    NIVEL bajo el agua: costa (3 m) %zu particiones del agua, %zu nodos seleccionados"
                        "  |  mar abierto %zu particiones, %zu nodos\n", pS, nS, pD, nD);
            CHECK(cS > 0, "en la costa la zancada se acota (si no, el tope no hace nada)");
            CHECK(cD == 0, "CONTRAPRUEBA: en mar abierto NO se acota ni un nodo (el tope es de 200 m alli)");
            CHECK(tS >= tD, "y el coste va donde el agua es somera: mas triangulos en la costa que en mar abierto");
            // ⚠️ A node under water is judged by the WATER level, so the open sea is refined like land at sea level
            // and is not a cheap reference. The shallow-water rule asks splits the screen did not: some on the coast,
            // none in the open sea.
            CHECK(pS > 0 && pD == 0, "en la costa el agua pide particiones que la pantalla no pedia, y en mar abierto ninguna");
            CHECK(pD == 0, "CONTRAPRUEBA: en mar abierto (presupuesto 500 m) el agua no pide ni una particion");

            // ── ¿EL AGUA CUESTA POR VERTICE O POR PIXEL? (Andoni, 20-09: "sigue con el .5") ──────
            // En el juego `v5.agua` son 10-16 ms en la costa, el mayor pase del frame, y apagar los
            // parches de costa no lo baja. Dos sospechosos: el vertex (4 evaluaciones de
            // `harukaTerrainDetail` por vertice desde el corte continuo) o el fragment (Green,
            // espuma, absorcion). Se separan con el MISMO dibujo a dos tamaños de viewport: los
            // vertices son los mismos y los pixeles 1/4. Con c = V + F y c/4 = V + F/4:
            //     V = (4·c_cuarto − c_entero) / 3,   F = c_entero − V.
            // Escena: la costa de arriba (fondo 3 m, 200 m de altura, −3 grados), agua encendida.
            {
                s_fondo = -3.0f;
                r.setHeightSampler([](const glm::dvec3&, void*) { return s_fondo; }, nullptr);
                TextureHandle fl = makeFloor(-3.0f);
                std::vector<uint8_t> one(4, 0);
                auto timeCoast = [&](bool waterOn, int div, int frames) {
                    Haruka::World::Terrain::TerrainNodeRenderer::Water wc; wc.heightTex = fl; wc.oceanParams = oceanR; wc.on = waterOn;
                    r.setWater(wc);
                    auto frame = [&]() {
                        if (Context* c = g_dev->beginFrame()) {
                            r.prepare(c, cam, pc, R, fwdH, radPerPx, cone);
                            ClearValues cv; cv.clearColor = true; cv.clearDepth = true; cv.depth = 0.0f;
                            c->beginRenderPass({}, cv);
                            c->setViewport(0, 0, w / div, h / div);
                            r.draw(c, cam, pc, R, mvpH);
                            // ⚠️ Y SE DEJA COMO ESTABA: en GL el viewport persiste entre pases y el
                            // test siguiente ("LINEA DEL MAR") leia un cuadro a 128x128 con el resto
                            // negro (100 % negro, 0 % agua). En Vulkan no se notaba.
                            c->setViewport(0, 0, w, h);
                            c->endRenderPass();
                            g_dev->endFrame(); pumpWindowEvents();
                        }
                    };
                    for (int f = 0; f < 8; ++f) frame();
                    g_dev->readPixels(0, 0, 1, 1, Format::RGBA8, one.data());   // sync
                    const auto t0 = std::chrono::high_resolution_clock::now();
                    for (int f = 0; f < frames; ++f) frame();
                    g_dev->readPixels(0, 0, 1, 1, Format::RGBA8, one.data());
                    return std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t0).count() / frames;
                };
                const double tOff1 = timeCoast(false, 1, 30), tOff2 = timeCoast(false, 2, 30);
                const double tOn1  = timeCoast(true,  1, 30), tOn2  = timeCoast(true,  2, 30);
                const double agua1 = tOn1 - tOff1, agua2 = tOn2 - tOff2;
                const double aguaV = std::max((4.0 * agua2 - agua1) / 3.0, 0.0), aguaF = agua1 - aguaV;
                const double terrV = std::max((4.0 * tOff2 - tOff1) / 3.0, 0.0), terrF = tOff1 - terrV;
                const bool vs = (tOff1 > 15.5 && tOff1 < 18.0);
                std::printf("    AGUA, VERTICE O PIXEL (costa 3 m, %dx%d contra %dx%d): terreno %.3f / %.3f ms · agua %.3f / %.3f ms\n"
                            "      -> agua: vertice %.3f ms (%.0f %%) · pixel %.3f ms  |  terreno: vertice %.3f ms (%.0f %%) · pixel %.3f ms%s\n",
                            w, h, w / 2, h / 2, tOff1, tOff2, agua1, agua2,
                            aguaV, agua1 > 0 ? 100.0 * aguaV / agua1 : 0.0, aguaF,
                            terrV, tOff1 > 0 ? 100.0 * terrV / tOff1 : 0.0, terrF,
                            vs ? "  (VSYNC: no vale)" : "");
                {
                    // DONDE ESTAN LOS VERTICES: nodos de agua por zancada y triangulos. Un nodo cuesta
                    // (129/zancada)^2 vertices este donde este, asi que la cuenta por zancada dice
                    // que parte del pase es la malla fina de cerca y que parte el numero de nodos.
                    const auto& st = r.stats();
                    std::printf("      nodos de agua %zu (%zu con mas zancada que el terreno) · %.2f M tris de agua, %.2f M de terreno\n"
                                "      por zancada (1,2,4,8,16,32,64): agua", st.waterNodes, st.waterCoarsened,
                                st.waterTris / 1e6, st.tris / 1e6);
                    for (int k = 0; k < 7; ++k) std::printf(" %zu", st.waterByStride[k]);
                    std::printf("  ·  tris terreno (M)");
                    for (int k = 0; k < 7; ++k) std::printf(" %.2f", st.trisByStride[k] / 1e6);
                    std::printf("\n");
                }
                CHECK(vs || agua1 > 0.0, "el coste del agua en la costa queda medido");
                baselineMetric("agua.costa_ms", agua1, 0.30, true, true, !vs);
                baselineMetric("agua.costa_vertice_ms", aguaV, 0.30, true, true, !vs);
                r.setWater(Haruka::World::Terrain::TerrainNodeRenderer::Water{});
                g_dev->destroy(fl);
            }
        }
        // Without written waves this bench's water is still: its "roughness" is quantisation noise, so it is
        // only judged when there is real roughness to measure.
        if (rMax > 1.0)
            CHECK(jump < 0.25 * rMax, "el mar NO cambia de rugosidad en un escalon (anillo de zancada): el mayor salto entre filas es menos del 25 % del maximo");
        else
            std::printf("    ANILLOS: agua quieta (rugosidad < 1 nivel de luz): nada que juzgar\n");
        g_dev->destroy(floorR); g_dev->destroy(oceanR);
    }

    // ── ⚠️ BLOQUES NEGROS EN LA LINEA DEL MAR (captura de Andoni, 18-09) ────────────────────────
    // Desde 2 m mirando al horizonte con MAR en todo el suelo, en la banda justo bajo el horizonte
    // (0,05-1,5 grados) no puede haber pixeles NEGROS: o es agua (azul) o es cielo/nada. Se cuentan
    // los negros por FILA para ver si van a bloques (nodos) y se imprime.
    {
        Haruka::World::Water::OceanState stH = Haruka::World::Water::oceanDefaultState();
        stH.seaLevelM = 0.0f;
        BufferHandle oceanH = makeOceanStateUBO(stH);
        TextureHandle floorTex = makeFloor(-500.0f);
        Haruka::World::Terrain::TerrainNodeRenderer::Water wcfg;
        wcfg.heightTex = floorTex; wcfg.oceanParams = oceanH; wcfg.on = true;
        r.setWater(wcfg);
        const glm::dvec3 cam = pc + up0 * (R + 2.0);
        const glm::dvec3 fwd = glm::normalize(glm::cross(up0, glm::dvec3(0, 1, 0)));
        const float aspect = (float)w / (float)h;
        const float fCot   = 1.0f / std::tan((float)fovY * 0.5f);
        glm::mat4 proj(0.0f);
        proj[0][0] = fCot / aspect; proj[1][1] = fCot; proj[2][3] = -1.0f; proj[3][2] = 1.0f;
        const glm::mat4 mvp = proj * glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0.0f), glm::vec3(fwd), glm::vec3(up0))));
        std::vector<uint8_t> px((size_t)w * h * 4, 0xAA);
        for (int f = 0; f < 12; ++f) {
            Context* ctx = g_dev->beginFrame();
            if (!ctx) break;
            r.prepare(ctx, cam, pc, R, fwd, radPerPx, cone);
            ClearValues cv; cv.clearColor = true; cv.clearDepth = true;
            cv.color[0] = 0.0f; cv.color[1] = 0.0f; cv.color[2] = 0.0f; cv.color[3] = 1.0f; cv.depth = 0.0f;
            ctx->beginRenderPass({}, cv);
            r.draw(ctx, cam, pc, R, mvp);
            ctx->endRenderPass();
            if (!isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
            g_dev->endFrame(); pumpWindowEvents();
            if (isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
        }
        // Filas: el horizonte geometrico esta a −0,045 grados desde 2 m; la mitad "agua" del cuadro es
        // la que tiene agua (azul). Se busca la orientacion por donde hay azul.
        const double tanHalf = std::tan(fovY * 0.5);
        size_t blueTop = 0, blueBot = 0;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            const size_t k = ((size_t)y * w + x) * 4;
            if (px[k+2] > px[k] + 4 && px[k+2] > 8) { if (y < h / 2) ++blueTop; else ++blueBot; }
        }
        const bool waterIsTop = blueTop > blueBot;
        size_t nBand = 0, nBlack = 0, nBlue = 0; int rowsWithBlack = 0;
        for (int y = 0; y < h; ++y) {
            double e = std::atan(((h * 0.5 - (y + 0.5)) / (h * 0.5)) * tanHalf) * 180.0 / 3.14159265358979;
            if (waterIsTop) e = -e;                       // e < 0 = bajo el horizonte
            if (e > -0.05 || e < -1.5) continue;
            size_t rowBlack = 0;
            for (int x = 0; x < w; ++x) {
                const size_t k = ((size_t)y * w + x) * 4;
                if (px[k] == 0xAA && px[k+1] == 0xAA && px[k+2] == 0xAA) continue;
                ++nBand;
                if (px[k] < 6 && px[k+1] < 6 && px[k+2] < 6) { ++nBlack; ++rowBlack; }
                else if (px[k+2] > px[k] + 4 && px[k+2] > 8) ++nBlue;
            }
            if (rowBlack > 0) ++rowsWithBlack;
        }
        std::printf("    LINEA DEL MAR desde 2 m (banda 0,05-1,5 grados bajo el horizonte): %zu px · agua %.1f %% · NEGRO %.1f %% (en %d filas)\n",
                    nBand, nBand ? 100.0 * nBlue / nBand : 0.0, nBand ? 100.0 * nBlack / nBand : 0.0, rowsWithBlack);
        CHECK(nBand > 0 && nBlack < nBand / 50, "bajo el horizonte, sobre el mar, no hay pixeles negros (< 2 %)");
        g_dev->destroy(floorTex); g_dev->destroy(oceanH);
    }

    // ⚠️ EL CENTINELA PRIMERO: un `readPixels` que no escribe deja 0xAA y el conteo daria 0, o sea
    // que el test acusaria al pase de no dibujar cuando el que fallo fue el instrumento. Ya paso una
    // vez en el camino de Vulkan.
    // ── ⚠️ EL COSTE DEL PASE DE AGUA, QUE NUNCA SE HABIA MEDIDO ────────────────────────────────
    //
    // Estaba en la lista de deudas: *"el perfil de rendimiento del agua no se ha corrido nunca"*, y
    // encima se acaba de DOBLAR el trabajo del vertice (4 -> 8 trenes de Gerstner). Doblar un coste
    // desconocido es exactamente lo que paso con el geomorph, asi que aqui se mide.
    //
    // El metodo: el MISMO pase con `Water::on` en false y en true, 40 frames cada uno, y un
    // `readPixels` al final de cada tanda que FUERZA el sync — sin el se estaria midiendo lo que
    // tarda la CPU en encolar, no lo que tarda la GPU en dibujar. La diferencia es el agua.
    {
        TextureHandle floorTex = makeFloor(-500.0f);
        std::vector<uint8_t> one(4, 0);
        const glm::dvec3 camT = up0 * (R + 3000.0);
        const glm::dvec3 fwdT = -up0;
        const glm::dvec3 vupT = glm::normalize(glm::cross(fwdT, glm::dvec3(0, 1, 0)));
        const float aspectT = (float)w / (float)h;
        const float fCotT   = 1.0f / std::tan((float)fovY * 0.5f);
        glm::mat4 projT(0.0f);
        projT[0][0] = fCotT / aspectT; projT[1][1] = fCotT;
        projT[2][3] = -1.0f;           projT[3][2] = 1.0f;
        const glm::mat4 mvpT = projT * glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0.0f),
                                                    glm::vec3(fwdT), glm::vec3(vupT))));
        auto timeFrames = [&](bool waterOn, int frames) {
            Haruka::World::Terrain::TerrainNodeRenderer::Water wc;
            wc.heightTex = floorTex; wc.oceanParams = oceanUBO; wc.on = waterOn;
            r.setWater(wc);
            // Calentamiento: la primera pasada crea/compila y mediria eso.
            for (int f = 0; f < 8; ++f) {
                if (Context* c = g_dev->beginFrame()) {
                    r.prepare(c, camT, pc, R, fwdT, radPerPx, cone);
                    ClearValues cv; cv.clearColor = true; cv.clearDepth = true; cv.depth = 0.0f;
                    c->beginRenderPass({}, cv); r.draw(c, camT, pc, R, mvpT); c->endRenderPass();
                    g_dev->endFrame(); pumpWindowEvents();
                }
            }
            g_dev->readPixels(0, 0, 1, 1, Format::RGBA8, one.data());   // sync
            const auto t0 = std::chrono::high_resolution_clock::now();
            for (int f = 0; f < frames; ++f) {
                if (Context* c = g_dev->beginFrame()) {
                    r.prepare(c, camT, pc, R, fwdT, radPerPx, cone);
                    ClearValues cv; cv.clearColor = true; cv.clearDepth = true; cv.depth = 0.0f;
                    c->beginRenderPass({}, cv); r.draw(c, camT, pc, R, mvpT); c->endRenderPass();
                    g_dev->endFrame(); pumpWindowEvents();
                }
            }
            g_dev->readPixels(0, 0, 1, 1, Format::RGBA8, one.data());   // sync: cierra la cuenta
            return std::chrono::duration<double, std::milli>(
                       std::chrono::high_resolution_clock::now() - t0).count() / (double)frames;
        };
        const double msOff = timeFrames(false, 40);
        const double msOn  = timeFrames(true,  40);
        std::printf("    COSTE DEL PASE: terreno solo %.3f ms/frame · terreno+agua %.3f ms/frame"
                    "  ->  el agua cuesta %.3f ms (%.1f %% de un frame de 16,7)\n",
                    msOff, msOn, msOn - msOff, 100.0 * (msOn - msOff) / 16.7);
        // (sin olas escritas por vértice desde el 14-11)
        // ⚠️ Y SI HAY VSYNC, ESTA CIFRA NO VALE. Con FIFO cualquier ms/frame se clava en 16,67 y la
        // diferencia mide el hueco que sobra, no el pase. Es la trampa que ya esta escrita en el
        // TODO ("para medir tiempos, HARUKA_NO_VSYNC=1") y sin este aviso la segunda pasada del banco
        // publicaria 0,1 ms como si fuera el coste del agua.
        const bool vsync = (msOff > 15.5 && msOff < 18.0);
        if (vsync)
            std::printf("    \033[33m⚠️ la base son %.1f ms = VSYNC (FIFO): esta medida NO es el coste del "
                        "pase. Repite con HARUKA_NO_VSYNC=1.\033[0m\n", msOff);
        CHECK(msOff > 0.0 && msOn > 0.0, "el coste del pase de agua queda MEDIDO (deuda cerrada)");
        // No se fija un techo: la cifra depende de la GPU del que corra el banco. Lo que se fija es
        // que el agua no multiplique el pase, que es la forma en que esto se volveria un problema.
        CHECK(vsync || msOn < msOff * 6.0 + 1.0,
              "el agua no multiplica por 6 el coste del pase de terreno (salvo con vsync, que no mide)");
        baselineMetric("agua.pase_ms", msOn - msOff, 0.30, true, true, !vsync);
        baselineMetric("terreno.pase_ms", msOff, 0.30, true, true, !vsync);
        r.setWater(Haruka::World::Terrain::TerrainNodeRenderer::Water{});
        g_dev->destroy(floorTex);
    }

    CHECK(sSea < total / 2, "el readback escribio (si no, el conteo no significa nada)");
    CHECK(blueSea > total / 20, "el pase de nodos DIBUJA agua sobre un fondo de mar");
    // CONTRAPRUEBA: sobre tierra el mismo pase no debe pintar ni una gota. Sin esto, "hay pixeles
    // azules" no distingue el agua de cualquier cosa que el pase pinte.
    CHECK(blueLand < blueSea / 10,
          "CONTRAPRUEBA: sobre TIERRA el agua se descarta — es la profundidad quien manda");
    r.shutdown();
    if (valid(oceanUBO)) g_dev->destroy(oceanUBO);
}

// ================================================================================================
// A CRATER BELOW SEA LEVEL FILLS WITH SEA — ON SCREEN TOO.
//
// `terrain_node_water.vert` must measure depth against the ground WITH the bowl (`lib/surface_bowls.glsl`,
// like `TerrainSampler::heightAt` with `surfaceDeltaM`). Scene: dry ground at +3500 m (± 915 m relief),
// sea at +2000 m, and a 4500 m deep, 2500 m radius crater under the camera (its floor at −1000 ± 915 m:
// sea). COUNTER-PROOF: the same scene without the crater has no water.
void testNodeWaterCrater()
{
    BEGIN("agua: un crater bajo la cota del mar se LLENA (el fondo del agua baja con el hoyo)");

    using namespace Haruka::World::Terrain;
    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);
    TerrainNodeRenderer r;
    if (!r.init(g_dev, Haruka::Renderer::Shader::baseDir() + "shaders/", 256)) {
        CHECK(false, "init del pase"); return;
    }
    uint32_t uw = 0, uh = 0; g_dev->framebufferSize(uw, uh);
    const int w = (uw > 0) ? (int)uw : 256, h = (uh > 0) ? (int)uh : 256;
    const double fovY = 60.0 * 3.14159265358979 / 180.0;
    const double radPerPx = fovY / (double)h;
    const double cone = nodeFrustumConeHalfAngle(fovY, (double)w / (double)h);
    const glm::dvec3 up0 = glm::normalize(glm::dvec3(1.0, 0.05, 0.03));
    const bool isVk = (g_dev->backend() == Backend::Vulkan);

    const float floorM = 3500.0f, seaM = 2000.0f, craterR = 2500.0f, craterD = 4500.0f;
    std::vector<float> fd(8, floorM);
    TextureDesc td; td.width = 4; td.height = 2; td.format = Format::R32F;
    td.filter = Filter::Linear; td.wrap = Wrap::ClampToEdge; td.mipmaps = false; td.initialData = fd.data();
    TextureHandle floorTex = g_dev->createTexture(td);
    Haruka::World::Water::OceanState st = Haruka::World::Water::oceanDefaultState();
    st.seaLevelM = seaM;
    BufferHandle oceanUBO = makeOceanStateUBO(st);
    TerrainNodeRenderer::Water wcfg;
    wcfg.heightTex = floorTex; wcfg.oceanParams = oceanUBO; wcfg.on = true;
    wcfg.seaMarginM = seaM + 15.0f;
    r.setWater(wcfg);

    // Al nadir desde +6000 m (por encima de cualquier pico: 3500 + 915). Reversed-Z infinita, como
    // `testNodeWaterDraws` (ver allí por qué `glm::perspective` no vale).
    const glm::dvec3 cam = pc + up0 * (R + 6000.0);
    const glm::dvec3 fwd = -up0;
    const glm::dvec3 vup = glm::normalize(glm::cross(fwd, glm::dvec3(0, 1, 0)));
    const float fCot = 1.0f / std::tan((float)fovY * 0.5f);
    glm::mat4 proj(0.0f);
    proj[0][0] = fCot / ((float)w / (float)h); proj[1][1] = fCot; proj[2][3] = -1.0f; proj[3][2] = 1.0f;
    const glm::mat4 mvp = proj * glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0.0f), glm::vec3(fwd), glm::vec3(vup))));

    auto waterPixels = [&](bool crater) {
        TerrainNodeRenderer::Shade sh;
        if (crater) {
            // Centro RELATIVO AL OJO, en el suelo nominal bajo la cámara; u = vertical, w = hondo.
            sh.craterC.push_back(glm::vec4(glm::vec3(up0 * (double)(floorM - 6000.0f)), craterR));
            sh.craterU.push_back(glm::vec4(glm::vec3(up0), craterD));
        }
        r.setShade(sh);
        std::vector<uint8_t> px((size_t)w * h * 4, 0xAA);
        for (int f = 0; f < 12; ++f) {
            Context* ctx = g_dev->beginFrame();
            if (!ctx) break;
            r.prepare(ctx, cam, pc, R, fwd, radPerPx, cone);
            ClearValues cv; cv.clearColor = true; cv.clearDepth = true; cv.depth = 0.0f;
            ctx->beginRenderPass({}, cv);
            r.draw(ctx, cam, pc, R, mvp);
            ctx->endRenderPass();
            if (!isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
            g_dev->endFrame();
            pumpWindowEvents();
            if (isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
        }
        // Mismo discriminante que `testNodeWaterDraws`: el agua es la única con B > R.
        size_t blue = 0, sentinel = 0;
        for (size_t k = 0; k < px.size(); k += 4) {
            if (px[k] == 0xAA && px[k+1] == 0xAA && px[k+2] == 0xAA) { ++sentinel; continue; }
            if (px[k+2] > px[k] + 4 && px[k+2] > 8) ++blue;
        }
        std::printf("    %s: %zu px de agua (%.1f %%) · centinela %zu\n", crater ? "con CRATER" : "sin crater",
                    blue, 100.0 * (double)blue / ((double)w * h), sentinel);
        CHECK(sentinel < (size_t)w * h / 2, "el readback escribio (si no, el conteo no significa nada)");
        return blue;
    };
    const size_t total = (size_t)w * h;
    const size_t withC = waterPixels(true);
    const size_t noC   = waterPixels(false);
    CHECK(withC > total / 20, "el crater que baja de la cota del mar se LLENA de agua en pantalla");
    CHECK(noC * 10 < withC + 1, "CONTRAPRUEBA: sin el crater el mismo suelo esta seco — es el hoyo quien trae el agua");
    r.setShade(TerrainNodeRenderer::Shade{});
    r.shutdown();
    g_dev->destroy(floorTex);
    if (valid(oceanUBO)) g_dev->destroy(oceanUBO);
}



// ⚠️ SIN USO desde el commit 5025b4f (nadie la llama). Se conserva al partir RHITestMain.cpp por si un
// test de agua la recupera; si no, se puede borrar.
// ================================================================================================
// EL MAR DIBUJA PÍXELES, Y SOLO DONDE HAY AGUA.
//
// ⚠️ POR QUÉ NO BASTA CON "¿ENLAZA EL PIPELINE?". Se escribió antes un test que solo comprobaba que
// `createPipeline` devolviera un handle válido, se le hizo la CONTRAPRUEBA —romper `ocean_far.vert`
// quitándole el varying `vLoc`, que es el bug real que tumbó la esfera del océano— y el test SIGUIÓ
// PASANDO. El enlazado de módulos SPIR-V tolera una entrada que nadie escribe; el error solo salta
// por el camino GLSL. Un test que no falla cuando el bug está es una tautología: peor que nada,
// porque da confianza falsa.
//
// Esto mira PÍXELES, que es lo único que el usuario ve. Y no comprueba "hay algo": comprueba que el
// shader DISCRIMINA. Con el mismo pipeline y la misma geometría, cambiando UN dato de entrada:
//
//   fondo a -1000 m (océano) → tiene que ESCRIBIR   (hay agua)
//   fondo a +1000 m (tierra) → tiene que DESCARTAR  (no hay agua)
//
// Si las dos salen iguales, algo está roto aunque todo "funcione": el discard, la profundidad, el
// muestreo del bake o la propia superficie. Y de paso caza NaN y saturaciones, que son las dos
// formas en que este motor se ha roto hoy en Vulkan.
// ================================================================================================
[[maybe_unused]] static bool oceanDrawsPixels(float bakeHeightM, uint8_t out[4])
{
    // Bake de altura sintético: una textura 1x1 con la cota que queramos. `harukaSampleHeightField`
    // la lee con texelFetch, así que un solo téxel basta para decidir mar o tierra.
    TextureDesc td;
    td.width = td.height = 1;
    td.format = Format::R32F;
    td.filter = Filter::Nearest;
    td.wrap   = Wrap::ClampToEdge;
    td.initialData = &bakeHeightM;
    TextureHandle height = g_dev->createTexture(td);
    if (!valid(height)) return false;

    // SimplePlanetUBO. uMVP = identidad y uCenter = 0 para que los vértices caigan tal cual en clip
    // space: así el triángulo cubre la pantalla sin depender de una cámara real.
    struct PlanetUBO {
        float mvp[16];
        float center[4], lightDir[4], lightColor[4], ambient[4], extra[4], debug[4], texAnchor[4];
    } u{};
    u.mvp[0] = u.mvp[5] = u.mvp[10] = u.mvp[15] = 1.0f;
    u.lightDir[1]   = 1.0f;                                  // sol al cénit
    u.lightColor[0] = u.lightColor[1] = u.lightColor[2] = 1.0f;
    u.ambient[0] = 0.2f; u.ambient[1] = 0.2f; u.ambient[2] = 0.3f;
    u.extra[3] = 6371000.0f;                                 // radio del planeta
    u.debug[2] = 1.0f;                                       // hay bake de altura
    BufferHandle ubo = g_dev->createBuffer(BufferUsage::Uniform, sizeof(u), &u, BufferMemory::Dynamic);

    // Campo de agua interior: presente pero VACÍO (misc.w = 0). Se ata SIEMPRE porque en Vulkan un
    // bloque sin atar es indefinido — la misma regla que el motor aprendió con el UBO de marea.
    struct InlandUBO { float anchor[4], tanU[4], tanV[4], misc[4]; } iu{};
    BufferHandle inlandUbo = g_dev->createBuffer(BufferUsage::Uniform, sizeof(iu), &iu, BufferMemory::Dynamic);
    float zero = 0.0f;
    BufferHandle inlandSsbo = g_dev->createBuffer(BufferUsage::Storage, sizeof(zero), &zero, BufferMemory::Dynamic);

    // Un triángulo que cubre la pantalla, en el formato que espera `ocean_far.vert` (pos3 + normal3).
    const float verts[] = {
        -1.0f, -1.0f, 1.0f,   0.0f, 0.0f, 1.0f,
         3.0f, -1.0f, 1.0f,   0.0f, 0.0f, 1.0f,
        -1.0f,  3.0f, 1.0f,   0.0f, 0.0f, 1.0f,
    };
    BufferHandle vb = g_dev->createBuffer(BufferUsage::Vertex, sizeof(verts), verts, BufferMemory::Static);

    const std::string sh = Haruka::Renderer::Shader::baseDir() + "shaders/";
    const std::string vs = sh + "planet/ocean_far.vert", fs = sh + "planet/ocean.frag";
    PipelineDesc pd;
    pd.vertexPath   = vs.c_str();
    pd.fragmentPath = fs.c_str();
    pd.vertexLayout.strides    = { (uint32_t)(6 * sizeof(float)) };
    pd.vertexLayout.attributes = { { 0, 0, Format::RGB32F },
                                   { 1, (uint32_t)(3 * sizeof(float)), Format::RGB32F } };
    pd.topology     = PrimitiveTopology::Triangles;
    pd.depth.test   = false; pd.depth.write = false;
    pd.cull         = CullMode::None;
    pd.blend.enable = false;                 // sin mezcla: lo que se lee es lo que escribió el shader
    PipelineHandle pipe = g_dev->createPipeline(pd);
    if (!valid(pipe)) {
        g_dev->destroy(height); g_dev->destroy(ubo); g_dev->destroy(vb);
        g_dev->destroy(inlandUbo); g_dev->destroy(inlandSsbo);
        return false;
    }

    const bool isVk = (g_dev->backend() == Backend::Vulkan);
    Context* c = g_dev->beginFrame();
    if (c) {
        ClearValues cv;
        cv.clearColor = true;
        cv.color[0] = 1.0f; cv.color[1] = 0.0f; cv.color[2] = 0.0f; cv.color[3] = 1.0f;  // ROJO
        cv.clearDepth = true; cv.depth = 0.0f;
        c->beginRenderPass({}, cv);
        c->bindPipeline(pipe);
        c->bindUniformBuffer(0, ubo);
        c->bindUniformBuffer(24, inlandUbo);
        c->bindStorageBuffer(25, inlandSsbo);
        c->bindTexture(16, height);
        c->bindVertexBuffer(vb);
        c->draw(3);
        c->endRenderPass();
    }
    std::memset(out, 0, 4);
    if (!isVk) g_dev->readPixels(128, 128, 1, 1, Format::RGBA8, out);
    g_dev->endFrame();
        pumpWindowEvents();
    if (isVk)  g_dev->readPixels(128, 128, 1, 1, Format::RGBA8, out);

    g_dev->destroy(pipe); g_dev->destroy(height); g_dev->destroy(ubo);
    g_dev->destroy(vb); g_dev->destroy(inlandUbo); g_dev->destroy(inlandSsbo);
    return true;
}

// ── THE SHORE OF A LAKE IS CUT BY THE TERRAIN, PER PIXEL ────────────────────────────────────────
//
// Andoni's captures (11-10 and 12-10): lakes with straight edges and angles, ignoring the contour
// lines. Three causes, each measured here:
//   1. The shore was where the interpolated DEPTH crossed zero inside each water triangle, against a
//      dry neighbour that had the SEA's level (0 m): a polygon of the window's 62 m texels. Now the GPU
//      copy of the window carries the lake level two texels past the shore (`lakeWindowGpu`) and
//      those vertices are a sheet at the lake level that the terrain's depth cuts.
//   2. The water node filter read the window WITHOUT that band (`lakeLevelAt`): a node on the band
//      held no lake sample, was not drawn, and the lake ended on the node's edges. The planet now
//      gives the filter the drawn level (`lakeDrawnLevelAt`); this test uses the same CPU sampler.
//   3. The water's vertex law measured the distance to the SEA's surface: over a lake at 400 m with
//      the eye 60 m above, the water "was" 460 m away and took ~30 m quads, and the end of the band
//      was cut by one triangle across the whole view. Before the fix, scene "band end": 4091 wrong.
//   4. (12-10, terraced blue slabs with walls on a slope) The band was carried into EVERY dry texel,
//      also a lower one — the lake's outlet, downhill: a slab over falling ground ended by a wall.
//      Now only into a shore that rises to the level (`heightM`), and a triangle with a dry vertex
//      keeps the depth rule in the fragment. Scene "outlet".
//
// Measured: a lake in the window (its west half, level = the ground under the eye + 0.5 m, calm) over
// the detail terrain, 60 m up. For each pixel the CPU twin of the terrain says where the ray meets the
// ground, and so whether that point is under the lake. On the lake's texels and the shore texels a
// pixel must be water exactly when its ground is below the level (0.3 m of margin both ways). Two
// scenes: the lake's texel edge under the eye, and the END of the shore band under the eye. CONTROL:
// the same window WITHOUT the shore texels (the old behaviour) misclassifies far more.
// `HARUKA_WATER_PNG=<dir>` dumps the frames and the truth maps (R = drawn water, G = ground below).
void testLakeShoreline()
{
    BEGIN("water: a lake's shore is cut by the terrain per pixel, not by texels, nodes or triangles");
    using namespace Haruka::World::Terrain;
    namespace Water = Haruka::World::Water;
    const double R = 6371000.0;
    const glm::dvec3 pc(0.0);
    const glm::dvec3 up0 = glm::normalize(glm::dvec3(1.0, 0.05, 0.03));
    uint32_t uw = 0, uh = 0; g_dev->framebufferSize(uw, uh);
    const int w = (uw > 0) ? (int)uw : 256, h = (uh > 0) ? (int)uh : 256;
    const bool isVk = (g_dev->backend() == Backend::Vulkan);
    const double fovY = 60.0 * 3.14159265358979 / 180.0;
    const double radPerPx = fovY / (double)h;
    const double cone = nodeFrustumConeHalfAngle(fovY, (double)w / (double)h);

    // A constant bake of 500 m (land) and the zero cube: the ground is 500 + detail, as the pass draws it.
    const float B0 = 500.0f;
    static float s_b0 = 500.0f; s_b0 = B0;
    std::vector<float> bake(8, B0);
    TextureDesc bd; bd.width = 4; bd.height = 2; bd.format = Format::R32F; bd.filter = Filter::Linear;
    bd.wrap = Wrap::ClampToEdge; bd.mipmaps = false; bd.initialData = bake.data();
    TextureHandle bakeTex = g_dev->createTexture(bd);
    std::vector<float> rgba((size_t)6 * 9 * 9 * 4, 0.0f);
    TextureDesc cd; cd.width = cd.height = 9; cd.layers = 6; cd.format = Format::RGBA32F;
    cd.filter = Filter::Nearest; cd.wrap = Wrap::ClampToEdge; cd.initialData = rgba.data();
    TextureHandle cubeTex = g_dev->createTexture(cd);
    auto groundAt = [&](const glm::dvec3& dir) {
        return (double)B0 + (double)terrainDetail(dir, R + (double)B0, 0.5f) * seaLevelAttenuation(B0);
    };

    TerrainNodeRenderer r;
    if (!r.init(g_dev, Haruka::Renderer::Shader::baseDir() + "shaders/", 4096)) { CHECK(false, "pass init"); return; }
    r.setBaseField(cubeTex);
    r.setHeightTex(bakeTex);
    // The node ranges from the FULL ground, as the planet gives them (`sampleHeight`): with the bake
    // alone (500 m) every node "lay" 100 m above the lake and the water filter dropped them all.
    r.setHeightSampler([](const glm::dvec3& d, void*) {
        return (float)((double)s_b0 + (double)terrainDetail(d, 6371000.0 + (double)s_b0, 0.5f) * seaLevelAttenuation(s_b0));
    }, nullptr);

    // The lake window, centred on `up0`: 256² over +-8 km (62.5 m a texel). The lake is its WEST half.
    const int WN = 256; const double halfM = 8000.0, texelM = 2.0 * halfM / WN;
    const double latC = std::asin(up0.y), lonC = std::atan2(up0.z, up0.x);
    const double halfLat = halfM / R, halfLon = halfLat / std::cos(latC);
    const double invSpanLon = 1.0 / (2.0 * halfLon), invSpanLat = 1.0 / (2.0 * halfLat);
    auto texelOf = [&](const glm::dvec3& d, double& tx, double& ty) {
        const double lat = std::asin(std::clamp(d.y, -1.0, 1.0)), lon = std::atan2(d.z, d.x);
        tx = ((lon - lonC) * invSpanLon + 0.5) * WN; ty = ((lat - latC) * invSpanLat + 0.5) * WN;
    };
    const glm::vec4 rect[3] = { glm::vec4((float)lonC, (float)latC, (float)invSpanLon, (float)invSpanLat) };
    BufferHandle rectUBO = g_dev->createBuffer(BufferUsage::Uniform, sizeof(rect), &rect, BufferMemory::Dynamic);
    Water::OceanState st = Water::oceanDefaultState();   // agua quieta (sin olas escritas desde el 14-11)
    BufferHandle oceanUBO = makeOceanStateUBO(st);
    const glm::dvec3 east(-std::sin(lonC), 0.0, std::cos(lonC));
    uint64_t epoch = 1;

    // eastTexels = where the eye is, in texels east of the lake's texel edge; the lake's level is the
    // ground under the eye + `aboveM`. Otherwise the dry side is a shore that RISES above the level —
    // what a fill reports for a dry texel next to a lake. `outlet` = what a fill reports on a spill
    // side: the first dry column is the RIM, at the level (a priority-flood never leaves a dry texel
    // lower than the lake next to it), and past it the ground FALLS (`heightM` = the real ground).
    // `upperM` > 0: TERRACES. Past a one-texel rim, a second lake `upperM` higher (the probe on the real
    // bake, 12-10: 1179 lakes in the 16 km window, band texels next to a lake up to 5.95 m away in level).
    auto scene = [&](const char* name, double eastTexels, double aboveM, bool outlet, double upperM = 0.0) {
        const glm::dvec3 eye = glm::normalize(up0 + east * (eastTexels * texelM / R));
        const double h0 = groundAt(eye);
        const float level = (float)(h0 + aboveM);
        std::vector<float> lv((size_t)WN * WN, Water::WATER_FILL_DRY), hm((size_t)WN * WN, 0.0f);
        for (int y = 0; y < WN; ++y)
            for (int x = 0; x < WN; ++x) {
                const size_t i = (size_t)y * WN + x;
                if (x < WN / 2) { lv[i] = level; hm[i] = level - 1.0f; continue; }
                if (upperM > 0.0) {
                    if (x == WN / 2) { hm[i] = level + (float)upperM + 0.1f; continue; }   // the rim between them
                    lv[i] = level + (float)upperM; hm[i] = level - 1.0f; continue;
                }
                if (!outlet) { hm[i] = level + 1.0f; continue; }
                if (x == WN / 2) { hm[i] = level + 0.1f; continue; }   // the rim
                // Past it, a slope that only falls. (With the real ground at the texel centres a hump
                // past the rim — measured: 407.87 m against a lake at 407.48 — is a shore that rises and
                // rightly takes the level; its lower half then shows water cut on the texel's edges.
                // That is a limit of deciding per texel, not this cause.)
                hm[i] = level - 2.0f - 0.5f * (float)(x - WN / 2 - 1);
            }

        // 60 m up: there the drawn terrain IS its CPU twin to the millimetre (`v5: un frame entero`,
        // band 2-150 m), so the twin can say where the shore must be. From 400 m the two differ by up to
        // 1.35 m, which on a shallow lake moves the shore by metres: the measure judged that instead.
        const glm::dvec3 cam = pc + eye * (R + h0 + 60.0);
        const glm::dvec3 fwd = -eye;
        const glm::dvec3 vup = glm::normalize(glm::cross(fwd, glm::dvec3(0, 1, 0)));
        const float aspect = (float)w / (float)h, fCot = 1.0f / std::tan((float)fovY * 0.5f);
        glm::mat4 proj(0.0f);
        proj[0][0] = fCot / aspect; proj[1][1] = fCot; proj[2][3] = -1.0f; proj[3][2] = 1.0f;
        const glm::mat4 view = glm::lookAt(glm::vec3(0.0f), glm::vec3(fwd), glm::vec3(vup));
        const glm::mat4 mvp = proj * glm::mat4(glm::mat3(view));
        const glm::mat4 invVP = glm::inverse(mvp);

        // WATER = what changes against the same frame drawn WITHOUT the water pass. Not "blue": with
        // the default light this water comes out grey-blue (B barely above R) and a colour rule saw none.
        auto drawFrame = [&](std::vector<uint8_t>& px) {
            px.assign((size_t)w * h * 4, 0xAA);
            for (int f = 0; f < 12; ++f) {
                Context* ctx = g_dev->beginFrame();
                if (!ctx) break;
                r.prepare(ctx, cam, pc, R, fwd, radPerPx, cone);
                ClearValues cv; cv.clearColor = true; cv.clearDepth = true; cv.depth = 0.0f;
                ctx->beginRenderPass({}, cv);
                r.draw(ctx, cam, pc, R, mvp);
                ctx->endRenderPass();
                if (!isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
                g_dev->endFrame(); pumpWindowEvents();
                if (isVk && f == 11) g_dev->readPixels(0, 0, w, h, Format::RGBA8, px.data());
            }
        };
        std::vector<uint8_t> dryPx;
        { TerrainNodeRenderer::Water off; off.on = false; r.setWater(off); drawFrame(dryPx); }
        // Wrong pixels within TWO water quads of the band's end are the mesh's own transition (a
        // triangle with a sheet vertex and a dry one keeps the depth rule, and its diagonal is ~1.4
        // quads); farther in they are a defect. The quad the pass asks for here:
        // `waveVertexPx` (16, the game's) pixels at 60 m, never under `waveQuadMinM` (2 m).
        const double quadM = std::max(2.0, 16.0 * 60.0 * radPerPx);
        struct Count { size_t wrongWet = 0, wrongDry = 0, judged = 0, water = 0, deepWrong = 0, slab = 0; double worstFromEndM = 0.0; };
        auto measure = [&](int shoreTexels, bool useHeights) {
            Count c;
            std::vector<float> rg;
            Water::lakeWindowGpu(lv, WN, WN, shoreTexels, rg, useHeights ? &hm : nullptr);
            TextureDesc td; td.width = WN; td.height = WN; td.format = Format::R32F; td.filter = Filter::Nearest;
            td.wrap = Wrap::ClampToEdge; td.mipmaps = false; td.initialData = rg.data();
            TextureHandle win = g_dev->createTexture(td);
            // The node filter reads what the GPU draws, as the planet does (`lakeMaxIn`).
            auto drawn = std::make_shared<Water::LakeMaxMap>();
            drawn->build(rg, WN, WN);
            TerrainNodeRenderer::Water wc; wc.heightTex = bakeTex; wc.oceanParams = oceanUBO; wc.on = true;
            wc.lakeWinTex = win; wc.lakeWinUBO = rectUBO;
            // Terraces: 16 m water quads, what the game draws a few hundred metres away (16 px a
            // vertex). A ramp between two levels spans one quad; with the 2-4 m quads of 60 m up it
            // was 1.4 % of the lake and hid under any threshold.
            if (upperM > 0.0) wc.waveQuadMinM = 16.0f;
            wc.lakeMaxFn = [drawn, lonC, latC, invSpanLon, invSpanLat](const glm::dvec4& lonLat) {
                return Water::waterWindowMaxIn(*drawn, WN, WN, lonLat, lonC, latC, invSpanLon, invSpanLat);
            };
            wc.lakeEpoch = ++epoch;   // a new window: the filter's per-node cache must not answer
            r.setWater(wc);
            std::vector<uint8_t> px;
            drawFrame(px);
            // Rows by the backend, not `detectRowFlip`: that one looks for the sun, and looking at the
            // nadir there is none (it guessed, and the CPU truth came out mirrored). GL reads bottom-up;
            // VK reads top-down but this raw `mvp` has no Vulkan clip fix (y points down there), so VK
            // draws upside down and both end in the same order. Measured: either other choice mirrors.
            const bool flip = true;
            const char* dumpDir = std::getenv("HARUKA_WATER_PNG");
            const std::string tag = std::string(isVk ? "vk" : "gl") + "_shore_" + name + "_" + std::to_string(shoreTexels) + (useHeights ? "" : "_noheights");
            if (dumpDir) {
                std::vector<uint8_t> img(px.size());
                for (int y = 0; y < h; ++y) std::memcpy(&img[(size_t)y * w * 4], &px[(size_t)(flip ? h - 1 - y : y) * w * 4], (size_t)w * 4);
                Haruka::IO::writePNG(std::string(dumpDir) + "/" + tag + ".png", w, h, 4, img.data());
            }
            std::vector<uint8_t> truth(dumpDir ? (size_t)w * h * 4 : 0, 0);
            for (int y = 0; y < h; y += 2)
                for (int x = 0; x < w; x += 2) {
                    const int yy = flip ? (h - 1 - y) : y;
                    const size_t k = ((size_t)yy * w + x) * 4;
                    const bool water = std::abs((int)px[k] - (int)dryPx[k]) + std::abs((int)px[k + 1] - (int)dryPx[k + 1])
                                     + std::abs((int)px[k + 2] - (int)dryPx[k + 2]) > 6;
                    // The ray of this pixel, met with the ground by a few fixed-point steps (near nadir).
                    const glm::vec4 ndc((x + 0.5f) / w * 2.0f - 1.0f, 1.0f - (y + 0.5f) / h * 2.0f, 0.5f, 1.0f);
                    glm::vec4 wv = invVP * ndc; const glm::dvec3 ray = glm::normalize(glm::dvec3(wv) / (double)wv.w);
                    double t = 60.0;
                    glm::dvec3 p;
                    for (int it = 0; it < 8; ++it) {
                        p = cam + ray * t;
                        const glm::dvec3 d = glm::normalize(p - pc);
                        const double alt = glm::length(p - pc) - (R + groundAt(d));
                        t += alt / std::max(-glm::dot(ray, d), 0.2);
                    }
                    const glm::dvec3 d = glm::normalize(p - pc);
                    double tx, ty; texelOf(d, tx, ty);
                    if (water) ++c.water;
                    // A SLAB: water past the lake's texels (more than ~6 m out) over ground that is not a
                    // shore rising to the level. Only meaningful on an outlet side, where nothing may be drawn.
                    if (outlet && water && tx > WN * 0.5 + 1.1) ++c.slab;   // past the rim column
                    if (outlet) continue;   // the truth below assumes a rising shore
                    // Judged only where the truth is known: the lake's texels and the shore band.
                    // (Terraces: only the LOWER lake's texels, where the truth is its level.)
                    if (tx >= WN * 0.5 + (upperM > 0.0 ? 0.0 : (double)Water::LAKE_WINDOW_SHORE_TEXELS)) continue;
                    const double g = groundAt(d);
                    if (!truth.empty())
                        for (int q = 0; q < 4; ++q) {
                            const size_t o = ((size_t)(y + q / 2) * w + x + q % 2) * 4;
                            truth[o] = water ? 255 : 0; truth[o + 1] = g < level ? 255 : 0; truth[o + 2] = 0; truth[o + 3] = 255;
                        }
                    bool wrong = false;
                    if (g < level - 0.3)      { ++c.judged; if (!water) { ++c.wrongDry; wrong = true; } }
                    else if (g > level + 0.3) { ++c.judged; if (water) { ++c.wrongWet; wrong = true; } }
                    if (wrong) {
                        const double fromEndM = (WN * 0.5 + Water::LAKE_WINDOW_SHORE_TEXELS - tx) * texelM;
                        c.worstFromEndM = std::max(c.worstFromEndM, fromEndM);
                        if (fromEndM > 2.0 * quadM) ++c.deepWrong;
                    }
                }
            if (dumpDir) Haruka::IO::writePNG(std::string(dumpDir) + "/" + tag + "_truth.png", w, h, 4, truth.data());
            g_dev->destroy(win);
            return c;
        };
        const std::string n(name);
        if (outlet) {
            const Count now = measure(Water::LAKE_WINDOW_SHORE_TEXELS, true), first = measure(Water::LAKE_WINDOW_SHORE_TEXELS, false);
            std::printf("    [%s] eye %.2f texels east of the lake's edge, past the rim the ground FALLS (lake %.1f m over the ground under the eye)\n",
                        name, eastTexels, aboveM);
            std::printf("      WITH the rising-shore rule: %zu water · %zu water pixels past the rim, over falling ground (a slab)\n", now.water, now.slab);
            std::printf("      CONTROL, the band into every dry texel (11-10): %zu water · %zu slab pixels\n", first.water, first.slab);
            CHECK(now.slab * 100 < 2 * (size_t)(w * h / 4), ("[" + n + "] no slab past an outlet: under 2 % of the view").c_str());
            CHECK(first.slab > 10 * now.slab + 200, ("[" + n + "] CONTROL: carrying the level into a lower texel draws the slab").c_str());
            return;
        }
        if (upperM > 0.0) {
            const Count now = measure(Water::LAKE_WINDOW_SHORE_TEXELS, true);
            std::printf("    [%s] lower lake %.1f m, the upper one %.1f m higher past a one-texel rim: %zu pixels of the lower lake judged\n",
                        name, level, upperM, now.judged);
            std::printf("      water over HIGHER ground (a ramp from the upper level) %zu · dry over lower ground %zu\n",
                        now.wrongWet, now.wrongDry);
            CHECK(now.judged > 200, ("[" + n + "] there is a lower lake to judge").c_str());
            CHECK((now.wrongWet + now.wrongDry) * 100 < now.judged * 2,
                  ("[" + n + "] the lower lake stays at ITS level: under 2 % wrong (no ramp from the upper lake's level)").c_str());
            return;
        }
        const Count now = measure(Water::LAKE_WINDOW_SHORE_TEXELS, true), old = measure(0, true);
        std::printf("    [%s] eye %.2f texels east of the lake's edge, level %.1f m (ground under the eye %.1f): %zu pixels judged\n",
                    name, eastTexels, level, h0, now.judged);
        std::printf("      WITH the shore (what runs): %zu water · water over HIGHER ground %zu · dry over LOWER ground %zu"
                    " · worst %.1f m from the band's end (a quad: %.1f m) · %zu wrong past two quads\n",
                    now.water, now.wrongWet, now.wrongDry, now.worstFromEndM, quadM, now.deepWrong);
        std::printf("      CONTROL without it (before): %zu water · water over higher %zu · dry over lower %zu\n",
                    old.water, old.wrongWet, old.wrongDry);
        CHECK(now.judged > 200, ("[" + n + "] there is a shore to judge (pixels on both sides of the level)").c_str());
        CHECK(now.deepWrong * 100 < now.judged * 2,
              ("[" + n + "] with the shore, under 2 % of the judged pixels are wrong farther than two water quads from the band's end").c_str());
        CHECK(old.wrongWet + old.wrongDry > 3 * (now.wrongWet + now.wrongDry) + 20 && old.deepWrong > 3 * now.deepWrong + 20,
              ("[" + n + "] CONTROL: without the shore (the old rule) far more are wrong").c_str());
    };
    scene("edge", 0.0, 0.5, false);       // the lake's texel edge under the eye: the old straight cut
    scene("band_end", 1.75, 0.5, false);  // the end of the shore band under the eye: nodes and quads, causes 2 and 3
    scene("outlet", 1.5, 3.0, true);      // past the rim the ground falls: no slab, no wall (cause 4)
    scene("terraces", -0.4, 0.5, false, 4.0);   // a lake 4 m higher past the rim: no ramp between them (cause 5)
    g_dev->destroy(bakeTex); g_dev->destroy(cubeTex); g_dev->destroy(rectUBO); g_dev->destroy(oceanUBO);
}

// ── LO QUE CUESTA EL PASE DE AGUA SOBRE NODOS, A 1080p, EN LA CAPITAL ─────────────────────────
//
// Las capturas del juego en la capital (18-12) dan al pase `v5.agua` 85-167 ms de GPU por frame,
// contra ~12 ms del pase de terreno sobre los MISMOS nodos. Este banco mide el agua ENCENDIDA contra
// APAGADA con los DATOS REALES: el bake de altura del juego (Survival/build/bin/bakes) y las 3 300
// plataformas de la capital (Survival/assets/settlements/capital/objects.json), con el ojo en la
// capital a 40 m sobre sus plataformas mirando en cuatro rumbos. Sin esos ficheros se salta.
void testNodeWaterCost()
{
    BEGIN("agua: coste del pase de nodos a 1080p en la capital (encendida contra apagada)");

    namespace fs = std::filesystem;
    using namespace Haruka::World::Terrain;
    const fs::path root = (fs::path(__FILE__).parent_path() / "../../../../Survival").lexically_normal();
    const fs::path objFile = root / "assets/settlements/capital/objects.json";
    std::string hf;
    if (fs::exists(root / "build/bin/bakes")) {
        fs::file_time_type best = fs::file_time_type::min();
        for (const auto& e : fs::directory_iterator(root / "build/bin/bakes"))
            if (e.path().string().ends_with("_height.hfield") && e.last_write_time() > best) { best = e.last_write_time(); hf = e.path().string(); }
    }
    if (!fs::exists(objFile) || hf.empty()) { std::printf("    (sin capital o sin bake: se salta)\n"); return; }

    // El planeta donde lo pone la escena del juego (main.scene: Earth).
    const glm::dvec3 PC(149597872.0, 0.0, 10000.0);
    int32_t hw = 0, hh = 0; float baseR = 0.0f;
    std::vector<float> height;
    {
        std::ifstream f(hf, std::ios::binary);
        char magic[4]; int32_t ver = 0;
        f.read(magic, 4); f.read((char*)&ver, 4); f.read((char*)&hw, 4); f.read((char*)&hh, 4); f.read((char*)&baseR, 4);
        height.resize((size_t)std::max(hw, 0) * (size_t)std::max(hh, 0));
        f.read((char*)height.data(), (std::streamsize)(height.size() * sizeof(float)));
        CHECK(f.good() && hw > 0 && hh > 0, "el bake del juego carga");
        if (!f.good()) return;
    }
    const double R = (double)baseR;
    const glm::dvec3 pc(0.0);
    std::vector<TerrainPad> padList;
    std::string err;
    padsFromSceneFile(objFile.string(), PC, padList, &err);
    CHECK(padList.size() > 1000, "las plataformas de la capital cargan");
    if (padList.empty()) { std::printf("    %s\n", err.c_str()); return; }
    TerrainPads pads; pads.setRadius(R); pads.addGroup(padList);
    glm::dvec3 up0(0.0); double padTop = -1e9;
    for (const auto& p : padList) { up0 += p.center; padTop = std::max(padTop, p.heightM); }
    up0 = glm::normalize(up0);
    double padMean = 0.0;
    for (const auto& p : padList) padMean += p.heightM;
    padMean /= (double)padList.size();

    TerrainNodeRenderer r;
    if (!r.init(g_dev, Haruka::Renderer::Shader::baseDir() + "shaders/", 2048)) {
        CHECK(false, "init del pase"); return;
    }
    const int w = 1920, h = 1080;
    RenderTargetDesc rtd;
    rtd.width = (uint32_t)w; rtd.height = (uint32_t)h;
    rtd.colorFormats = { Format::RGBA8 };
    rtd.hasDepth = true;
    RenderPassHandle rt = g_dev->createRenderTarget(rtd);
    CHECK(valid(rt), "render target de 1920x1080 creado");
    if (!valid(rt)) { r.shutdown(); return; }

    // El MISMO bake para terreno y agua, como en el juego (`Planet.cpp`: los dos atan `m_heightTex`).
    TextureDesc td; td.width = (uint32_t)hw; td.height = (uint32_t)hh; td.format = Format::R32F;
    td.filter = Filter::Linear; td.wrap = Wrap::ClampToEdge; td.mipmaps = false;
    td.initialData = height.data();
    TextureHandle hTex = g_dev->createTexture(td);
    r.setHeightTex(hTex);
    r.setPads(&pads);

    Haruka::World::Water::OceanState st = Haruka::World::Water::oceanDefaultState();
    st.seaLevelM = 0.0f;
    BufferHandle oceanUBO = makeOceanStateUBO(st);

    const double fovY = 60.0 * 3.14159265358979 / 180.0;
    const double radPerPx = fovY / (double)h;
    const double cone = nodeFrustumConeHalfAngle(fovY, (double)w / (double)h);
    const glm::dvec3 cam = pc + up0 * (R + padMean + 40.0);
    glm::dvec3 e0, n0; tangentFrame(up0, e0, n0);
    const glm::mat4 proj = Haruka::Core::Camera(Haruka::Tools::WorldPos(0.0, 0.0, 0.0))
                               .getProjectionMatrix((float)w / (float)h);
    std::printf("    %zu plataformas · bake %dx%d · ojo a %.0f m (plataformas: media %.0f, max %.0f)\n",
                padList.size(), hw, hh, padMean + 40.0, padMean, padTop);
    double worst = 0.0;
    bool vsyncBound = false;
    size_t waterSeen = 0;
    for (int head = 0; head < 4; ++head) {
        const double az = head * 1.5707963267948966;
        const glm::dvec3 hor = e0 * std::cos(az) + n0 * std::sin(az);
        const glm::dvec3 fwd = glm::normalize(hor * std::cos(0.09) - up0 * std::sin(0.09));   // 5° abajo
        const glm::mat4 mvp = proj * glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0.0f), glm::vec3(fwd),
                                                                     glm::vec3(up0))));
        auto runFrames = [&](bool waterOn, int frames) {
            TerrainNodeRenderer::Water wc;
            wc.heightTex = hTex; wc.oceanParams = oceanUBO; wc.on = waterOn;
            r.setWater(wc);
            const auto t0 = std::chrono::high_resolution_clock::now();
            for (int f = 0; f < frames; ++f) {
                Context* ctx = g_dev->beginFrame();
                if (!ctx) break;
                r.prepare(ctx, cam, pc, R, fwd, radPerPx, cone);
                ClearValues cv; cv.clearColor = true; cv.clearDepth = true;
                cv.color[0] = cv.color[1] = cv.color[2] = 0.0f; cv.color[3] = 1.0f; cv.depth = 0.0f;
                ctx->beginRenderPass(rt, cv);
                r.draw(ctx, cam, pc, R, mvp);
                ctx->endRenderPass();
                g_dev->endFrame();
                pumpWindowEvents();
            }
            return std::chrono::duration<double, std::milli>(
                       std::chrono::high_resolution_clock::now() - t0).count() / std::max(frames, 1);
        };
        runFrames(true, 40);                     // calentar: pool lleno, pipelines compilados
        const double off1 = runFrames(false, 30);
        const double on1  = runFrames(true, 30);
        const auto stOn = r.stats();
        const double off2 = runFrames(false, 30);
        const double on2  = runFrames(true, 30);
        const double off = std::min(off1, off2), on = std::min(on1, on2);
        waterSeen += stOn.waterNodes;
        std::printf("    rumbo %3d°: %zu nodos · agua %zu nodos, %.2f M tris · sin agua %6.2f ms · con agua %6.2f ms  ->  agua %.2f ms\n",
                    head * 90, stOn.drawn, stOn.waterNodes, (double)stOn.waterTris / 1e6, off, on, on - off);
        worst = std::max(worst, on - off);
        for (int mult = 1; mult <= 4; ++mult)
            if (std::fabs(off - 16.667 * mult) < 16.667 * mult * 0.03) vsyncBound = true;
    }
    if (vsyncBound) std::printf("    ⚠ MEDIDA INVALIDA: periodo del VSYNC. Reejecutar con HARUKA_NO_VSYNC=1.\n");
    CHECK(waterSeen > 0, "el agua se dibuja en la escena del banco");
    baselineMetric("agua.capital_1080p_ms", worst, 0.30, true, true, !vsyncBound);
    g_dev->destroy(hTex);
    r.shutdown();
}

// ── LA GENERACIÓN DE NODOS EN LA CAPITAL: CON SUS PLATAFORMAS CONTRA SIN ELLAS ──────────────────
//
// Partida en la capital (18-12, HARUKA_GPU_SPIKE_MS): los frames de 100-120 ms eran GPU, y de ella
// `frame.compute.prepare` (la generación de nodos, `terrain_node.comp`) se comía 25-88 ms. El
// compute evalúa `harukaTerrainPads` en cada texel de cada nodo nuevo. Aquí el ojo VUELA sobre la
// capital (40 m/frame, así siempre hay nodos que generar) y se mide la GPU del `prepare` por frame
// con las 3 300 plataformas reales y con el índice vacío, mismo recorrido, mismo bake.
void testTerrainGenPadsCost()
{
    BEGIN("terreno: coste GPU de generar nodos en la capital (plataformas reales contra ninguna)");

    namespace fs = std::filesystem;
    using namespace Haruka::World::Terrain;
    const fs::path root = (fs::path(__FILE__).parent_path() / "../../../../Survival").lexically_normal();
    const fs::path objFile = root / "assets/settlements/capital/objects.json";
    std::string hf;
    if (fs::exists(root / "build/bin/bakes")) {
        fs::file_time_type best = fs::file_time_type::min();
        for (const auto& e : fs::directory_iterator(root / "build/bin/bakes"))
            if (e.path().string().ends_with("_height.hfield") && e.last_write_time() > best) { best = e.last_write_time(); hf = e.path().string(); }
    }
    if (!fs::exists(objFile) || hf.empty()) { std::printf("    (sin capital o sin bake: se salta)\n"); return; }
    const glm::dvec3 PC(149597872.0, 0.0, 10000.0);
    int32_t hw = 0, hh = 0; float baseR = 0.0f;
    std::vector<float> height;
    {
        std::ifstream f(hf, std::ios::binary);
        char magic[4]; int32_t ver = 0;
        f.read(magic, 4); f.read((char*)&ver, 4); f.read((char*)&hw, 4); f.read((char*)&hh, 4); f.read((char*)&baseR, 4);
        height.resize((size_t)std::max(hw, 0) * (size_t)std::max(hh, 0));
        f.read((char*)height.data(), (std::streamsize)(height.size() * sizeof(float)));
        if (!f.good()) { CHECK(false, "el bake del juego carga"); return; }
    }
    const double R = (double)baseR;
    const glm::dvec3 pc(0.0);
    std::vector<TerrainPad> padList;
    padsFromSceneFile(objFile.string(), PC, padList);
    CHECK(padList.size() > 1000, "las plataformas de la capital cargan");
    glm::dvec3 up0(0.0); double padMean = 0.0;
    for (const auto& p : padList) { up0 += p.center; padMean += p.heightM; }
    up0 = glm::normalize(up0); padMean /= (double)std::max<size_t>(padList.size(), 1);
    glm::dvec3 e0, n0; tangentFrame(up0, e0, n0);

    TextureDesc td; td.width = (uint32_t)hw; td.height = (uint32_t)hh; td.format = Format::R32F;
    td.filter = Filter::Linear; td.wrap = Wrap::ClampToEdge; td.mipmaps = false;
    td.initialData = height.data();
    TextureHandle hTex = g_dev->createTexture(td);
    RenderTargetDesc rtd; rtd.width = 1920; rtd.height = 1080; rtd.colorFormats = { Format::RGBA8 }; rtd.hasDepth = true;
    RenderPassHandle rt = g_dev->createRenderTarget(rtd);
    const double fovY = 60.0 * 3.14159265358979 / 180.0;
    const double radPerPx = fovY / 1080.0;
    const double cone = nodeFrustumConeHalfAngle(fovY, 1920.0 / 1080.0);
    const glm::mat4 proj = Haruka::Core::Camera(Haruka::Tools::WorldPos(0.0, 0.0, 0.0)).getProjectionMatrix(1920.0f / 1080.0f);

    struct Res { double mean = 0, p95 = 0, max = 0; size_t gen = 0; };
    auto run = [&](bool withPads) {
        TerrainPads pads; pads.setRadius(R);
        if (withPads) pads.addGroup(padList);
        TerrainNodeRenderer r;
        Res res;
        if (!r.init(g_dev, Haruka::Renderer::Shader::baseDir() + "shaders/", 2048)) { CHECK(false, "init del pase"); return res; }
        r.setHeightTex(hTex);
        r.setPads(&pads);
        std::vector<double> ms;
        uint64_t lastF = g_dev->gpuScopesFrame();
        const int frames = 160;
        for (int f = 0; f < frames + 8; ++f) {
            // Vuelo recto de 3,2 km a través de la capital, 40 m por frame, 60 m sobre las plataformas.
            const double s = -1600.0 + 20.0 * f;
            const glm::dvec3 pos = up0 * R + e0 * s;
            const glm::dvec3 up = glm::normalize(pos);
            const glm::dvec3 cam = pc + up * (R + padMean + 60.0);
            const glm::dvec3 fwd = glm::normalize(e0 - up * glm::dot(e0, up) - up * 0.09);
            const glm::mat4 mvp = proj * glm::mat4(glm::mat3(glm::lookAt(glm::vec3(0.0f), glm::vec3(fwd), glm::vec3(up))));
            Context* ctx = g_dev->beginFrame();
            if (!ctx) break;
            {
                HARUKA_GPU_SCOPE("bench.prepare");
                r.prepare(ctx, cam, pc, R, fwd, radPerPx, cone);
            }
            ClearValues cv; cv.clearColor = true; cv.clearDepth = true; cv.depth = 0.0f;
            ctx->beginRenderPass(rt, cv);
            r.draw(ctx, cam, pc, R, mvp);
            ctx->endRenderPass();
            g_dev->endFrame();
            pumpWindowEvents();
            res.gen += r.stats().generated;
            if (g_dev->gpuScopesFrame() != lastF) {
                lastF = g_dev->gpuScopesFrame();
                for (const auto& sc : g_dev->gpuScopes()) if (sc.name == "bench.prepare" && f >= 8) ms.push_back(sc.ms);
            }
        }
        r.shutdown();
        if (!ms.empty()) {
            std::sort(ms.begin(), ms.end());
            for (double v : ms) res.mean += v;
            res.mean /= (double)ms.size();
            res.p95 = ms[(size_t)(0.95 * (double)(ms.size() - 1))];
            res.max = ms.back();
        }
        return res;
    };
    const Res none = run(false), with = run(true);
    std::printf("    %zu plataformas · vuelo de 3,2 km a 60 m, 1080p\n", padList.size());
    std::printf("    sin plataformas: GPU prepare media %6.2f · p95 %6.2f · peor %6.2f ms · %zu nodos generados\n",
                none.mean, none.p95, none.max, none.gen);
    std::printf("    con plataformas: GPU prepare media %6.2f · p95 %6.2f · peor %6.2f ms · %zu nodos generados\n",
                with.mean, with.p95, with.max, with.gen);
    CHECK(with.gen > 0, "hay nodos generados");
    if (none.mean > 0.0) baselineMetric("terreno.gen_capital_p95_ms", with.p95, 0.30, true, true);
    else std::printf("    (este backend no da tramos de GPU: sin medida)\n");
    g_dev->destroy(hTex);
}
