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
#include <array>
#include <map>
#include "RHI/Common/RHITestCommon.h"

#include "Haruka/World/Materials/GroundField.h"
#include "Haruka/World/Materials/MaterialTable.h"
#include "Haruka/World/Planet/GroundView.h"
#include "Haruka/World/Props/GroundCover.h"
#include "Haruka/World/Props/InstanceDensity.h"
#include "Haruka/World/Props/PxLod.h"
#include "Haruka/World/SolidFootprints.h"
#include "Haruka/World/Terrain/CubeSphere.h"
#include "Haruka/World/Terrain/TerrainNode.h"
#include "Haruka/World/Terrain/TerrainPads.h"

#include <glm/gtc/packing.hpp>
#include <nlohmann/json.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <tuple>
#include <vector>

namespace {
using namespace Haruka::World;

struct CoverInst { glm::vec3 pos; glm::vec4 q; glm::vec3 scale; float alpha; };
std::vector<CoverInst> decodeCover(const std::vector<uint32_t>& w) {
    std::vector<CoverInst> out(w.size() / 10);
    for (size_t i = 0; i < out.size(); ++i) {
        const uint32_t* p = &w[i * 10];
        std::memcpy(&out[i].pos, p, 12);
        out[i].q = glm::vec4(glm::unpackSnorm2x16(p[3]), glm::unpackSnorm2x16(p[4]));
        std::memcpy(&out[i].scale, p + 5, 12);
        float tag; std::memcpy(&tag, p + 9, 4);
        out[i].alpha = (float)(((uint32_t)tag >> 18) & 63u) / 63.0f;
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
    BufferHandle solidsBuf{}; glm::dvec3 solidsAnchor(0.0);
    auto run = [&](const Props::PropLayer& layer, const glm::dvec3& cam, std::vector<uint32_t>& cmd) {
        Props::GroundCover::Kind k; k.layer = layer; k.layerIndex = 2;
        gc.setKinds({ k }, 1234u);
        Props::GroundCover::Frame f;
        f.view = ViewCull::make(cam, east, 2.0 * std::atan(0.577), 1.0, 1080.0, up);
        f.groundM = drawnAt(up); f.ground = &gv; f.solids = solidsBuf; f.solidsAnchor = solidsAnchor;
        bool ok = false;
        if (Context* c = g_dev->beginFrame()) { ok = gc.dispatch(c, f, [](size_t, int) { return 3u; }); g_dev->endFrame(); }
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
    Materials::GroundField::Config fc; fc.planetRadiusM = R; fc.cellLevel = 15; fc.snowMaterial = T.find("snow"); fc.startColdC = -100.0;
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

    // ── 6. LO QUE HAY ENCIMA DEL TERRENO: una plaza empedrada y un trozo de grava en medio del prado ─────────
    // Crece según la `fertility` del material de la plataforma (la tabla), no por código de hierba: en la losa (0)
    // nada; en la grava (0,5) la mitad; fuera, EXACTAMENTE las mismas instancias que sin plataformas.
    Materials::MaterialTable TS; std::vector<std::string> errS;
    TS.load(nlohmann::json::parse(R"({ "materials": {
        "flagstone": { "phase": "solid", "densityKgM3": 2500, "fertility": 0.0 },
        "gravel":    { "phase": "granular", "densityKgM3": 1800, "fertility": 0.5 } } })"), errS);
    Materials::GroundField fieldS;
    Materials::GroundField::Config fs; fs.planetRadiusM = R; fs.cellLevel = 15; fs.startColdC = -100.0;
    fieldS.configure(fs, &TS,
        [](const glm::dvec3&, double, const Materials::GroundField::ClimateSample&) { return Materials::GroundField::SkySample{}; },
        [](const glm::dvec3&) { Materials::GroundField::ClimateSample s; s.tempC = 15.0f; s.humidity = 0.6f; return s; });
    std::vector<uint32_t> packedS;
    fieldS.packGpu(packedS);
    auto square = [&](double e, double n, double half, uint16_t surface) {
        Terrain::TerrainPad p;
        p.center = glm::normalize(up * R + east * e + north * n);
        Terrain::tangentFrame(p.center, p.east, p.north);
        p.poly[0] = { -half, -half }; p.poly[1] = { half, -half }; p.poly[2] = { half, half }; p.poly[3] = { -half, half };
        p.count = 4; p.heightM = drawnAt(p.center); p.marginM = 1.0; p.surface = surface;
        return p;
    };
    Terrain::TerrainPads padsS; padsS.setRadius(R);
    padsS.addGroup({ square(4.5, -2.3, 2.0, TS.find("flagstone")), square(4.5, 2.3, 2.0, TS.find("gravel")) });   // juntas, cerca: muchas briznas
    const std::vector<float>& words = padsS.packed();
    BufferHandle padBuf = g_dev->createBuffer(BufferUsage::Storage, words.size() * 4, words.data(), BufferMemory::Static);
    gv.groundCover = &packedS; gv.pads = padBuf;
    std::vector<uint32_t> cmdP;
    const std::vector<CoverInst> paved = run(base, cam, cmdP);
    gv.groundCover = nullptr; gv.pads = {};
    auto surfOf = [&](const CoverInst& e) { return padsS.surfaceAt(glm::normalize(cam + glm::dvec3(e.pos)), R); };
    auto key = [](const CoverInst& e) { return std::make_tuple(e.pos.x, e.pos.y, e.pos.z); };
    size_t onStone = 0, onGravel = 0, baseGravel = 0, baseStone = 0, outside = 0, outsideMatch = 0, baseOutside = 0;
    std::set<std::tuple<float, float, float>> baseOut;
    for (const CoverInst& e : a) {
        const uint32_t s = surfOf(e);
        if (s == TS.find("flagstone")) ++baseStone; else if (s == TS.find("gravel")) ++baseGravel;
        else { ++baseOutside; baseOut.insert(key(e)); }
    }
    for (const CoverInst& e : paved) {
        const uint32_t s = surfOf(e);
        if (s == TS.find("flagstone")) ++onStone;
        else if (s == TS.find("gravel")) ++onGravel;
        else { ++outside; outsideMatch += baseOut.count(key(e)); }
    }
    const double gravelRatio = baseGravel ? (double)onGravel / (double)baseGravel : 0.0;
    std::printf("    plaza empedrada: %zu → %zu · grava (0,5): %zu → %zu (%.2f) · fuera: %zu → %zu (%zu iguales)\n",
                baseStone, onStone, baseGravel, onGravel, gravelRatio, baseOutside, outside, outsideMatch);
    CHECK(baseStone > 100 && baseGravel > 100, "CONTRAPRUEBA: sin plataformas sí hay hierba donde van la plaza y la grava");
    CHECK(onStone == 0, "en la losa (fertility 0) no crece ninguna");
    // Como la densidad 0,5 de arriba: la parte que toca con su borde suave (`kInstanceFade`); margen por ser pocas.
    CHECK(std::abs(gravelRatio - 0.5 / (1.0 - Props::kInstanceFade)) < 0.08, "en la grava (fertility 0,5) la parte que toca, densidad continua");
    CHECK(outside == baseOutside && outsideMatch == baseOutside, "fuera, exactamente las mismas instancias que sin plataformas");

    // ── 6b. UN LAGO ENCIMA (23-12: solo se miraba el mar): la lámina corta la rampa bajo la cámara. La que se ahoga se queda en lo
    // seco; la que aguanta medio metro, hasta medio metro; y en lo seco, las mismas instancias que sin lago.
    {
        auto lakeRun = [&](const Props::PropLayer& layer, double levelM, bool window) {
            const std::vector<float> lv(16, (float)levelM);
            TextureDesc ld; ld.width = ld.height = 4; ld.format = Format::R32F; ld.filter = Filter::Nearest; ld.wrap = Wrap::ClampToEdge;
            ld.mipmaps = false; ld.initialData = lv.data();
            TextureHandle tex = g_dev->createTexture(ld);
            const float rect[12] = { (float)std::atan2(up.z, up.x), (float)std::asin(up.y), 100.0f, 100.0f };   // ±0,005 rad: ±32 km
            BufferHandle ubo = g_dev->createBuffer(BufferUsage::Uniform, sizeof(rect), rect, BufferMemory::Static);
            if (window) { gv.lakeWinTex = tex; gv.lakeWinUBO = ubo; } else gv.lakeTex = tex;
            std::vector<uint32_t> c;
            std::vector<CoverInst> r = run(layer, cam, c);
            gv.lakeTex = {}; gv.lakeWinTex = {}; gv.lakeWinUBO = {};
            g_dev->destroy(tex); g_dev->destroy(ubo);
            return r;
        };
        auto deepest = [&](const std::vector<CoverInst>& v, double levelM) {
            double d = -1e9; for (const CoverInst& e : v) d = std::max(d, levelM - drawnAt(glm::normalize(cam + glm::dvec3(e.pos)))); return d;
        };
        auto dryKept = [&](const std::vector<CoverInst>& v, double levelM, double limit) {   // las de `a` que no se ahogan y faltan en `v`
            std::set<std::tuple<float, float, float>> have; for (const CoverInst& e : v) have.insert(key(e));
            size_t miss = 0;
            for (const CoverInst& e : a)
                if (levelM - drawnAt(glm::normalize(cam + glm::dvec3(e.pos))) < limit - 2e-3 && !have.count(key(e))) ++miss;
            return miss;
        };
        const double shore = Props::PropLayer::kWetShoreM, h0 = drawnAt(up);
        Props::PropLayer reed = base; reed.waterMaxM = 0.5f;
        Props::PropLayer bed  = base; bed.waterMaxM = Props::PropLayer::kAnyWaterM;
        for (const bool window : { false, true }) {
            const double lvDry = h0 - shore, lvReed = h0 + 0.5;
            const auto g = lakeRun(base, lvDry, window), r = lakeRun(reed, lvReed, window), none = lakeRun(base, lvReed, window), b = lakeRun(bed, h0 + 50.0, window);
            std::printf("    lago (%s): sin lago %zu · se ahoga %zu · aguanta 0,5 m %zu (hasta %.3f m) · bajo el agua %zu · lecho %zu\n",
                        window ? "ventana" : "global", a.size(), g.size(), r.size(), deepest(r, lvReed), none.size(), b.size());
            CHECK(g.size() > 100 && g.size() < a.size() && deepest(g, lvDry) <= -shore + 2e-3, "la que se ahoga solo crece fuera del agua");
            CHECK(r.size() > 100 && r.size() < a.size() && deepest(r, lvReed) <= 0.5 + 2e-3, "la que aguanta medio metro llega hasta ahí y no más");
            CHECK(dryKept(g, lvDry, -shore) == 0 && dryKept(r, lvReed, 0.5) == 0, "donde no se ahoga, las mismas que sin lago");
            CHECK(none.empty() && b.size() == a.size(), "con todo bajo el agua, ninguna; la del lecho, todas");
        }
    }
    g_dev->destroy(padBuf);

    // ── 6b. LO SÓLIDO APOYADO EN EL SUELO: un arco (malla), y una caja girada como la que pone el jugador ─────────
    // Bajo los pilares y la caja nada; bajo el vano del arco y fuera, EXACTAMENTE las mismas matas. La GPU = la CPU.
    {
        std::vector<glm::vec3> vp; std::vector<uint32_t> vi;
        auto block = [&](glm::vec3 lo, glm::vec3 hi) {
            const uint32_t b = (uint32_t)vp.size();
            for (int i = 0; i < 8; ++i) vp.push_back({ i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z });
            for (uint32_t t : { 0,2,1, 1,2,3, 4,5,6, 5,7,6, 0,1,4, 1,5,4, 2,6,3, 3,6,7, 0,4,2, 2,4,6, 1,3,5, 3,7,5 }) vi.push_back(b + t);
        };
        block({ -2.5f, -1.0f, -0.5f }, { -1.5f, 3.0f, 0.5f }); block({ 1.5f, -1.0f, -0.5f }, { 2.5f, 3.0f, 0.5f }); block({ -2.5f, 3.0f, -0.5f }, { 2.5f, 4.0f, 0.5f });
        const auto shape = std::make_shared<const SolidFootprints::Shape>(SolidFootprints::bakeShape(vp, vi));
        const glm::dmat3 rot(north, up, east);   // el arco, de través
        const glm::dvec3 archAt = up * (R + drawnAt(up)) + east * 5.0;
        const glm::dmat3 turned(north * 0.8 + east * 0.6, up, east * 0.8 - north * 0.6);
        const auto snap = SolidFootprints::build({ SolidFootprints::solidOf(SolidFootprints::Mesh{ "", archAt, rot, 1.0 }, shape),
                                                  SolidFootprints::solidOf(SolidFootprints::Box{ up * (R + drawnAt(up) + 0.5) + east * 9.0 + north * 2.0, { 1.5, 0.5, 0.4 }, turned }) }, 1);
        std::vector<uint32_t> packedB;
        solidsAnchor = cam + east * 3.0 - north * 2.0;
        SolidFootprints::packGpu(*snap, solidsAnchor, up, 128.0, packedB);
        solidsBuf = g_dev->createBuffer(BufferUsage::Storage, packedB.size() * 4, packedB.data(), BufferMemory::Static);
        std::vector<uint32_t> cmdB;
        const std::vector<CoverInst> built = run(base, cam, cmdB);
        g_dev->destroy(solidsBuf); solidsBuf = {};
        std::set<std::tuple<float, float, float>> left;
        for (const CoverInst& e : built) left.insert(key(e));
        size_t under = 0, wrong = 0, gap = 0;
        for (const CoverInst& e : a) {
            const glm::dvec3 w = cam + glm::dvec3(e.pos);
            const bool b = snap->blocked(w, glm::normalize(w), 0.0, 0.0, 1.0);
            under += b; wrong += b == (left.count(key(e)) != 0);
            const glm::dvec3 d = w - archAt;
            if (std::abs(glm::dot(d, north)) < 1.0 && std::abs(glm::dot(d, east)) < 0.5) { ++gap; wrong += b; }
        }
        std::printf("    arco y caja: %zu matas debajo quitadas · %zu en el vano, que siguen · %zu en desacuerdo CPU/GPU\n", under, gap, wrong);
        CHECK(under > 50 && gap > 10, "CONTRAPRUEBA: sin ellos sí había matas ahí");
        CHECK(wrong <= under / 50 && built.size() + under <= a.size() + wrong + 2, "nada bajo lo sólido, todo igual en el vano y fuera; GPU = CPU");
    }

    // ── 7. NIVELES DE MALLA: cada instancia en el de su distancia (la ley de píxeles), las mismas instancias ──────
    {
        std::vector<uint32_t> cmdL, wordsL, lods;
        const std::vector<CoverInst> ref = run(base, cam, cmdL);   // vuelve a sembrar lo de siempre
        gc.readBack(0, cmdL, wordsL, cfg.capacity, &lods);
        const std::vector<CoverInst> all = decodeCover(wordsL);
        Props::PxLod px; px.focalPx = (float)ViewCull::make(cam, east, 2.0 * std::atan(0.577), 1.0, 1080.0, up).focalPx();
        px.widthM = cfg.widthM; px.thrPx = gc.thrPx(); px.tallM = cfg.tallM;
        const double fullM = Props::pxFullM(px);
        size_t wrong = 0, k = 0, inN = 0, inLight = 0, outN = 0, outLight = 0;
        for (int l = 0; l < Props::GroundCover::kLods; ++l)
            for (uint32_t j = 0; j < (lods.size() > (size_t)l ? lods[(size_t)l] : 0u) && k < all.size(); ++j, ++k) {
                const double d = glm::length(glm::dvec3(all[k].pos));
                // Cada mata tiene su distancia de cambio: ×2^±0,7 alrededor de la nominal.
                const double k0 = Props::GroundCover::kLod0OfFull * fullM, sp = std::exp2(0.71);
                if ((l == 0 && d > k0 * sp) || (l == 1 && (d < k0 / sp || d > fullM * sp)) || (l == 2 && d < fullM / sp && all[k].alpha > 0.98f)) ++wrong;
                if (d >= 0.8 * fullM && d < fullM) { ++inN; inLight += l == 2; }
                if (d >= fullM && d < 1.2 * fullM) { ++outN; outLight += l == 2; }
            }
        std::printf("    niveles: %u · %u · %u (pxFullM %.1f m) · %zu en el nivel equivocado · total %zu (antes %zu)\n",
                    lods.size() > 2 ? lods[0] : 0u, lods.size() > 2 ? lods[1] : 0u, lods.size() > 2 ? lods[2] : 0u, fullM, wrong, all.size(), a.size());
        const double fi = (double)inLight / std::max<size_t>(inN, 1), fo = (double)outLight / std::max<size_t>(outN, 1);
        std::printf("    malla ligera justo antes de %.1f m: %.0f %% de las matas · justo despues: %.0f %%\n", fullM, 100.0 * fi, 100.0 * fo);
        // SE VAN TRANSPARENTANDO: la misma siembra desde 0,5 m más allá. Una mata que está en una y no en la otra tiene que
        // ser ya casi invisible (antes: matas enteras que aparecían y un círculo de motas en el alcance).
        {
            std::vector<uint32_t> c2;
            const std::vector<CoverInst> moved = run(base, cam + east * 0.5, c2);
            std::map<std::array<int, 3>, float> at;
            const auto key = [](const glm::dvec3& p) { return std::array<int, 3>{ (int)std::floor(p.x * 50.0), (int)std::floor(p.y * 50.0), (int)std::floor(p.z * 50.0) }; };
            for (const CoverInst& e : ref) at[key(glm::dvec3(e.pos))] = e.alpha;
            // Al avanzar, las de delante quedan más cerca: ninguna se va, ENTRAN. (Retroceder es lo mismo al revés.)
            double pop = 0.0, edge = 0.0; size_t lost = 0;
            const double reach = Props::pxReachM(px);
            for (const CoverInst& e : ref) if (glm::length(glm::dvec3(e.pos)) > 0.97 * reach) edge = std::max(edge, (double)e.alpha);
            for (const CoverInst& e : moved) {
                const glm::dvec3 was = glm::dvec3(e.pos) + east * 0.5;                  // desde donde se miraba antes
                if (glm::dot(glm::normalize(was), east) < 0.9) continue;                // el cono que ven las dos
                const auto k = key(was); bool found = false;
                for (int dx = -1; dx <= 1 && !found; ++dx) for (int dy = -1; dy <= 1 && !found; ++dy) for (int dz = -1; dz <= 1 && !found; ++dz)
                    found = at.count({ k[0] + dx, k[1] + dy, k[2] + dz }) > 0;
                if (!found) { ++lost; pop = std::max(pop, (double)e.alpha); }
            }
            std::printf("    al avanzar 0,5 m entran %zu matas, la mas visible al %.0f %% · en el 3 %% final del alcance, como mucho al %.0f %%\n", lost, 100.0 * pop, 100.0 * edge);
            CHECK(lost > 20 && pop < 0.35, "las matas entran transparentes, no de golpe (antes, al 100 %)");
            CHECK(edge < 0.04, "en el alcance ya no se ven: no hay círculo");
        }
        CHECK(inN > 200 && outN > 200 && fo - fi < 0.35, "la malla ligera entra poco a poco: no hay una raya donde cambia toda la hierba (antes, de 0 a 100 %)");
        CHECK(lods.size() == 3 && lods[0] > 0 && lods[1] > 0 && lods[2] > 0, "hay instancias en los tres niveles");
        CHECK(wrong == 0, "cada una en el nivel de su distancia");
        CHECK(all.size() == a.size() && ref.size() == a.size(), "y son las mismas que sin niveles (el nivel no quita ninguna)");
    }

    gc.shutdown();
    g_dev->destroy(hBuf); g_dev->destroy(fieldTex);
}
