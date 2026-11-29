#pragma once
/**
 * @file ParticleSystem.h
 * @brief Sistema de partículas de efectos del MOTOR (genérico, reusable): GL_POINTS
 *        radiantes (blend aditivo), núcleo brillante, gravedad + fade. Singleton. El juego
 *        (u otro) llama a emit(); update()/render() se conducen donde convenga.
 */
#include <vector>
#include <memory>
#include <glm/glm.hpp>
#include "Haruka/RHI/RHITypes.h"

namespace Haruka { namespace Renderer { class Shader; } }

namespace Haruka::Renderer {

class ParticleSystem {
public:
    static ParticleSystem& get();
    ~ParticleSystem();

    /** @brief Emite n partículas en 'pos' saliendo hacia 'up' + dispersión. color (±var),
     *  speed (m/s), life (s), size (m, pequeño). */
    void emit(const glm::dvec3& pos, int n, const glm::vec3& color,
              float speed, float life, float size, const glm::dvec3& up);
    /** @brief UNA partícula EXACTA (sin sorteo de vida, tamaño ni color): para lo que tiene forma y se apaga entero (el canal de un
     *  rayo: con el sorteo de `emit` salía punteado al apagarse a trozos). `vel` en m/s. */
    void spawn(const glm::dvec3& pos, const glm::dvec3& vel, const glm::vec3& color, float life, float size);
    void update(double dt, const glm::dvec3& up);   // gravedad hacia -up + fade
    void render(const glm::dvec3& camPos);          // GL_POINTS aditivos
    void clear();
    size_t count() const { return m_parts.size(); }

private:
    ParticleSystem() = default;
    struct P { glm::dvec3 pos; glm::dvec3 vel; glm::vec3 color; float life; float maxLife; float size; };
    std::vector<P> m_parts;
    // Ruta PSO: el pipeline hornea shader + layout + estado (blend ADITIVO, depth-write off,
    // topología Points). Ya no hay Shader ni VAO propios.
    Haruka::RHI::PipelineHandle m_pso;
    Haruka::RHI::BufferHandle   m_vboH;   // VBO Stream (se re-sube cada frame)
};

} // namespace Haruka::Renderer
