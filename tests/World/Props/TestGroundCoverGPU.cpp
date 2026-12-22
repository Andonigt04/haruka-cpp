// ================================================================================================
// LA CUBIERTA DEL SUELO EN LA GPU (World/Props/GroundCover + assets/shaders/ground_seed.comp, paso 6 de MATERIALES.md).
//
// Montaje: un suelo dibujado a mano —UN nodo hoja bajo la cámara con una rampa de alturas conocida y un campo base
// uniforme (15 °C, humedad 0,6: bosque templado)— y el compute sembrando una capa de la tabla sobre él. Se comprueba:
//   1. que siembra, que cabe, y que cada instancia está EN LA COTA DIBUJADA menos el hundido, al centímetro;
//   2. que está FIJA AL MUNDO: con la cámara 0,3 m más allá, las cercanas están en el mismo sitio al milímetro;
//   3. LA DENSIDAD: con `density` 0,5 se ve la parte que toca (0,5 / 0,85 de las de densidad 1) y con densidad 1
//      todas están enteras;
//   4. EL CAMPO DE SUELO: con 0,5 m de nieve encima, una capa con `buryM` 0,2 desaparece y una con `buryM` 0 no cambia;
//   5. EL GEMELO DE CPU: con bandas, bioma y mancha, ninguna instancia sale donde `coverLayerRule` da 0, y ninguna es
//      más grande de lo que esa densidad permite.
// En GL y en Vulkan.
// ================================================================================================
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/World/Materials/GroundField.h"
#include "Haruka/World/Materials/MaterialTable.h"
#include "Haruka/World/Planet/GroundView.h"
#include "Haruka/World/Props/GroundCover.h"
#include "Haruka/World/Props/InstanceDensity.h"
#include "Haruka/World/Terrain/CubeSphere.h"
#include "Haruka/World/Terrain/TerrainNode.h"

#include <glm/gtc/packing.hpp>
#include <nlohmann/json.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
using namespace Haruka::World;

struct CoverInst { glm::vec3 pos; glm::vec4 q; glm::vec3 scale; };
std::vector<CoverInst> decodeCover(const std::vector<uint32_t>& w) {
    std::vector<CoverInst> out(w.size() / 10);
    for (size_t i = 0; i < out.size(); ++i) {
        const uint32_t* p = &w[i * 10];
        std::memcpy(&out[i].pos, p, 12);
        out[i].q = glm::vec4(glm::unpackSnorm2x16(p[3]), glm::unpackSnorm2x16(p[4]));
        std::memcpy(&out[i].scale, p + 5, 12);
    }
    return out;
}
} // namespace

void testGroundCoverGpu()
{
    BEGIN("cubierta del suelo: en la cota dibujada, fija al mundo, densidad continua y campo de suelo (GL y Vulkan)");
    const double R = 6371000.0;
    const int    L = 13;                                   // nodo de ~1,2 km: el alcance cabe dentro
    using Haruka::Tools::PlanetFace;
    const PlanetFace face = PlanetFace::FRONT;
    const double lx0 = 0.123, ly0 = -0.087;
    const glm::dvec3 up = glm::normalize(Terrain::cubeFaceToDir(face, lx0, ly0));
    const int N1 = (int)Terrain::TERRAIN_NODE_TEXELS, cells = (int)Terrain::TERRAIN_NODE_CELLS;
    const double cellsL = std::ldexp(1.0, L);
    const int ni = (int)std::floor((lx0 + 1.0) * 0.5 * cellsL), nj = (int)std::floor((ly0 + 1.0) * 0.5 * cellsL);

    auto rampAt = [&](double tu, double tv) { return 12.0 + 0.02 * tu + 0.01 * tv; };
    std::vector<float> heights((size_t)N1 * N1);
    for (int v = 0; v < N1; ++v) for (int u = 0; u < N1; ++u) heights[(size_t)v * N1 + u] = (float)rampAt(u, v);
    BufferHandle hBuf = g_dev->createBuffer(BufferUsage::Storage, heights.size() * 4, heights.data(), BufferMemory::Static);

    // Campo base 2×2 × 6 caras: elevación 0, 15 °C, humedad 0,6.
    std::vector<float> fld(2 * 2 * 6 * 4);
    for (size_t i = 0; i < fld.size(); i += 4) { fld[i] = 0.0f; fld[i + 1] = 15.0f; fld[i + 2] = 0.6f; fld[i + 3] = 0.0f; }
    TextureDesc fd; fd.width = fd.height = 2; fd.layers = 6; fd.format = Format::RGBA32F;
    fd.filter = Filter::Nearest; fd.wrap = Wrap::ClampToEdge; fd.initialData = fld.data();
    TextureHandle fieldTex = g_dev->createTexture(fd);

    Planet::GroundView gv;
    gv.planetCenter = glm::dvec3(0.0); gv.planetRadiusM = R; gv.seaLevelM = -1000.0f;
    Terrain::TerrainNodeRenderer::NearNode nn{};
    nn.node[0] = (int32_t)face; nn.node[1] = L; nn.node[2] = ni; nn.node[3] = nj;
    gv.nodes.push_back(nn);
    gv.finestTexelM = (float)(R * 1.5707963267948966 / cellsL / cells);
    gv.heights = hBuf; gv.baseField = fieldTex;
    CHECK(valid(hBuf) && valid(fieldTex), "los recursos del suelo de prueba se crean");

    Props::GroundCover gc;
    Props::GroundCover::Config cfg;
    cfg.capacity = 200000;
    CHECK(gc.init(g_dev, cfg), "GroundCover se inicia (compute + buffers)");

    auto drawnAt = [&](const glm::dvec3& dir) {
        PlanetFace f; double lx, ly;
        Terrain::dirToCubeFaceClosed(dir, f, lx, ly);
        const double fx = (lx + 1.0) * 0.5 * cellsL - ni, fy = (ly + 1.0) * 0.5 * cellsL - nj;
        return rampAt(fx * cells, fy * cells);
    };
    const glm::dvec3 east = glm::normalize(glm::cross(up, glm::dvec3(0, 1, 0)));
    // Siembra UNA capa y devuelve sus instancias. Detalle fijo (el controlador no tiene medidas aquí).
    auto run = [&](const Props::PropLayer& layer, const glm::dvec3& cam, std::vector<uint32_t>& cmd) {
        Props::GroundCover::Kind k; k.layer = layer; k.layerIndex = 2;
        gc.setKinds({ k }, 1234u);
        Props::GroundCover::Frame f;
        f.view = ViewCull::make(cam, east, 2.0 * std::atan(0.577), 1.0, 1080.0, up);
        f.groundM = drawnAt(up); f.ground = &gv;
        bool ok = false;
        if (Context* c = g_dev->beginFrame()) { ok = gc.dispatch(c, f, [](size_t) { return 3u; }); g_dev->endFrame(); }
        std::vector<uint32_t> words;
        if (ok) gc.readBack(0, cmd, words, cfg.capacity);
        return decodeCover(words);
    };

    Props::PropLayer base;
    base.name = "hierba"; base.mesh = "grass"; base.density = 1.0f; base.scaleMin = base.scaleMax = 1.0f;
    const glm::dvec3 cam = up * (R + drawnAt(up) + 1.7);

    // ── 1. SIEMBRA, CABE, EN LA COTA DIBUJADA ────────────────────────────────────────────────
    std::vector<uint32_t> cmd;
    const std::vector<CoverInst> a = run(base, cam, cmd);
    const uint32_t wanted = cmd.size() > 5 ? cmd[5] : 0u;
    double worstH = 0.0, worstQ = 0.0, worstScale = 0.0;
    for (const CoverInst& e : a) {
        const glm::dvec3 w = cam + glm::dvec3(e.pos);
        const double r = glm::length(w);
        worstH = std::max(worstH, std::abs(r - (R + drawnAt(w / r) - cfg.sinkM)));
        worstQ = std::max(worstQ, std::abs((double)glm::length(e.q) - 1.0));
        worstScale = std::max(worstScale, std::abs((double)e.scale.y - cfg.baseScale));
    }
    std::printf("    %zu instancias (pedidas %u) · alcance %.1f m · peor cota %.4f m · peor |q|-1 %.5f · peor escala %.5f\n",
                a.size(), wanted, gc.reachM(), worstH, worstQ, worstScale);
    CHECK(a.size() > 500 && cmd.size() > 1 && cmd[0] == 3u && wanted == (uint32_t)a.size(), "siembra, el comando lleva la malla y todo cabe");
    CHECK(worstH < 0.02, "cada instancia está en la cota DIBUJADA (−hundido) al centímetro");
    CHECK(worstQ < 1e-3, "el giro es unitario");
    CHECK(worstScale < 1e-4, "con densidad 1 todas están ENTERAS (peso 1)");

    // ── 2. FIJA AL MUNDO ─────────────────────────────────────────────────────────────────────
    const glm::dvec3 cam2 = cam + east * 0.3;
    std::vector<uint32_t> cmd2;
    const std::vector<CoverInst> b = run(base, cam2, cmd2);
    size_t nearA = 0, matched = 0;
    for (const CoverInst& e : a) {
        const glm::vec3 hz = e.pos - glm::vec3(up) * glm::dot(e.pos, glm::vec3(up));
        const float dh = glm::length(hz);
        if (dh < 4.0f || dh > 10.0f || glm::dot(hz / dh, glm::vec3(east)) < std::cos(glm::radians(20.0f))) continue;
        ++nearA;
        const glm::dvec3 wa = cam + glm::dvec3(e.pos);
        for (const CoverInst& f : b)
            if (glm::length(wa - (cam2 + glm::dvec3(f.pos))) < 1e-3) { ++matched; break; }
    }
    std::printf("    fija al mundo: %zu de %zu cercanas en el mismo sitio con la cámara 0,3 m más allá\n", matched, nearA);
    CHECK(nearA > 50 && matched == nearA, "las instancias cercanas no se mueven al mover la cámara");

    // ── 3. LA DENSIDAD ───────────────────────────────────────────────────────────────────────
    Props::PropLayer half = base; half.density = 0.5f;
    std::vector<uint32_t> cmdH;
    const std::vector<CoverInst> h = run(half, cam, cmdH);
    const double ratio = (double)h.size() / (double)std::max<size_t>(a.size(), 1);
    const double want = 0.5 / (1.0 - Props::kInstanceFade);
    size_t partial = 0;
    for (const CoverInst& e : h) partial += e.scale.y < cfg.baseScale * 0.999f;
    std::printf("    densidad 0,5: %zu de %zu (%.3f; toca %.3f) · %zu encogidas\n", h.size(), a.size(), ratio, want, partial);
    CHECK(std::abs(ratio - want) < 0.03, "con densidad 0,5 se ve la parte que toca, sin patrón");
    CHECK(partial > h.size() / 10, "y las del borde de su umbral están encogidas, no cortadas");

    // ── 4. EL CAMPO DE SUELO: 0,5 m de nieve encima ──────────────────────────────────────────
    Materials::MaterialTable T; std::vector<std::string> errs;
    T.load(nlohmann::json::parse(R"({ "materials": { "snow": { "phase": "granular", "densityKgM3": 300, "reposeDeg": 40 } } })"), errs);
    Materials::GroundField field;
    Materials::GroundField::Config fc; fc.cellLevel = 15; fc.snowMaterial = T.find("snow"); fc.startColdC = -100.0;
    field.configure(fc, &T,
        [](const glm::dvec3&, double, const Materials::GroundField::ClimateSample&) { return Materials::GroundField::SkySample{}; },
        [](const glm::dvec3&) { Materials::GroundField::ClimateSample s; s.tempC = 15.0f; s.humidity = 0.6f; return s; });
    const glm::dvec3 north = glm::cross(east, up);
    for (int dy = -6; dy <= 6; ++dy)
        for (int dx = -6; dx <= 6; ++dx) {
            const uint64_t cell = field.cellOf(glm::normalize(up * R + east * (dx * 100.0) + north * (dy * 100.0)));
            auto& c = field.touch(cell, 0);
            if (c.layers.empty()) Materials::GroundField::push(c.layers, T.find("snow"), (int32_t)(0.5 / Materials::GroundField::kThickUnitM));
        }
    std::vector<uint32_t> packed;
    field.packGpu(packed);
    gv.groundCover = &packed;
    Props::PropLayer grass = base; grass.buryM = 0.2f;
    std::vector<uint32_t> cmdS, cmdT;
    const std::vector<CoverInst> snowGrass = run(grass, cam, cmdS);
    const std::vector<CoverInst> snowTree  = run(base, cam, cmdT);
    std::printf("    con %.2f m de nieve encima: buryM 0,2 → %zu · buryM 0 → %zu (sin nieve %zu)\n",
                field.coverAt(up).thicknessM, snowGrass.size(), snowTree.size(), a.size());
    CHECK(field.coverAt(up).thicknessM > 0.45f, "el campo de prueba tiene la nieve que dice");
    CHECK(snowGrass.empty(), "con la nieve encima, la capa que no la aguanta desaparece");
    CHECK(snowTree.size() == a.size(), "y la que no le afecta lo de encima no cambia");
    gv.groundCover = nullptr;

    // ── 5. EL GEMELO DE CPU: bandas, bioma y mancha ──────────────────────────────────────────
    Props::PropLayer rich = base;
    rich.clumpM = 6.0f; rich.clumpAmount = 1.0f;                 // manchas de 6 m: dentro del alcance hay muchas
    rich.when = "biome == bosque || biome == pradera";         // 15 °C y 0,6 = bosque templado
    rich.tempMin = 10.0f; rich.tempMax = 30.0f; rich.feather = 0.08f;
    std::vector<uint32_t> cmdR;
    const std::vector<CoverInst> rr = run(rich, cam, cmdR);
    const Props::CoverLayerGpu g = Props::makeCoverLayer(rich, 1234u, 2);
    size_t zeroRule = 0, tooBig = 0;
    for (const CoverInst& e : rr) {
        const glm::dvec3 w = cam + glm::dvec3(e.pos);
        const glm::dvec3 dir = glm::normalize(w);
        const double elev = drawnAt(dir) - gv.seaLevelM;
        const float rule = Props::coverLayerRule(rich, g, 0.6f, 15.0f, 0.01f, (float)elev, glm::vec3(dir), R);
        const float dens = Props::instanceDensity(rule, rich.density, rich.buryM, 0.0f);
        if (rule <= 0.0f) ++zeroRule;
        // El peso no puede pasar de densidad / fade (umbral ≥ 0); margen por el float de la mancha en la GPU.
        if (e.scale.y / cfg.baseScale > std::min(1.0f, dens / Props::kInstanceFade) + 0.05f) ++tooBig;
    }
    std::printf("    con mancha y bioma: %zu instancias (de %zu sin mancha) · %zu donde la CPU dice 0 · %zu más grandes de lo que permite\n",
                rr.size(), a.size(), zeroRule, tooBig);
    CHECK(rr.size() > 100 && rr.size() < a.size() * 9 / 10, "la mancha deja claros (si no, la prueba no prueba nada)");
    CHECK(zeroRule <= rr.size() / 200 && tooBig <= rr.size() / 200, "la GPU sigue a la regla de CPU (gemelo)");

    gc.shutdown();
    g_dev->destroy(hBuf); g_dev->destroy(fieldTex);
}
