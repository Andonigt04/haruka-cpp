#pragma once
/**
 * @file Audio/AudioLoader.h
 * @brief Crea/gestiona buffers de audio (OpenAL). Hoy: tono PROCEDURAL (sin assets), cacheado
 *        por parámetros (se reutiliza, no se libera por uso). Futuro: carga de ficheros
 *        (WAV/OGG) desde assets/audio/<idioma>. Devuelve handles de buffer AL.
 */
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/Audio/SoundSynth.h"

namespace Haruka::Audio {

class AudioLoader {
public:
    // Tono procedural → buffer AL (cacheado). loop=true → onda continua (sin decaimiento).
    uint32_t tone(float freq, float dur, const glm::vec3& timbre, bool loop);

    // Carga un fichero de audio → buffer AL (cacheado por ruta). Soporta WAV PCM (8/16-bit,
    // mono/estéreo). Devuelve 0 si falla. (OGG: pendiente, vía libvorbis.) MONO = espacializable.
    uint32_t file(const std::string& path);

    /// Sonido SINTETIZADO del mundo (SoundSynth.h) → buffer AL (cacheado por sonido).
    uint32_t synth(Audio::Sound s);

    /// (27-11) Un buffer de UN SOLO USO (un trueno: cada uno distinto, de la geometría de su rayo), mono a `rate` Hz. Se libera solo
    /// pasados `lifeS` segundos (lo que dura sonando, con margen) en una llamada posterior.
    uint32_t transient(const std::vector<int16_t>& pcm, int rate, double lifeS);

    void clear();   // libera todos los buffers (al cerrar)

private:
    std::unordered_map<uint64_t, uint32_t>    m_cache;   // tonos: clave(params) → buffer
    std::unordered_map<std::string, uint32_t> m_files;   // ficheros: ruta → buffer
    std::unordered_map<int, uint32_t>         m_synth;   // sintetizados: Sound → buffer
    std::vector<std::pair<uint32_t, double>>  m_transient;   // de un uso: buffer → cuándo liberarlo (s, reloj monótono)
};

} // namespace Haruka::Audio
