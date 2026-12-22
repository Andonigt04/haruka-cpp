#pragma once
/**
 * @file PropPieces.h
 * @brief LOS TROZOS de lo que se rompe (World/Materials/Fracture.h) como CUERPOS de la física: caen, ruedan, se apoyan.
 *
 * Un trozo es una pieza de fractura (madera = conos enlazados, roca = sólido convexo) + su material + un cuerpo rígido.
 * La física es la única verdad de dónde está: el trozo solo guarda su geometría en SU marco y el desplazamiento de
 * ese marco al centro de masas, y el mundo de cualquier punto suyo sale de la pose del cuerpo.
 *
 *  · Madera: un cono truncado de Jolt por tramo (`CollisionPrim::rB`), masa = (volumen − lo que sacaron las muescas)·ρ.
 *  · Roca: el casco convexo de sus vértices (`RigidBody::points`), masa = volumen·ρ.
 *  · Plantado (el árbol vivo, el tocón): cuerpo anclado; lo demás, dinámico.
 *
 * Golpear (`hit`) busca el trozo donde da, le aplica la rotura con los números de la tabla y, si se rompe, cambia su
 * cuerpo por los de los trozos nuevos, con la velocidad que tenía cada punto. La masa se conserva.
 */
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "Haruka/Physics/PhysicsEngine.h"
#include "Haruka/World/Materials/Fracture.h"
#include "Haruka/World/Materials/MaterialTable.h"

namespace Haruka::World::Props {

struct Piece {
    enum class Kind { Wood, Rock };
    uint32_t id = 0;
    Kind     kind = Kind::Wood;
    Materials::MaterialId material = Materials::kNone;
    Materials::WoodPiece   wood;
    Materials::ConvexPiece rock;
    glm::dvec3 centroid{0.0};       ///< centro de masas en el marco del trozo: mundo = cuerpo.pos + cuerpo.rot·(x − centroid)
    double     massKg = 0.0;
    std::shared_ptr<Physics::RigidBody> body;
    /// De qué prototipo de prop salió (índice del registro de `PropSystem`; -1 = ninguno, no se dibuja) y con qué escala
    /// de instancia: su malla es la del prototipo así escalada (el marco del trozo), recortada por su rotura (PieceMesh.h).
    int        prototype = -1;
    glm::vec3  meshScale{1.0f};

    glm::dvec3 toWorld(const glm::dvec3& local) const { return body->position + body->orientation * (local - centroid); }
    glm::dvec3 toLocal(const glm::dvec3& world) const { return glm::conjugate(body->orientation) * (world - body->position) + centroid; }
};

/** @brief La forma física de una pieza de madera / de roca, en el marco de su centro de masas. Puras. */
void woodBodyShape(const Materials::WoodPiece& w, glm::dvec3& centroid, std::vector<Physics::RigidBody::CollisionPrim>& prims,
                   glm::dvec3& halfExtents, double& radius);
void rockBodyShape(const Materials::ConvexPiece& r, glm::dvec3& centroid, std::vector<glm::dvec3>& points,
                   glm::dvec3& halfExtents, double& radius);

/// Con qué malla se dibuja un trozo (ver `Piece::prototype`).
struct PieceLook { int prototype = -1; glm::vec3 meshScale{1.0f}; };

class PieceSet {
public:
    void setPhysics(Physics::PhysicsEngine* p) { m_physics = p; }
    void setMaterials(const Materials::MaterialTable* t) { m_materials = t; }
    const Materials::MaterialTable* materials() const { return m_materials; }

    /** @brief Un trozo cuyo marco está en `origin` con giro `rot`. Devuelve su id (0 = no se pudo: sin física, sin
     *  material o sin volumen). */
    using Look = PieceLook;
    uint32_t addWood(const Materials::WoodPiece& w, Materials::MaterialId mat, const glm::dvec3& origin, const glm::dquat& rot,
                     const glm::dvec3& velocity = glm::dvec3(0.0), const glm::dvec3& angularVel = glm::dvec3(0.0), Look look = {});
    /// `anchored`: una roca ENTERA sembrada se queda donde está (suele estar medio enterrada: suelta, el suelo la
    /// escupiría); sus trozos ya son libres.
    uint32_t addRock(const Materials::ConvexPiece& r, Materials::MaterialId mat, const glm::dvec3& origin, const glm::dquat& rot,
                     const glm::dvec3& velocity = glm::dvec3(0.0), const glm::dvec3& angularVel = glm::dvec3(0.0), Look look = {},
                     bool anchored = false);

    struct HitOutcome {
        bool     hit = false;           ///< dio en un trozo y la herramienta puede con su material
        bool     broke = false;         ///< se rompió: `piece` ya no existe y `created` son los nuevos
        uint32_t piece = 0;
        std::vector<uint32_t> created;
        double   removedM3 = 0.0;       ///< astillas (madera) / polvo (roca) que salieron con este golpe
    };
    /** @brief Un golpe en el mundo: punto de contacto, dirección (hacia dentro), energía y herramienta. */
    HitOutcome hit(const glm::dvec3& point, const glm::dvec3& dir, double energyJ, const std::string& tool, uint32_t seed);

    /** @brief El trozo cuya superficie está más cerca de `center` (a menos de `radius`), con ese punto de su superficie
     *  y la distancia. 0 = ninguno. */
    uint32_t nearest(const glm::dvec3& center, double radius, glm::dvec3& point, double& dist) const;

    void remove(uint32_t id);
    void clear();
    const Piece* find(uint32_t id) const;
    const std::vector<Piece>& pieces() const { return m_pieces; }

private:
    uint32_t addPiece(Piece p, const glm::dvec3& origin, const glm::dquat& rot, const glm::dvec3& v, const glm::dvec3& w, bool anchored);

    Physics::PhysicsEngine*         m_physics = nullptr;
    const Materials::MaterialTable* m_materials = nullptr;
    std::vector<Piece> m_pieces;
    uint32_t m_next = 1;
};

} // namespace Haruka::World::Props
