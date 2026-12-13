// ================================================================================================
// PIEZAS A LO LARGO DE UN TRAZADO (World/Paths/PathPieces.h): las piedras de una vía diseñada en el editor.
//
// Lo que este banco fija
// ----------------------
//  1. EL FICHERO (HPP1) se lee como lo escribe el editor (`plan_roads.h`): trazado, materiales, piezas (rectángulos y
//     recortadas).
//  2. EL SITIO: (s, o, h) cae donde dice su marco (punto, izquierda, arriba) y, en una curva, una pieza sigue el
//     trazado (sus bordes se parten en cada punto: ninguno se sale del anillo).
//  3. LAS CARAS: la tapa mira arriba (antihoraria vista desde arriba), los costados hacia fuera; lo llano solo tapa.
// ================================================================================================
#include "Common/TestCommon.h"
#include "Haruka/World/Paths/PathPieces.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace {
using namespace Haruka::World::Paths;

/// Un fichero como el del editor: trazado `S`, dos materiales (lecho llano, piedra de 5 cm), las piezas dadas.
std::string writeFile(const std::vector<float>& S, const std::vector<std::vector<float>>& pieces) {
    const std::string path = (std::filesystem::temp_directory_path() / "haruka_test_path.hpp").string();
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto f32 = [&](float v) { f.write((const char*)&v, 4); };
    f.write("HPP1", 4);
    u32(1); u32((uint32_t)S.size()); u32(2); u32((uint32_t)pieces.size());
    for (float s : S) f32(s);
    for (float v : { 0.5f, 0.5f, 0.5f, 0.05f, 0.05f, 0.0f }) f32(v);
    for (float v : { 0.6f, 0.55f, 0.5f, 0.05f, 0.10f, 0.06f }) f32(v);
    for (const auto& p : pieces) {
        // { mat, s0, s1, o0, o1 } = rectángulo; { mat, s, o, s, o, ... } con un número impar de valores tras mat = polígono.
        const bool rect = p.size() == 5;
        const uint8_t head[4] = { (uint8_t)p[0], (uint8_t)(rect ? 0 : (p.size() - 1) / 2), 0, 0 };
        f.write((const char*)head, 4);
        for (size_t k = 1; k < p.size(); ++k) f32(p[k]);
    }
    return path;
}

void test_path_pieces_file_and_place() {
    const std::string path = writeFile({ 0.f, 10.f, 20.f }, { { 0, 0, 20, -3, 3 }, { 1, 2, 5, -1, 1 }, { 1, 6, 0, 7, 0, 6, 1 } });
    PathPiecesData d;
    std::string err;
    CHECK(d.load(path, &err), "lee el fichero del editor");
    CHECK(d.S.size() == 3 && d.mats.size() == 2 && d.pieces.size() == 3, "trazado, materiales y piezas");
    CHECK(d.pieces[0].count == 4 && d.pieces[2].count == 3, "rectángulo = 4 esquinas, recortada = las suyas");
    CHECK(d.mats[0].flat() && !d.mats[1].flat(), "el lecho es llano, la piedra no");
    std::filesystem::remove(path);
    // Un trazado recto por +x, la izquierda +z... no: izquierda = arriba × adelante = (0,1,0) × (1,0,0) = (0,0,-1).
    std::vector<PathFrame> f(3);
    for (int i = 0; i < 3; ++i) { f[i].center = glm::dvec3(10.0 * i, 0.0, 0.0); f[i].up = glm::dvec3(0, 1, 0); f[i].left = glm::dvec3(0, 0, -1); }
    const glm::dvec3 p = PathPieces::place(d, f, 5.0, 2.0, 0.1);
    CHECK(glm::length(p - glm::dvec3(5.0, 0.1, -2.0)) < 1e-9, "(s, o, h) = punto + izquierda·o + arriba·h");
    // La piedra [2,5]×[-1,1]: tapa a 0.10 y costados; mira arriba y antihoraria.
    PathMesh m;
    PathPieces::buildMesh(d, f, 0, d.pieces.size(), 1, glm::dvec3(0.0), m);
    CHECK(!m.empty() && m.pos.size() == m.nrm.size(), "malla de las piedras");
    bool upOk = true, sidesOut = true;
    double topY = -1;
    for (size_t t = 0; t + 2 < m.idx.size(); t += 3) {
        const glm::vec3 a = m.pos[m.idx[t]], b = m.pos[m.idx[t + 1]], c = m.pos[m.idx[t + 2]];
        const glm::vec3 n = glm::cross(b - a, c - a);
        const glm::vec3 vn = m.nrm[m.idx[t]];
        if (glm::dot(n, vn) <= 0.0f) { if (vn.y > 0.5f) upOk = false; else { sidesOut = false; std::printf("    giro: n (%.2f %.2f %.2f) vn (%.2f %.2f %.2f)\n", n.x, n.y, n.z, vn.x, vn.y, vn.z); } }
        if (vn.y > 0.5f) topY = a.y;
        if (vn.y < 0.5f) {   // un costado: su normal se aleja del centro de su piedra
            const glm::vec3 mid = (a + b + c) / 3.0f;
            const glm::vec3 centre = mid.x < 5.5f ? glm::vec3(3.5f, 0.075f, 0.0f) : glm::vec3(6.33f, 0.075f, -0.33f);
            if (glm::dot(vn, mid - centre) <= 0.0f) { sidesOut = false; std::printf("    costado: mid (%.2f %.2f %.2f) n (%.2f %.2f %.2f)\n", mid.x, mid.y, mid.z, vn.x, vn.y, vn.z); }
        }
    }
    CHECK(upOk && std::abs(topY - 0.10) < 1e-5, "la tapa mira arriba (antihoraria), a su altura");
    CHECK(sidesOut, "los costados miran hacia fuera");
    PathMesh bed;
    PathPieces::buildMesh(d, f, 0, d.pieces.size(), -1, glm::dvec3(0.0), bed);
    CHECK(bed.idx.size() == 3 * 4 && bed.pos.size() == 6, "el lecho: solo su tapa, partida en el punto del medio (6 esquinas, 4 triángulos)");
}

void test_path_pieces_follow_curve() {
    // Un anillo de radio 50, un punto cada 2°: una piedra larga (12 m) en el borde exterior (o = -4..-3, a la derecha).
    std::vector<float> S;
    std::vector<PathFrame> f;
    const double R = 50.0, kPi = 3.14159265358979323846;
    for (int i = 0; i <= 45; ++i) {
        const double a = i * 2.0 * kPi / 180.0;
        S.push_back((float)(R * a));
        PathFrame fr;
        fr.center = glm::dvec3(R * std::cos(a), 0.0, R * std::sin(a));
        fr.up = glm::dvec3(0, 1, 0);
        const glm::dvec3 fwd(-std::sin(a), 0.0, std::cos(a));
        fr.left = glm::normalize(glm::cross(fr.up, fwd));
        f.push_back(fr);
    }
    const std::string path = writeFile(S, { { 1, 10, 22, -4, -3 } });
    PathPiecesData d;
    CHECK(d.load(path), "lee");
    std::filesystem::remove(path);
    PathMesh m;
    PathPieces::buildMesh(d, f, 0, 1, 1, glm::dvec3(0.0), m);
    // Ningún vértice se sale de su banda del anillo: la izquierda (arriba × adelante) mira afuera aquí, o<0 = dentro: [R−4, R−3].
    double lo = 1e9, hi = -1e9;
    for (const glm::vec3& v : m.pos) { const double r = std::hypot(v.x, v.z); lo = std::min(lo, r); hi = std::max(hi, r); }
    std::printf("    piedra de 12 m en curva R 50: radios %.4f .. %.4f (banda 46..47) · %zu vértices\n", lo, hi, m.pos.size());
    CHECK(lo > 46.0 - 0.01 && hi < 47.0 + 0.01, "la piedra sigue la curva: sus bordes se parten en cada punto del trazado");
    CHECK(m.pos.size() > 4 * 5, "más esquinas que un rectángulo (se partió)");
}

} // namespace

// Version 2 (13-12, road junctions): after the pieces, the GROUND to level (a road's curb-return corners, convex, in (s, o)).
// Read as written; a version-1 file has none.
void test_path_pieces_ground_v2() {
    const std::string path = (std::filesystem::temp_directory_path() / "haruka_test_path_v2.hpp").string();
    {
        std::ofstream f(path, std::ios::binary);
        auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
        auto f32 = [&](float v) { f.write((const char*)&v, 4); };
        f.write("HPP1", 4);
        u32(2); u32(2); u32(1); u32(1);
        f32(0.f); f32(30.f);
        for (float v : { 0.5f, 0.5f, 0.5f, 0.05f, 0.05f, 0.0f }) f32(v);
        const uint8_t ph[4] = { 0, 0, 0, 0 };
        f.write((const char*)ph, 4);
        for (float v : { 0.f, 30.f, -3.f, 3.f }) f32(v);
        u32(2);
        const uint8_t g4[4] = { 4, 0, 0, 0 }, g3[4] = { 3, 0, 0, 0 };
        f.write((const char*)g4, 4);
        for (float v : { 20.f, 3.f, 26.f, 3.f, 26.f, 9.f, 20.f, 9.f }) f32(v);
        f.write((const char*)g3, 4);
        for (float v : { 20.f, -3.f, 20.f, -9.f, 26.f, -3.f }) f32(v);
    }
    PathPiecesData d;
    std::string err;
    const bool ok = d.load(path, &err);
    std::printf("    v2: %s · %zu pieces · %zu ground polygons (%zu, %zu corners)\n", ok ? "read" : err.c_str(), d.pieces.size(), d.ground.size(),
                d.ground.size() > 0 ? d.ground[0].size() : 0, d.ground.size() > 1 ? d.ground[1].size() : 0);
    CHECK(ok && d.pieces.size() == 1, "a version-2 file reads its pieces");
    CHECK(d.ground.size() == 2 && d.ground[0].size() == 4 && d.ground[1].size() == 3, "and its ground polygons");
    CHECK(d.ground.size() == 2 && d.ground[0][2] == glm::vec2(26.f, 9.f) && d.ground[1][1] == glm::vec2(20.f, -9.f), "their corners as written");
    std::filesystem::remove(path);
    const std::string v1 = writeFile({ 0.f, 10.f }, { { 0, 0, 10, -2, 2 } });
    PathPiecesData d1;
    CHECK(d1.load(v1, &err) && d1.ground.empty(), "a version-1 file has no ground");
    std::filesystem::remove(v1);
}

HARUKA_REGISTER_TESTS(
    { "path_pieces_ground_v2", test_path_pieces_ground_v2 },
    { "path_pieces_file_and_place", test_path_pieces_file_and_place },
    { "path_pieces_follow_curve", test_path_pieces_follow_curve });
