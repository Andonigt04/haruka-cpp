#include "Haruka/World/Settlement/SettlementLayout.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <set>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Haruka::World::Settlement {

namespace {

constexpr double kDeg = 3.14159265358979323846 / 180.0;

glm::dvec3 vec3Of(const nlohmann::json& j, const glm::dvec3& def = glm::dvec3(0.0)) {
    if (!j.is_array() || j.size() < 2) return def;
    return glm::dvec3(j[0].get<double>(), j[1].get<double>(), j.size() > 2 ? j[2].get<double>() : 0.0);
}

/// Paso EXACTO por el círculo máximo desde `a` (unitario) con el desplazamiento (e, n) metros sobre su
/// plano tangente (E, N).
glm::dvec3 greatCircle(const glm::dvec3& a, const glm::dvec3& E, const glm::dvec3& N, double e, double n, double R) {
    const double d = std::sqrt(e * e + n * n);
    if (d < 1e-9) return a;
    const double t = d / R;
    return glm::normalize(a * std::cos(t) + (E * (e / d) + N * (n / d)) * std::sin(t));
}

double signedArea(const std::vector<glm::dvec2>& p) {
    double s = 0.0;
    for (size_t i = 0; i < p.size(); ++i) {
        const glm::dvec2& a = p[i], & b = p[(i + 1) % p.size()];
        s += a.x * b.y - b.x * a.y;
    }
    return 0.5 * s;
}

} // namespace

glm::dvec3 dirFromLatLon(double latDeg, double gameLonDeg) {
    const double la = latDeg * kDeg, lo = gameLonDeg * kDeg;
    return glm::dvec3(std::cos(la) * std::cos(lo), std::sin(la), std::cos(la) * std::sin(lo));
}

glm::dvec3 planToDir(const Data& d, double x, double y) {
    const glm::dvec3 A = dirFromLatLon(d.latDeg, -d.lonDegSeen);
    glm::dvec3 EA, NA; Terrain::tangentFrame(A, EA, NA);
    const double h = d.headingDeg * kDeg, S = d.scale;
    return greatCircle(A, EA, NA, S * (x * std::cos(h) - y * std::sin(h)), S * (x * std::sin(h) + y * std::cos(h)), d.radiusM);
}

bool parseSettlement(const std::string& text, const std::string& dir, Data& out, std::string& error) {
    nlohmann::json j;
    try { j = nlohmann::json::parse(text); }
    catch (const std::exception& e) { error = std::string("JSON: ") + e.what(); return false; }
    if (j.value("format", std::string()) != "haruka-settlement") { error = "no es un 'haruka-settlement'"; return false; }
    if (j.value("version", 0) != 1) { error = "version no soportada"; return false; }
    out = Data{};
    out.name = j.value("name", std::string());
    out.dir = dir;
    if (!j.contains("geo")) { error = "sin 'geo': el plano no esta georreferenciado"; return false; }
    const auto& g = j["geo"];
    out.latDeg = g.value("latDeg", 0.0);
    out.lonDegSeen = g.value("lonDeg", 0.0);
    out.headingDeg = g.value("headingDeg", 0.0);
    out.scale = g.value("scale", 1.0);
    out.radiusM = g.value("radiusM", 0.0);
    const std::filesystem::path base(dir);
    for (const auto& m : j.value("models", nlohmann::json::array())) {
        ModelDef md;
        md.name = m.value("name", std::string());
        for (const auto& l : m.value("lods", nlohmann::json::array())) {
            md.lodFiles.push_back((base / l.value("file", std::string())).lexically_normal().string());
            md.lodDetail.push_back(l.value("detail", 0));
        }
        // `collision` es el DETALLE de la malla de colisión; se guarda como índice en la lista.
        const int cd = m.value("collision", -1);
        for (size_t k = 0; k < md.lodDetail.size(); ++k) if (md.lodDetail[k] == cd) md.collisionLod = (int)k;
        if (md.collisionLod < 0 && !md.lodFiles.empty()) md.collisionLod = (int)md.lodFiles.size() - 1;
        if (m.contains("bounds")) {
            md.bmin = vec3Of(m["bounds"].value("min", nlohmann::json::array()));
            md.bmax = vec3Of(m["bounds"].value("max", nlohmann::json::array()));
        }
        for (const auto& p : m.value("footprint", nlohmann::json::array()))
            if (p.is_array() && p.size() >= 2) md.footprint.emplace_back(p[0].get<double>(), p[1].get<double>());
        if (signedArea(md.footprint) < 0.0) std::reverse(md.footprint.begin(), md.footprint.end());
        out.models.push_back(std::move(md));
    }
    for (const auto& p : j.value("placements", nlohmann::json::array())) {
        PlacementDef pd;
        pd.model = p.value("model", -1);
        pd.parent = p.value("parent", -1);
        pd.pos = vec3Of(p.value("position", nlohmann::json::array()));
        pd.rotDeg = p.value("rotationDeg", 0.0);
        pd.scale = p.value("scale", 1.0);
        if (auto jt = p.find("joint"); jt != p.end() && jt->is_object() && jt->value("type", std::string()) == "hinge") {
            pd.joint.hinge = true;
            pd.joint.pivot = vec3Of(jt->value("pivot", nlohmann::json::array()));
            pd.joint.axis = vec3Of(jt->value("axis", nlohmann::json::array({ 0.0, 0.0, 1.0 })));
            if (glm::length(pd.joint.axis) < 1e-9) pd.joint.axis = { 0.0, 0.0, 1.0 };
            pd.joint.axis = glm::normalize(pd.joint.axis);
            const auto lim = jt->value("limitsDeg", nlohmann::json::array({ 0.0, 90.0 }));
            if (lim.is_array() && lim.size() >= 2) pd.joint.limitsDeg = { lim[0].get<double>(), lim[1].get<double>() };
        }
        if (pd.model < 0 || pd.model >= (int)out.models.size()) { error = "colocacion con modelo fuera de rango"; return false; }
        out.placements.push_back(pd);
    }
    for (const PlacementDef& p : out.placements)
        if (p.parent >= (int)out.placements.size()) { error = "colocacion con padre fuera de rango"; return false; }
    return true;
}

bool loadSettlement(const std::string& dir, Data& out, std::string& error) {
    std::ifstream f(std::filesystem::path(dir) / "settlement.json");
    if (!f) { error = "no puedo abrir " + dir + "/settlement.json"; return false; }
    std::stringstream ss; ss << f.rdbuf();
    return parseSettlement(ss.str(), dir, out, error);
}

Layout layoutSettlement(const Data& d, double R, const std::function<double(const glm::dvec3&)>& groundH,
                        const GroundRules& rules) {
    Layout L;
    const size_t n = d.placements.size();
    L.placed.resize(n);
    const glm::dvec3 A = dirFromLatLon(d.latDeg, -d.lonDegSeen);
    glm::dvec3 EA, NA; Terrain::tangentFrame(A, EA, NA);
    const double h = d.headingDeg * kDeg, S = d.scale;
    // Del plano al MAPA (metros este, norte desde el ancla).
    auto toMap = [&](double x, double y) { return glm::dvec2(S * (x * std::cos(h) - y * std::sin(h)),
                                                             S * (x * std::sin(h) + y * std::cos(h))); };
    // Ejes glTF girados `a` (desde el este hacia el norte) en el marco (E, N, U): X = este girado,
    // Y = arriba, Z = −(norte girado) — dextrógiro como glTF.
    auto rotOf = [](double a, const glm::dvec3& E, const glm::dvec3& N, const glm::dvec3& U) {
        const glm::dvec3 X = E * std::cos(a) + N * std::sin(a);
        const glm::dvec3 Yp = -E * std::sin(a) + N * std::cos(a);   // el +y del plano (norte girado)
        return glm::dmat3(X, U, -Yp);
    };
    auto radiusOf = [&](const ModelDef& m) {
        double r = 0.0;
        for (int k = 0; k < 8; ++k) {
            const glm::dvec3 c((k & 1) ? m.bmax.x : m.bmin.x, (k & 2) ? m.bmax.y : m.bmin.y, (k & 4) ? m.bmax.z : m.bmin.z);
            r = std::max(r, glm::length(c));
        }
        return r;
    };

    // ── LA TERRAZA ───────────────────────────────────────────────────────────────────────────────
    // Casillas de `terraceCellM` (en el plano tangente del ancla) que tocan algún edificio (su esfera
    // + una casilla: las calles entre ellos). Las que están ENTERAS por debajo de `terraceM` se rellenan
    // hasta ella; las que suben por encima no se tocan (ahí manda la regla de cada edificio). Solo donde
    // hay edificios: el golfo y lo que no es ciudad siguen como están.
    std::function<double(const glm::dvec3&)> ground = groundH;
    Terrain::TerrainPads terrace;
    if (rules.terraceM > 0.0 && rules.terraceCellM > 0.0) {
        const double cell = rules.terraceCellM;
        std::set<std::pair<long, long>> cells;
        for (size_t i = 0; i < n; ++i) {
            const PlacementDef& p = d.placements[i];
            if (p.parent < 0 || d.placements[(size_t)p.parent].parent >= 0) continue;   // solo los que pisan suelo
            const glm::dvec2 mp = toMap(p.pos.x, p.pos.y);
            const double r = radiusOf(d.models[(size_t)p.model]) * S * p.scale + cell;
            for (long cy = (long)std::floor((mp.y - r) / cell); cy <= (long)std::floor((mp.y + r) / cell); ++cy)
                for (long cx = (long)std::floor((mp.x - r) / cell); cx <= (long)std::floor((mp.x + r) / cell); ++cx)
                    cells.insert({ cx, cy });
        }
        std::vector<Terrain::TerrainPad> tp;
        const double half = 0.5 * cell + 1.0;   // solapadas: sin rendijas entre casillas
        for (const auto& [cx, cy] : cells) {
            const double x0 = (double)cx * cell, y0 = (double)cy * cell;
            double hi = -1e30;
            for (int sy = 0; sy <= 4 && hi < rules.terraceM; ++sy)
                for (int sx = 0; sx <= 4 && hi < rules.terraceM; ++sx)
                    hi = std::max(hi, groundH(greatCircle(A, EA, NA, x0 + cell * sx / 4.0, y0 + cell * sy / 4.0, R)));
            if (hi >= rules.terraceM) continue;
            Terrain::TerrainPad pad;
            pad.center = greatCircle(A, EA, NA, x0 + 0.5 * cell, y0 + 0.5 * cell, R);
            Terrain::tangentFrame(pad.center, pad.east, pad.north);
            pad.count = 4;
            pad.poly[0] = { -half, -half }; pad.poly[1] = { half, -half }; pad.poly[2] = { half, half }; pad.poly[3] = { -half, half };
            pad.heightM = rules.terraceM;
            pad.marginM = std::max(rules.minMarginM, rules.slopeRun * rules.terraceM);   // el talud del terraplén
            tp.push_back(pad);
        }
        L.terraceCells = (int)tp.size();
        if (!tp.empty()) {
            L.pads = tp;
            terrace.setRadius(R);
            terrace.addGroup(std::move(tp));
            ground = [&groundH, &terrace, R](const glm::dvec3& dir) {
                return (double)terrace.apply(dir, R, (float)groundH(dir));
            };
        }
    }

    std::vector<char> done(n, 0);
    std::function<void(size_t)> place = [&](size_t i) {
        if (done[i]) return;
        done[i] = 1;
        const PlacementDef& p = d.placements[i];
        const ModelDef& m = d.models[(size_t)p.model];
        Placed& q = L.placed[i];
        q.model = p.model; q.parent = p.parent;
        q.scale = S * p.scale;
        q.radiusM = radiusOf(m) * q.scale;
        const double a = h + p.rotDeg * kDeg;
        const glm::dvec2 mp = toMap(p.pos.x, p.pos.y);

        const bool root = p.parent < 0;
        const bool onGround = !root && d.placements[(size_t)p.parent].parent < 0;
        if (root || onGround) {
            const glm::dvec3 dir = greatCircle(A, EA, NA, mp.x, mp.y, R);
            q.up = dir;
            Terrain::tangentFrame(dir, q.east, q.north);
            q.rot = rotOf(a, q.east, q.north, q.up);
            q.site = root;
            q.onGround = onGround;
            if (root) { q.groundM = 0.0; q.origin = dir * R; return; }

            // ── EL SUELO: terreno bajo la huella ────────────────────────────────────────────────
            std::vector<glm::dvec2> hull = m.footprint;
            if (hull.size() < 3) hull = { { m.bmin.x, m.bmin.y }, { m.bmax.x, m.bmin.y }, { m.bmax.x, m.bmax.y }, { m.bmin.x, m.bmax.y } };
            if (hull.size() > (size_t)Terrain::TerrainPad::kMaxVerts)   // la plataforma admite 8 lados: la caja
                hull = { { m.bmin.x, m.bmin.y }, { m.bmax.x, m.bmin.y }, { m.bmax.x, m.bmax.y }, { m.bmin.x, m.bmax.y } };
            // Huella → plano tangente del edificio (girada y escalada).
            auto local = [&](const glm::dvec2& v) {
                return glm::dvec2(q.scale * (v.x * std::cos(a) - v.y * std::sin(a)),
                                  q.scale * (v.x * std::sin(a) + v.y * std::cos(a)));
            };
            std::vector<glm::dvec2> poly;
            for (const glm::dvec2& v : hull) poly.push_back(local(v));
            glm::dvec2 c(0.0);
            for (const glm::dvec2& v : poly) c += v;
            c /= (double)poly.size();
            std::vector<glm::dvec2> samples = { c };
            for (size_t k = 0; k < poly.size(); ++k) {
                const glm::dvec2 v = poly[k], w = poly[(k + 1) % poly.size()];
                samples.push_back(v);
                samples.push_back(0.5 * (v + w));
                samples.push_back(0.5 * (v + c));
            }
            std::vector<double> hs;
            for (const glm::dvec2& s : samples) hs.push_back(ground(greatCircle(dir, q.east, q.north, s.x, s.y, R)));
            std::vector<double> sorted = hs;
            std::sort(sorted.begin(), sorted.end());
            const double lo = sorted.front(), hi = sorted.back(), med = sorted[sorted.size() / 2];
            const double spread = hi - lo;

            double H;
            if (spread <= rules.flatMaxSpreadM && med >= rules.minAboveSeaM) {
                H = med;
                Terrain::TerrainPad pad;
                pad.center = dir; pad.east = q.east; pad.north = q.north;
                pad.count = (int)poly.size();
                for (size_t k = 0; k < poly.size(); ++k) pad.poly[k] = poly[k];
                pad.heightM = H;
                pad.marginM = std::max(rules.minMarginM, rules.slopeRun * spread + 2.0);
                L.pads.push_back(pad);
                ++L.flattened;
            } else {
                H = std::max(hi, rules.minAboveSeaM);
                q.foundation = true;
                ++L.founded;
                // Zócalo: la caja de la huella (ejes del modelo), de H hasta 1 m bajo lo más bajo.
                const double bottom = std::min(lo, H) - rules.plinthBelowM;
                Plinth pl;
                const glm::dvec2 cc = local(glm::dvec2(0.5 * (m.bmin.x + m.bmax.x), 0.5 * (m.bmin.y + m.bmax.y)));
                const double mid = 0.5 * (H + bottom);
                pl.rot = q.rot;
                pl.half = glm::dvec3(0.5 * q.scale * (m.bmax.x - m.bmin.x), 0.5 * (H - bottom), 0.5 * q.scale * (m.bmax.y - m.bmin.y));
                pl.center = dir * (R + mid) + q.east * cc.x + q.north * cc.y;
                L.plinths.push_back(pl);
            }
            q.groundM = H + S * p.pos.z;
            q.origin = dir * (R + q.groundM);
            return;
        }

        // ── HIJO DE UN EDIFICIO: rígido con su padre ────────────────────────────────────────────
        place((size_t)p.parent);
        const Placed& P = L.placed[(size_t)p.parent];
        const PlacementDef& pp = d.placements[(size_t)p.parent];
        const glm::dvec2 dm = mp - toMap(pp.pos.x, pp.pos.y);
        const double dz = S * (p.pos.z - pp.pos.z);
        q.east = P.east; q.north = P.north; q.up = P.up;
        q.rot = rotOf(a, q.east, q.north, q.up);
        q.origin = P.origin + q.east * dm.x + q.north * dm.y + q.up * dz;
        q.groundM = P.groundM + dz;
        q.foundation = false;
    };
    for (size_t i = 0; i < n; ++i) place(i);
    // Las ARTICULACIONES: del modelo (ejes del plano) al mundo. glTF: X = x, Y = z, Z = −y.
    auto toGltf = [](const glm::dvec3& v) { return glm::dvec3(v.x, v.z, -v.y); };
    for (size_t i = 0; i < n; ++i) {
        const JointDef& jd = d.placements[i].joint;
        if (!jd.hinge || L.placed[i].site) continue;
        Placed& q = L.placed[i];
        const ModelDef& m = d.models[(size_t)q.model];
        JointPlaced jp;
        jp.piece = i;
        jp.pivot = q.origin + q.rot * (toGltf(jd.pivot) * q.scale);
        jp.axis = glm::normalize(q.rot * toGltf(jd.axis));
        jp.limitsDeg = jd.limitsDeg;
        const glm::dvec3 a = toGltf(m.bmin), b = toGltf(m.bmax);
        jp.boxCenter = 0.5 * (a + b) * q.scale;
        jp.boxHalf = 0.5 * glm::abs(b - a) * q.scale;
        q.joint = (int)L.joints.size();
        L.joints.push_back(jp);
    }
    return L;
}

} // namespace Haruka::World::Settlement
