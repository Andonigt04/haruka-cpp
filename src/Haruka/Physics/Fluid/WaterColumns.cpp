#include "Haruka/Physics/Fluid/WaterColumns.h"

#include <algorithm>
#include <string>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <bit>
#include <cstring>
#include <limits>
#include <queue>
#include <type_traits>

#include "Haruka/World/Terrain/CubeSphere.h"

namespace Haruka::Physics::Fluid {

namespace {
constexpr int kT = WaterColumns::kTile;
constexpr int kCells = kT * kT;
constexpr int kLX = WaterColumns::kLinksX, kLIn = WaterColumns::kLinksIn;
/// Media pendiente limitada (van Leer, por componente) entre dos saltos seguidos `a` (detrás → aquí) y `b`
/// (aquí → delante): 0 en un extremo o un frente, la media armónica donde la onda es suave. Para la advección de
/// segundo orden (MUSCL). ⚠️ Igual, en float y en el mismo orden, que `vanLeer` en water_columns.comp.
/// Un componente. Sin saltos, para que el bucle de `tileSlopes` se vectorice: las dos ramas se calculan siempre y se
/// elige con máscaras de bits (con `?:` GCC no lo vectoriza: -ftrapping-math no le deja juntar las ramas). Mismas
/// operaciones y misma elección que con ramas: los mismos bits.
/// (15-11) TVD PURO: solo en los FRENTES (ver `advSlope`). La rama de "extremo suave" (pendiente central donde los dos
/// saltos se parecen) no era TVD y colgaba `columns_runup` caso 3 (|u| ~1e5 m/s en el frente que rompe).
inline float vanLeerHalf(float a, float b) {
    const float p = a * b, t = a + b;
    const float hm = (2.0f * p) / t;   // la media armónica: los dos saltos del mismo signo
    const uint32_t mHm = 0u - (uint32_t)(p > 0.0f);
    const uint32_t s = std::bit_cast<uint32_t>(hm) & mHm;   // si no: +0
    return 0.5f * std::bit_cast<float>(s);
}
/// LA RECONSTRUCCIÓN DE LA ADVECCIÓN EN UNA CARA (15-11), un componente, con los saltos `a` (detrás → aquí) y `b`
/// (aquí → delante) a lo largo de un eje: cara +eje = v + C + E, cara −eje = v − C + E.
/// - Onda SUAVE: κ = 1/3 sin limitar (tercer orden aguas arriba: cara = v + a/6 + b/3): C = (a+b)/4 impar, E = (b−a)/12
///   par (`ek` = 1/12). Para la ACELERACIÓN de advección en la cara (la segunda pasada, `flux`) `ek` = 1/4: la media de
///   las dos celdas (κ = 1, centrada): cogerla de la celda de aguas arriba se comía la ola en celdas gruesas (la media
///   sin limitar ya se midió 13-11: la ola llegaba entera, 0,58 = sin advección; sin sensor rompía Stoker).
///   ⚠️ El limitador TVD recorta en CADA extremo, y en una ola (la corriente va y viene) todo son extremos: a
///   ~7 celdas por largo dejaba ν ≈ |u|·dx/2 y se comía la ola camino de la costa (`ColumnsFineCoast` llano 20 m,
///   celda 8,6 m: Hs 0,67 → 0,48 en 1 km; sin advección 0,67 → 0,58).
/// - CORRIENTE o FRENTE (la velocidad `uc` de la celda o un salto `au`/`bu` que es una fracción de la celeridad:
///   max(uc², au², bu²) > `thr2` = kAdvShockFr²·g·h): aguas arriba con van Leer TVD, E = 0. Ahí sí hace falta: con la
///   media centrada la rotura de presa salía −24 % (Stoker) y el remonte +48 % (el abanico es suave pero CORRE, Fr ~1;
///   una ola solo va y viene, Fr ≈ η/h ~0,01-0,05 mar adentro).
/// `au`/`bu`: los saltos de la VELOCIDAD (el sensor; en la primera pasada son los mismos `a`/`b`). Sin saltos (máscaras):
/// se vectoriza. ⚠️ Mismas operaciones, en el mismo orden y en float, que `advFace` en water_columns.comp.
inline void advSlope(float a, float b, float uc, float au, float bu, float thr2, float ek, float& C, float& E) {
    const float vl = vanLeerHalf(a, b);
    const float ce = (a + b) * 0.25f;
    const float ev = (b - a) * ek;
    const float a2 = au * au, b2 = bu * bu, c2 = uc * uc;
    const float m2 = a2 > b2 ? a2 : b2;
    const uint32_t rough = 0u - (uint32_t)((m2 > c2 ? m2 : c2) > thr2);
    C = std::bit_cast<float>((std::bit_cast<uint32_t>(vl) & rough) | (std::bit_cast<uint32_t>(ce) & ~rough));
    E = std::bit_cast<float>(std::bit_cast<uint32_t>(ev) & ~rough);
}
/// La reconstrucción de la advección (`advSlope`) de un campo de vec3 en UNA tesela, por eje: la cara +x de la celda c
/// lleva v[c] + sx[c] + ex[c] y la −x v[c] − sx[c] + ex[c] (`sx` impar, `ex` par); `sy`/`ey` igual en y. `s`: el campo
/// del SENSOR de frentes (la velocidad; en la primera pasada el mismo `v`), `thr2[c]` = kAdvShockFr²·g·h de la celda.
/// 0 donde falta la celda de detrás o la de delante dentro de la tesela o alguna de las tres está seca: ahí la cara
/// lleva la de la celda tal cual (primer orden).
/// Una vez por tesela en vez de una por cara, y en un bucle plano sobre los floats (los tres componentes se tratan
/// igual) que se vectoriza. Mismos bits que `advFace` cara a cara en la GPU (salvo el signo de un cero, que no cambia
/// ningún caudal): la parte impar de la cara de enfrente es exactamente la opuesta.
template <int kT>
void tileSlopes(const glm::vec3* __restrict v, const glm::vec3* __restrict s, const double* __restrict h,
                const float* __restrict thr2, float ek, double dry,
                glm::vec3* __restrict sx, glm::vec3* __restrict sy, glm::vec3* __restrict ex, glm::vec3* __restrict ey) {
    constexpr int kC = kT * kT, kN = 3 * kC, kRow = 3 * kT;
    alignas(32) float pad[kN + 2 * kRow];   // la tesela con una fila de relleno a cada lado: sin casos en el bucle
    alignas(32) float spad[kN + 2 * kRow];
    alignas(32) float th[kN];
    std::memset(pad, 0, sizeof(float) * kRow);
    std::memcpy(pad + kRow, v, sizeof(float) * kN);
    std::memset(pad + kRow + kN, 0, sizeof(float) * kRow);
    std::memset(spad, 0, sizeof(float) * kRow);
    std::memcpy(spad + kRow, s, sizeof(float) * kN);
    std::memset(spad + kRow + kN, 0, sizeof(float) * kRow);
    for (int c = 0; c < kC; ++c) th[3 * c] = th[3 * c + 1] = th[3 * c + 2] = thr2[c];
    const float* __restrict P = pad + kRow;
    const float* __restrict Q = spad + kRow;
    float* __restrict X = &sx[0].x;
    float* __restrict Y = &sy[0].x;
    float* __restrict EX = &ex[0].x;
    float* __restrict EY = &ey[0].x;
    for (int k = 0; k < kN; ++k) advSlope(P[k] - P[k - 3], P[k + 3] - P[k], Q[k], Q[k] - Q[k - 3], Q[k + 3] - Q[k], th[k], ek, X[k], EX[k]);
    for (int k = 0; k < kN; ++k) advSlope(P[k] - P[k - kRow], P[k + kRow] - P[k], Q[k], Q[k] - Q[k - kRow], Q[k + kRow] - Q[k], th[k], ek, Y[k], EY[k]);
    // Dónde no vale (fuera de la tesela o seca): 0.
    bool wet[kC];
    for (int c = 0; c < kC; ++c) wet[c] = h[c] > dry;
    for (int j = 0; j < kT; ++j) for (int i = 0; i < kT; ++i) {
        const int c = j * kT + i;
        if (!(i >= 1 && i + 1 < kT && wet[c - 1] && wet[c] && wet[c + 1]))   { sx[c] = glm::vec3(0.0f); ex[c] = glm::vec3(0.0f); }
        if (!(j >= 1 && j + 1 < kT && wet[c - kT] && wet[c] && wet[c + kT])) { sy[c] = glm::vec3(0.0f); ey[c] = glm::vec3(0.0f); }
    }
}
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
/// x^(−1/3) para x > 0: semilla por bits y tres pasos de Newton sin divisiones (error < 3e-10, medido
/// en 1e-3..2e4). Solo operaciones IEEE: sale igual en el cliente y en el servidor. `std::cbrt` era
/// lo más caro de una tubería.
inline double invCbrt(double x) {
    uint64_t i; std::memcpy(&i, &x, sizeof i);
    i = 0x553EF0FF289DD796ull - i / 3;
    double y; std::memcpy(&y, &i, sizeof y);
    for (int k = 0; k < 3; ++k) y = y * (4.0 - x * y * y * y) * (1.0 / 3.0);
    return y;
}
}

glm::dvec3 WaterColumns::cellDir(const TileKey& k, double ci, double cj) {
    // (ci, cj) en celdas de la tesela: centro = i + 0,5; esquinas = enteros.
    const double span = 2.0 / (double)(1u << k.level);
    const double lx = -1.0 + span * ((double)k.x + ci / kTile);
    const double ly = -1.0 + span * ((double)k.y + cj / kTile);
    return World::Terrain::cubeFaceToDir((Tools::PlanetFace)k.face, lx, ly);
}

double WaterColumns::cellSizeM(const TileKey& k) const {
    // Lado medio de una celda: el arco de la cara (π/2·R) entre las celdas que caben en él.
    return 1.5707963267948966 * m_R / (double)(kTile * (1u << k.level));
}

static bool nhPadeOn() { static const bool on = !(std::getenv("HARUKA_NH_PADE") && std::atoi(std::getenv("HARUKA_NH_PADE")) == 0); return on; }
double WaterColumns::advShockFr() {
    static const double v = std::getenv("HARUKA_ADV_SHOCK") ? std::atof(std::getenv("HARUKA_ADV_SHOCK")) : kAdvShockFr;
    return v;
}
double WaterColumns::breakEtaH() {
    static const double v = std::getenv("HARUKA_BREAK_ETAH") ? std::atof(std::getenv("HARUKA_BREAK_ETAH")) : kBreakEtaH;
    return v;
}
double WaterColumns::nhPadeB() { return nhPadeOn() ? kNhPadeB : 0.0; }
double WaterColumns::nhKappa() { return nhPadeOn() ? 1.0 / (4.0 * kNhPadeC) : 1.0; }

double WaterColumns::defaultNhTheta() {
    static const double th = [] {
        const char* e = std::getenv("HARUKA_NH_THETA");
        const double v = e ? std::atof(e) : kNhTheta;
        return v < 0.5 ? 0.5 : v > 1.0 ? 1.0 : v;
    }();
    return th;
}

void WaterColumns::init(double radiusM, BedFn bed, LevelFn initialLevel, double gravity) {
    syncStep();
    m_R = radiusM; m_g = gravity;
    m_bedFn = std::move(bed); m_levelFn = std::move(initialLevel);
    m_h.clear(); m_bed.clear(); m_area.clear(); m_cellM.clear(); m_dir.clear(); m_manning.clear(); m_ocean.clear();
    m_out.clear(); m_fac.clear(); m_iq.clear(); m_iw.clear(); m_iwd.clear();
    m_blinks.clear(); m_freeLinks.clear(); m_tiles.clear(); m_freeSlots.clear(); m_index.clear();
    m_new.clear(); m_touched.clear(); m_awakeList.clear(); m_bActive.clear();
    m_wind.clear(); m_tau.clear(); m_airP.clear(); m_air.clear(); m_grad.clear(); m_uBar.clear(); m_uFloor.clear();
    m_fric.clear(); m_u.clear(); m_acc.clear(); m_scr.clear(); m_scrFree.clear(); m_scrSlots = 0;
    m_curT = -1e300;
    m_windFn = nullptr; m_windOn = false; m_windRef = 0.0; m_time = 0.0; m_airT = -1e300;
    m_seaLevel = std::numeric_limits<double>::quiet_NaN();
    for (int& n : m_levelCount) n = 0;
    m_alive = 0;
}

namespace {
constexpr int kChunkTiles = 8;   ///< teselas por trozo del paso en paralelo (~16 000 tuberías)
}

template <class Fn>
void WaterColumns::forAwake(Fn&& fn) {
    const size_t n = m_awakeList.size();
    const size_t chunks = (n + kChunkTiles - 1) / kChunkTiles;
    auto run = [&](size_t ch) {
        const size_t b = ch * kChunkTiles, e = std::min(n, b + kChunkTiles);
        for (size_t k = b; k < e; ++k) fn(m_awakeList[k], ch);
    };
    if (m_parallel && chunks > 1) m_parallel(chunks, run);
    else for (size_t ch = 0; ch < chunks; ++ch) run(ch);
}

template <class Fn>
void WaterColumns::forAwakeIdx(Fn&& fn) {
    // Como `forAwake`, pero da el ÍNDICE en m_awakeList (para tramos numerados en ese orden).
    const size_t n = m_awakeList.size();
    const size_t chunks = (n + kChunkTiles - 1) / kChunkTiles;
    auto run = [&](size_t ch) {
        const size_t b = ch * kChunkTiles, e = std::min(n, b + kChunkTiles);
        for (size_t k = b; k < e; ++k) fn(k);
    };
    if (m_parallel && chunks > 1) m_parallel(chunks, run);
    else for (size_t ch = 0; ch < chunks; ++ch) run(ch);
}

namespace {
// ¿Mueve agua esta tubería (o sostiene un desnivel mojado)? Lo que decide si una tesela duerme.
inline bool linkMoving(double ha, double hb, double ba, double bb, double q, float width) {
    const double h = std::max(ha, hb);
    if (h <= WaterColumns::kDryM) return false;
    const double u  = std::abs(q) / ((double)width * h);
    const double Ha = ba + ha, Hb = bb + hb;
    const bool wa = ha > WaterColumns::kDryM, wb = hb > WaterColumns::kDryM;
    const double dH = (wa && wb) ? std::abs(Ha - Hb)
                    : std::max(0.0, (wa ? Ha - Hb : Hb - Ha));   // agua sobre seco más bajo
    return u > WaterColumns::kSleepSpeed || dH > WaterColumns::kSleepDH;
}
}

WaterColumns::TileGeom WaterColumns::buildGeom(const TileKey& k, double R, const BedFn& bed) {
    TileGeom g; g.key = k;
    g.dir.resize(kCells); g.area.resize(kCells); g.cellM.resize(kCells); g.bed.resize(kCells);
    g.linkW.resize(kLIn); g.linkWD.resize(kLIn); g.linkN.resize(kLIn);
    // Las esquinas, una vez: cada una la comparten cuatro celdas y dos caras de tubería.
    std::vector<glm::dvec3> corner((size_t)(kT + 1) * (kT + 1));
    for (int j = 0; j <= kT; ++j) for (int i = 0; i <= kT; ++i) corner[(size_t)j * (kT + 1) + i] = cellDir(k, i, j);
    auto C = [&](int i, int j) -> const glm::dvec3& { return corner[(size_t)j * (kT + 1) + i]; };
    for (int j = 0; j < kTile; ++j) for (int i = 0; i < kTile; ++i) {
        const int c = j * kTile + i;
        const glm::dvec3 &c00 = C(i, j), &c10 = C(i + 1, j), &c01 = C(i, j + 1), &c11 = C(i + 1, j + 1);
        // Área del cuadrilátero por sus diagonales: exacta para un cuadrilátero plano y, a estas
        // escalas, la misma que la esférica. Da igual que no sea perfecta: el volumen se mide con ella.
        g.area[c]  = 0.5 * glm::length(glm::cross(c11 - c00, c01 - c10)) * R * R;
        g.cellM[c] = std::sqrt(g.area[c]);
        g.dir[c]   = cellDir(k, i + 0.5, j + 0.5);
        g.bed[c]   = bed ? bed(g.dir[c], g.cellM[c]) : 0.0;
    }
    // Las tuberías interiores: la cara compartida (ancho) y la distancia entre centros.
    auto link = [&](int l, int a, int b, const glm::dvec3& e0, const glm::dvec3& e1) {
        const double w = glm::length(e1 - e0) * R, d = glm::length(g.dir[a] - g.dir[b]) * R;
        g.linkW[l]  = (float)w;
        g.linkWD[l] = (w > 0.0 && d > 0.0) ? (float)(w / d) : 0.0f;
        g.linkN[l]  = d > 0.0 ? glm::vec3(glm::normalize(g.dir[b] - g.dir[a])) : glm::vec3(0.0f);
    };
    for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i)
        link(j * (kT - 1) + i, j * kT + i, j * kT + i + 1, C(i + 1, j), C(i + 1, j + 1));
    for (int j = 0; j + 1 < kT; ++j) for (int i = 0; i < kT; ++i)
        link(kLX + j * kT + i, j * kT + i, (j + 1) * kT + i, C(i, j + 1), C(i + 1, j + 1));
    return g;
}

void WaterColumns::setManning(float n) {
    syncStep();
    m_manningDefault = n;
    std::fill(m_manning.begin(), m_manning.end(), n);
    ++m_geoEpoch;
}

void WaterColumns::reserveTiles(int n) {
    syncStep();
    const size_t nc = (size_t)n * kCells, nl = (size_t)n * kLIn;
    m_h.reserve(nc); m_bed.reserve(nc); m_area.reserve(nc); m_cellM.reserve(nc); m_dir.reserve(nc);
    m_manning.reserve(nc); m_ocean.reserve(nc); m_invA.reserve(nc);
    m_W.reserve(nc); m_qnh.reserve(nc); m_nhIdx.reserve(nc);
    m_hNh.reserve(nc); m_hNhT.reserve(nc); m_break.reserve(nc); m_aer.reserve(nc);
    m_iq.reserve(nl); m_iw.reserve(nl); m_iwd.reserve(nl); m_iinvW.reserve(nl); m_iinvD.reserve(nl); m_in.reserve(nl); m_ihalfD.reserve(nl);
    m_uBar.reserve(nc); m_uFloor.reserve(nc);
    // El scratch NO: solo lo llevan las teselas que se calculan (ver `assignScratch`).
    m_tiles.reserve((size_t)n); m_scr.reserve((size_t)n);
}

int WaterColumns::appendTile(const TileGeom& g) {
    int slot;
    if (!m_freeSlots.empty()) { slot = m_freeSlots.back(); m_freeSlots.pop_back(); }
    else {
        slot = (int)m_tiles.size();
        m_tiles.emplace_back();
        const size_t n = m_tiles.size() * kCells;
        m_h.resize(n, 0.0); m_bed.resize(n, 0.0); m_area.resize(n, 0.0); m_cellM.resize(n, 0.0);
        m_dir.resize(n); m_manning.resize(n, m_manningDefault); m_ocean.resize(n, 0);
        m_invA.resize(n, 0.0);
        m_W.resize(n, 0.0); m_qnh.resize(n, 0.0); m_nhIdx.resize(n, -1);
        m_hNh.resize(n, 0.0); m_hNhT.resize(n, -1e300); m_break.resize(n, 0); m_aer.resize(n, 0.0f);
        const size_t nl = m_tiles.size() * kLIn;
        m_iq.resize(nl, 0.0); m_iw.resize(nl, 0.0f); m_iwd.resize(nl, 0.0f); m_iinvW.resize(nl, 0.0f); m_iinvD.resize(nl, 0.0f);
        m_in.resize(nl, glm::vec3(0.0f)); m_ihalfD.resize(nl, 0.0f);
        m_scr.resize(m_tiles.size(), -1);
        m_uBar.resize(n, glm::vec3(0.0f)); m_uFloor.resize(n, 0.0f);
    }
    const int first = slot * kCells;
    std::copy(g.bed.begin(), g.bed.end(), m_bed.begin() + first);
    std::copy(g.area.begin(), g.area.end(), m_area.begin() + first);
    for (int c = 0; c < kCells; ++c) m_invA[first + c] = g.area[c] > 0.0 ? 1.0 / g.area[c] : 0.0;
    std::copy(g.cellM.begin(), g.cellM.end(), m_cellM.begin() + first);
    std::copy(g.dir.begin(), g.dir.end(), m_dir.begin() + first);
    std::fill(m_h.begin() + first, m_h.begin() + first + kCells, 0.0);
    std::fill(m_W.begin() + first, m_W.begin() + first + kCells, 0.0);
    std::fill(m_qnh.begin() + first, m_qnh.begin() + first + kCells, 0.0);
    std::fill(m_hNhT.begin() + first, m_hNhT.begin() + first + kCells, -1e300);
    std::fill(m_break.begin() + first, m_break.begin() + first + kCells, 0);
    std::fill(m_aer.begin() + first, m_aer.begin() + first + kCells, 0.0f);
    std::fill(m_manning.begin() + first, m_manning.begin() + first + kCells, m_manningDefault);
    std::fill(m_uBar.begin() + first, m_uBar.begin() + first + kCells, glm::vec3(0.0f));
    std::fill(m_uFloor.begin() + first, m_uFloor.begin() + first + kCells, 0.0f);
    bool anyOcean = false;
    for (int c = first; c < first + kCells; ++c) {
        m_ocean[c] = std::isfinite(m_seaLevel) && m_bed[c] < m_seaBelowBed;
        anyOcean |= m_ocean[c] != 0;
    }
    const int lb = slot * kLIn;
    std::fill(m_iq.begin() + lb, m_iq.begin() + lb + kLIn, 0.0);
    std::copy(g.linkW.begin(), g.linkW.end(), m_iw.begin() + lb);
    std::copy(g.linkWD.begin(), g.linkWD.end(), m_iwd.begin() + lb);
    if ((int)g.linkN.size() == kLIn) std::copy(g.linkN.begin(), g.linkN.end(), m_in.begin() + lb);
    for (int l = 0; l < kLIn; ++l) {
        const float w = g.linkW[l];
        m_iinvW[lb + l] = w > 0.0f ? 1.0f / w : 0.0f;
        m_iinvD[lb + l] = w > 0.0f ? g.linkWD[l] / w : 0.0f;   // (w/d)/w = 1/d
        m_ihalfD[lb + l] = g.linkWD[l] > 0.0f ? 0.5f * w / g.linkWD[l] : 0.0f;   // d/2
    }
    Tile t; t.key = g.key; t.alive = true; t.first = first; t.version = ++m_versionClock; t.hasOcean = anyOcean;
    m_tiles[slot] = std::move(t);
    ++m_levelCount[g.key.level];
    ++m_alive;
    m_index[g.key.packed()] = slot;
    m_new.push_back(slot);
    noteWind(slot);   // su viento por celda, al tomar hueco de scratch
    return slot;
}

bool WaterColumns::addTile(const TileKey& k) {
    if (hasTile(k) || k.level > 26 || k.face > 5) return false;
    return addTile(buildGeom(k, m_R, m_bedFn));
}

bool WaterColumns::addTile(const TileGeom& g) {
    syncStep();
    const TileKey& k = g.key;
    if (hasTile(k) || k.level > 26 || k.face > 5 || (int)g.bed.size() != kCells || (int)g.linkW.size() != kLIn) return false;
    const int t = appendTile(g);
    const int first = m_tiles[t].first;
    for (int c = first; c < first + kCells; ++c) {
        const double lvl = m_levelFn ? m_levelFn(m_dir[c]) : kNaN;
        m_h[c] = std::isfinite(lvl) ? std::max(0.0, lvl - m_bed[c]) : 0.0;
    }
    oceanSums(t);   // su parte de la media del océano (ver `holdSeaMean`), ya con su agua
    return true;
}

void WaterColumns::freeLink(int l) {
    m_blinks[l] = Link{};
    m_freeLinks.push_back(l);
}

int WaterColumns::newLink(int a, int b, const glm::dvec3& e0, const glm::dvec3& e1) {
    const double w = glm::length(e1 - e0) * m_R;
    const double d = glm::length(m_dir[a] - m_dir[b]) * m_R;
    if (!(w > 0.0) || !(d > 0.0)) return -1;
    int l;
    if (!m_freeLinks.empty()) { l = m_freeLinks.back(); m_freeLinks.pop_back(); }
    else { l = (int)m_blinks.size(); m_blinks.emplace_back(); }
    Link& L = m_blinks[l];
    L = Link{}; L.a = a; L.b = b; L.width = (float)w; L.wOverD = (float)(w / d);
    L.invW = (float)(1.0 / w); L.invD = (float)(1.0 / d);
    L.n = glm::vec3(glm::normalize(m_dir[b] - m_dir[a]));
    return l;
}

void WaterColumns::removeTile(int t) {
    Tile& T = m_tiles[t];
    // Sus tuberías de borde se van, y la tesela de enfrente lo apunta para rehacer las suyas.
    for (int l : T.border) {
        const Link& L = m_blinks[l];
        const int o = (L.a / kCells == t) ? L.b / kCells : L.a / kCells;
        if (o != t) {   // una periódica de una sola tesela (`wrap`) se toca a sí misma
            auto& ob = m_tiles[o].border;
            ob.erase(std::remove(ob.begin(), ob.end(), l), ob.end());
            m_touched.push_back(o);
        }
        freeLink(l);
    }
    T.border.clear();
    std::fill(m_h.begin() + T.first, m_h.begin() + T.first + kCells, 0.0);
    std::fill(m_W.begin() + T.first, m_W.begin() + T.first + kCells, 0.0);
    std::fill(m_qnh.begin() + T.first, m_qnh.begin() + T.first + kCells, 0.0);
    std::fill(m_ocean.begin() + T.first, m_ocean.begin() + T.first + kCells, 0);
    std::fill(m_iq.begin() + (size_t)t * kLIn, m_iq.begin() + (size_t)(t + 1) * kLIn, 0.0);
    m_index.erase(T.key.packed());
    --m_levelCount[T.key.level];
    --m_alive;
    T.alive = false; T.awake = false; T.coastal = false; T.hasOcean = false;
    if (m_scr[t] >= 0) { m_scrFree.push_back(m_scr[t]); m_scr[t] = -1; }
    m_freeSlots.push_back(t);
}

bool WaterColumns::split(const TileKey& k) {
    if (!hasTile(k) || k.level >= 26) return false;
    TileGeom g[4];
    for (int q = 0; q < 4; ++q) {
        TileKey ck; ck.face = k.face; ck.level = (uint8_t)(k.level + 1);
        ck.x = k.x * 2 + (q & 1); ck.y = k.y * 2 + (q >> 1);
        g[q] = buildGeom(ck, m_R, m_bedFn);
    }
    return split(k, g);
}

bool WaterColumns::split(const TileKey& k, const TileGeom* geo) {
    syncStep();
    auto it = m_index.find(k.packed());
    if (it == m_index.end() || k.level >= 26) return false;
    const int parent = it->second;
    int child[4];
    for (int q = 0; q < 4; ++q) {
        TileKey ck; ck.face = k.face; ck.level = (uint8_t)(k.level + 1);
        ck.x = k.x * 2 + (q & 1); ck.y = k.y * 2 + (q >> 1);
        if (hasTile(ck) || !(geo[q].key == ck) || (int)geo[q].bed.size() != kCells || (int)geo[q].linkW.size() != kLIn)
            return false;
    }
    for (int q = 0; q < 4; ++q) child[q] = appendTile(geo[q]);
    const int pf = m_tiles[parent].first;
    // ── EL AGUA DE CADA CELDA GRUESA, A SUS 2×2 FINAS: LA MISMA SUPERFICIE, NO EL MISMO VOLUMEN ─
    //
    // Cambiar de resolución es REMUESTREAR el agua, como el LOD del terreno remuestrea el suelo. El
    // volumen de una celda gruesa está medido sobre SU lecho, que es el del terreno suavizado a su
    // escala: una celda de 78 km en la costa tiene el lecho a cientos de metros bajo el mar aunque la
    // mitad sea playa. ⚠️ Conservarlo al partir INUNDABA: ese volumen no es agua de verdad, es la
    // representación gruesa, y repartido sobre el agua fina de la costa dio 1 056 m de calado bajo la
    // cámara (medido en el juego, 31.08,126.10). Así que lo que pasa de madre a hijas es la COTA: una
    // hija con el lecho por debajo de la de su madre mojada queda a esa cota. El volumen se conserva
    // donde es físico —en el paso, al cavar, al verter—, no al cambiar de lupa.
    for (int j = 0; j < kTile; ++j) for (int i = 0; i < kTile; ++i) {
        const int pc = pf + j * kTile + i;
        const bool wet = m_h[pc] > kDryM;
        const double H = m_bed[pc] + m_h[pc];
        for (int sIdx = 0; sIdx < 4; ++sIdx) {
            const int gi = 2 * i + (sIdx & 1), gj = 2 * j + (sIdx >> 1);
            const int q = (gi / kTile) | ((gj / kTile) << 1);
            const int fc = m_tiles[child[q]].first + (gj % kTile) * kTile + (gi % kTile);
            m_h[fc] = wet ? std::max(0.0, H - m_bed[fc]) : 0.0;
        }
    }
    // LAS FINAS MÁS HONDAS QUE SU MADRE SECA (su centro estaba sobre el agua, pero ellas no): en
    // reposo estarían llenas hasta la cota de la vecina mojada. Si se dejan secas se llenan de golpe y
    // el escalón sale como una ola. Se inundan desde sus vecinas mojadas, sobre las cuatro hijas.
    const int n2 = 2 * kTile;
    auto fine = [&](int gi, int gj) {
        const int q = (gi / kTile) | ((gj / kTile) << 1);
        return m_tiles[child[q]].first + (gj % kTile) * kTile + (gi % kTile);
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (int gj = 0; gj < n2; ++gj) for (int gi = 0; gi < n2; ++gi) {
            const int c = fine(gi, gj);
            if (m_h[c] > 0.0) continue;
            double Hn = -1e300;
            const int nb[4][2] = { {gi - 1, gj}, {gi + 1, gj}, {gi, gj - 1}, {gi, gj + 1} };
            for (const auto& o : nb) {
                if (o[0] < 0 || o[1] < 0 || o[0] >= n2 || o[1] >= n2) continue;
                const int nc = fine(o[0], o[1]);
                if (m_h[nc] > kDryM) Hn = std::max(Hn, m_bed[nc] + m_h[nc]);
            }
            if (Hn > m_bed[c] + kDryM) { m_h[c] = Hn - m_bed[c]; changed = true; }
        }
    }
    // Las sumas del océano de las hijas, ya con su agua: sin ellas una hija dormida contaba como océano
    // vacío en la media y `holdSeaMean` subía o bajaba el océano entero (medido en el juego: 0,18 m, y
    // 132 costas despiertas de golpe).
    {
        oceanSums(parent);
        matchOceanMean(child, 4, m_tiles[parent].oceanAH, m_tiles[parent].oceanA);
    }
    const bool parentAwake = m_tiles[parent].awake;
    // LA VELOCIDAD, remuestreada como la cota: cada hija la de la celda gruesa que la contiene (ver `seedFluxes`).
    std::vector<glm::dvec3> uNew((size_t)4 * kCells, glm::dvec3(0.0));
    if (parentAwake) {
        std::vector<glm::dvec3> up(kCells);
        // Por filas, repartido (solo lee): 1024 ajustes de 3×3 son ~0,3 ms en serie.
        auto row = [&](size_t j) { for (int i = 0; i < kTile; ++i) up[j * kTile + i] = cellVelocity(parent, pf + (int)j * kTile + i, true); };
        if (m_parallel) m_parallel((size_t)kTile, row); else for (int j = 0; j < kTile; ++j) row((size_t)j);
        for (int gj = 0; gj < n2; ++gj) for (int gi = 0; gi < n2; ++gi) {
            const int q = (gi / kTile) | ((gj / kTile) << 1);
            uNew[(size_t)q * kCells + (gj % kTile) * kTile + (gi % kTile)] = up[(gj / 2) * kTile + gi / 2];
        }
    }
    removeTile(parent);
    // HIJAS EN REPOSO, DORMIDAS: si su madre dormía y al remuestrear no queda desnivel con nadie, no
    // hay nada que calcular (antes cada partición despertaba 4 teselas 10 s, aunque fuera mar en calma).
    relink();
    if (parentAwake) seedFluxes(child, 4, uNew);
    for (int q = 0; q < 4; ++q) {
        Tile& C = m_tiles[child[q]];
        if (!parentAwake && tileQuiet(child[q])) { C.awake = false; C.quietS = 0.0; }
    }
    return true;
}

bool WaterColumns::merge(const TileKey& parent) {
    if (hasTile(parent)) return false;
    return merge(parent, buildGeom(parent, m_R, m_bedFn));
}

bool WaterColumns::merge(const TileKey& parent, const TileGeom& geo) {
    syncStep();
    if (hasTile(parent) || !(geo.key == parent) || (int)geo.bed.size() != kCells || (int)geo.linkW.size() != kLIn)
        return false;
    TileKey ck[4];
    for (int q = 0; q < 4; ++q) {
        ck[q].face = parent.face; ck[q].level = (uint8_t)(parent.level + 1);
        ck[q].x = parent.x * 2 + (q & 1); ck[q].y = parent.y * 2 + (q >> 1);
        if (!hasTile(ck[q])) return false;
    }
    int cs[4];
    for (int q = 0; q < 4; ++q) cs[q] = m_index[ck[q].packed()];
    // La COTA media de lo mojado (por volumen) de las 2×2 finas, sobre el lecho GRUESO de la madre (ver
    // `split`: se remuestrea la superficie, no se conserva el volumen al cambiar de lupa).
    std::vector<double> hc(kCells, 0.0);
    double spread = 0.0;   // la mayor diferencia de cota entre finas mojadas de una misma gruesa
    for (int j = 0; j < kTile; ++j) for (int i = 0; i < kTile; ++i) {
        double V = 0.0, Hv = 0.0, lo = 1e300, hi = -1e300;
        for (int s = 0; s < 4; ++s) {
            const int gi = 2 * i + (s & 1), gj = 2 * j + (s >> 1);
            const int q = (gi / kTile) | ((gj / kTile) << 1);
            const int fc = m_tiles[cs[q]].first + (gj % kTile) * kTile + (gi % kTile);
            const double v = m_h[fc] * m_area[fc];
            V += v; Hv += v * (m_bed[fc] + m_h[fc]);
            if (m_h[fc] > kDryM) { lo = std::min(lo, m_bed[fc] + m_h[fc]); hi = std::max(hi, m_bed[fc] + m_h[fc]); }
        }
        hc[j * kTile + i] = V > 0.0 ? std::max(0.0, Hv / V - geo.bed[j * kTile + i]) : 0.0;
        if (hi > lo) spread = std::max(spread, hi - lo);
    }
    bool anyAwake = false;
    for (int q = 0; q < 4; ++q) anyAwake |= m_tiles[cs[q]].awake;
    // ── SOLO SI NO SE PIERDE NADA (B10, Andoni 2026-10-25) ──────────────────────────────────────
    // Agua EN REPOSO (las cuatro duermen) solo se une si en grueso seguiría en reposo: una gruesa no
    // puede llevar dos masas de agua (dos cotas), y el lecho grueso, suavizado, borra crestas estrechas
    // (medido, `columns_merge_bodies`: un lago a +8 tras una cresta de 40 m se vaciaba hasta 6,80 al
    // unir y partir). Si no, se queda fino: dormido no cuesta.
    // El agua que SE MUEVE tampoco puede ganar desnivel al unir: el margen es el doble del mayor que ya
    // tiene en fino (sus olas). Medido en el juego (31.08,126.10, 2026-10-25): al llenarse el tope de
    // teselas se unían de golpe las ocultas, y un lago de montaña a ~2 616 m extendido sobre una celda de
    // 78 km con el lecho medio a 258 m creaba 2,4 km de agua sobre tierra — 170 teselas despiertas.
    double tol = kMergeDH;
    if (anyAwake) {
        double fine = 0.0;
        auto dHof = [&](int a, int b) {
            const double ha = m_h[a], hb = m_h[b];
            if (std::max(ha, hb) <= kDryM) return 0.0;
            const bool wa = ha > kDryM, wb = hb > kDryM;
            const double Ha = m_bed[a] + ha, Hb = m_bed[b] + hb;
            return (wa && wb) ? std::abs(Ha - Hb) : std::max(0.0, wa ? Ha - m_bed[b] : Hb - m_bed[a]);
        };
        for (int q = 0; q < 4; ++q) {
            const int f = cs[q] * kCells;
            for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i) fine = std::max(fine, dHof(f + j * kT + i, f + j * kT + i + 1));
            for (int m = 0; m < kLX; ++m) fine = std::max(fine, dHof(f + m, f + m + kT));
            for (int l : m_tiles[cs[q]].border) fine = std::max(fine, dHof(m_blinks[l].a, m_blinks[l].b));
        }
        tol = std::max(kMergeDH, 2.0 * fine);
    }
    if (!mergeAtRest(parent, geo, hc, spread, tol)) return false;
    // LA VELOCIDAD de la gruesa: el momento de sus 2×2 finas entre su volumen (ver `seedFluxes`).
    std::vector<glm::dvec3> uNew(anyAwake ? (size_t)kCells : 0, glm::dvec3(0.0));
    auto mrow = [&](size_t jj) {
        const int j = (int)jj;
        for (int i = 0; i < kTile; ++i) {
            glm::dvec3 mom(0.0); double V = 0.0;
            for (int s = 0; s < 4; ++s) {
                const int gi = 2 * i + (s & 1), gj = 2 * j + (s >> 1);
                const int q = (gi / kTile) | ((gj / kTile) << 1);
                const int fc = m_tiles[cs[q]].first + (gj % kTile) * kTile + (gi % kTile);
                const double v = m_h[fc] * m_area[fc];
                if (!(v > 0.0)) continue;
                mom += cellVelocity(cs[q], fc, true) * v; V += v;
            }
            uNew[j * kTile + i] = V > 0.0 ? mom / V : glm::dvec3(0.0);
        }
    };
    if (anyAwake) { if (m_parallel) m_parallel((size_t)kTile, mrow); else for (int j = 0; j < kTile; ++j) mrow((size_t)j); }
    const int pt = appendTile(geo);
    const int pf = m_tiles[pt].first;
    std::copy(hc.begin(), hc.end(), m_h.begin() + pf);
    {
        double ah = 0.0, a = 0.0;
        for (int q = 0; q < 4; ++q) { oceanSums(cs[q]); ah += m_tiles[cs[q]].oceanAH; a += m_tiles[cs[q]].oceanA; }
        matchOceanMean(&pt, 1, ah, a);   // la media del océano de las hijas (ver `split`)
    }
    for (int q = 0; q < 4; ++q) removeTile(cs[q]);
    relink();
    if (anyAwake) seedFluxes(&pt, 1, uNew);
    if (!anyAwake && tileQuiet(pt)) { m_tiles[pt].awake = false; m_tiles[pt].quietS = 0.0; }
    return true;
}

bool WaterColumns::mergeAtRest(const TileKey& parent, const TileGeom& geo, const std::vector<double>& hc, double spread, double tol) const {
    // ¿El estado grueso `hc` (sobre `geo`) estaría en reposo (o no más movido de lo que ya está, `tol`)?
    // Con el MISMO criterio con el que duerme una tesela (`linkMoving`), con margen: cada tubería
    // gruesa junta dos celdas finas.
    if (spread > tol) return false;   // dos masas de agua en una gruesa
    auto moving = [tol](double ha, double hb, double ba, double bb) {
        const double h = std::max(ha, hb);
        if (h <= kDryM) return false;
        const bool wa = ha > kDryM, wb = hb > kDryM;
        const double dH = (wa && wb) ? std::abs((ba + ha) - (bb + hb))
                        : std::max(0.0, wa ? (ba + ha) - bb : (bb + hb) - ba);   // agua sobre seco más bajo
        return dH > tol;
    };
    for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i) {
        const int a = j * kT + i;
        if (moving(hc[a], hc[a + 1], geo.bed[a], geo.bed[a + 1])) return false;
    }
    for (int m = 0; m < kLX; ++m)
        if (moving(hc[m], hc[m + kT], geo.bed[m], geo.bed[m + kT])) return false;
    // Los bordes: la celda de enfrente tal como está (más fina, igual o más gruesa), dos muestras por
    // lado de cada celda de borde, a un cuarto de celda gruesa por fuera.
    auto outside = [&](int c, double ci, double cj) {
        int nc = -1;
        if (locate(cellDir(parent, ci, cj), &nc) < 0 || nc < 0) return false;
        return moving(hc[c], m_h[nc], geo.bed[c], m_bed[nc]);
    };
    for (int k = 0; k < kT; ++k) for (double f : { 0.25, 0.75 }) {
        if (outside(k * kT,            -0.25,      k + f)) return false;   // oeste
        if (outside(k * kT + kT - 1,   kT + 0.25,  k + f)) return false;   // este
        if (outside(k,                 k + f,      -0.25)) return false;   // sur
        if (outside((kT - 1) * kT + k, k + f,      kT + 0.25)) return false;   // norte
    }
    return true;
}

uint64_t WaterColumns::groupVersion(const TileKey& parent) const {
    uint64_t v = 0;
    for (int q = 0; q < 4; ++q) {
        TileKey ck; ck.face = parent.face; ck.level = (uint8_t)(parent.level + 1);
        ck.x = parent.x * 2 + (q & 1); ck.y = parent.y * 2 + (q >> 1);
        auto it = m_index.find(ck.packed());
        if (it == m_index.end()) return 0;
        v = std::max(v, m_tiles[it->second].version);
    }
    return v;
}

int WaterColumns::locate(const glm::dvec3& dir, int* outCell) const {
    if (m_alive == 0) return -1;
    Tools::PlanetFace face; double lx, ly;
    World::Terrain::dirToCubeFaceClosed(dir, face, lx, ly);
    const double u = std::clamp((lx + 1.0) * 0.5, 0.0, 1.0 - 1e-12);
    const double v = std::clamp((ly + 1.0) * 0.5, 0.0, 1.0 - 1e-12);
    for (int L = 26; L >= 0; --L) {
        if (!(m_levelCount[L] > 0)) continue;   // solo los niveles que existen
        const double n = (double)(1u << L);
        TileKey k; k.face = (uint8_t)face; k.level = (uint8_t)L;
        k.x = (uint32_t)(u * n); k.y = (uint32_t)(v * n);
        auto it = m_index.find(k.packed());
        if (it == m_index.end()) continue;
        if (outCell) {
            const int i = std::min(kTile - 1, (int)((u * n - k.x) * kTile));
            const int j = std::min(kTile - 1, (int)((v * n - k.y) * kTile));
            *outCell = m_tiles[it->second].first + j * kTile + i;
        }
        return it->second;
    }
    return -1;
}

template <class Want>
void WaterColumns::scanBorder(int t, Want want, std::vector<int>* nbrs) {
    const TileKey k = m_tiles[t].key;
    const int first = m_tiles[t].first;
    for (int j = 0; j < kTile; ++j) for (int i = 0; i < kTile; ++i) {
        if (i != 0 && j != 0 && i != kTile - 1 && j != kTile - 1) continue;
        const int c = first + j * kTile + i;
        // En el BORDE: la celda de enfrente, sea de esta cara o de otra, de este nivel o de otro.
        struct Edge { bool on; double ex, ey; double i0, j0, i1, j1; };
        const Edge edges[4] = {
            { i == 0,         (double)i,     j + 0.5, (double)i,     (double)j,     (double)i,     (double)j + 1 },
            { i == kTile - 1, (double)i + 1, j + 0.5, (double)i + 1, (double)j,     (double)i + 1, (double)j + 1 },
            { j == 0,         i + 0.5, (double)j,     (double)i,     (double)j,     (double)i + 1, (double)j     },
            { j == kTile - 1, i + 0.5, (double)j + 1, (double)i,     (double)j + 1, (double)i + 1, (double)j + 1 },
        };
        for (const Edge& e : edges) {
            if (!e.on) continue;
            // El centro de la celda de enfrente ≈ el reflejo del centro propio en la cara. Se
            // calcula así, y no saliéndose de [-1,1] en la cara, porque fuera de su cara la
            // fórmula del cubo ya no describe la esfera.
            const glm::dvec3 mid = cellDir(k, e.ex, e.ey);
            const glm::dvec3 across = glm::normalize(2.0 * mid - m_dir[c]);
            int nc = -1;
            const int nt = locate(across, &nc);
            if (nt < 0 || nt == t) continue;           // fuera de lo simulado: pared
            if (nbrs) nbrs->push_back(nt);
            // LA CARA FINA PONE LA TUBERÍA: una por cada borde fino. Del mismo nivel, la pone la
            // de clave menor (las dos se ven, una basta).
            const TileKey& nk = m_tiles[nt].key;
            if (nk.level > k.level) continue;
            if (nk.level == k.level && nk.packed() < k.packed()) continue;
            if (!want(nt)) continue;
            const int l = newLink(c, nc, cellDir(k, e.i0, e.j0), cellDir(k, e.i1, e.j1));
            if (l < 0) continue;
            m_tiles[t].border.push_back(l);
            m_tiles[nt].border.push_back(l);
        }
    }
}

void WaterColumns::relink() {
    if (m_new.empty() && m_touched.empty()) return;
    ++m_geoEpoch;   // cambian las teselas: la geometría de fuera (GPU) se rehace
    // ── SOLO LO QUE CAMBIÓ ──────────────────────────────────────────────────────────────────────
    // Las tuberías de una tesela que se fue ya se quitaron (`removeTile`); las demás siguen bien. Lo
    // que FALTA son exactamente las que tocan a una tesela NUEVA: las pone la nueva si es la fina (o
    // la de clave menor), o su vecina si lo es ella. Las vecinas son las que la quitada tocaba
    // (`m_touched`) más las que encuentra la nueva al mirar por su borde.
    if (m_newFlag.size() < m_tiles.size()) m_newFlag.resize(m_tiles.size(), 0);
    std::vector<int> fresh, nbrs;
    for (int t : m_new) if (m_tiles[t].alive && !m_newFlag[t]) { m_newFlag[t] = 1; fresh.push_back(t); }
    for (int t : fresh) scanBorder(t, [](int) { return true; }, &nbrs);
    nbrs.insert(nbrs.end(), m_touched.begin(), m_touched.end());
    std::sort(nbrs.begin(), nbrs.end());
    nbrs.erase(std::unique(nbrs.begin(), nbrs.end()), nbrs.end());
    for (int o : nbrs) {
        if (!m_tiles[o].alive || m_newFlag[o]) continue;
        scanBorder(o, [this](int nt) { return m_newFlag[nt] != 0; }, nullptr);
    }
    for (int t : fresh) refreshCoastal(t);
    for (int o : nbrs) if (m_tiles[o].alive) refreshCoastal(o);
    for (int t : fresh) m_newFlag[t] = 0;
    m_new.clear(); m_touched.clear();
}

bool WaterColumns::wrap(const TileKey& lo, int nx, int ny) {
    syncStep();
    if (nx < 1 || ny < 1) return false;
    auto slot = [&](int x, int y) {
        TileKey k = lo; k.x = lo.x + (uint32_t)x; k.y = lo.y + (uint32_t)y;
        auto it = m_index.find(k.packed());
        return it == m_index.end() ? -1 : it->second;
    };
    for (int y = 0; y < ny; ++y) for (int x = 0; x < nx; ++x) if (slot(x, y) < 0) return false;
    relink();
    // La celda de enfrente de la del borde es la del borde opuesto; la tubería se mide desde el lado
    // `a` como si el agua siguiera: su cara, su dirección (hacia el reflejo del centro en la cara) y la
    // distancia a ese reflejo.
    auto add = [&](int ta, int ia, int ja, int tb, int ib, int jb, bool alongX) {
        const TileKey& k = m_tiles[ta].key;
        const int a = m_tiles[ta].first + ja * kT + ia, b = m_tiles[tb].first + jb * kT + ib;
        const glm::dvec3 e0 = alongX ? cellDir(k, ia + 1, ja) : cellDir(k, ia, ja + 1);
        const glm::dvec3 e1 = alongX ? cellDir(k, ia + 1, ja + 1) : cellDir(k, ia + 1, ja + 1);
        const glm::dvec3 mid = alongX ? cellDir(k, ia + 1, ja + 0.5) : cellDir(k, ia + 0.5, ja + 1);
        const glm::dvec3 across = glm::normalize(2.0 * mid - m_dir[a]);
        const double w = glm::length(e1 - e0) * m_R, d = glm::length(across - m_dir[a]) * m_R;
        int l;
        if (!m_freeLinks.empty()) { l = m_freeLinks.back(); m_freeLinks.pop_back(); }
        else { l = (int)m_blinks.size(); m_blinks.emplace_back(); }
        Link& L = m_blinks[l];
        L = Link{}; L.a = a; L.b = b; L.width = (float)w; L.wOverD = (float)(w / d);
        L.invW = (float)(1.0 / w); L.invD = (float)(1.0 / d);
        L.n = glm::vec3(glm::normalize(across - m_dir[a]));
        m_tiles[ta].border.push_back(l);
        if (tb != ta) m_tiles[tb].border.push_back(l);
    };
    for (int y = 0; y < ny; ++y)
        for (int j = 0; j < kT; ++j) add(slot(nx - 1, y), kT - 1, j, slot(0, y), 0, j, true);
    for (int x = 0; x < nx; ++x)
        for (int i = 0; i < kT; ++i) add(slot(x, ny - 1), i, kT - 1, slot(x, 0), i, 0, false);
    for (int y = 0; y < ny; ++y) for (int x = 0; x < nx; ++x) wakeTile(slot(x, y));
    return true;
}

void WaterColumns::refreshCoastal(int t) {
    Tile& T = m_tiles[t];
    T.coastal = false;
    if (!T.alive) return;
    const char* f = m_ocean.data() + T.first;
    bool any = false;
    for (int c = 0; c < kCells && !any; ++c) any = f[c] != 0;
    T.hasOcean = any;
    for (int l = 0; l < kLIn && !T.coastal; ++l) {
        const int a = l < kLX ? (l / (kT - 1)) * kT + l % (kT - 1) : l - kLX;
        const int b = l < kLX ? a + 1 : a + kT;
        T.coastal = f[a] != f[b];
    }
    for (int l : T.border) {
        if (T.coastal) break;
        const Link& L = m_blinks[l];
        if (m_ocean[L.a] != m_ocean[L.b]) {
            T.coastal = true;
            m_tiles[(L.a / kCells == t) ? L.b / kCells : L.a / kCells].coastal = true;
        }
    }
}

void WaterColumns::setOpenSea(double level, double belowBedM) {
    syncStep();
    relink();
    const bool had = std::isfinite(m_seaLevel);
    const bool sameBed = had && belowBedM == m_seaBelowBed;
    m_seaLevel = level; m_seaBelowBed = belowBedM;
    if (!std::isfinite(level)) {
        std::fill(m_ocean.begin(), m_ocean.end(), 0);
        for (Tile& T : m_tiles) { T.coastal = false; T.hasOcean = false; }
        return;
    }
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        Tile& T = m_tiles[t];
        if (!T.alive) continue;
        // Qué es depósito depende solo del lecho: con la marea solo cambia su cota.
        if (!sameBed)
            for (int c = T.first; c < T.first + kCells; ++c) m_ocean[c] = m_bed[c] < belowBedM;
        if (!sameBed) refreshCoastal(t);
        oceanSums(t);
    }
    // El océano entero sube o baja hasta que su cota MEDIA es la de la marea.
    holdSeaMean(0.0, true);
}

void WaterColumns::oceanSums(int t) {
    Tile& T = m_tiles[t];
    T.oceanAH = 0.0; T.oceanA = 0.0;
    if (!T.alive || !T.hasOcean) return;
    // Solo lo MOJADO: una celda de océano seca no tiene cota (con ella entraba su lecho, −200 m o más,
    // y la media se iba).
    for (int c = T.first; c < T.first + kCells; ++c)
        if (m_ocean[c] && m_h[c] > kDryM) { T.oceanAH += m_area[c] * (m_bed[c] + m_h[c]); T.oceanA += m_area[c]; }
}

void WaterColumns::matchOceanMean(const int* tiles, int n, double oldAH, double oldA) {
    // CAMBIAR DE RESOLUCIÓN NO MUEVE EL MAR: las teselas nuevas llevan la cota media de su océano a la
    // que tenían las de antes. Sin esto el remuestreo movía la media global, `holdSeaMean` subía o
    // bajaba el océano ENTERO y despertaba todas las costas del planeta (medido en el juego: 135
    // teselas de golpe al unir). El ajuste se queda en ellas: su borde lo arregla la física.
    if (!(oldA > 0.0)) return;
    double ah = 0.0, a = 0.0;
    for (int k = 0; k < n; ++k) { oceanSums(tiles[k]); ah += m_tiles[tiles[k]].oceanAH; a += m_tiles[tiles[k]].oceanA; }
    if (!(a > 0.0)) return;
    const double d = oldAH / oldA - ah / a;
    if (!(std::abs(d) > 0.0)) return;
    for (int k = 0; k < n; ++k) {
        const Tile& T = m_tiles[tiles[k]];
        for (int c = T.first; c < T.first + kCells; ++c)
            if (m_ocean[c] && m_h[c] > kDryM) m_h[c] = std::max(0.0, m_h[c] + d);
        oceanSums(tiles[k]);
    }
}

void WaterColumns::holdSeaMean(double tol, bool all) {
    // ── LA MAREA: la cota MEDIA del océano, no la de cada celda ───────────────────────────────────
    // Subir o bajar el océano entero a la vez no cambia ningún desnivel dentro de él: las olas siguen
    // como estaban. Solo la COSTA nota el salto, y lo sigue por la física. Las sumas de las dormidas
    // no cambian mientras duermen: se rehacen solo las de las despiertas.
    if (!std::isfinite(m_seaLevel)) return;
    if (!all) for (int t : m_awakeList) oceanSums(t);
    double ah = 0.0, a = 0.0;
    for (const Tile& T : m_tiles) if (T.alive && T.hasOcean) { ah += T.oceanAH; a += T.oceanA; }
    if (!(a > 0.0)) return;
    const double d = m_seaLevel - ah / a;
    if (!(std::abs(d) > tol)) return;
    ++m_holdCount; m_holdMax = std::max(m_holdMax, std::abs(d));
    const double oldSea = ah / a;
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        Tile& T = m_tiles[t];
        if (!T.alive || !T.hasOcean) continue;
        for (int c = T.first; c < T.first + kCells; ++c) if (m_ocean[c]) m_h[c] = std::max(0.0, m_h[c] + d);
        oceanSums(t);
        T.version = ++m_versionClock;
    }
    // LA COSTA EN REPOSO SIGUE A LA MAREA SIN DESPERTARSE (cuasiestático: la marea tarda horas, el agua
    // de las columnas responde en minutos). Antes CADA corrección, aunque fuera de 1 cm, despertaba
    // todas las costas del planeta (medido en el juego: 135 teselas a la vez, 6-8 ms/frame). Ahora, en
    // una costa DORMIDA, el agua conectada al mar (a su cota ± kTideQuasiM) sube o baja con él, y con
    // marea que sube se llenan las celdas secas que quedan bajo la cota junto a ella. Si aun así queda
    // un desnivel —un canal que deja entrar la marea en una hondonada—, esa tesela sí se despierta:
    // ahí la física tiene algo que hacer. Las despiertas ya lo hacen por la física.
    const double newSea = oldSea + d;
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        Tile& T = m_tiles[t];
        if (!T.alive || !T.coastal || T.awake) continue;
        const int f = T.first;
        bool changed = false;
        for (int c = f; c < f + kCells; ++c) {
            if (m_ocean[c] || !(m_h[c] > kDryM)) continue;
            if (std::abs(m_bed[c] + m_h[c] - oldSea) > kTideQuasiM) continue;
            m_h[c] = std::max(0.0, m_h[c] + d); changed = true;
        }
        if (d > 0.0)
            for (int j = 0; j < kT; ++j) for (int i = 0; i < kT; ++i) {
                const int c = f + j * kT + i;
                if (m_h[c] > kDryM || m_bed[c] >= newSea) continue;
                bool nextToSea = false;
                for (int nb : { i > 0 ? c - 1 : -1, i + 1 < kT ? c + 1 : -1, j > 0 ? c - kT : -1, j + 1 < kT ? c + kT : -1 })
                    if (nb >= 0 && m_h[nb] > kDryM && std::abs(m_bed[nb] + m_h[nb] - newSea) <= kTideQuasiM) nextToSea = true;
                if (nextToSea) { m_h[c] = newSea - m_bed[c]; changed = true; }
            }
        if (changed) T.version = ++m_versionClock;
        if (!tileQuiet(t)) wakeTile(t);
    }
}

void WaterColumns::wakeTile(int t) {
    if (t < 0 || t >= (int)m_tiles.size() || !m_tiles[t].alive) return;
    m_tiles[t].awake = true;
    m_tiles[t].quietS = 0.0;
    m_tiles[t].version = ++m_versionClock;
}

void WaterColumns::wakeAround(int t) {
    // Lo que se vierte o se cava empuja YA a las vecinas: se despiertan por adelantado en vez de
    // esperar a que el agua cruce su borde (con pasos largos eso es un paso entero de retraso).
    if (t < 0 || t >= (int)m_tiles.size()) return;
    relink();
    wakeTile(t);
    for (int l : m_tiles[t].border) { wakeTile(m_blinks[l].a / kCells); wakeTile(m_blinks[l].b / kCells); }
}

int WaterColumns::awakeTiles() const {
    int n = 0;
    for (const Tile& t : m_tiles) n += (t.alive && t.awake) ? 1 : 0;
    return n;
}

void WaterColumns::collectActive() {
    // Lo que se calcula: lo interior de las despiertas y todos sus bordes (también el que da a una
    // dormida: es por donde le llega el agua que la despierta).
    m_awakeList.clear(); m_bActive.clear();
    if (++m_stamp == 0) { for (Link& L : m_blinks) L.stamp = 0; m_stamp = 1; }
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        const Tile& T = m_tiles[t];
        if (!T.alive || !T.awake) continue;
        m_awakeList.push_back(t);
        for (int l : T.border) if (m_blinks[l].stamp != m_stamp) { m_blinks[l].stamp = m_stamp; m_bActive.push_back(l); }
    }
    assignScratch();
}

void WaterColumns::assignScratch() {
    // Las que se calculan: las despiertas y las de los bordes activos (sus celdas de borde se leen y se
    // escriben en el paso). Primero se sueltan los huecos que sobran, luego se dan: se reaprovechan.
    m_scrNeed.assign(m_tiles.size(), 0);
    for (int t : m_awakeList) m_scrNeed[t] = 1;
    for (int l : m_bActive) { m_scrNeed[m_blinks[l].a / kCells] = 1; m_scrNeed[m_blinks[l].b / kCells] = 1; }
    int need = 0;
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        need += m_scrNeed[t];
        if (m_scr[t] >= 0 && !m_scrNeed[t]) { m_scrFree.push_back(m_scr[t]); m_scr[t] = -1; }
    }
    auto each = [&](auto&& fn) {
        fn(m_out); fn(m_fac); fn(m_fric); fn(m_u); fn(m_acc); fn(m_wind); fn(m_tau); fn(m_airP); fn(m_air); fn(m_grad);
    };
    // COMPACTAR: si sobra más de la mitad (todo despertó al empezar y luego se durmió), los huecos que
    // siguen se copian juntos a arrays justos y lo demás se devuelve. Con margen: no cada vez que una
    // tesela se duerme.
    if (m_scrSlots >= 2 * need && m_scrSlots - need >= kScrSlack) {
        int k = 0;
        std::vector<int> from;
        for (int t = 0; t < (int)m_tiles.size(); ++t)
            if (m_scr[t] >= 0) { from.push_back(m_scr[t]); m_scr[t] = k++; }
        each([&](auto& v) {
            std::remove_reference_t<decltype(v)> nv((size_t)need * kCells);
            for (int s = 0; s < k; ++s)
                std::copy_n(v.begin() + (size_t)from[s] * kCells, kCells, nv.begin() + (size_t)s * kCells);
            v.swap(nv);
        });
        m_scrSlots = need;
        m_scrFree.clear();
        for (int s = need - 1; s >= k; --s) m_scrFree.push_back(s);
    }
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        if (!m_scrNeed[t] || m_scr[t] >= 0) continue;
        if (!m_scrFree.empty()) { m_scr[t] = m_scrFree.back(); m_scrFree.pop_back(); }
        else {
            m_scr[t] = m_scrSlots++;
            // Crece de a poco (+25 %), no al doble: la capacidad es la memoria que se queda.
            const size_t n = (size_t)m_scrSlots * kCells;
            each([&](auto& v) {
                if (n > v.capacity()) v.reserve(n + (size_t)std::max(m_scrSlots / 4, 1) * kCells);
                v.resize(n);
            });
        }
        // Lo que dura más de un subpaso: el viento (función pura de la celda) y las ráfagas (a 0, como
        // una tesela que despierta; las rehace `refreshGusts`). Lo demás se rehace en cada subpaso.
        sampleWind(t);
        clearAir(t);
    }
    // Las de borde activas guardan sus huecos: el paso no rehace `sc` cinco veces por tubería y subpaso.
    for (int l : m_bActive) { Link& L = m_blinks[l]; L.sa = sc(L.a); L.sb = sc(L.b); }
}

void WaterColumns::clearAir(int t) {
    if (m_scr[t] < 0) return;
    markExt(t, kExtGust);
    const int s = m_scr[t] * kCells;
    std::fill(m_airP.begin() + s, m_airP.begin() + s + kCells, 0.0f);
    std::fill(m_air.begin() + s, m_air.begin() + s + kCells, 0.0);
}

void WaterColumns::updateSleep(double dt) {
    // Una tesela está QUIETA si ninguna de sus tuberías mueve agua ni sostiene un desnivel mojado.
    // Las de borde que dan a una dormida y sí la mueven la DESPIERTAN.
    if (m_moving.size() < m_tiles.size()) m_moving.resize(m_tiles.size(), 0);
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        if (linkMoving(m_h[L.a], m_h[L.b], m_bed[L.a], m_bed[L.b], L.q, L.width)) {
            m_moving[L.a / kCells] = 1; m_moving[L.b / kCells] = 1;
        }
    }
    forAwake([&](int t, size_t) {   // cada tesela escribe solo su `m_moving[t]`
        if (m_tiles[t].windy) m_moving[t] = 1;   // el aire la está empujando
        if (m_moving[t]) return;
        const int f = t * kCells, lb = t * kLIn;
        bool mv = false;
        for (int c = f; c < f + kCells && !mv; ++c) mv = std::abs(m_W[c]) > kSleepSpeed;   // la columna sube o baja
        for (int j = 0; j < kT && !mv; ++j) for (int i = 0; i + 1 < kT && !mv; ++i) {
            const int a = f + j * kT + i, l = lb + j * (kT - 1) + i;
            mv = linkMoving(m_h[a], m_h[a + 1], m_bed[a], m_bed[a + 1], m_iq[l], m_iw[l]);
        }
        for (int m = 0; m < kLX && !mv; ++m) {
            const int a = f + m, l = lb + kLX + m;
            mv = linkMoving(m_h[a], m_h[a + kT], m_bed[a], m_bed[a + kT], m_iq[l], m_iw[l]);
        }
        m_moving[t] = mv;
    });
    for (int t : m_awakeList) {
        Tile& T = m_tiles[t];
        T.version = ++m_versionClock;   // su agua pudo cambiar en este paso
        T.awakeS += dt;
        if (m_moving[t]) { T.quietS = 0.0; continue; }
        T.quietS += dt;
        if (T.quietS >= kSleepAfterS) {
            T.awake = false; T.awakeS = 0.0;
            std::fill(m_iq.begin() + (size_t)t * kLIn, m_iq.begin() + (size_t)(t + 1) * kLIn, 0.0);
            std::fill(m_W.begin() + T.first, m_W.begin() + T.first + kCells, 0.0);
            std::fill(m_qnh.begin() + T.first, m_qnh.begin() + T.first + kCells, 0.0);
            markExt(t, kExtNh);   // el paso de fuera (GPU) guarda su estado NH: que lo sepa
            clearAir(t);
        }
    }
    // Una dormida a la que su borde le mueve agua, despierta.
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        for (int t : { L.a / kCells, L.b / kCells })
            if (m_moving[t] && !m_tiles[t].awake) wakeTile(t);
    }
    // Un borde entre dos dormidas no se calcula: su caudal no puede quedarse con un valor viejo que
    // se usaría tal cual al despertar.
    for (int l : m_bActive) {
        Link& L = m_blinks[l];
        if (!m_tiles[L.a / kCells].awake && !m_tiles[L.b / kCells].awake) L.q = 0.0;
    }
    for (int t : m_awakeList) m_moving[t] = 0;
    for (int l : m_bActive) { m_moving[m_blinks[l].a / kCells] = 0; m_moving[m_blinks[l].b / kCells] = 0; }
}

double WaterColumns::cflDt() const {
    // CFL de la tubería más exigente: la ola va a √(g·h) más lo que ya corra el agua. Sin una raíz
    // por tubería: max(g·h/d²) y max(u/d) por separado, y el paso con su suma (más corto o igual).
    double gh = 0.0, ud = 0.0;
    auto one = [&](double ha, double hb, double q, float w, float invD) {
        const double h = std::max(ha, hb);
        if (h <= 0.0) return;
        gh = std::max(gh, m_g * h * (double)invD * (double)invD);
        ud = std::max(ud, std::abs(q) / ((double)w * std::max(h, 1e-3)) * (double)invD);
    };
    for (int t : m_awakeList) {
        const int f = t * kCells, lb = t * kLIn;
        for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i) {
            const int a = f + j * kT + i, l = lb + j * (kT - 1) + i;
            one(m_h[a], m_h[a + 1], m_iq[l], m_iw[l], m_iinvD[l]);
        }
        for (int m = 0; m < kLX; ++m) {
            const int a = f + m, l = lb + kLX + m;
            one(m_h[a], m_h[a + kT], m_iq[l], m_iw[l], m_iinvD[l]);
        }
    }
    for (int l : m_bActive) { const Link& L = m_blinks[l]; one(m_h[L.a], m_h[L.b], L.q, L.width, L.invD); }
    const double rate = std::sqrt(gh) + ud;
    return rate > 0.0 ? 0.4 / rate : 1e30;
}

void WaterColumns::advect(double dt) {
    // ── EL FLUJO DE MOMENTO, CONSERVADO: ∂(hu)/∂t = −∇·(hu ⊗ u) ─────────────────────────────────
    // 1. La velocidad de cada celda como VECTOR, desde sus caras (Perot): primero su MOMENTO,
    //    h·u = Σ Q·(dist/2)·n / A, y luego u = (h·u)/h: una división por celda, no por cara.
    // 2. Lo que su momento cambia por lo que cruza sus caras, con la velocidad de AGUAS ARRIBA:
    //    m = (Σ_entra |Q|·u_vecina − Σ_sale Q·u) / A. ⚠️ Es la forma de CAUDAL (se avanza Q = h·u, no
    //    u): la de velocidad (solo lo que entra, /h) perdía −u·∇·(hu) y el resalto de una rotura de
    //    presa salía un 15 % lento y un 23 % alto (Stoker).
    // 3. Cada cara lo toma de su celda aguas arriba, proyectado en su dirección: Q += dt·ancho·(m·n).
    //    Eso lo hace la pasada de flujo del subpaso (`flux`), para no recorrer las tuberías otra vez.
    // Solo usa las tuberías: vale igual entre teselas, caras del cubo y niveles. En float: es un
    // término de corrección y la mitad de memoria es la mitad de tiempo (el paso va por ancho de banda).
    // ⚠️ POR CELDA, NO POR CARA: cada celda LEE sus cuatro caras interiores y escribe solo lo suyo. Ir
    // por caras sumando en las dos celdas hacía que cada cara leyera lo que la anterior acababa de
    // escribir (dependencia por memoria): 8 ns por cara. Las de borde, después y en serie.
    (void)dt;
    const double* h = m_h.data();
    glm::vec3* u = m_u.data();
    glm::vec3* acc = m_acc.data();
    const double shock2g = advShockFr() * advShockFr() * m_g;   // el sensor de frentes (`advSlope`)
    const glm::vec3 rot2f(m_rot2);
    const bool rotOn = m_rot2 != glm::dvec3(0.0);
    const double* iq = m_iq.data();
    // Las caras interiores de la celda (i,j) de la tesela que empieza en f / lb: `fn(q, l, vecina, signo)`
    // con signo +1 si la celda es el lado a (la cara apunta hacia fuera) y −1 si es el b.
    auto faces = [&](int f, int lb, int i, int j, auto&& fn) {
        const int c = f + j * kT + i;
        if (i + 1 < kT) { const int l = lb + j * (kT - 1) + i;       fn(l, c + 1,  1.0f); }
        if (i > 0)      { const int l = lb + j * (kT - 1) + i - 1;   fn(l, c - 1, -1.0f); }
        if (j + 1 < kT) { const int l = lb + kLX + j * kT + i;       fn(l, c + kT, 1.0f); }
        if (j > 0)      { const int l = lb + kLX + (j - 1) * kT + i; fn(l, c - kT, -1.0f); }
    };
    auto cellScale = [&](int c) { return h[c] > kDryM ? (float)(m_invA[c] / h[c]) : 0.0f; };
    // 1. Velocidad de celda: su momento desde sus caras, entre su calado. De las teselas lentas (ver
    //    kAdvFroude) solo el anillo del borde: es lo que leen sus vecinas rápidas.
    forAwake([&](int t, size_t) {
        const int f = t * kCells, lb = t * kLIn, o = scOff(t);
        const bool all = m_tileAdv[t] != 0;
        for (int j = 0; j < kT; ++j) for (int i = 0; i < kT; ++i) {
            if (!all && i != 0 && j != 0 && i != kT - 1 && j != kT - 1) { i = kT - 2; continue; }
            glm::vec3 m(0.0f);
            faces(f, lb, i, j, [&](int l, int, float) { m += m_in[l] * (float)(iq[l] * (double)m_ihalfD[l]); });
            const int c = f + j * kT + i;
            u[c + o] = m * cellScale(c);
        }
    });
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        if (!m_tiles[L.a / kCells].awake) u[L.sa] = glm::vec3(0.0f);
        if (!m_tiles[L.b / kCells].awake) u[L.sb] = glm::vec3(0.0f);
    }
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        if (L.q == 0.0) continue;
        u[L.sa] += L.n * (float)(L.q * perotArm(L, L.a)) * cellScale(L.a);
        u[L.sb] += L.n * (float)(L.q * perotArm(L, L.b)) * cellScale(L.b);
    }
    // La velocidad en la cara entre la celda (i, j) de la tesela que empieza en `f` y su vecina interior `c + d`
    // (d = ±1, ±kT), con el agua saliendo de la celda (`outflow`) o entrando: la de aguas arriba más media pendiente
    // limitada (van Leer, por componente) entre la de detrás de ella, ella y la de aguas abajo. Si la de detrás
    // cae fuera de la tesela o alguna de las tres está seca, la de aguas arriba tal cual (primer orden: frentes
    // mojado/seco y fronteras de tesela). Las dos celdas de la cara llegan al MISMO valor: el momento se conserva.
    // ⚠️ El mismo cálculo, en el mismo orden y en float, que `P_ACC` en water_columns.comp.
    // (Las pendientes, una vez por tesela: `tileSlopes`. Antes `faceU` las sacaba cara a cara, dos veces cada una.)
    // 2. Flujo de momento por celda: lo que cruza cada cara lleva la velocidad de AGUAS ARRIBA, reconstruida en la
    //    cara con su pendiente limitada (MUSCL, van Leer: `tileSlopes`). ⚠️ Con la de la celda tal cual (primer orden)
    //    la viscosidad numérica ν ≈ |u|·dx/2 se comía la ola camino de la costa: de 0,68 m a 0,28 m en 1 km de
    //    fondo 14 → 1 m (`ColumnsFineCoast`, 2026-11-12). Dentro de la tesela; en sus bordes, primer orden.
    forAwake([&](int t, size_t) {
        const int f = t * kCells, lb = t * kLIn, o = scOff(t);
        if (!m_tileAdv[t]) { std::fill(acc + f + o, acc + f + o + kCells, glm::vec3(0.0f)); return; }
        const glm::vec3* U = u + f + o;   // por celda de la tesela
        alignas(32) glm::vec3 sx[kCells], sy[kCells], ex[kCells], ey[kCells];
        alignas(32) float thr2[kCells];
        for (int c = 0; c < kCells; ++c) thr2[c] = (float)(shock2g * h[f + c]);   // = float(uAdv.x · cH) en la GPU
        tileSlopes<kT>(U, U, h + f, thr2, 1.0f / 12.0f, kDryM, sx, sy, ex, ey);
        for (int j = 0; j < kT; ++j) for (int i = 0; i < kT; ++i) {
            const int lc = j * kT + i, c = f + lc;
            if (!(h[c] > kDryM)) { acc[c + o] = glm::vec3(0.0f); continue; }
            glm::vec3 m(0.0f);
            // Cada cara: el caudal que SALE de c; si sale, la de c reconstruida hacia esa cara, si entra la de la
            // vecina hacia c. En el orden de `faces` (+x, −x, +y, −y): las sumas salen igual.
            if (i + 1 < kT) { const float qo = (float)iq[lb + j * (kT - 1) + i] * 1.0f;
                              m += -qo * (qo > 0.0f ? (U[lc] + sx[lc]) + ex[lc] : (U[lc + 1] - sx[lc + 1]) + ex[lc + 1]); }
            if (i > 0)      { const float qo = (float)iq[lb + j * (kT - 1) + i - 1] * -1.0f;
                              m += -qo * (qo > 0.0f ? (U[lc] - sx[lc]) + ex[lc] : (U[lc - 1] + sx[lc - 1]) + ex[lc - 1]); }
            if (j + 1 < kT) { const float qo = (float)iq[lb + kLX + j * kT + i] * 1.0f;
                              m += -qo * (qo > 0.0f ? (U[lc] + sy[lc]) + ey[lc] : (U[lc + kT] - sy[lc + kT]) + ey[lc + kT]); }
            if (j > 0)      { const float qo = (float)iq[lb + kLX + (j - 1) * kT + i] * -1.0f;
                              m += -qo * (qo > 0.0f ? (U[lc] - sy[lc]) + ey[lc] : (U[lc - kT] + sy[lc - kT]) + ey[lc - kT]); }
            acc[c + o] = m * (float)m_invA[c];
            if (rotOn) {
                // CORIOLIS (`setFrameRotation`): −f·(k × h·u), f·k = (2Ω·K)·K/|K|² con K = n_x × n_y (la vertical de la
                // celda sin saber hacia dónde mira la cara del cubo: el signo se va). ⚠️ Igual, en float, que P_ACC.
                const glm::vec3 nx = m_in[i + 1 < kT ? lb + j * (kT - 1) + i : lb + j * (kT - 1) + i - 1];
                const glm::vec3 ny = m_in[j + 1 < kT ? lb + kLX + j * kT + i : lb + kLX + (j - 1) * kT + i];
                const glm::vec3 K = glm::cross(nx, ny);
                const glm::vec3 fk = K * (glm::dot(rot2f, K) / glm::dot(K, K));
                acc[c + o] -= glm::cross(fk, U[lc]) * (float)h[c];
            }
        }
    });
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        if (!m_tiles[L.a / kCells].awake) acc[L.sa] = glm::vec3(0.0f);
        if (!m_tiles[L.b / kCells].awake) acc[L.sb] = glm::vec3(0.0f);
    }
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        if (L.q == 0.0) continue;
        const int sa = L.sa, sb = L.sb;
        const glm::vec3 m = L.q > 0.0 ? (float)L.q * u[sa] : (float)(-L.q) * u[sb];
        const bool fwd = L.q > 0.0;
        const int to = fwd ? L.b : L.a, from = fwd ? L.a : L.b;
        if (h[to] > kDryM)   acc[fwd ? sb : sa] += m * (float)m_invA[to];
        if (h[from] > kDryM) acc[fwd ? sa : sb] -= m * (float)m_invA[from];
    }
}

namespace {
/// Ruido de valor 3D en [−1, 1] con semilla, solo con enteros y double IEEE: sale igual en el cliente
/// y en el servidor.
inline double hashUnit(int64_t x, int64_t y, int64_t z, uint64_t seed) {
    uint64_t h = (uint64_t)x * 0x9E3779B97F4A7C15ull ^ (uint64_t)y * 0xC2B2AE3D27D4EB4Full
               ^ (uint64_t)z * 0x165667B19E3779F9ull ^ seed * 0xD6E8FEB86659FD93ull;
    h ^= h >> 30; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 27; h *= 0x94D049BB133111EBull; h ^= h >> 31;
    return (double)(h >> 11) * (2.0 / 9007199254740992.0) - 1.0;
}
inline double valueNoise(const glm::dvec3& p, uint64_t seed) {
    const double fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
    const int64_t x = (int64_t)fx, y = (int64_t)fy, z = (int64_t)fz;
    auto s = [](double t) { return t * t * (3.0 - 2.0 * t); };
    const double u = s(p.x - fx), v = s(p.y - fy), w = s(p.z - fz);
    auto lerp = [](double a, double b, double t) { return a + (b - a) * t; };
    double c[2];
    for (int k = 0; k < 2; ++k)
        c[k] = lerp(lerp(hashUnit(x, y, z + k, seed),     hashUnit(x + 1, y, z + k, seed), u),
                    lerp(hashUnit(x, y + 1, z + k, seed), hashUnit(x + 1, y + 1, z + k, seed), u), v);
    return lerp(c[0], c[1], w);
}
/// Vida de una ráfaga (sus remolinos), en U/g: la de `ApicFluid` (se descorrelaciona en 5·L/U con
/// L = 4·U²/g).
constexpr double kGustLife = 20.0;
}

const glm::dvec3* WaterColumns::tileWind(int t) {
    m_windTile.resize(kCells);
    m_windFn(m_dir.data() + (size_t)t * kCells, kCells, m_windTile.data());
    return m_windTile.data();
}

void WaterColumns::sampleWind(int t, const glm::dvec3* Uin) {
    const int f = t * kCells, o = scOff(t);
    markExt(t, kExtWind);
    if (!m_windFn) {
        std::fill(m_wind.begin() + f + o, m_wind.begin() + f + o + kCells, glm::vec3(0.0f));
        std::fill(m_tau.begin() + f + o, m_tau.begin() + f + o + kCells, glm::vec3(0.0f));
        return;
    }
    const glm::dvec3* Uc = Uin ? Uin : tileWind(t);
    for (int c = f; c < f + kCells; ++c) {
        const glm::dvec3 d = m_dir[c], U = Uc[c - f];
        const glm::dvec3 Ut = U - d * glm::dot(d, U);   // solo lo tangente sopla sobre el agua
        const double Us = glm::length(Ut);
        // La PRESIÓN (ráfagas + abrigo, lo que hace olas) solo donde el viento puede alimentar las olas
        // que esta celda lleva (ver `windFeedsCell`); el ARRASTRE (corrientes, la subida contra la
        // costa: onda larga) en todas.
        m_wind[c + o] = windFeedsCell(c, Us) ? glm::vec3(Ut) : glm::vec3(0.0f);
        // El arrastre: τ/ρw = (ρa/ρw)·Cd·|U|·U, con Cd de Wu (1982). Por debajo de la calma, nada.
        const double cd = m_drag * AirOnWater::dragCd(Us);
        m_tau[c + o] = Us >= kWindCalm ? glm::vec3(kRhoAir / kRhoWater * cd * Us * Ut) : glm::vec3(0.0f);
    }
}

bool WaterColumns::noteWind(int t, const glm::dvec3* Uin) {
    // El viento de TODAS las teselas (también las que no llevan scratch) fija m_windRef: la vida de las
    // ráfagas no depende de qué teselas se estén calculando.
    if (!m_windFn) return false;
    bool windy = false;
    const glm::dvec3* Uc = Uin ? Uin : tileWind(t);
    for (int c = t * kCells; c < (t + 1) * kCells; ++c) {
        const glm::dvec3 d = m_dir[c], U = Uc[c - t * kCells];
        const glm::dvec3 Ut = U - d * glm::dot(d, U);
        const double Us = glm::length(Ut);
        m_windRef = std::max(m_windRef, Us);
        windy |= m_h[c] > kDryM && Us >= kWindCalm && windFeedsCell(c, Us);
    }
    m_windOn = m_windRef >= kWindCalm;
    return windy;
}

void WaterColumns::setWindField(WindBatchFn wind, double sheltering, double phillips, double drag) {
    syncStep();
    m_windFn = std::move(wind); m_shelter = sheltering; m_phillips = phillips; m_drag = drag;
    m_windRef = 0.0; m_windOn = false; m_airT = -1e300;
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        Tile& T = m_tiles[t];
        if (!T.alive) continue;
        const glm::dvec3* U = m_windFn ? tileWind(t) : nullptr;   // una vez para las dos
        T.windy = noteWind(t, U);
        if (m_scr[t] >= 0) sampleWind(t, U);
        if (T.windy && !T.awake) wakeTile(t);
        if (!m_windFn) clearAir(t);
    }
}

int WaterColumns::refreshWind(int maxTiles) {
    // En rueda: con un paso en vuelo se salta esta vuelta (no merece esperar a la GPU).
    if (!m_windFn || m_tiles.empty() || m_inFlight) return 0;
    int done = 0;
    for (size_t k = 0; k < m_tiles.size() && done < maxTiles; ++k) {
        m_windCursor = (m_windCursor + 1) % (int)m_tiles.size();
        const int t = m_windCursor;
        Tile& T = m_tiles[t];
        if (!T.alive) continue;
        const glm::dvec3* U = tileWind(t);   // una vez para las dos
        const bool windy = noteWind(t, U);
        if (m_scr[t] >= 0) sampleWind(t, U);
        if (windy && !T.awake) { T.windy = true; wakeTile(t); }
        ++done;
    }
    return done;
}

void WaterColumns::refreshGusts() {
    if (m_extDirty.size() < m_tiles.size()) m_extDirty.resize(m_tiles.size(), 0xFF);
    // ── PHILLIPS: la presión de la turbulencia del aire ────────────────────────────────────────
    // Un campo de ruido CONGELADO que viaja con el viento a 0,8·U (lo que se ve en el aire de verdad) y
    // que cada `kGustLife`·U/g se cambia por otro, fundido (los remolinos nacen y mueren). Se evalúa en
    // 3D sobre la esfera (sin costuras entre caras), en octavas de L0 = 4·U²/g hacia abajo hasta la
    // celda (Andoni, 2026-10-24: la turbulencia tiene remolinos de todos los tamaños); las que no caben
    // en dos celdas no se ponen (se doblarían en otra longitud). Amplitud A·ρa·u*².
    const double g = m_g, t = m_time;
    const double life = std::max(kGustLife * m_windRef / g, 1e-3);
    const double kf = std::floor(t / life), wB = t / life - kf, wA = 1.0 - wB;
    const double norm = 1.0 / std::sqrt(wA * wA + wB * wB);
    const int64_t k0 = (int64_t)kf;
    forAwake([&](int ti, size_t) {
        Tile& T = m_tiles[ti];
        m_extDirty[ti] |= kExtGust;   // (tamaño asegurado antes de repartir)
        T.windy = false;
        const int o = scOff(ti);
        for (int c = T.first; c < T.first + kCells; ++c) {
            const glm::dvec3 U(m_wind[c + o]);
            const double Us = glm::length(U);
            if (!(m_h[c] > kDryM) || Us < kWindCalm) { m_airP[c + o] = 0.0f; continue; }
            T.windy = true;
            const glm::dvec3 pos = m_dir[c] * m_R, Uc = 0.8 * U;
            const double L0 = 4.0 * Us * Us / g;
            // Octavas HASTA LA CELDA (como en `HosOcean`): pesos 1/2^o normados con la serie entera.
            double n = 0.0;
            const double wsum = 2.0;
            for (int o = 0; o < 40; ++o) {
                const double L = L0 / std::ldexp(1.0, o), wo = 1.0 / std::ldexp(1.0, o);
                if (L < 2.0 * m_cellM[c]) break;
                const double invL = 1.0 / L;
                const double a = valueNoise((pos - Uc * (t - (double)k0 * life)) * invL, (uint64_t)(k0 * 4 + o));
                const double b = valueNoise((pos - Uc * (t - (double)(k0 + 1) * life)) * invL, (uint64_t)((k0 + 1) * 4 + o));
                n += wo * (wA * a + wB * b) * norm;
            }
            const double ustar2 = 1.3e-3 * Us * Us;
            m_airP[c + o] = (float)(m_phillips * kRhoAir * ustar2 / (kRhoWater * g) * n / wsum);
        }
    });
}

void WaterColumns::airPressure() {
    // ── JEFFREYS + las ráfagas: la presión del aire en este subpaso, en m de agua ──────────────
    // El aire que pasa sobre una cresta la aprieta por barlovento: p = s·ρa·|U|·(U·∇η). ∇η por celda
    // con Green–Gauss sobre sus caras (solo entre celdas mojadas): ∇η·A = Σ ½·(η_vecina − η)·ancho·n.
    if (!m_windOn) return;
    const double* h = m_h.data();
    const double* bed = m_bed.data();
    glm::vec3* grad = m_grad.data();
    auto wet = [&](int c) { return h[c] > kDryM; };
    forAwake([&](int t, size_t) {
        if (!m_tiles[t].windy) return;
        const int f = t * kCells, lb = t * kLIn, o = scOff(t);
        for (int j = 0; j < kT; ++j) for (int i = 0; i < kT; ++i) {
            const int c = f + j * kT + i;
            glm::vec3 m(0.0f);
            if (wet(c)) {
                const double Hc = bed[c] + h[c];
                auto face = [&](int l, int nb, float sgn) {
                    if (wet(nb)) m += m_in[l] * (sgn * m_iw[l] * (float)(0.5 * (bed[nb] + h[nb] - Hc)));
                };
                if (i + 1 < kT) face(lb + j * (kT - 1) + i,       c + 1,   1.0f);
                if (i > 0)      face(lb + j * (kT - 1) + i - 1,   c - 1,  -1.0f);
                if (j + 1 < kT) face(lb + kLX + j * kT + i,       c + kT,  1.0f);
                if (j > 0)      face(lb + kLX + (j - 1) * kT + i, c - kT, -1.0f);
            }
            grad[c + o] = m;
        }
    });
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        if (!wet(L.a) || !wet(L.b)) continue;
        const glm::vec3 m = L.n * (L.width * (float)(0.5 * ((bed[L.b] + h[L.b]) - (bed[L.a] + h[L.a]))));
        if (m_tiles[L.a / kCells].windy) grad[L.sa] += m;
        if (m_tiles[L.b / kCells].windy) grad[L.sb] += m;   // para b: ½(η_a − η_b)·(−n)
    }
    const double kJ = m_shelter * kRhoAir / (kRhoWater * m_g);
    forAwake([&](int t, size_t) {
        const int f = t * kCells, o = scOff(t);
        if (!m_tiles[t].windy) { std::fill(m_air.begin() + f + o, m_air.begin() + f + o + kCells, 0.0); return; }
        for (int c = f; c < f + kCells; ++c) {
            if (!wet(c)) { m_air[c + o] = 0.0; continue; }
            const glm::dvec3 U(m_wind[c + o]);
            const double slopeU = glm::dot(U, glm::dvec3(grad[c + o])) * m_invA[c];   // U·∇η
            m_air[c + o] = (double)m_airP[c + o] + kJ * glm::length(U) * slopeU;
        }
    });
}

void WaterColumns::sampleCurrents() {
    if (m_extDirty.size() < m_tiles.size()) m_extDirty.resize(m_tiles.size(), 0xFF);   // (se marca repartido, abajo)
    // ── LA VELOCIDAD MEDIA: corriente u ola ─────────────────────────────────────────────────────
    // Cada `kCurrentSampleS`, la velocidad de cada celda (Perot, desde sus caras) entra en una media de
    // ventana `kCurrentT`. Lo que va y viene (una ola, un vaivén) se anula; lo que corre (un río, el
    // agua que entra por un canal) queda. El suelo de Manning sale de ahí. Una tesela recién puesta
    // toma la velocidad de ahora como media (un río no pierde su rozamiento al cambiar de resolución).
    const bool due = m_time - m_curT >= kCurrentSampleS;
    bool any = due;
    for (int t : m_awakeList) any |= !m_tiles[t].currentSeeded;
    if (!any) return;
    const double a = std::min(1.0, std::max(m_time - m_curT, 0.0) / kCurrentT);
    if (due) m_curT = m_time;
    glm::vec3* u = m_u.data();
    auto cellScale = [&](int c) { return m_h[c] > kDryM ? (float)(m_invA[c] / m_h[c]) : 0.0f; };
    // ⚠️ POR CELDA, leyendo sus caras (como `advect`): sumar por caras en las dos celdas encadena cada
    // cara con la escritura de la anterior.
    forAwake([&](int t, size_t) {
        if (!due && m_tiles[t].currentSeeded) return;
        const int f = t * kCells, lb = t * kLIn, o = scOff(t);
        auto face = [&](int l) { return m_in[l] * (float)(m_iq[l] * (double)m_ihalfD[l]); };
        for (int j = 0; j < kT; ++j) for (int i = 0; i < kT; ++i) {
            glm::vec3 m(0.0f);
            if (i + 1 < kT) m += face(lb + j * (kT - 1) + i);
            if (i > 0)      m += face(lb + j * (kT - 1) + i - 1);
            if (j + 1 < kT) m += face(lb + kLX + j * kT + i);
            if (j > 0)      m += face(lb + kLX + (j - 1) * kT + i);
            u[f + j * kT + i + o] = m;
        }
    });
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        if (m_tiles[L.a / kCells].awake) u[L.sa] += L.n * (float)(L.q * perotArm(L, L.a));
        if (m_tiles[L.b / kCells].awake) u[L.sb] += L.n * (float)(L.q * perotArm(L, L.b));
    }
    forAwake([&](int t, size_t) {
        Tile& T = m_tiles[t];
        if (!due && T.currentSeeded) return;
        const float w = T.currentSeeded ? (float)a : 1.0f;
        const int o = scOff(t);
        m_extDirty[t] |= kExtFloor;
        for (int c = T.first; c < T.first + kCells; ++c) {
            m_uBar[c] += (u[c + o] * cellScale(c) - m_uBar[c]) * w;
            m_uFloor[c] = (float)(kTurbU0 * std::min(1.0, (double)glm::length(m_uBar[c]) / kCurrentU));
        }
        T.currentSeeded = true;
    });
}

void WaterColumns::substep(double dt, double* nextDt) {
    const double g = m_g;
    double* h = m_h.data();
    const double* bed = m_bed.data();
    const double* area = m_area.data();
    const double* invA = m_invA.data();
    const float* man = m_manning.data();
    double* out = m_out.data();
    double* fac = m_fac.data();
    glm::vec4* fric = m_fric.data();
    const float* uFloor = m_uFloor.data();
    // ⚠️ EN PARALELO POR TESELA: lo de cada tesela solo lee y escribe SUS celdas y SUS tuberías
    // interiores. Las de BORDE tocan dos teselas: van después, en serie. Así no hay carreras y el
    // resultado es el mismo con un hilo que con doce.
    const size_t chunks = (m_awakeList.size() + kChunkTiles - 1) / kChunkTiles;
    m_chunkGh.assign(chunks + 1, 0.0); m_chunkUd.assign(chunks + 1, 0.0);
    const size_t serial = chunks;   // el hueco del CFL de lo que va en serie (los bordes)

    // 0. Lo que la fricción necesita de cada celda, UNA vez por celda y no por tubería: el calado que
    //    empuja es siempre el de la celda aguas arriba, así que 1/h y g·n²/h^(4/3) son de la celda
    //    (y el suelo de Manning, ya multiplicado: max(fr·u, fr·suelo) = fr·max(u, suelo)).
    //    Lo de scratch va en `s` (el hueco de scratch de la celda c, ver `sc`).
    auto cellPrep = [&](int c, int s) {
        const double hU = std::max(h[c], 1e-3);
        const double ih = 1.0 / hU, ic = invCbrt(hU);
        const float f = (float)(g * (double)man[c] * (double)man[c] * ih * ic);   // g·n² / h^(4/3)
        fric[s] = glm::vec4((float)ih, f, f * uFloor[c], 0.0f);
    };
    // 1. Aceleración de cada tubería por la diferencia de cota, con el calado de la cara AGUAS ARRIBA
    //    (el de la celda más alta: es el agua que hay para empujar) y la fricción de Manning implícita.
    //    De paso, lo que pide el CFL: g·h/d² y u/d.
    const bool adv = m_advect;
    const double shock2g = advShockFr() * advShockFr() * m_g;   // el sensor de frentes de la advección (`advSlope`)
    // La aceleración en la cara, en la onda suave: la media de las dos celdas (`kAdvAccEk`).
    const float kAccEk = (float)kAdvAccEk;
    const glm::vec3* macc = m_acc.data();
    const double* air = m_windOn ? m_air.data() : nullptr;   // la presión del aire, en m de agua
    const glm::vec3* tau = m_tau.data();
    // a, b: celdas; sa, sb: sus huecos de scratch.
    auto flux = [dt, g, h, bed, fric, adv, macc, air, tau, this](int a, int b, int sa, int sb, float wd, float invW, float invD, float w, const glm::vec3& n, double& q, size_t ch, const glm::vec3* slA, const glm::vec3* slB, const glm::vec3* elA, const glm::vec3* elB) {
        // La advección (ver `advect`): el flujo de momento de la celda aguas arriba, en esta cara.
        // La de aguas arriba con media pendiente limitada hacia la de aguas abajo (MUSCL, como la velocidad en
        // `advect`): solo en las interiores con la celda de detrás en la tesela y las tres mojadas; si no, tal cual.
        // ⚠️ La media sin limitar de las dos celdas se acercaba más en una ola suave, pero rompía Stoker (−17 %) y
        // los pasos de 5 s (`columns_time_scale`).
        // `slA`/`slB`: la media pendiente de a y de b a lo largo de la tubería (`tileSlopes`); nullptr en las de borde.
        if (adv && q != 0.0) {
            const bool fwd = q > 0.0;
            glm::vec3 ma = macc[fwd ? sa : sb];
            if (slA) ma = fwd ? (ma + *slA) + *elA : (ma - *slB) + *elB;
            q += dt * (double)w * (double)glm::dot(ma, n);
        }
        double dH = (bed[a] + h[a]) - (bed[b] + h[b]);
        if (air) dH += air[sa] - air[sb];
        // El calado de la CARA: la media de las dos si están mojadas (la malla escalonada de siempre);
        // en el frente mojado/seco, el de la más alta (el agua que hay para empujar). Con la media la
        // rotura de presa se acerca a Stoker: tramo central −2,5 → −0,3 %, resalto +2,3 → −1,2 %.
        const double hf = (h[a] > kDryM && h[b] > kDryM) ? 0.5 * (h[a] + h[b]) : (dH > 0.0 ? h[a] : h[b]);
        if (hf <= 0.0) { q = 0.0; return; }
        q += dt * g * hf * (double)wd * dH;
        // El arrastre del viento en la cara (la media de sus dos celdas): d(h·u)/dt = τ/ρw, y Q = h·u·ancho.
        if (air && hf > kDryM) q += dt * (double)w * 0.5 * (double)glm::dot(tau[sa] + tau[sb], n);
        const glm::vec4 F = fric[q > 0.0 ? sa : sb];   // la celda aguas arriba
        const double uRaw = std::abs(q) * (double)invW * (double)F.x;
        q /= 1.0 + dt * std::max((double)F.y * uRaw, (double)F.z);
        const double hm = std::max(h[a], h[b]);
        m_chunkGh[ch] = std::max(m_chunkGh[ch], hm * (double)invD * (double)invD);
        m_chunkUd[ch] = std::max(m_chunkUd[ch], uRaw * (double)invD);
    };
    // Las interiores de una tesela, en orden de memoria: x y luego y. `fn(a, b, l, y, i, j)`: y = ¿en y?; (i, j) la de a.
    auto interior = [&](int t, auto&& fn) {
        const int f = t * kCells, lb = t * kLIn;
        for (int j = 0; j < kT; ++j) {
            const int a0 = f + j * kT, l0 = lb + j * (kT - 1);
            for (int i = 0; i + 1 < kT; ++i) fn(a0 + i, a0 + i + 1, l0 + i, false, i, j);
        }
        for (int j = 0; j + 1 < kT; ++j) {
            const int m0 = j * kT;
            for (int i = 0; i < kT; ++i) fn(f + m0 + i, f + m0 + i + kT, lb + kLX + m0 + i, true, i, j);
        }
    };
    const float* iwd = m_iwd.data(); const float* iinvW = m_iinvW.data(); const float* iinvD = m_iinvD.data();
    double* iq = m_iq.data();
    // 0b. LA ADVECCIÓN primero (el agua arrastra su movimiento): parte del predictor, con la
    //     velocidad del principio del subpaso.
    if (m_advect) advect(dt);
    airPressure();
    forAwake([&](int t, size_t ch) {
        const int o = scOff(t);
        for (int c = t * kCells; c < (t + 1) * kCells; ++c) cellPrep(c, c + o);
    });
    for (int l : m_bActive) { cellPrep(m_blinks[l].a, m_blinks[l].sa); cellPrep(m_blinks[l].b, m_blinks[l].sb); }
    forAwake([&](int t, size_t ch) {
        const int o = scOff(t), f = t * kCells;
        if (!adv) {
            interior(t, [&](int a, int b, int l, bool, int, int) { flux(a, b, a + o, b + o, iwd[l], iinvW[l], iinvD[l], m_iw[l], m_in[l], iq[l], ch, nullptr, nullptr, nullptr, nullptr); });
        } else if (m_tileAdv[t]) {
            // El sensor de frentes es la VELOCIDAD de la celda (`advect` la dejó en m_u), no lo que se reconstruye.
            alignas(32) glm::vec3 sx[kCells], sy[kCells], ex[kCells], ey[kCells];
            alignas(32) float thr2[kCells];
            for (int c = 0; c < kCells; ++c) thr2[c] = (float)(shock2g * h[f + c]);
            tileSlopes<kT>(macc + f + o, m_u.data() + f + o, h + f, thr2, kAccEk, kDryM, sx, sy, ex, ey);
            const glm::vec3* sxf = sx - f; const glm::vec3* syf = sy - f;   // por celda global
            const glm::vec3* exf = ex - f; const glm::vec3* eyf = ey - f;
            interior(t, [&](int a, int b, int l, bool y, int, int) {
                const glm::vec3* S = y ? syf : sxf;
                const glm::vec3* E = y ? eyf : exf;
                flux(a, b, a + o, b + o, iwd[l], iinvW[l], iinvD[l], m_iw[l], m_in[l], iq[l], ch, S + a, S + b, E + a, E + b);
            });
        } else {
            // Teselas LENTAS (kAdvFroude): su aceleración de advección es 0 salvo en el anillo; sin reconstrucción
            // (con κ = 1/3 la pendiente junto al anillo no sería 0 y no merece la pena: Froude < 1e-3).
            interior(t, [&](int a, int b, int l, bool, int, int) { flux(a, b, a + o, b + o, iwd[l], iinvW[l], iinvD[l], m_iw[l], m_in[l], iq[l], ch, nullptr, nullptr, nullptr, nullptr); });
        }
    });
    for (int l : m_bActive) { Link& L = m_blinks[l]; flux(L.a, L.b, L.sa, L.sb, L.wOverD, L.invW, L.invD, L.width, L.n, L.q, serial, nullptr, nullptr, nullptr, nullptr); }
    double gh = 0.0, ud = 0.0;
    for (size_t c = 0; c <= chunks; ++c) { gh = std::max(gh, m_chunkGh[c]); ud = std::max(ud, m_chunkUd[c]); }
    const double rate = std::sqrt(g * gh) + ud;
    *nextDt = rate > 0.0 ? 0.4 / rate : 1e30;

    // 1b. LA PRESIÓN NO HIDROSTÁTICA: corrige los caudales (y la velocidad vertical) para que cada
    //     columna sea incompresible. Es lo que da a cada ola su velocidad de verdad en agua honda.
    if (m_nonHydro) { nhProject(dt); trimSolve(); }

    // 2. Ninguna celda entrega más de lo que tiene: lo que pide salir se escala a lo que hay.
    //    (out y fac van por hueco de scratch: sa, sb.)
    auto acc = [&](int sa, int sb, double q) { if (q > 0.0) out[sa] += q; else out[sb] -= q; };
    forAwake([&](int t, size_t) {
        const int o = scOff(t);
        std::fill(out + t * kCells + o, out + (t + 1) * kCells + o, 0.0);
        interior(t, [&](int a, int b, int l, bool, int, int) { acc(a + o, b + o, iq[l]); });
    });
    // Los extremos de borde que caen en una DORMIDA no los ha puesto a cero nadie.
    for (int l : m_bActive) {
        const Link& L = m_blinks[l];
        if (!m_tiles[L.a / kCells].awake) out[L.sa] = 0.0;
        if (!m_tiles[L.b / kCells].awake) out[L.sb] = 0.0;
    }
    for (int l : m_bActive) { const Link& L = m_blinks[l]; acc(L.sa, L.sb, L.q); }
    auto factor = [&](int c, int s) {
        const double have = h[c] * area[c], want = out[s] * dt;
        fac[s] = (want > have && want > 0.0) ? have / want : 1.0;
    };
    forAwake([&](int t, size_t) {
        const int o = scOff(t);
        for (int c = t * kCells; c < (t + 1) * kCells; ++c) factor(c, c + o);
    });
    for (int l : m_bActive) { factor(m_blinks[l].a, m_blinks[l].sa); factor(m_blinks[l].b, m_blinks[l].sb); }

    // 3. Lo que sale de una entra en la otra: exactamente.
    auto move = [&](int a, int b, int sa, int sb, double& q) {
        q *= q > 0.0 ? fac[sa] : fac[sb];
        const double v = q * dt;
        h[a] -= v * invA[a];
        h[b] += v * invA[b];
    };
    forAwake([&](int t, size_t) {
        const int o = scOff(t);
        interior(t, [&](int a, int b, int l, bool, int, int) { move(a, b, a + o, b + o, iq[l]); });
    });
    for (int l : m_bActive) { Link& L = m_blinks[l]; move(L.a, L.b, L.sa, L.sb, L.q); }

    // 4. Solo el redondeo de la celda que se vacía entera.
    forAwake([&](int t, size_t) {
        for (int c = t * kCells; c < (t + 1) * kCells; ++c) if (h[c] < 0.0) h[c] = 0.0;
    });
    for (int l : m_bActive) for (int c : { m_blinks[l].a, m_blinks[l].b }) if (h[c] < 0.0) h[c] = 0.0;
}

namespace { constexpr size_t kNhChunk = 4096; }   ///< incógnitas (o tuberías) por trozo del solve
template <class Fn>
size_t WaterColumns::forNhChunks(size_t n, Fn&& fn) const {
    // Los trozos son los MISMOS se reparta o no (el resultado no cambia); solo se reparte desde
    // kNhParallelMin: por debajo los vectores caben en la caché de un núcleo y repartirlos solo los
    // pasea entre núcleos (medido: axpy de 64 k, 28 µs en serie, 35-45 µs repartido en 2-16 trozos).
    const size_t chunks = (n + kNhChunk - 1) / kNhChunk;
    auto run = [&](size_t ch) { const size_t b = ch * kNhChunk; fn(b, std::min(n, b + kNhChunk), ch); };
    if (m_parallel && chunks > 1 && m_nhCells.size() >= m_nhParallelMin) m_parallel(chunks, run);
    else for (size_t ch = 0; ch < chunks; ++ch) run(ch);
    return chunks;
}

void WaterColumns::nhMatVec(const HotVec<double>& x, HotVec<double>& y) const {
    // y = A·x con la matriz montada en `nhProject` (diagonal m_nhDiag + una entrada por tubería y lado).
    forNhChunks(m_nhCells.size(), [&](size_t b, size_t e, size_t) {
        for (size_t k = b; k < e; ++k) {
            double v = m_nhDiag[k] * x[k];
            for (int r = m_nhRowOff[k]; r < m_nhRowOff[k + 1]; ++r) v += m_nhRowV[r] * x[m_nhRowCol[r]];
            y[k] = v;
        }
    });
}

void WaterColumns::trimSolve() {
    // Sin incógnitas, lo del último solve ya no sirve (todo se rehace en el siguiente): fuera.
    if (m_nhCells.empty()) {
        m_nhLinks.clear(); m_nhRowOff.clear(); m_nhRowCol.clear(); m_nhRowV.clear(); m_nhFill.clear(); m_nhPart.clear();
        for (auto* v : { &m_nhDiag, &m_nhRhs, &m_nhX, &m_nhR, &m_nhP, &m_nhV, &m_nhT, &m_nhY, &m_nhSh }) v->clear();
    }
    // Con margen (el doble + kSolveSlack): una ola que crece y mengua no realoja en cada subpaso.
    auto trim = [](auto& v) { if (v.capacity() > 2 * v.size() + kSolveSlack) v.shrink_to_fit(); };
    trim(m_nhCells); trim(m_nhLinks); trim(m_nhRowOff); trim(m_nhRowCol); trim(m_nhRowV); trim(m_nhFill); trim(m_nhPart);
    for (auto* v : { &m_nhDiag, &m_nhRhs, &m_nhX, &m_nhR, &m_nhP, &m_nhV, &m_nhT, &m_nhY, &m_nhSh }) trim(*v);
    for (int t = 0; t < (int)m_nhTileCells.size(); ++t) {
        auto& cells = m_nhTileCells[t];
        if (cells.capacity() == 0) continue;
        const bool on = t < (int)m_tiles.size() && m_tiles[t].alive && m_tiles[t].awake && t < (int)m_tileNh.size() && m_tileNh[t];
        if (!on) std::vector<int>().swap(cells);
    }
}

void WaterColumns::nhProject(double dt) {
    using Clk = std::chrono::steady_clock;
    const auto tNh0 = Clk::now();
    struct Lap { StepProfile& p; Clk::time_point t0; double* into; ~Lap() { *into += std::chrono::duration<double, std::milli>(Clk::now() - t0).count(); } };
    // ── LAS INCÓGNITAS: la presión en el fondo de cada columna mojada de una tesela no hidrostática ─
    // Por tesela y REPARTIDO: cada tesela decide sus celdas y sus tuberías interiores en lo suyo; luego,
    // en el orden de `m_awakeList` (el mismo en serie y en paralelo), se numeran y se juntan.
    for (int c : m_nhCells) m_nhIdx[c] = -1;
    m_nhCells.clear(); m_nhLinks.clear();
    m_breakCount = 0;
    const size_t nAw = m_awakeList.size();
    if (m_nhTileCells.size() < m_tiles.size()) m_nhTileCells.resize(m_tiles.size());
    m_nhTileBreak.assign(m_tiles.size(), 0);
    forAwake([&](int t, size_t) {
        auto& cells = m_nhTileCells[t];
        cells.clear();
        if (!m_tileNh[t]) return;
        const int f = t * kCells;
        // EL FRENTE QUE ROMPE (ver kBreakAlpha): ∂η/∂t desde el último solve que vio la celda (el lecho
        // no se mueve en el paso: ∂η/∂t = ∂h/∂t). Primero quién rompe, con lo de la vez anterior
        // (empezar: α; seguir: β si ella o una vecina de la tesela rompía); luego las incógnitas.
        const double etaH = std::isfinite(m_seaLevel) ? breakEtaH() : 0.0;   // la rotura por la cresta (`kBreakEtaH`)
        char brk[kCells];
        for (int c = f; c < f + kCells; ++c) {
            const double el = m_time - m_hNhT[c];
            brk[c - f] = 0;
            if (!m_breakOn || !(el > 0.0) || el > 4.0 * dt || m_h[c] <= kNhMinDepth) continue;
            const double rise = (m_h[c] - m_hNh[c]) / el;   // sin raíz: rise² frente a α²·g·h
            if (!(rise > 0.0)) continue;
            const double r2 = rise * rise, gh = m_g * m_h[c];
            if (r2 > kBreakAlpha * kBreakAlpha * gh) { brk[c - f] = 1; continue; }
            if (etaH > 0.0) {   // por la cresta (`kBreakEtaH`), bajo el nivel del mar
                const double d0 = m_seaLevel - m_bed[c], eta = m_bed[c] + m_h[c] - m_seaLevel;
                if (d0 > 0.0 && eta > etaH * d0) { brk[c - f] = 1; continue; }
            }
            if (!(r2 > kBreakBeta * kBreakBeta * gh)) continue;
            const int i = (c - f) % kT, j = (c - f) / kT;
            brk[c - f] = m_break[c] || (i > 0 && m_break[c - 1]) || (i + 1 < kT && m_break[c + 1])
                      || (j > 0 && m_break[c - kT]) || (j + 1 < kT && m_break[c + kT]);
        }
        int nb = 0;
        for (int c = f; c < f + kCells; ++c) {
            m_break[c] = brk[c - f];
            // La presión del subpaso anterior (el θ-esquema la usa) solo vale si esta columna estuvo en ese solve.
            if (const double el = m_time - m_hNhT[c]; !(el > 0.0) || el > 4.0 * dt) m_qnh[c] = 0.0;
            m_hNh[c] = m_h[c]; m_hNhT[c] = m_time;
            if (m_break[c]) { ++nb; m_qnh[c] = 0.0; m_W[c] = 0.0; continue; }
            if (m_h[c] > kNhMinDepth) cells.push_back(c);
        }
        m_nhTileBreak[t] = nb;
    });
    // Numerar: cada tesela despierta, en orden, tiene su tramo de incógnitas (y luego de tuberías).
    m_nhAwCellOff.assign(nAw + 1, 0);
    for (size_t k = 0; k < nAw; ++k) {
        const int t = m_awakeList[k];
        m_breakCount += m_nhTileBreak[t];
        m_nhAwCellOff[k + 1] = m_nhAwCellOff[k] + (int)m_nhTileCells[t].size();
    }
    const size_t n = (size_t)m_nhAwCellOff[nAw];
    if (n == 0) return;
    m_nhCells.resize(n);
    forAwakeIdx([&](size_t k) {
        int r = m_nhAwCellOff[k];
        for (int c : m_nhTileCells[m_awakeList[k]]) { m_nhIdx[c] = r; m_nhCells[r++] = c; }
    });
    // ── LAS TUBERÍAS QUE LAS TOCAN ──────────────────────────────────────────────────────────────
    // Corrección del caudal (Yamazaki et al. 2009, en forma de flujo por la cara):
    //   Q ← Q − dt·ancho/dist · [ (D/2)·(q_b − q_a) + (q_a + q_b)·Δ(H + B)/4 ]
    // y la columna, D·∇·U + 2W − 2·U·∇B, con U·ancho = Q/D en cada cara.
    const double theta = m_nhTheta, dtI = theta * dt;
    auto makeLink = [&](int a, int b, float w, float invD, double* Q, NhLink& L) {
        if (m_nhIdx[a] < 0 && m_nhIdx[b] < 0) return false;
        const double ha = m_h[a], hb = m_h[b];
        if (ha <= kNhMinDepth || hb <= kNhMinDepth) return false;   // la orilla: hidrostática
        const double D = 0.5 * (ha + hb);
        const double c = dtI * (double)w * (double)invD;   // θ·dt: la parte implícita (ver `setNhTheta`)
        const double dS = (2.0 * m_bed[b] + hb) - (2.0 * m_bed[a] + ha);   // Δ(H + 2B)
        const double dB = m_bed[b] - m_bed[a];
        L.a = a; L.b = b; L.Q = Q;
        L.ca = c * (-0.5 * D + 0.25 * dS);
        L.cb = c * ( 0.5 * D + 0.25 * dS);
        L.ka = ( ha - dB) * m_invA[a] / D;
        L.kb = (-hb - dB) * m_invA[b] / D;
        L.wd = (double)w * (double)invD;
        return true;
    };
    // Cada tesela: primero CUÁNTAS (para saber su tramo), luego se escriben en su sitio de m_nhLinks.
    // Sin vector por tesela + copia: eran 95 KB más por tesela (B11, `memoryBytes`).
    auto linkOn = [&](int a, int b) {
        return (m_nhIdx[a] >= 0 || m_nhIdx[b] >= 0) && m_h[a] > kNhMinDepth && m_h[b] > kNhMinDepth;
    };
    auto interiorLinks = [&](int t, auto&& fn) {   // fn(a, b, l) para las interiores de t, en orden
        const int f = t * kCells, lb = t * kLIn;
        for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i) fn(f + j * kT + i, f + j * kT + i + 1, lb + j * (kT - 1) + i);
        for (int m = 0; m < kLX; ++m) fn(f + m, f + m + kT, lb + kLX + m);
    };
    m_nhAwLinkOff.assign(nAw + 1, 0);
    forAwakeIdx([&](size_t k) {
        const int t = m_awakeList[k];
        int cnt = 0;
        if (m_tileNh[t]) interiorLinks(t, [&](int a, int b, int) { cnt += linkOn(a, b); });
        m_nhAwLinkOff[k + 1] = cnt;
    });
    for (size_t k = 0; k < nAw; ++k) m_nhAwLinkOff[k + 1] += m_nhAwLinkOff[k];
    const size_t nIn = (size_t)m_nhAwLinkOff[nAw];
    m_nhLinks.reserve(nIn + m_bActive.size());   // con las de borde: sin esto el push_back de abajo doblaba la capacidad
    m_nhLinks.resize(nIn);
    forAwakeIdx([&](size_t k) {
        const int t = m_awakeList[k];
        if (!m_tileNh[t]) return;
        NhLink* out = m_nhLinks.data() + m_nhAwLinkOff[k];
        interiorLinks(t, [&](int a, int b, int l) { if (makeLink(a, b, m_iw[l], m_iinvD[l], &m_iq[l], *out)) ++out; });
    });
    for (int l : m_bActive) { Link& BL = m_blinks[l]; NhLink L; if (makeLink(BL.a, BL.b, BL.width, BL.invD, &BL.q, L)) m_nhLinks.push_back(L); }

    // ── LA PARTE EXPLÍCITA DEL θ-ESQUEMA: la presión del subpaso anterior, con peso (1 − θ), antes del sistema ──
    // (sus coeficientes llevan θ·dt: la parte explícita es (1−θ)/θ de lo mismo con la q de antes). Con θ = 1, nada.
    if (theta < 1.0) {
        const double rr = (1.0 - theta) / theta;
        for (const NhLink& L : m_nhLinks) {
            const double qa = m_nhIdx[L.a] >= 0 ? m_qnh[L.a] : 0.0, qb = m_nhIdx[L.b] >= 0 ? m_qnh[L.b] : 0.0;
            *L.Q -= rr * (L.ca * qa + L.cb * qb);
        }
        for (int c : m_nhCells) m_W[c] += (1.0 - theta) * nhKappa() * dt * m_qnh[c] / m_h[c];
    }
    // ── EL TÉRMINO DE PADÉ (ver `kNhPadeB`): Q += dt·g·b·D·(ancho/dist)·(K_b − K_a), K = h·∇·(h∇η) en cada incógnita
    // (con sus tuberías del solve: hacia la orilla, sin gradiente). Solo entre dos incógnitas.
    if (nhPadeB() != 0.0) {
        if (m_nhK.size() < m_h.size()) m_nhK.resize(m_h.size(), 0.0);
        for (int c : m_nhCells) m_nhK[c] = 0.0;
        for (const NhLink& L : m_nhLinks) {
            const double D = 0.5 * (m_h[L.a] + m_h[L.b]);
            const double f = D * L.wd * ((m_bed[L.b] + m_h[L.b]) - (m_bed[L.a] + m_h[L.a]));   // D·(ancho/dist)·(η_b − η_a)
            if (m_nhIdx[L.a] >= 0) m_nhK[L.a] += f;
            if (m_nhIdx[L.b] >= 0) m_nhK[L.b] -= f;
        }
        for (int c : m_nhCells) m_nhK[c] *= m_h[c] * m_invA[c];
        const double gb = dt * m_g * nhPadeB();
        for (const NhLink& L : m_nhLinks) {
            if (m_nhIdx[L.a] < 0 || m_nhIdx[L.b] < 0) continue;
            *L.Q += gb * 0.5 * (m_h[L.a] + m_h[L.b]) * L.wd * (m_nhK[L.b] - m_nhK[L.a]);
        }
    }
    // ── EL SISTEMA: A·q = −R(Q*, W*) ─────────────────────────────────────────────────────────────
    for (auto* v : { &m_nhDiag, &m_nhRhs, &m_nhX, &m_nhR, &m_nhP, &m_nhV, &m_nhT, &m_nhY, &m_nhSh })
        v->assign(n, 0.0);
    const auto tCsr0 = Clk::now();
    // Las filas (CSR), en el orden de las tuberías: cada fila suma sus términos siempre igual. Las
    // interiores de una tesela solo tocan filas de su tesela: el recuento y el relleno van por tesela,
    // repartidos; las de borde (al final de m_nhLinks), después y en serie. Mismo orden por fila.
    m_nhRowOff.assign(n + 1, 0);
    auto count = [&](const NhLink& L) {
        if (m_nhIdx[L.a] >= 0) ++m_nhRowOff[m_nhIdx[L.a] + 1];
        if (m_nhIdx[L.b] >= 0) ++m_nhRowOff[m_nhIdx[L.b] + 1];
    };
    forAwakeIdx([&](size_t k) { for (int l = m_nhAwLinkOff[k]; l < m_nhAwLinkOff[k + 1]; ++l) count(m_nhLinks[l]); });
    for (size_t l = nIn; l < m_nhLinks.size(); ++l) count(m_nhLinks[l]);
    for (size_t k = 0; k < n; ++k) m_nhRowOff[k + 1] += m_nhRowOff[k];
    const size_t nnz = (size_t)m_nhRowOff[n];
    m_nhRowCol.resize(nnz); m_nhRowV.resize(nnz);
    // La diagonal (2·dt/h de la velocidad vertical) y el lado derecho (−2W) de cada fila, y encima lo
    // de sus tuberías AL RELLENAR, en el mismo orden que sus entradas: la fila de a recibe ka·t y la de
    // b kb·t, con t = −(ca·q_a + cb·q_b); lo de su propia celda va a la diagonal, lo de la otra es su
    // entrada (columna + coeficiente: 12 B, lo único que lee el producto).
    forNhChunks(n, [&](size_t b, size_t e, size_t) {
        for (size_t k = b; k < e; ++k) {
            const int c = m_nhCells[k];
            m_nhDiag[k] = 2.0 * nhKappa() * dtI / m_h[c];
            m_nhRhs[k] = -2.0 * m_W[c];
            m_nhX[k] = m_qnh[c];   // lo del subpaso anterior: arranca cerca
        }
    });
    m_nhFill.assign(m_nhRowOff.begin(), m_nhRowOff.end() - 1);
    auto fillOne = [&](size_t l) {
        const NhLink& L = m_nhLinks[l];
        const int ia = m_nhIdx[L.a], ib = m_nhIdx[L.b];
        if (ia >= 0) {
            const int r = m_nhFill[ia]++;
            m_nhRowCol[r] = ib >= 0 ? ib : ia; m_nhRowV[r] = ib >= 0 ? -L.ka * L.cb : 0.0;
            m_nhRhs[ia] -= L.ka * *L.Q; m_nhDiag[ia] -= L.ka * L.ca;
        }
        if (ib >= 0) {
            const int r = m_nhFill[ib]++;
            m_nhRowCol[r] = ia >= 0 ? ia : ib; m_nhRowV[r] = ia >= 0 ? -L.kb * L.ca : 0.0;
            m_nhRhs[ib] -= L.kb * *L.Q; m_nhDiag[ib] -= L.kb * L.cb;
        }
    };
    forAwakeIdx([&](size_t k) { for (int l = m_nhAwLinkOff[k]; l < m_nhAwLinkOff[k + 1]; ++l) fillOne((size_t)l); });
    for (size_t l = nIn; l < m_nhLinks.size(); ++l) fillOne(l);
    m_prof.nhCsrMs += std::chrono::duration<double, std::milli>(Clk::now() - tCsr0).count();
    m_prof.nhSetupMs += std::chrono::duration<double, std::milli>(Clk::now() - tNh0).count();
    Lap lapSolve{ m_prof, Clk::now(), &m_prof.nhSolveMs };
    // BiCGSTAB con Jacobi (la matriz no es simétrica con fondo en pendiente). ⚠️ ILU(0) por tesela se probó
    // (2026-10-25): la mitad de vueltas (445 → 240 en `columns_nh_parallel`) pero cada una el doble de cara:
    // serie 65 → 88 ms, repartido igual. El solve va por ancho de banda (cada vuelta recorre todas las
    // incógnitas): la palanca es tener MENOS incógnitas o la GPU, no el precondicionador. REPARTIDO y aun así el
    // mismo en el cliente y en el servidor: los productos escalares suman por trozos FIJOS (kNhChunk) y
    // luego los trozos en orden; lo demás es elemento a elemento. Los pasos van fundidos (cada pasada
    // por los vectores hace todo lo que puede: el solve va por ancho de banda).
    const size_t chunks = (n + kNhChunk - 1) / kNhChunk;
    m_nhPart.assign(2 * chunks, 0.0);
    auto total = [&](int which) { double s = 0.0; for (size_t ch = 0; ch < chunks; ++ch) s += m_nhPart[2 * ch + which]; return s; };
    auto dot = [&](const HotVec<double>& a, const HotVec<double>& b) {
        forNhChunks(n, [&](size_t lo, size_t hi, size_t ch) {
            double s = 0.0; for (size_t k = lo; k < hi; ++k) s += a[k] * b[k]; m_nhPart[2 * ch] = s;
        });
        return total(0);
    };
    const double bnorm = std::sqrt(dot(m_nhRhs, m_nhRhs));
    if (!(bnorm > 0.0)) {
        for (size_t k = 0; k < n; ++k) m_qnh[m_nhCells[k]] = 0.0;
        return;
    }
    // ── LA CORRECCIÓN ───────────────────────────────────────────────────────────────────────────
    // Cada tubería escribe solo su caudal y cada celda lo suyo: repartido.
    auto correct = [&]() {
        // `HARUKA_NH_DIAG=1` (solo medir, en serie): CUÁNTO MUEVE la corrección los caudales de cada tesela,
        // Σ|ΔQ| / Σ|Q| de sus tuberías. Si en muchas es despreciable, ahí la presión no hidrostática no hace nada.
        static const bool s_nhDiag = std::getenv("HARUKA_NH_DIAG") != nullptr;
        if (s_nhDiag) {
            static std::vector<double> sdq, sq; static std::vector<int> cnt;
            static long calls = 0; static long bucketT[4] = {}, bucketN[4] = {};
            sdq.assign((size_t)m_tiles.size(), 0.0); sq.assign(sdq.size(), 0.0); cnt.assign(sdq.size(), 0);
            for (size_t l = 0; l < m_nhLinks.size(); ++l) {
                const NhLink& L = m_nhLinks[l];
                const int ia = m_nhIdx[L.a], ib = m_nhIdx[L.b];
                const double dq = L.ca * (ia >= 0 ? m_nhX[ia] : 0.0) + L.cb * (ib >= 0 ? m_nhX[ib] : 0.0);
                const size_t t = (size_t)(L.a / kCells);
                if (t < sdq.size()) { sdq[t] += std::abs(dq); sq[t] += std::abs(*L.Q); }
            }
            for (size_t k = 0; k < n; ++k) { const size_t t = (size_t)(m_nhCells[k] / kCells); if (t < cnt.size()) ++cnt[t]; }
            for (size_t t = 0; t < sdq.size(); ++t) {
                if (!cnt[t]) continue;
                const double r = sq[t] > 0.0 ? sdq[t] / sq[t] : 0.0;
                const int b = r < 1e-3 ? 0 : r < 1e-2 ? 1 : r < 5e-2 ? 2 : 3;
                ++bucketT[b]; bucketN[b] += cnt[t];
            }
            if (++calls % 200 == 0) {
                const long tN = bucketN[0] + bucketN[1] + bucketN[2] + bucketN[3];
                std::fprintf(stderr, "[NH_DIAG] %ld solves · teselas por |dQ|/|Q|: <0,1%% %ld · <1%% %ld · <5%% %ld · >=5%% %ld · "
                             "incognitas: %.0f%% / %.0f%% / %.0f%% / %.0f%%\n", calls, bucketT[0], bucketT[1], bucketT[2], bucketT[3],
                             100.0 * bucketN[0] / std::max(tN, 1L), 100.0 * bucketN[1] / std::max(tN, 1L),
                             100.0 * bucketN[2] / std::max(tN, 1L), 100.0 * bucketN[3] / std::max(tN, 1L));
                for (int b = 0; b < 4; ++b) bucketT[b] = bucketN[b] = 0;
            }
        }
        // Lo que mueve en cada tesela (sus tuberías interiores, antes de corregir): ver `kNhSkipRatio`.
        forAwakeIdx([&](size_t k) {
            const int t = m_awakeList[k];
            double dqs = 0.0, qs = 0.0;
            for (int l = m_nhAwLinkOff[k]; l < m_nhAwLinkOff[k + 1]; ++l) {
                const NhLink& L = m_nhLinks[(size_t)l];
                const int ia = m_nhIdx[L.a], ib = m_nhIdx[L.b];
                dqs += std::abs(L.ca * (ia >= 0 ? m_nhX[ia] : 0.0) + L.cb * (ib >= 0 ? m_nhX[ib] : 0.0));
                qs += std::abs(*L.Q);
            }
            m_nhDqT[(size_t)t] += dqs; m_nhQT[(size_t)t] += qs;
        });
        forNhChunks(m_nhLinks.size(), [&](size_t lo, size_t hi, size_t) {
            for (size_t l = lo; l < hi; ++l) {
                const NhLink& L = m_nhLinks[l];
                const int ia = m_nhIdx[L.a], ib = m_nhIdx[L.b];
                *L.Q -= L.ca * (ia >= 0 ? m_nhX[ia] : 0.0) + L.cb * (ib >= 0 ? m_nhX[ib] : 0.0);
            }
        });
        forNhChunks(n, [&](size_t lo, size_t hi, size_t) {
            for (size_t k = lo; k < hi; ++k) {
                const int c = m_nhCells[k];
                m_qnh[c] = m_nhX[k];
                m_W[c] += nhKappa() * dtI * m_nhX[k] / m_h[c];
            }
        });
    };
    // `HARUKA_NH_DUMP=<carpeta>`: guarda los primeros `HARUKA_NH_DUMP_N` (8) sistemas con más de 20 000 incógnitas
    // (para probar precondicionadores fuera con los sistemas de verdad: `columns_nh_precond`). Binario: n, nnz,
    // tol, rowOff[n+1], rowCol[nnz], rowV[nnz], diag[n], rhs[n], x0[n], celda[n] (hueco·kTile² + i).
    {
        static const char* s_dump = std::getenv("HARUKA_NH_DUMP");
        static int s_dumped = 0;
        static const int s_dumpN = std::getenv("HARUKA_NH_DUMP_N") ? std::atoi(std::getenv("HARUKA_NH_DUMP_N")) : 8;
        static const int s_skip = std::getenv("HARUKA_NH_DUMP_SKIP") ? std::atoi(std::getenv("HARUKA_NH_DUMP_SKIP")) : 0;
        static int s_seen = 0;   // los primeros `HARUKA_NH_DUMP_SKIP` no (al empezar el mar aún está en calma)
        if (s_dump && s_dumped < s_dumpN && n > 20000 && s_seen++ >= s_skip) {
            const std::string path = std::string(s_dump) + "/nh_" + std::to_string(s_dumped++) + ".bin";
            if (FILE* f = std::fopen(path.c_str(), "wb")) {
                const int nn = (int)n, nnz = (int)m_nhRowCol.size();
                const double tol = m_nhTol * bnorm;
                std::fwrite(&nn, 4, 1, f); std::fwrite(&nnz, 4, 1, f); std::fwrite(&tol, 8, 1, f);
                std::fwrite(m_nhRowOff.data(), 4, n + 1, f); std::fwrite(m_nhRowCol.data(), 4, nnz, f);
                std::fwrite(m_nhRowV.data(), 8, nnz, f); std::fwrite(m_nhDiag.data(), 8, n, f);
                std::fwrite(m_nhRhs.data(), 8, n, f); std::fwrite(m_nhX.data(), 8, n, f);
                std::fwrite(m_nhCells.data(), 4, n, f);
                std::fclose(f);
            }
        }
    }
    // FUERA (la GPU, `setNhSolver`): el mismo sistema, la misma tolerancia. Si no puede, la CPU.
    if (m_nhSolver) {
        NhSystem sys;
        sys.n = (int)n; sys.nnz = (int)m_nhRowCol.size();
        sys.rowOff = m_nhRowOff.data(); sys.rowCol = m_nhRowCol.data(); sys.rowV = m_nhRowV.data();
        sys.diag = m_nhDiag.data(); sys.rhs = m_nhRhs.data(); sys.x = m_nhX.data(); sys.tol = m_nhTol * bnorm;
        double res = 0.0;
        const int its = m_nhSolver(sys, &res);
        if (its >= 0) {
            m_nhIters += its;
            m_nhRes = std::max(m_nhRes, res / bnorm);
            correct();
            return;
        }
    }
    nhMatVec(m_nhX, m_nhY);
    // r0 ocupa el sitio del lado derecho (ya no hace falta) y s el de r (r se rehace desde s): dos
    // vectores menos, la misma aritmética.
    HotVec<double>& r0 = m_nhRhs;
    forNhChunks(n, [&](size_t lo, size_t hi, size_t ch) {
        double s = 0.0;
        for (size_t k = lo; k < hi; ++k) {
            m_nhR[k] = m_nhRhs[k] - m_nhY[k]; r0[k] = m_nhR[k]; m_nhP[k] = 0.0; m_nhV[k] = 0.0;
            s += m_nhR[k] * m_nhR[k];
        }
        m_nhPart[2 * ch] = s;
    });
    double rr = total(0);
    double rho = 1.0, alpha = 1.0, omega = 1.0;
    // Tolerancia 1e-4: medido, la dispersión (`columns_dispersion`) sale IDÉNTICA que con 1e-9 y el
    // solve con olas cuesta la mitad (arranca del q del subpaso anterior, que ya está cerca).
    const double tol = m_nhTol * bnorm;
    int it = 0;
    double rn = std::sqrt(rr);
    HotVec<double>& ph = m_nhT;   // reutilizados como M⁻¹p y M⁻¹s
    HotVec<double>& sh = m_nhSh;
    // ρ = r0·r de la vuelta siguiente sale ya con r (la primera, aparte).
    double rhoN = dot(r0, m_nhR);
    for (; it < 200 && rn > tol; ++it) {
        if (std::abs(rhoN) < 1e-300) break;
        const double beta = (rhoN / rho) * (alpha / omega);
        rho = rhoN;
        forNhChunks(n, [&](size_t lo, size_t hi, size_t) {
            for (size_t k = lo; k < hi; ++k) {
                m_nhP[k] = m_nhR[k] + beta * (m_nhP[k] - omega * m_nhV[k]);
                ph[k] = m_nhP[k] / m_nhDiag[k];
            }
        });
        nhMatVec(ph, m_nhV);
        const double r0v = dot(r0, m_nhV);
        if (std::abs(r0v) < 1e-300) break;
        alpha = rho / r0v;
        forNhChunks(n, [&](size_t lo, size_t hi, size_t) {
            for (size_t k = lo; k < hi; ++k) {
                m_nhR[k] -= alpha * m_nhV[k];   // s
                sh[k] = m_nhR[k] / m_nhDiag[k];
            }
        });
        nhMatVec(sh, m_nhY);
        forNhChunks(n, [&](size_t lo, size_t hi, size_t ch) {
            double yy = 0.0, ys = 0.0;
            for (size_t k = lo; k < hi; ++k) { yy += m_nhY[k] * m_nhY[k]; ys += m_nhY[k] * m_nhR[k]; }
            m_nhPart[2 * ch] = yy; m_nhPart[2 * ch + 1] = ys;
        });
        const double tt = total(0);
        omega = tt > 0.0 ? total(1) / tt : 0.0;
        forNhChunks(n, [&](size_t lo, size_t hi, size_t ch) {
            double r2 = 0.0, r0r = 0.0;
            for (size_t k = lo; k < hi; ++k) {
                m_nhX[k] += alpha * ph[k] + omega * sh[k];
                m_nhR[k] -= omega * m_nhY[k];   // r = s − ω·y
                r2 += m_nhR[k] * m_nhR[k]; r0r += r0[k] * m_nhR[k];
            }
            m_nhPart[2 * ch] = r2; m_nhPart[2 * ch + 1] = r0r;
        });
        rn = std::sqrt(total(0));
        rhoN = total(1);
        if (omega == 0.0) break;
    }
    m_nhIters += it;
    m_nhRes = std::max(m_nhRes, rn / bnorm);
    correct();
}

void WaterColumns::step(double dt) {
    syncStep();
    const bool cpuOnly = m_cpuOnce;   // el paso que el de fuera no pudo (`finishStep`)
    m_cpuOnce = false;
    m_lastSub = 0; m_lastLinks = 0;
    m_prof = {};
    if (m_alive == 0 || dt <= 0.0) return;
    using Clk = std::chrono::steady_clock;
    auto ms = [](Clk::time_point a) { return std::chrono::duration<double, std::milli>(Clk::now() - a).count(); };
    auto t0 = Clk::now();
    relink();
    m_prof.rebuildMs = ms(t0); t0 = Clk::now();
    applyRelaxation(dt);   // antes de decidir quién trabaja: las forzadas se despiertan ya
    m_prof.relaxMs = ms(t0); t0 = Clk::now();
    collectActive();
    m_prof.collectMs = ms(t0);
    if (m_awakeList.empty()) {                // todo duerme: un océano en calma no cuesta nada
        for (int c : m_nhCells) m_nhIdx[c] = -1;   // y no guarda el solve de la última ola
        m_nhCells.clear();
        trimSolve();
        return;
    }
    // ¿Qué teselas despiertas llevan presión no hidrostática? Las que tienen agua honda frente a su
    // celda (ver `kNhDepthPerCell`). Una vez por paso: el calado cambia poco en uno.
    m_nhIters = 0; m_nhRes = 0.0;
    if (m_tileNh.size() < m_tiles.size()) m_tileNh.resize(m_tiles.size(), 0);
    // LO QUE MOVIÓ EL PASO ANTERIOR la corrección no hidrostática de cada tesela que la llevó (CPU o GPU, mismas sumas):
    // decide si sigue en el solve (`kNhSkipRatio`). Las que no la llevaban por fondo, sin medida.
    if (m_nhRatio.size() < m_tiles.size()) {
        m_nhRatio.resize(m_tiles.size(), -1.0); m_nhAge.resize(m_tiles.size(), 0);
        m_nhDqT.resize(m_tiles.size(), 0.0); m_nhQT.resize(m_tiles.size(), 0.0);
    }
    // (Solo si de verdad sumó algo: una tesela recién despierta puede traer `m_tileNh` viejo y las sumas a 0.)
    for (int t : m_awakeList)
        if (m_tileNh[t] && m_nhQT[t] > 0.0) { m_nhRatio[t] = m_nhDqT[t] / m_nhQT[t]; m_nhAge[t] = 0; }
    std::fill(m_nhDqT.begin(), m_nhDqT.end(), 0.0); std::fill(m_nhQT.begin(), m_nhQT.end(), 0.0);
    // LAS VECINAS CALIENTES: una tesela solo sale si ninguna vecina lleva una corrección que importa (o sin medir y en
    // el solve). Si no, una ola que llega a una tesela en calma (que midió ~0) cruzaba sin dispersión hasta re-mirarla
    // (medido: `columns_relax_coast`, `columns_runup`). En un paso una ola no cruza una tesela de kT celdas.
    m_nhHotNb.assign(m_tiles.size(), 0);
    if (m_nonHydro) {
        auto hot = [&](int t) { return m_nhRatio[t] >= nhSkipRatio() || (m_nhRatio[t] < 0.0 && m_tileNh[t]); };
        for (int l : m_bActive) {
            const int ta = m_blinks[l].a / kCells, tb = m_blinks[l].b / kCells;
            if (ta == tb) continue;
            if (hot(ta)) m_nhHotNb[tb] = 1;
            if (hot(tb)) m_nhHotNb[ta] = 1;
        }
    }
    // Y qué teselas llevan ADVECCIÓN: donde alguna cara corra con Froude > kAdvFroude (|Q|/ancho = u·h,
    // así que Fr² = (Q/ancho)² / (g·h³)); sus bordes cuentan (por ahí entra lo que corre en la vecina).
    // Las dos cosas en UNA pasada por tesela.
    if (m_tileAdv.size() < m_tiles.size()) m_tileAdv.resize(m_tiles.size(), 0);
    const double fr2g = kAdvFroude * kAdvFroude * m_g;
    auto fast = [&](int a, int b, double q, float invW) {
        const double hm = std::max(m_h[a], m_h[b]);
        if (!(hm > kDryM)) return false;
        const double qw = q * (double)invW;
        return qw * qw > fr2g * hm * hm * hm;
    };
    if (m_nonHydro || m_advect)
        forAwake([&](int t, size_t) {
            const int f = t * kCells, lb = t * kLIn;
            if (m_nonHydro) {
                double hMax = 0.0, cellMin = 1e30;
                for (int c = f; c < f + kCells; ++c) { hMax = std::max(hMax, m_h[c]); cellMin = std::min(cellMin, m_cellM[c]); }
                const bool deep = hMax > kNhDepthPerCell * cellMin;
                if (!deep) m_nhRatio[t] = -1.0;   // al volver a haber fondo, se mide primero
                // Fuera del solve si su corrección no hacía nada; dentro otra vez cada kNhRecheck pasos, a medirse.
                const bool idle = deep && m_nhRatio[t] >= 0.0 && m_nhRatio[t] < nhSkipRatio() && m_nhAge[t] < kNhRecheck
                               && !m_nhHotNb[t];
                if (idle) ++m_nhAge[t];
                m_tileNh[t] = deep && !idle;
            }
            bool on = false;
            if (m_advect) {
                for (int j = 0; j < kT && !on; ++j) for (int i = 0; i + 1 < kT && !on; ++i) {
                    const int l = lb + j * (kT - 1) + i;
                    on = fast(f + j * kT + i, f + j * kT + i + 1, m_iq[l], m_iinvW[l]);
                }
                for (int m = 0; m < kLX && !on; ++m) on = fast(f + m, f + m + kT, m_iq[lb + kLX + m], m_iinvW[lb + kLX + m]);
            }
            m_tileAdv[t] = on;
        });
    m_nhSkipped = 0;
    if (m_nonHydro) for (int t : m_awakeList) m_nhSkipped += !m_tileNh[t] && m_nhRatio[t] >= 0.0 && m_nhAge[t] > 0;
    if (m_advect)
        for (int l : m_bActive) {
            const Link& L = m_blinks[l];
            if (fast(L.a, L.b, L.q, L.invW)) {
                if (m_tiles[L.a / kCells].awake) m_tileAdv[L.a / kCells] = 1;
                if (m_tiles[L.b / kCells].awake) m_tileAdv[L.b / kCells] = 1;
            }
        }
    sampleCurrents();
    double left = dt;
    double next = cflDt();
    // FUERA (la GPU, fase 2 M1): todo el paso de una vez, con los subpasos iguales del CFL de ahora. Sin
    // despertar dormidas entre subpasos (lo hace `updateSleep` al final).
    const bool useAsync = m_async.launch && m_async.collect && !cpuOnly;
    if ((m_extStep || useAsync) && !cpuOnly) {
        // Con MARGEN: aquí no se puede reajustar a mitad del paso como en la CPU (que rehace el CFL tras
        // cada subpaso). Medido (`ColumnsGpuStep`): una columna de 222 m que se desploma pedía 5 → 7
        // subpasos dentro del mismo paso; sin margen se descontrolaba.
        const int k = (int)std::max(1.0, std::ceil(m_extCflMargin * dt / next - 1e-9));
        ExternalStepView& v = m_extView;
        v = ExternalStepView{};
        v.g = m_g; v.dryM = kDryM; v.rot2 = m_rot2;
        v.seaLevel = std::isfinite(m_seaLevel) ? m_seaLevel : 0.0;
        v.breakEtaH = std::isfinite(m_seaLevel) ? breakEtaH() : 0.0;
        v.tileSlots = (int)m_tiles.size(); v.scrSlots = m_scrSlots; v.scr = m_scr.data(); v.geoEpoch = m_geoEpoch; v.cpuSteps = m_cpuSteps;
        if (m_extDirty.size() < m_tiles.size()) m_extDirty.resize(m_tiles.size(), 0xFF);
        v.extDirty = m_extDirty.data();
        v.h = m_h.data(); v.bed = m_bed.data(); v.area = m_area.data(); v.invA = m_invA.data();
        v.manning = m_manning.data(); v.uFloor = m_uFloor.data();
        v.awake = m_awakeList.data(); v.nAwake = (int)m_awakeList.size();
        v.iq = m_iq.data(); v.iw = m_iw.data(); v.iwd = m_iwd.data(); v.iinvW = m_iinvW.data(); v.iinvD = m_iinvD.data();
        v.in = m_in.data(); v.ihalfD = m_ihalfD.data();
        v.border.reserve(m_bActive.size());
        for (int l : m_bActive) {
            const Link& L = m_blinks[l];
            v.border.push_back({ L.a, L.b, L.sa, L.sb, L.wOverD, L.width, L.invW, L.invD, L.q, L.n,
                                 (float)perotArm(L, L.a), (float)perotArm(L, L.b) });
        }
        v.advect = m_advect; v.wind = m_windOn;
        v.jeffreys = m_shelter * kRhoAir / (kRhoWater * m_g);
        v.tileAdv = m_tileAdv.data();
        // Las ráfagas, una vez por paso (la CPU las rehace cada 0,125·U/g también a mitad de paso). Antes de
        // leer `windy`: es `refreshGusts` quien lo pone.
        if (m_windOn && m_time - m_airT >= 0.125 * m_windRef / m_g) { refreshGusts(); m_airT = m_time; }
        v.tileWindy.resize(m_tiles.size());
        for (size_t t = 0; t < m_tiles.size(); ++t) v.tileWindy[t] = m_tiles[t].alive && m_tiles[t].windy;
        v.windS = m_wind.data(); v.tauS = m_tau.data(); v.gustS = m_airP.data();
        v.nonHydro = m_nonHydro; v.breakOn = m_breakOn; v.time = m_time;
        v.nhMinDepth = kNhMinDepth; v.breakAlpha = kBreakAlpha; v.breakBeta = kBreakBeta; v.nhTol = m_nhTol; v.nhTheta = m_nhTheta;
        v.tileNh = m_tileNh.data();
        v.nhDq = m_nhDqT.data(); v.nhQ = m_nhQT.data();
        v.W = m_W.data(); v.qnh = m_qnh.data(); v.hNh = m_hNh.data(); v.hNhT = m_hNhT.data(); v.brk = m_break.data();
        t0 = Clk::now();
        if (useAsync) {
            // EN VUELO: el final del paso (aplicar, sueño, mar) lo hace `finishStep` cuando acabe.
            if (m_async.launch(v, dt / k, k)) {
                m_inFlight = true; m_flightDt = dt; m_flightK = k;
                m_prof.substepMs += ms(t0);
                return;
            }
        } else if (m_extStep(v, dt / k, k)) {
            applyExternal(v, dt, k); left = 0.0;
            m_prof.substepMs += ms(t0);
        }
    }
    while (left > 0.0) {
        // Subpasos IGUALES: k = ⌈lo que queda / CFL⌉, rehecho si el CFL cambia. ⚠️ El esquema es de
        // salto de rana (caudales a medio paso): "pasos de CFL + un resto corto" cambiaba el paso de
        // golpe en cada `step` y eso hace crecer el modo de 2 celdas (medido: ×10⁸ en 1000 s en un
        // estanque con olas, también sin viento; con subpasos iguales, nada).
        const double h = left / std::max(1.0, std::ceil(left / next - 1e-9));
        t0 = Clk::now();
        // Las ráfagas cambian a la escala U/g: se refrescan cada décima de ella, no cada subpaso.
        if (m_windOn && m_time - m_airT >= 0.125 * m_windRef / m_g) { refreshGusts(); m_airT = m_time; }
        substep(h, &next);
        ++m_cpuSteps;
        m_prof.substepMs += ms(t0); t0 = Clk::now();
        left -= h;
        m_time += h;
        // ¿Le ha llegado agua a una DORMIDA por su borde? Se despierta YA, en este mismo paso: esperar
        // al siguiente retrasa la onda un paso por cada tesela que cruza (medido: 5 % de diferencia
        // con pasos de 60 s).
        bool woke = false;
        for (int li : m_bActive) {
            const Link& L = m_blinks[li];
            const int ta = L.a / kCells, tb = L.b / kCells;
            if (m_tiles[ta].awake && m_tiles[tb].awake) continue;
            const double hh = std::max(m_h[L.a], m_h[L.b]);
            if (hh <= kDryM || std::abs(L.q) / ((double)L.width * hh) <= kSleepSpeed) continue;
            wakeTile(ta); wakeTile(tb); woke = true;
        }
        if (woke) { collectActive(); next = std::min(next, cflDt()); }
        m_prof.wakeMs += ms(t0);
        if (++m_lastSub > 100000) break;   // red de seguridad: nunca un bucle infinito
    }
    endStep(dt);
}

void WaterColumns::applyRelaxation(double dt) {
    m_relaxCells = 0; m_relaxTiles = 0;
    if (!m_relax || !std::isfinite(m_seaLevel) || !(dt > 0.0)) return;
    const double a = 1.0 - std::exp(-dt / std::max(m_relaxTau, 1e-6));
    // CADA TESELA POR SU CUENTA (solo toca sus celdas y sus caras interiores): en paralelo, y despertar y contar
    // después, en orden. Medido en el juego (30-10, 13 400 celdas en 16 teselas): el estado de fuera cuesta
    // 110-180 ns por celda.
    const int nT = (int)m_tiles.size();
    m_relaxN.assign((size_t)nT, 0);
    auto tile = [&](int t) {
        if (!m_tiles[t].alive) return;
        thread_local std::vector<RelaxTarget> buf, out;
        thread_local std::vector<int> idx;
        buf.resize(kCells); out.resize(kCells); idx.resize(kCells);
        const int f = t * kCells, lb = t * kLIn;
        RelaxBatch q;
        q.key = m_tiles[t].key.packed();
        q.cell = idx.data(); q.out = out.data();
        q.dir = m_dir.data() + f; q.cellM = m_cellM.data() + f; q.depthM = m_h.data() + f;
        // Primero el centro y las esquinas: casi todo el planeta no tiene a nadie de fuera.
        q.n = 0;
        for (int i : { (kT / 2) * kT + kT / 2, 0, kT - 1, kCells - kT, kCells - 1 })
            if (m_h[f + i] > kDryM) idx[q.n++] = i;
        if (q.n == 0) return;
        m_relax(q);
        bool any = false;
        for (int k = 0; k < q.n && !any; ++k) any = out[k].w > 0.0;
        if (!any) return;
        // Toda la tesela (lo mojado) de una vez; lo seco, sin estado de fuera.
        q.n = 0;
        for (int i = 0; i < kCells; ++i) if (m_h[f + i] > kDryM) idx[q.n++] = i;
        m_relax(q);
        for (int i = 0; i < kCells; ++i) buf[i] = RelaxTarget{};
        for (int k = 0; k < q.n; ++k) buf[idx[k]] = out[k];
        int n = 0;
        for (int i = 0; i < kCells; ++i) {
            const int c = f + i;
            RelaxTarget& r = buf[i];
            r.w = std::clamp(r.w, 0.0, 1.0);
            if (!(r.w > 0.0)) continue;
            // La cota hacia la del otro: agua del mar en reposo + su η.
            const double target = m_seaLevel + r.eta;
            m_h[c] = std::max(0.0, m_h[c] + a * r.w * (target - (m_bed[c] + m_h[c])));
            ++n;
        }
        if (n == 0) return;
        // Y el caudal de cada cara (interior) hacia el de fuera, con el peso medio de sus dos celdas.
        auto face = [&](int ia, int ib, int l) {
            const RelaxTarget &ra = buf[ia], &rb = buf[ib];
            const double wl = 0.5 * (ra.w + rb.w);
            if (!(wl > 0.0) || m_h[f + ia] <= kDryM || m_h[f + ib] <= kDryM) return;
            const double qT = glm::dot(0.5 * (ra.Q + rb.Q), glm::dvec3(m_in[l])) * (double)m_iw[l];
            m_iq[l] += a * wl * (qT - m_iq[l]);
        };
        for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i) face(j * kT + i, j * kT + i + 1, lb + j * (kT - 1) + i);
        for (int m = 0; m < kLX; ++m) face(m, m + kT, lb + kLX + m);
        m_relaxN[t] = n;
    };
    constexpr int kRelaxChunk = 1;   // una tesela por tarea: las pocas que trabajan suelen ir seguidas
    const size_t chunks = ((size_t)nT + kRelaxChunk - 1) / kRelaxChunk;
    auto run = [&](size_t ch) {
        const int b = (int)ch * kRelaxChunk, e = std::min(nT, b + kRelaxChunk);
        for (int t = b; t < e; ++t) tile(t);
    };
    if (m_parallel && chunks > 1) m_parallel(chunks, run);
    else for (size_t ch = 0; ch < chunks; ++ch) run(ch);
    for (int t = 0; t < nT; ++t)
        if (m_relaxN[t] > 0) { wakeTile(t); m_relaxCells += m_relaxN[t]; ++m_relaxTiles; }
}

double WaterColumns::nhSkipRatio() {
    // `HARUKA_NH_SKIP=<fracción>` para medir (0 = el solve en todas, como antes del 01-11).
    static const double r = [] { const char* e = std::getenv("HARUKA_NH_SKIP"); return e ? std::atof(e) : kNhSkipRatio; }();
    return r;
}

void WaterColumns::applyExternal(ExternalStepView& v, double dt, int k) {
    for (size_t j = 0; j < m_bActive.size() && j < v.border.size(); ++j) m_blinks[m_bActive[j]].q = v.border[j].q;
    m_time += dt; m_lastSub = k;
    if (m_nonHydro) {
        m_nhIters = v.nhIters; m_nhRes = v.nhRes;
        m_breakCount = 0;
        for (int t : m_awakeList)
            if (m_tileNh[t]) for (int c = t * kCells; c < (t + 1) * kCells; ++c) m_breakCount += m_break[c] != 0;
        // El solve de la CPU ya no vale (se rehace entero si vuelve a hacerlo ella).
        for (int c : m_nhCells) m_nhIdx[c] = -1;
        m_nhCells.clear();
        trimSolve();
    }
}

void WaterColumns::endStep(double dt) {
    // LA AIREACIÓN (ver `setAeration`): gana donde el frente rompe, se pierde con su vida media. Las despiertas (una
    // dormida está quieta: su espuma ya se fue).
    if (m_aerGain > 0.0f) {
        const float keep = (float)std::exp(-dt / (double)m_aerLife), add = m_aerGain * (float)dt;
        for (int t : m_awakeList)
            for (int c = t * kCells; c < (t + 1) * kCells; ++c)
                m_aer[c] = std::min(1.0f, m_aer[c] + (m_break[c] ? add : 0.0f)) * keep;
    }
    const auto t0 = std::chrono::steady_clock::now();
    m_lastLinks = (int)m_awakeList.size() * kLIn + (int)m_bActive.size();
    updateSleep(dt);
    holdSeaMean(kSeaMeanTolM, false);
    m_prof.sleepMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

bool WaterColumns::finishStep(bool wait) {
    if (!m_inFlight) return true;
    const int r = m_async.collect(m_extView, wait);
    if (r == 0) return false;
    m_inFlight = false;
    const double dt = m_flightDt;
    if (r > 0) {
        const auto t0 = std::chrono::steady_clock::now();
        applyExternal(m_extView, dt, m_flightK);
        m_prof.substepMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        endStep(dt);
    } else {
        // No pudo: el estado sigue siendo el de antes del paso → ese paso, en la CPU.
        m_cpuOnce = true;
        step(dt);
    }
    return true;
}

bool WaterColumns::tileQuiet(int t) const {
    const Tile& T = m_tiles[t];
    const int f = t * kCells, lb = t * kLIn;
    if (T.windy) return false;
    for (int c = f; c < f + kCells; ++c) if (std::abs(m_W[c]) > kSleepSpeed) return false;
    for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i) {
        const int a = f + j * kT + i, l = lb + j * (kT - 1) + i;
        if (linkMoving(m_h[a], m_h[a + 1], m_bed[a], m_bed[a + 1], m_iq[l], m_iw[l])) return false;
    }
    for (int m = 0; m < kLX; ++m) {
        const int a = f + m, l = lb + kLX + m;
        if (linkMoving(m_h[a], m_h[a + kT], m_bed[a], m_bed[a + kT], m_iq[l], m_iw[l])) return false;
    }
    for (int l : T.border) {
        const Link& L = m_blinks[l];
        if (linkMoving(m_h[L.a], m_h[L.b], m_bed[L.a], m_bed[L.b], L.q, L.width)) return false;
    }
    return true;
}

int WaterColumns::sleepQuietTiles() {
    syncStep();
    relink();
    int n = 0;
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        Tile& T = m_tiles[t];
        if (!T.alive || !T.awake || !tileQuiet(t)) continue;
        T.awake = false; T.quietS = 0.0; T.awakeS = 0.0;
        std::fill(m_iq.begin() + (size_t)t * kLIn, m_iq.begin() + (size_t)(t + 1) * kLIn, 0.0);
        clearAir(t);
        ++n;
    }
    return n;
}

double WaterColumns::settle() {
    syncStep();
    relink();
    if (!std::isfinite(m_seaLevel)) return 0.0;
    const size_t n = m_h.size();
    // Vecinas de borde por celda (las interiores salen del índice).
    std::unordered_map<int, std::vector<int>> across;
    for (const Link& L : m_blinks) if (L.a >= 0) { across[L.a].push_back(L.b); across[L.b].push_back(L.a); }
    // spill[c] = la cota más baja a la que el agua de c llega al mar: el máximo del lecho a lo largo
    // del mejor camino. Semillas: el depósito, a la marea.
    std::vector<double> spill(n, std::numeric_limits<double>::infinity());
    using Item = std::pair<double, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    for (const Tile& T : m_tiles) {
        if (!T.alive || !T.hasOcean) continue;
        for (int c = T.first; c < T.first + kCells; ++c)
            if (m_ocean[c]) { spill[c] = std::max(m_seaLevel, m_bed[c]); pq.push({ spill[c], c }); }
    }
    auto visit = [&](double lc, int nb) {
        if (!m_tiles[nb / kCells].alive) return;
        const double l = std::max(lc, m_bed[nb]);
        if (l < spill[nb]) { spill[nb] = l; pq.push({ l, nb }); }
    };
    while (!pq.empty()) {
        const auto [lc, c] = pq.top(); pq.pop();
        if (lc > spill[c]) continue;
        const int i = (c % kCells) % kT, j = (c % kCells) / kT;
        if (i > 0)      visit(lc, c - 1);
        if (i < kT - 1) visit(lc, c + 1);
        if (j > 0)      visit(lc, c - kT);
        if (j < kT - 1) visit(lc, c + kT);
        if (i == 0 || j == 0 || i == kT - 1 || j == kT - 1) {
            auto it = across.find(c);
            if (it != across.end()) for (int nb : it->second) visit(lc, nb);
        }
    }
    const double v0 = totalVolume();
    // 1. Lo que quede por encima de su desagüe, fuera.
    for (const Tile& T : m_tiles) {
        if (!T.alive) continue;
        for (int c = T.first; c < T.first + kCells; ++c) {
            if (m_ocean[c] || !std::isfinite(spill[c]) || m_h[c] <= 0.0) continue;
            m_h[c] = std::min(m_h[c], std::max(0.0, spill[c] - m_bed[c]));
        }
    }
    // 2. CADA MASA DE AGUA, PLANA. Dentro de una cuenca cerrada el borde no recorta nada, pero el mapa
    //    fino de lagos sobre el lecho grueso deja la lámina torcida (medido: 232 m entre dos celdas del
    //    mismo lago a 1 300 m). En reposo, el agua conectada está a UNA cota: la más baja que tenga.
    //    De la más baja a la más alta: cada masa inunda lo que tiene por debajo de su cota (y se traga
    //    las masas que toca, que bajan a ella); lo que queda por encima, seco.
    std::vector<std::pair<double, int>> wet;   // (cota, celda) de las mojadas libres
    for (const Tile& T : m_tiles) {
        if (!T.alive || !T.hasOcean) continue;
        for (int c = T.first; c < T.first + kCells; ++c) if (m_ocean[c]) m_h[c] = std::max(0.0, m_seaLevel - m_bed[c]);
    }
    for (const Tile& T : m_tiles) {
        if (!T.alive) continue;
        for (int c = T.first; c < T.first + kCells; ++c)
            if (m_h[c] > kDryM) wet.push_back({ m_ocean[c] ? m_seaLevel : m_bed[c] + m_h[c], c });
    }
    std::sort(wet.begin(), wet.end());
    std::vector<char> done(n, 0);
    std::vector<int> stack;
    auto neighbours = [&](int c, auto&& fn) {
        const int i = (c % kCells) % kT, j = (c % kCells) / kT;
        if (i > 0)      fn(c - 1);
        if (i < kT - 1) fn(c + 1);
        if (j > 0)      fn(c - kT);
        if (j < kT - 1) fn(c + kT);
        if (i == 0 || j == 0 || i == kT - 1 || j == kT - 1) {
            auto it = across.find(c);
            if (it != across.end()) for (int nb : it->second) fn(nb);
        }
    };
    // ⚠️ EN DOS PASADAS: primero se RECORRE la región que la masa inundaría a su cota (sin escribir), y se
    // apunta la cota más baja de las masas ya puestas que toca; luego se pone a la menor de las dos. Antes
    // se inundaba al vuelo: una masa alta que se extendía por celdas SECAS hasta pegarse a una más baja
    // (de la misma cuenca) se quedaba a su cota — medido (`columns_settle_mountains`, y en el juego tras el
    // reposo): 243 m de desnivel entre dos celdas mojadas vecinas, 92 de 96 teselas sin dormirse nunca.
    // En reposo el agua conectada está a UNA cota, la más baja: lo que sobra por encima era agua colgada.
    std::vector<int> region;
    for (const auto& [L0, seed] : wet) {
        if (done[seed]) continue;
        double L = L0;
        region.assign(1, seed); done[seed] = 1;
        stack.assign(1, seed);
        while (!stack.empty()) {
            const int c = stack.back(); stack.pop_back();
            neighbours(c, [&](int nb) {
                if (!m_tiles[nb / kCells].alive) return;
                if (done[nb]) {
                    // Una masa YA PUESTA (más baja: van en orden) que se toca: esta baja a ella. Y una
                    // celda ya puesta SECA y más baja (la secó una masa anterior): por ahí se iría el
                    // agua, así que no puede quedar por encima de su lecho.
                    if (m_bed[nb] < L0)
                        L = std::min(L, m_h[nb] > kDryM ? (m_ocean[nb] ? m_seaLevel : m_bed[nb] + m_h[nb]) : m_bed[nb]);
                    return;
                }
                // Se inunda lo que queda por debajo de la cota; una celda MOJADA que se toca baja a
                // ella aunque su lecho quede por encima (se seca: era agua colgada).
                if (m_bed[nb] < L0) { done[nb] = 1; region.push_back(nb); stack.push_back(nb); }
                else if (m_h[nb] > kDryM && !m_ocean[nb]) { done[nb] = 1; m_h[nb] = 0.0; }
            });
        }
        for (int c : region) if (!m_ocean[c]) m_h[c] = std::max(0.0, L - m_bed[c]);
    }
    for (int t = 0; t < (int)m_tiles.size(); ++t) if (m_tiles[t].alive) wakeTile(t);
    return v0 - totalVolume();
}

void WaterColumns::editBed(const glm::dvec3& dirIn, double radiusM) {
    syncStep();
    relink();
    const glm::dvec3 dir = glm::normalize(dirIn);
    const double ang = radiusM / m_R;
    std::vector<int> toWake;
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        const Tile& T = m_tiles[t];
        if (!T.alive) continue;
        // Descarte por tesela: su centro y su semidiagonal.
        const glm::dvec3 tc = cellDir(T.key, kTile * 0.5, kTile * 0.5);
        const double half = glm::length(cellDir(T.key, 0, 0) - tc);
        if (glm::length(tc - dir) > ang + half) continue;
        bool touched = false;
        for (int c = T.first; c < T.first + kCells; ++c)
            if (glm::length(m_dir[c] - dir) <= ang + 0.5 * m_cellM[c] / m_R) {
                m_bed[c] = m_bedFn ? m_bedFn(m_dir[c], m_cellM[c]) : m_bed[c];
                ++m_geoEpoch;
                m_ocean[c] = std::isfinite(m_seaLevel) && m_bed[c] < m_seaBelowBed;
                touched = true;
            }
        if (touched) toWake.push_back(t);
    }
    for (int t : toWake) refreshCoastal(t);
    for (int t : toWake) wakeAround(t);
}

double WaterColumns::surfaceAt(const glm::dvec3& dir) const {
    int c = -1;
    if (locate(dir, &c) < 0 || m_h[c] < kDryM) return kNaN;
    return m_bed[c] + m_h[c];
}

double WaterColumns::depthAt(const glm::dvec3& dir) const {
    int c = -1;
    if (locate(dir, &c) < 0) return 0.0;
    return m_h[c];
}

double WaterColumns::frictionFloorAt(const glm::dvec3& dir, double* meanSpeed) const {
    int c = -1;
    if (locate(dir, &c) < 0) { if (meanSpeed) *meanSpeed = 0.0; return 0.0; }
    if (meanSpeed) *meanSpeed = glm::length(m_uBar[c]);
    return m_uFloor[c];
}

double WaterColumns::cellSizeAt(const glm::dvec3& dir) const {
    int c = -1;
    if (locate(dir, &c) < 0) return 0.0;
    return m_cellM[c];
}

double WaterColumns::cellSizeAt(const glm::dvec3& dir, double* depth) const {
    int c = -1;
    if (locate(dir, &c) < 0) { *depth = 0.0; return 0.0; }
    *depth = m_h[c];
    return m_cellM[c];
}

double WaterColumns::bedAt(const glm::dvec3& dir) const {
    int c = -1;
    if (locate(dir, &c) < 0) return kNaN;
    return m_bed[c];
}

double WaterColumns::perotArm(const Link& L, int c) const {
    // De la distancia entre centros, la parte que va del centro de `c` a la cara: entre celdas iguales
    // la mitad; entre una fina (s) y una gruesa (2s), s/2 y s (no 0,75s cada una: la fina contaba esa
    // cara un 50 % de más y su velocidad salía torcida, medido en `columns_velocity`).
    const double ca = m_cellM[L.a], cb = m_cellM[L.b];
    return (c == L.a ? ca : cb) / ((ca + cb) * (double)L.invD);
}

glm::dvec3 WaterColumns::velocityAt(const glm::dvec3& dir) const {
    // La velocidad de UNA celda en el momento (el scratch `m_u` solo está al día en las teselas que
    // advectan; de las lentas, solo su borde). Cada cara da la velocidad a lo largo de SU dirección,
    // q = (u·n)·h_cara·ancho; la celda es la u que mejor las cumple todas (mínimos cuadrados, pesos
    // h_cara·ancho·brazo): u = M⁻¹·Σ n·q·brazo, M = Σ n nᵀ·h_cara·ancho·brazo. En una celda regular
    // M = A·h (es Perot, lo de `advect`); junto a un cambio de nivel la dirección de la tubería va de
    // centro a centro, torcida, y Perot daba una corriente lateral que no hay (31 %, `columns_velocity`).
    int c = -1;
    const int t = locate(dir, &c);
    if (t < 0 || !(m_h[c] > kDryM)) return glm::dvec3(0.0);
    return cellVelocity(t, c) + m_dir[c] * m_W[c];
}

glm::dvec3 WaterColumns::cellVelocity(int t, int c, bool fast) const {
    if (!(m_h[c] > kDryM)) return glm::dvec3(0.0);
    const Tile& T = m_tiles[t];
    {
        // `fast` (el remuestreo de `split`/`merge`): DENTRO de la tesela (sin caras de borde) y con las cuatro vecinas mojadas: Perot, u = Σ n·q·(d/2) / (A·h) (lo
        // de `advect`), que es lo mismo que el ajuste salvo por el calado de cara; ~10× más barato (`split`/`merge`).
        const int li0 = c - T.first, i0 = li0 % kT, j0 = li0 / kT;
        if (fast && i0 > 0 && j0 > 0 && i0 + 1 < kT && j0 + 1 < kT && m_h[c - 1] > kDryM && m_h[c + 1] > kDryM
            && m_h[c - kT] > kDryM && m_h[c + kT] > kDryM) {
            const int lb0 = t * kLIn;
            glm::dvec3 m(0.0);
            auto f = [&](int l) { m += glm::dvec3(m_in[l]) * (m_iq[l] * (double)m_ihalfD[l]); };
            f(lb0 + j0 * (kT - 1) + i0); f(lb0 + j0 * (kT - 1) + i0 - 1);
            f(lb0 + kLX + j0 * kT + i0); f(lb0 + kLX + (j0 - 1) * kT + i0);
            m *= m_invA[c] / m_h[c];
            return m - m_dir[c] * glm::dot(m, m_dir[c]);
        }
    }
    const int lb = t * kLIn, li = c - T.first, i = li % kT, j = li / kT;
    glm::dvec3 b(0.0);
    glm::dmat3 M(0.0);
    auto add = [&](const glm::dvec3& n, double q, double w, double arm, int nb) {
        const double hf = m_h[nb] > kDryM ? 0.5 * (m_h[c] + m_h[nb]) : m_h[c];
        b += n * (q * arm);
        M += glm::outerProduct(n, n) * (hf * w * arm);
    };
    auto face = [&](int l, int nb) { add(glm::dvec3(m_in[l]), m_iq[l], (double)m_iw[l], (double)m_ihalfD[l], nb); };
    if (i + 1 < kT) face(lb + j * (kT - 1) + i, c + 1);
    if (i > 0)      face(lb + j * (kT - 1) + i - 1, c - 1);
    if (j + 1 < kT) face(lb + kLX + j * kT + i, c + kT);
    if (j > 0)      face(lb + kLX + (j - 1) * kT + i, c - kT);
    for (int l : T.border) {
        const Link& L = m_blinks[l];
        if (!std::isfinite(L.q)) continue;   // por poner (`seedFluxes`): no cuenta
        if (L.a == c || L.b == c) add(glm::dvec3(L.n), L.q, (double)L.width, perotArm(L, c), L.a == c ? L.b : L.a);
    }
    // M solo vive en el plano tangente: la radial se fija a 0 (y sin caras mojadas, nada).
    const glm::dvec3 up = m_dir[c];
    const double tr = M[0][0] + M[1][1] + M[2][2];
    if (!(tr > 0.0)) return glm::dvec3(0.0);
    M += glm::outerProduct(up, up) * tr;
    return glm::inverse(M) * b;
}

void WaterColumns::seedFluxes(const int* nt, int n, const std::vector<glm::dvec3>& u) {
    // La velocidad de una celda: de las nuevas, la remuestreada; de una vieja vecina, la de sus caras (ya enlazada:
    // su tubería con la nueva aún va a 0, así que esa cara no cuenta en su ajuste más que con peso; basta).
    auto velOf = [&](int cell) -> glm::dvec3 {
        const int t = cell / kCells;
        for (int k = 0; k < n; ++k) if (nt[k] == t) return u[(size_t)k * kCells + (cell - m_tiles[t].first)];
        return cellVelocity(t, cell);
    };
    auto qOf = [&](int a, int b, const glm::dvec3& ua, const glm::dvec3& ub, const glm::dvec3& nrm, double w) {
        const bool wa = m_h[a] > kDryM, wb = m_h[b] > kDryM;
        if (!wa || !wb) return 0.0;   // el frente mojado/seco arranca quieto
        return glm::dot(0.5 * (ua + ub), nrm) * 0.5 * (m_h[a] + m_h[b]) * w;
    };
    for (int k = 0; k < n; ++k) {
        const int t = nt[k], f = m_tiles[t].first, lb = t * kLIn;
        const glm::dvec3* U = u.data() + (size_t)k * kCells;
        for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i) {
            const int l = lb + j * (kT - 1) + i, ca = j * kT + i;
            m_iq[l] = qOf(f + ca, f + ca + 1, U[ca], U[ca + 1], glm::dvec3(m_in[l]), (double)m_iw[l]);
        }
        for (int m = 0; m < kLX; ++m) {
            const int l = lb + kLX + m;
            m_iq[l] = qOf(f + m, f + m + kT, U[m], U[m + kT], glm::dvec3(m_in[l]), (double)m_iw[l]);
        }
    }
    // Las de borde: primero todas "por poner" (NaN: `cellVelocity` no las cuenta, o la vecina vieja saldría sesgada
    // hacia 0 a lo largo de ellas), luego se calculan todas y se escriben.
    std::vector<int> bl;
    for (int k = 0; k < n; ++k) for (int l : m_tiles[nt[k]].border) bl.push_back(l);
    std::sort(bl.begin(), bl.end());
    bl.erase(std::unique(bl.begin(), bl.end()), bl.end());
    for (int l : bl) m_blinks[l].q = kNaN;
    std::vector<double> qb(bl.size());
    for (size_t i = 0; i < bl.size(); ++i) {
        const Link& L = m_blinks[bl[i]];
        qb[i] = qOf(L.a, L.b, velOf(L.a), velOf(L.b), glm::dvec3(L.n), (double)L.width);
    }
    for (size_t i = 0; i < bl.size(); ++i) m_blinks[bl[i]].q = qb[i];
}

WaterColumns::Memory WaterColumns::memoryBytes() const {
    auto b = [](const auto& v) { return v.capacity() * sizeof(v[0]); };
    Memory m;
    m.state    = b(m_h) + b(m_iq) + b(m_W) + b(m_qnh) + b(m_hNh) + b(m_hNhT) + b(m_break) + b(m_aer) + b(m_uBar) + b(m_uFloor);
    m.geometry = b(m_bed) + b(m_area) + b(m_cellM) + b(m_dir) + b(m_manning) + b(m_ocean) + b(m_invA)
               + b(m_iw) + b(m_iwd) + b(m_iinvW) + b(m_iinvD) + b(m_in) + b(m_ihalfD);
    m.scratch  = b(m_out) + b(m_fac) + b(m_fric) + b(m_u) + b(m_acc) + b(m_grad) + b(m_air) + b(m_nhIdx);
    m.wind     = b(m_wind) + b(m_tau) + b(m_airP);
    m.solve    = b(m_nhCells) + b(m_nhLinks) + b(m_nhDiag) + b(m_nhRhs) + b(m_nhX) + b(m_nhR) + b(m_nhP)
               + b(m_nhV) + b(m_nhT) + b(m_nhY) + b(m_nhSh) + b(m_nhRowOff) + b(m_nhRowCol) + b(m_nhRowV)
               + b(m_nhPart) + b(m_nhFill);
    for (const auto& v : m_nhTileCells) m.solve += b(v);
    m.other    = b(m_tiles) + b(m_blinks) + b(m_freeLinks) + b(m_freeSlots) + m_index.size() * 32
               + b(m_scr) + b(m_scrFree) + b(m_scrNeed);
    for (const Tile& T : m_tiles) m.other += b(T.border);
    return m;
}

double WaterColumns::totalVolume() const {
    double v = 0.0;
    for (size_t c = 0; c < m_h.size(); ++c) v += m_h[c] * m_area[c];
    return v;
}

double WaterColumns::maxSpeed() const {
    double u = 0.0;
    auto one = [&](int a, int b, double q, float w) {
        const double h = std::max(m_h[a], m_h[b]);
        if (h > kDryM) u = std::max(u, std::abs(q) / ((double)w * h));
    };
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        if (!m_tiles[t].alive) continue;
        const int f = t * kCells, lb = t * kLIn;
        for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i)
            one(f + j * kT + i, f + j * kT + i + 1, m_iq[lb + j * (kT - 1) + i], m_iw[lb + j * (kT - 1) + i]);
        for (int m = 0; m < kLX; ++m) one(f + m, f + m + kT, m_iq[lb + kLX + m], m_iw[lb + kLX + m]);
    }
    for (const Link& L : m_blinks) if (L.a >= 0) one(L.a, L.b, L.q, L.width);
    return u;
}

void WaterColumns::addVolume(const glm::dvec3& dir, double m3) {
    syncStep();
    int c = -1;
    const int t = locate(dir, &c);
    if (t < 0) return;
    m_h[c] = std::max(0.0, m_h[c] + m3 / m_area[c]);
    wakeAround(t);
}

void WaterColumns::setFlow(const FlowFn& u) {
    syncStep();
    relink();
    // Q = (U·n)·calado de la cara·ancho, en el punto medio de la cara; la cara seca no lleva caudal.
    auto one = [&](int a, int b, float w, const glm::vec3& n, double& q) {
        const double hf = (m_h[a] > kDryM && m_h[b] > kDryM) ? 0.5 * (m_h[a] + m_h[b]) : 0.0;
        q = hf > 0.0 ? glm::dot(u(glm::normalize(m_dir[a] + m_dir[b])), glm::dvec3(n)) * hf * (double)w : 0.0;
    };
    for (int t = 0; t < (int)m_tiles.size(); ++t) {
        if (!m_tiles[t].alive) continue;
        const int f = t * kCells, lb = t * kLIn;
        for (int j = 0; j < kT; ++j) for (int i = 0; i + 1 < kT; ++i) {
            const int l = lb + j * (kT - 1) + i;
            one(f + j * kT + i, f + j * kT + i + 1, m_iw[l], m_in[l], m_iq[l]);
        }
        for (int m = 0; m < kLX; ++m) one(f + m, f + m + kT, m_iw[lb + kLX + m], m_in[lb + kLX + m], m_iq[lb + kLX + m]);
        std::fill(m_W.begin() + f, m_W.begin() + f + kCells, 0.0);
        std::fill(m_qnh.begin() + f, m_qnh.begin() + f + kCells, 0.0);
        markExt(t, kExtNh);
        wakeTile(t);
    }
    for (Link& L : m_blinks) if (L.a >= 0) one(L.a, L.b, L.width, L.n, L.q);
}

double WaterColumns::renderSurfaceAt(const glm::dvec3& dir) const {
    int c = -1;
    const int t = locate(dir, &c);
    if (t < 0) return kNaN;
    const int li = c - m_tiles[t].first;
    return cellRenderSurface(t, li % kTile, li / kTile);
}

double WaterColumns::cellRenderSurface(int t, int i, int j) const {
    const int f = m_tiles[t].first, c = f + j * kTile + i;
    if (m_h[c] >= kDryM) return m_bed[c] + m_h[c];
    // Seca: la cota del agua que toca (dentro de su tesela). La orilla exacta la pone el suelo de
    // quien dibuja, que es más fino que la celda: sin esto el agua acabaría en el borde de la celda.
    double best = -1e300;
    const int nb[4][2] = { {i - 1, j}, {i + 1, j}, {i, j - 1}, {i, j + 1} };
    for (const auto& o : nb) {
        if (o[0] < 0 || o[1] < 0 || o[0] >= kTile || o[1] >= kTile) continue;
        const int n = f + o[1] * kTile + o[0];
        if (m_h[n] >= kDryM) best = std::max(best, m_bed[n] + m_h[n]);
    }
    return best > -1e299 ? best : kNaN;
}

uint64_t WaterColumns::versionAt(const glm::dvec3& dir) const {
    const int t = locate(dir);
    return t < 0 ? 0 : m_tiles[t].version;
}

int WaterColumns::coverLeaf(const TileKey& k) const {
    TileKey a = k;
    for (int L = k.level; L >= 0; --L) {
        if (m_levelCount[L] > 0) {
            auto it = m_index.find(a.packed());
            if (it != m_index.end()) return it->second;
        }
        if (L == 0) break;
        a.level = (uint8_t)(L - 1); a.x >>= 1; a.y >>= 1;
    }
    return -1;
}

uint64_t WaterColumns::renderView(const TileKey& node, float* out, float drySentinel, float* cellOut, float* aerOut) const {
    uint64_t ver = 0;
    const int lt = coverLeaf(node);
    for (int jj = 0; jj < kView; ++jj) for (int ii = 0; ii < kView; ++ii) {
        const int i = ii - 1, j = jj - 1;      // celda del nodo (−1 y kTile: el anillo de fuera)
        double s = kNaN, cm = 0.0; float ae = 0.0f;
        if (lt >= 0 && i >= 0 && j >= 0 && i < kTile && j < kTile) {
            // RÁPIDO: una hoja cubre el nodo entero → su celda sale de los índices, sin buscar.
            const TileKey& lk = m_tiles[lt].key;
            const int sh = node.level - lk.level;
            const int gi = (int)((((uint64_t)node.x * kTile + (uint64_t)i) >> sh) - (uint64_t)lk.x * kTile);
            const int gj = (int)((((uint64_t)node.y * kTile + (uint64_t)j) >> sh) - (uint64_t)lk.y * kTile);
            s = cellRenderSurface(lt, gi, gj);
            cm = m_cellM[m_tiles[lt].first + gj * kTile + gi];
            ae = m_aer[m_tiles[lt].first + gj * kTile + gi];
            ver = std::max(ver, m_tiles[lt].version);
        } else {
            // El anillo (puede caer en otra tesela u otra cara) o un nodo más grueso que el agua.
            const glm::dvec3 d = glm::normalize(cellDir(node, ii - 0.5, jj - 0.5));
            int c = -1;
            const int t = locate(d, &c);
            if (t >= 0) {
                const int li = c - m_tiles[t].first;
                s = cellRenderSurface(t, li % kTile, li / kTile);
                cm = m_cellM[c]; ae = m_aer[c];
                ver = std::max(ver, m_tiles[t].version);
            }
        }
        out[jj * kView + ii] = std::isfinite(s) ? (float)s : drySentinel;
        if (cellOut) cellOut[jj * kView + ii] = (float)cm;
        if (aerOut) aerOut[jj * kView + ii] = ae;
    }
    return ver;
}

void WaterColumns::tileVersions(std::vector<std::pair<uint64_t, uint64_t>>& out) const {
    out.clear(); out.reserve(m_tiles.size());
    for (const Tile& t : m_tiles) if (t.alive) out.emplace_back(t.key.packed(), t.version);
}

double WaterColumns::tileMaxSurface(const TileKey& k, uint64_t* version) const {
    auto it = m_index.find(k.packed());
    if (it == m_index.end()) return kNaN;
    const Tile& T = m_tiles[it->second];
    if (version) *version = T.version;
    double m = -1e300;
    for (int c = T.first; c < T.first + kCells; ++c) if (m_h[c] >= kDryM) m = std::max(m, m_bed[c] + m_h[c]);
    return m > -1e299 ? m : kNaN;
}

std::vector<WaterColumns::AwakeReason> WaterColumns::whyAwake(double minAwakeS, int maxOut) const {
    std::vector<AwakeReason> out;
    auto score = [&](int a, int b, double q, float w, AwakeReason& r) {
        const double h = std::max(m_h[a], m_h[b]);
        if (h <= kDryM) return -1.0;
        const double u = std::abs(q) / ((double)w * h);
        const double Ha = m_bed[a] + m_h[a], Hb = m_bed[b] + m_h[b];
        const bool wa = m_h[a] > kDryM, wb = m_h[b] > kDryM;
        const double dH = (wa && wb) ? std::abs(Ha - Hb) : std::max(0.0, (wa ? Ha - Hb : Hb - Ha));
        const double sc = std::max(u / kSleepSpeed, dH / kSleepDH);
        r.u = u; r.dH = dH; r.ha = m_h[a]; r.hb = m_h[b]; r.ba = m_bed[a]; r.bb = m_bed[b];
        r.oceanA = m_ocean[a] != 0; r.oceanB = m_ocean[b] != 0;
        return sc;
    };
    for (int t = 0; t < (int)m_tiles.size() && (int)out.size() < maxOut; ++t) {
        const Tile& T = m_tiles[t];
        if (!T.alive || !T.awake || T.awakeS < minAwakeS) continue;
        AwakeReason best; best.key = T.key; best.awakeS = T.awakeS;
        double bestSc = -1.0;
        const int f = t * kCells, lb = t * kLIn;
        for (int l = 0; l < kLIn; ++l) {
            const int a = l < kLX ? f + (l / (kT - 1)) * kT + l % (kT - 1) : f + (l - kLX);
            const int b = l < kLX ? a + 1 : a + kT;
            AwakeReason r = best;
            const double sc = score(a, b, m_iq[lb + l], m_iw[lb + l], r);
            if (sc > bestSc) { bestSc = sc; best = r; best.border = false; }
        }
        for (int l : T.border) {
            const Link& L = m_blinks[l];
            AwakeReason r = best;
            const double sc = score(L.a, L.b, L.q, L.width, r);
            if (sc > bestSc) { bestSc = sc; best = r; best.border = true; }
        }
        out.push_back(best);
    }
    return out;
}

std::vector<WaterColumns::TileKey> WaterColumns::leaves() const {
    std::vector<TileKey> out; out.reserve(m_tiles.size());
    for (const Tile& t : m_tiles) if (t.alive) out.push_back(t.key);
    return out;
}

} // namespace Haruka::Physics::Fluid
