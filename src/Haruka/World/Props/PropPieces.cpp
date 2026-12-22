// Los trozos de lo que se rompe como cuerpos de la física (ver PropPieces.h).
#include "PropPieces.h"

#include <algorithm>
#include <cmath>

namespace Haruka::World::Props {

using namespace Haruka::World::Materials;

void woodBodyShape(const WoodPiece& w, glm::dvec3& c, std::vector<Physics::RigidBody::CollisionPrim>& prims,
                   glm::dvec3& halfExtents, double& radius) {
    c = woodCentroid(w);
    prims.clear();
    glm::dvec3 lo(1e300), hi(-1e300);
    radius = 0.0;
    for (const auto& s : w.segs) {
        Physics::RigidBody::CollisionPrim p;
        p.cylinder = true;
        p.a = s.at(s.t0) - c; p.b = s.at(s.t1) - c;
        p.r = s.radiusAt(s.t0); p.rB = s.radiusAt(s.t1);
        // Un extremo cortado en V no es un cono: el tramo entero va como casco de sus dos anillos, cada punto del
        // anillo llevado por su generatriz hasta la cara (es lineal en t: se resuelve exacto).
        glm::dvec3 nA, nB; double dA = 0.0, dB = 0.0;
        const bool vA = woodEndPlane(s, false, nA, dA), vB = woodEndPlane(s, true, nB, dB);
        if (vA || vB) {
            const glm::dvec3 ax = s.b - s.a, u = glm::normalize(ax);
            const glm::dvec3 e1 = glm::normalize(glm::cross(u, std::abs(u.x) < 0.6 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0)));
            const glm::dvec3 e2 = glm::cross(u, e1);
            // 24 generatrices por recurrencia de giro (sin sin/cos de libc: mismo resultado en cualquier máquina).
            constexpr int kN = 24;
            const double cs = 0.96592582628906829, sn = 0.25881904510252076;   // cos y sen de 15°
            double cx = 1.0, sy = 0.0;
            for (int k = 0; k < kN; ++k) {
                const glm::dvec3 rho = e1 * cx + e2 * sy;
                auto onLine = [&](double t) { return s.at(t) + rho * s.radiusAt(t); };
                double ta = s.t0, tb = s.t1;
                auto toFace = [&](const glm::dvec3& n, double d, double& tt, bool lower) {
                    // n·g(t) = d con g lineal en t: g(t) = g0 + (g1 − g0)·t
                    const glm::dvec3 g0 = onLine(0.0), g1 = onLine(1.0);
                    const double den = glm::dot(n, g1 - g0);
                    if (std::abs(den) < 1e-12) return;
                    const double tf = (d - glm::dot(n, g0)) / den;
                    tt = lower ? std::max(tt, std::min(tf, s.t1)) : std::min(tt, std::max(tf, s.t0));
                };
                if (vA) toFace(nA, dA, ta, true);
                if (vB) toFace(nB, dB, tb, false);
                if (tb < ta) tb = ta;
                p.hull.push_back(onLine(ta) - c);
                p.hull.push_back(onLine(tb) - c);
                const double nx = cx * cs - sy * sn; sy = cx * sn + sy * cs; cx = nx;
            }
        }
        prims.push_back(p);
        for (const glm::dvec3& e : { p.a, p.b }) {
            const double rr = std::max(p.r, p.rB);
            lo = glm::min(lo, e - glm::dvec3(rr)); hi = glm::max(hi, e + glm::dvec3(rr));
            radius = std::max(radius, glm::length(e) + rr);
        }
    }
    halfExtents = prims.empty() ? glm::dvec3(0.05) : glm::max(glm::abs(lo), glm::abs(hi));
}

void rockBodyShape(const ConvexPiece& r, glm::dvec3& c, std::vector<glm::dvec3>& points, glm::dvec3& halfExtents, double& radius) {
    c = convexCentroid(r);
    points.clear();
    halfExtents = glm::dvec3(0.0); radius = 0.0;
    for (const auto& v : convexVertices(r)) {
        points.push_back(v - c);
        halfExtents = glm::max(halfExtents, glm::abs(v - c));
        radius = std::max(radius, glm::length(v - c));
    }
}

uint32_t PieceSet::addPiece(Piece p, const glm::dvec3& origin, const glm::dquat& rot, const glm::dvec3& v,
                            const glm::dvec3& w, bool anchored) {
    if (!m_physics || !m_materials) return 0;
    const Material* mat = m_materials->get(p.material);
    if (!mat || mat->densityKgM3 <= 0.0) return 0;

    auto b = std::make_shared<Physics::RigidBody>();
    double vol = 0.0;
    if (p.kind == Piece::Kind::Wood) {
        woodBodyShape(p.wood, p.centroid, b->collisionPrims, b->halfExtents, b->radius);
        vol = woodVolumeM3(p.wood) - woodNotchedM3(p.wood);
        b->shape = Physics::RigidBody::Shape::Box;   // la envolvente; la forma de verdad son sus conos
    } else {
        rockBodyShape(p.rock, p.centroid, b->points, b->halfExtents, b->radius);
        vol = convexVolumeM3(p.rock);
        b->shape = Physics::RigidBody::Shape::Box;   // con `points`: su casco convexo
    }
    if (vol <= 0.0 || b->radius <= 0.0) return 0;
    p.massKg = vol * mat->densityKgM3;
    p.id = m_next++;
    b->name = "piece_" + std::to_string(p.id);
    b->mass = p.massKg;
    b->orientation = glm::normalize(rot);
    b->position = origin + b->orientation * p.centroid;
    b->velocity = v; b->angularVel = w;
    b->anchored = anchored;
    m_physics->addBody(b);
    p.body = b;
    m_pieces.push_back(std::move(p));
    return m_pieces.back().id;
}

uint32_t PieceSet::addWood(const WoodPiece& w, MaterialId mat, const glm::dvec3& origin, const glm::dquat& rot,
                           const glm::dvec3& v, const glm::dvec3& av, Look look) {
    Piece p; p.kind = Piece::Kind::Wood; p.material = mat; p.wood = w; p.prototype = look.prototype; p.meshScale = look.meshScale;
    return addPiece(std::move(p), origin, rot, v, av, w.rooted);
}

uint32_t PieceSet::addRock(const ConvexPiece& r, MaterialId mat, const glm::dvec3& origin, const glm::dquat& rot,
                           const glm::dvec3& v, const glm::dvec3& av, Look look, bool anchored) {
    Piece p; p.kind = Piece::Kind::Rock; p.material = mat; p.rock = r; p.prototype = look.prototype; p.meshScale = look.meshScale;
    return addPiece(std::move(p), origin, rot, v, av, anchored);
}

uint32_t PieceSet::nearest(const glm::dvec3& center, double radius, glm::dvec3& point, double& dist) const {
    uint32_t best = 0; dist = radius;
    for (const Piece& p : m_pieces) {
        if (!p.body) continue;
        const glm::dvec3 lc = p.toLocal(center);
        glm::dvec3 lp(0.0); double d = 1e300;
        if (p.kind == Piece::Kind::Wood) {
            for (const auto& s : p.wood.segs) {
                const glm::dvec3 ab = s.b - s.a;
                const double L2 = glm::dot(ab, ab);
                if (L2 <= 0.0) continue;
                const double t = std::clamp(glm::dot(lc - s.a, ab) / L2, s.t0, s.t1);
                const glm::dvec3 ax = s.at(t), u = ab / std::sqrt(L2);
                glm::dvec3 rad = (lc - ax) - u * glm::dot(lc - ax, u);
                const double rl = glm::length(rad);
                rad = rl > 1e-9 ? rad / rl : glm::normalize(glm::cross(u, std::abs(u.x) < 0.6 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0)));
                const glm::dvec3 q = ax + rad * s.radiusAt(t);
                const double dq = glm::length(lc - q);
                if (dq < d) { d = dq; lp = q; }
            }
        } else {
            // Al plano más saliente, unas pocas veces: queda sobre la superficie del sólido (o a milímetros en una arista).
            lp = lc;
            for (int it = 0; it < 4; ++it) {
                int worst = -1; double s = -1e300;
                for (int k = 0; k < (int)p.rock.planes.size(); ++k) {
                    const double v = glm::dot(glm::dvec3(p.rock.planes[(size_t)k]), lp) - p.rock.planes[(size_t)k].w;
                    if (v > s) { s = v; worst = k; }
                }
                if (worst < 0 || (it > 0 && s <= 1e-6)) break;
                lp -= glm::dvec3(p.rock.planes[(size_t)worst]) * s;   // dentro (s < 0): sale a la cara más cercana
            }
            d = glm::length(lc - lp);
        }
        if (d < dist) { dist = d; best = p.id; point = p.toWorld(lp); }
    }
    return best;
}

const Piece* PieceSet::find(uint32_t id) const {
    for (const auto& p : m_pieces) if (p.id == id) return &p;
    return nullptr;
}

void PieceSet::remove(uint32_t id) {
    for (size_t i = 0; i < m_pieces.size(); ++i) {
        if (m_pieces[i].id != id) continue;
        if (m_physics && m_pieces[i].body) m_physics->removeBody(m_pieces[i].body->name);
        m_pieces.erase(m_pieces.begin() + (long)i);
        return;
    }
}

void PieceSet::clear() {
    if (m_physics) for (const auto& p : m_pieces) if (p.body) m_physics->removeBody(p.body->name);
    m_pieces.clear();
}

PieceSet::HitOutcome PieceSet::hit(const glm::dvec3& point, const glm::dvec3& dir, double energyJ, const std::string& tool,
                                   uint32_t seed) {
    HitOutcome out;
    if (!m_materials) return out;

    // El trozo donde da: el de superficie más cercana al punto (madera: distancia a sus conos; roca: a sus caras).
    int best = -1; double bestGap = 0.10;
    for (int i = 0; i < (int)m_pieces.size(); ++i) {
        const Piece& p = m_pieces[(size_t)i];
        const glm::dvec3 lp = p.toLocal(point);
        double gap = 1e300;
        if (p.kind == Piece::Kind::Wood) {
            for (const auto& s : p.wood.segs) {
                const glm::dvec3 ab = s.b - s.a;
                const double t = std::clamp(glm::dot(lp - s.a, ab) / std::max(glm::dot(ab, ab), 1e-300), s.t0, s.t1);
                gap = std::min(gap, glm::length(s.at(t) - lp) - s.radiusAt(t));
            }
        } else {
            gap = -1e300;
            for (const auto& pl : p.rock.planes) gap = std::max(gap, glm::dot(glm::dvec3(pl), lp) - pl.w);
        }
        if (gap < bestGap) { bestGap = gap; best = i; }
    }
    if (best < 0) return out;

    Piece& p = m_pieces[(size_t)best];
    const Material* mat = m_materials->get(p.material);
    if (!mat) return out;
    Hit h;
    h.point = p.toLocal(point);
    h.dir = glm::normalize(glm::conjugate(p.body->orientation) * dir);
    h.energyJ = energyJ; h.tool = tool;
    out.piece = p.id;

    // Lo que hereda cada trozo nuevo: la velocidad que tenía su punto en el cuerpo roto.
    const glm::dvec3 v0 = p.body->velocity, w0 = p.body->angularVel, pos0 = p.body->position;
    const glm::dquat q0 = p.body->orientation;
    const glm::dvec3 origin = pos0 - q0 * p.centroid;   // el marco de la pieza en el mundo: los trozos lo comparten
    const MaterialId mid = p.material;
    const uint32_t oldId = p.id;
    const Look look{ p.prototype, p.meshScale };   // los trozos se dibujan con la malla de la que salieron
    auto velAt = [&](const glm::dvec3& localCom) { return v0 + glm::cross(w0, origin + q0 * localCom - pos0); };

    if (p.kind == Piece::Kind::Wood) {
        ChopResult r = chop(p.wood, h, *mat);
        if (!r.hit) return out;
        out.hit = true; out.removedM3 = r.removedM3;
        if (!r.severed) {   // la muesca le quita masa al cuerpo
            const double vol = woodVolumeM3(p.wood) - woodNotchedM3(p.wood);
            p.massKg = vol * mat->densityKgM3;
            p.body->mass = p.massKg;
            return out;
        }
        const bool wasRooted = p.wood.rooted;
        // Sin empujón: las caras del corte son las dos mitades de la V (`woodEndPlane`), así que lo de arriba apoya
        // solo en la bisagra, con su centro de masas hacia la boca, y vuelca hacia ella por su peso.
        remove(oldId);
        out.broke = true;
        if (!r.lower.segs.empty()) {
            const uint32_t id = addWood(r.lower, mid, origin, q0, wasRooted ? glm::dvec3(0.0) : velAt(woodCentroid(r.lower)), wasRooted ? glm::dvec3(0.0) : w0, look);
            if (id) out.created.push_back(id);
        }
        if (!r.upper.segs.empty()) {
            const uint32_t id = addWood(r.upper, mid, origin, q0, velAt(woodCentroid(r.upper)), w0, look);
            if (id) out.created.push_back(id);
        }
        return out;
    }

    StrikeResult r = strike(p.rock, h, *mat, seed);
    if (!r.hit) return out;
    out.hit = true; out.removedM3 = r.dustM3;
    if (r.pieces.size() == 1 && r.chips.empty()) {   // solo daño
        p.rock = r.pieces[0];
        return out;
    }
    remove(oldId);
    out.broke = true;
    for (const auto& q : r.pieces) {
        const uint32_t id = addRock(q, mid, origin, q0, velAt(convexCentroid(q)), w0, look);
        if (id) out.created.push_back(id);
    }
    // La lasca sale despedida hacia fuera del golpe (1 m/s): es lo que el golpe le arranca a la roca.
    for (const auto& q : r.chips) {
        const uint32_t id = addRock(q, mid, origin, q0, velAt(convexCentroid(q)) - glm::normalize(dir) * 1.0, w0, look);
        if (id) out.created.push_back(id);
    }
    return out;
}

} // namespace Haruka::World::Props
