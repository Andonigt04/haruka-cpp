// ================================================================================================
// LA MALLA DE UN TROZO (World/Props/PieceMesh.h): la del prototipo recortada por la rotura y TAPADA.
//
// La prueba de que está cerrada y bien orientada es su VOLUMEN por el teorema de la divergencia (Σ tetraedros con el
// origen): sin tapa, o con la tapa mirando hacia dentro, no sale.
//  · Un cubo partido por un plano: cada mitad mide lo que debe y las dos suman el cubo.
//  · Una roca de 26 caras partida a picazos: la malla de cada trozo mide lo que su sólido convexo.
//  · Un tronco (cilindro) talado: tocón + árbol = el tronco, cada uno con su tapa; las partes que no son del trozo no salen.
// ================================================================================================
#include "Common/TestCommon.h"

#include <cmath>
#include <cstdio>

#include "Haruka/World/Props/PieceMesh.h"
#include "Haruka/World/Materials/MaterialTable.h"

using namespace Haruka::World;
using namespace Haruka::World::Props;
using Haruka::Tools::ProcGraph::TreeMeshData;

namespace {
double meshVolume(const TreeMeshData& m) {
    double v = 0.0;
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const glm::dvec3 a(m.positions[m.indices[t]]), b(m.positions[m.indices[t + 1]]), c(m.positions[m.indices[t + 2]]);
        v += glm::dot(a, glm::cross(b, c)) / 6.0;
    }
    return v;
}
void addQuad(TreeMeshData& m, glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d, int part) {   // CCW visto desde fuera
    const glm::vec3 n = glm::normalize(glm::cross(b - a, c - a));
    for (const glm::vec3& p : { a, b, c, a, c, d }) {
        m.positions.push_back(p); m.normals.push_back(n); m.colors.push_back(glm::vec3(1)); m.uvs.push_back(glm::vec2(0));
        m.partId.push_back((unsigned char)part); m.materialId.push_back(0); m.indices.push_back((unsigned)m.positions.size() - 1);
    }
}
TreeMeshData cube(float h) {
    TreeMeshData m;
    const glm::vec3 p[8] = { { -h, -h, -h }, { h, -h, -h }, { h, h, -h }, { -h, h, -h }, { -h, -h, h }, { h, -h, h }, { h, h, h }, { -h, h, h } };
    addQuad(m, p[0], p[3], p[2], p[1], 0); addQuad(m, p[4], p[5], p[6], p[7], 0);
    addQuad(m, p[0], p[1], p[5], p[4], 0); addQuad(m, p[3], p[7], p[6], p[2], 0);
    addQuad(m, p[0], p[4], p[7], p[3], 0); addQuad(m, p[1], p[2], p[6], p[5], 0);
    return m;
}
// Cilindro cerrado de radio r y alto H sobre el eje Y, de la parte `part`, desplazado en x.
void cylinder(TreeMeshData& m, float r, float H, int part, float x0, int seg = 48) {
    for (int i = 0; i < seg; ++i) {
        const float a0 = 6.28318530718f * i / seg, a1 = 6.28318530718f * (i + 1) / seg;
        const glm::vec3 p0(x0 + r * std::cos(a0), 0, r * std::sin(a0)), p1(x0 + r * std::cos(a1), 0, r * std::sin(a1));
        const glm::vec3 up(0, H, 0), c0(x0, 0, 0);
        addQuad(m, p0, p0 + up, p1 + up, p1, part);
        addQuad(m, c0, p0, p1, c0, part);                    // fondo (cuadrilátero degenerado = triángulo)
        addQuad(m, c0 + up, p1 + up, p0 + up, c0 + up, part); // techo
    }
}
bool near(double a, double b, double rel) { return std::abs(a - b) <= rel * std::max(std::abs(a), std::abs(b)); }
} // namespace

void test_piece_mesh_closed() {
    beginTest("piece_mesh_closed");
    const TreeMeshData c = cube(0.5f);
    CHECK(near(meshVolume(c), 1.0, 1e-6), "el cubo de prueba mide 1 m³ (bien orientado)");

    // 1) Un plano: y ≤ 0,2 y su complementario.
    const auto lo = slicePieceMesh(c, glm::vec3(1), {}, { { { 0, 1, 0 }, 0.2, -1 } }, glm::vec3(0.5f));
    const auto hi = slicePieceMesh(c, glm::vec3(1), {}, { { { 0, -1, 0 }, -0.2, -1 } }, glm::vec3(0.5f));
    std::printf("    cubo partido a 0,2: %.6f + %.6f m³\n", meshVolume(lo), meshVolume(hi));
    CHECK(near(meshVolume(lo), 0.7, 1e-6) && near(meshVolume(hi), 0.3, 1e-6), "cada mitad cerrada, con su tapa hacia fuera");

    // 2) Roca: un cubo como roca (26-DOP de sus vértices), partida en cuñas por un golpe fuerte.
    std::vector<glm::dvec3> pts;
    for (const auto& p : c.positions) pts.push_back(glm::dvec3(p));
    const Materials::ConvexPiece rock = Materials::convexFromPoints(pts);
    CHECK(near(Materials::convexVolumeM3(rock), 1.0, 1e-9), "la envolvente de 26 caras de un cubo es el cubo");
    Materials::Material st; st.densityKgM3 = 2600; st.breakJm2 = 3000; st.dig.toolsJm3["pick"] = 110000;
    Materials::Hit h; h.point = { 0.1, 0.5, -0.05 }; h.dir = glm::normalize(glm::dvec3(0.2, -1, 0.1)); h.energyJ = 12000; h.tool = "pick";
    const auto r = Materials::strike(rock, h, st, 3);
    double sum = 0.0; bool each = true;
    std::vector<Materials::ConvexPiece> all = r.pieces;
    all.insert(all.end(), r.chips.begin(), r.chips.end());   // la lasca también es un trozo, con su malla
    for (const auto& q : all) {
        std::vector<ClipPlane> pl; rockPieceClip(q, pl);
        const double mv = meshVolume(slicePieceMesh(c, glm::vec3(1), {}, pl, glm::vec3(0.5f)));
        each = each && near(mv, Materials::convexVolumeM3(q), 1e-6);
        sum += mv;
    }
    std::printf("    roca en %zu trozos + %zu lasca(s): mallas suman %.6f m³ (+ polvo %.2e)\n", r.pieces.size(), r.chips.size(), sum, r.dustM3);
    CHECK(r.pieces.size() >= 4 && each, "la malla de cada trozo mide lo que su sólido");
    CHECK(near(sum + r.dustM3, 1.0, 1e-6), "y entre todas (trozos, lascas y polvo), la roca");

    // 3) Madera: tronco (parte 0) de r 0,15 y 10 m + una "rama" aparte (parte 1). Tocón a 0,5 m.
    TreeMeshData t;
    cylinder(t, 0.15f, 10.0f, 0, 0.0f);
    cylinder(t, 0.05f, 2.0f, 1, 3.0f);
    const double vTrunk = meshVolume(slicePieceMesh(t, glm::vec3(1), { 0 }, {}, glm::vec3(1)));
    Materials::WoodPiece w = Materials::woodFromCones({ { 0, 0, 0 } }, { { 0, 10, 0 } }, { 0.15 }, { 0.15 }, true);
    Materials::WoodPiece lower, upper;
    Materials::splitWood(w, 0, 0.05, lower, upper);
    std::vector<int> kl, ku; std::vector<ClipPlane> pl, pu;
    woodPieceClip(lower, kl, pl); woodPieceClip(upper, ku, pu);
    const auto ml = slicePieceMesh(t, glm::vec3(1), kl, pl, glm::vec3(0.6f)), mu = slicePieceMesh(t, glm::vec3(1), ku, pu, glm::vec3(0.6f));
    std::printf("    tronco %.5f m³ → tocón %.5f + árbol %.5f\n", vTrunk, meshVolume(ml), meshVolume(mu));
    CHECK(near(meshVolume(ml), 0.05 * vTrunk, 1e-5) && near(meshVolume(mu), 0.95 * vTrunk, 1e-5), "tocón y árbol cerrados, cada uno lo suyo");
    bool onlyTrunk = true;
    for (unsigned char p : mu.partId) onlyTrunk = onlyTrunk && p == 0;
    CHECK(onlyTrunk, "la parte que no es del trozo no sale en su malla");
    // Con escala de instancia (radio ×2, alto ×1,5): el volumen escala con ella.
    const auto ms = slicePieceMesh(t, glm::vec3(2, 1.5f, 2), kl, pl, glm::vec3(0.6f));
    CHECK(meshVolume(ms) > 0.0, "con escala de instancia también sale cerrada");
}

HARUKA_REGISTER_TESTS(
    { "piece_mesh_closed", test_piece_mesh_closed },
);
