#pragma once
/**
 * @file Renderer/CloudPass.h
 * @brief EL PASE VOLUMETRICO DE NUBES como modulo: el horneado del cielo del planeta (cobertura,
 *        base y techo por direccion, en un hilo), el fundido entre horneados, la deriva integrada
 *        del campo, la marcha a 1/N de resolucion contra una copia del depth de la escena y la
 * composicion a resolucion completa.
 *
 * Un gancho por frame: `draw()` despues de toda la geometria (la nube es un medio que se recorre,
 * no una superficie) y antes del post. `enabled()` es lo que consulta `sky.frag` para saber si
 * debe pintar el cumulo plano de respaldo — los dos sitios tienen que estar de acuerdo.
 */
#include <algorithm>
#include <cmath>
#include <utility>
#include <future>
#include <vector>
#include <glm/glm.hpp>

#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHITypes.h"
#include "Haruka/RHI/RHIResources.h"
#include "Haruka/World/CloudMotion.h"   // CloudDrift (deriva integrada) + BakeBlend (fundido de horneados) + CloudSpin
#include "Haruka/World/Props/ShellScatter.h"

namespace Haruka { namespace Core { class Camera; } }
namespace Haruka::World::Planet { class PlanetarySystem; }
namespace Haruka::World { class WorldSystem; }

namespace Haruka::Renderer {

class CloudPass {
public:
    /// Lo que el pase necesita del frame y no es suyo.
    struct Frame {
        Core::Camera*          camera  = nullptr;
        World::Planet::PlanetarySystem*       planets = nullptr;
        const World::WorldSystem*     world   = nullptr;
        RHI::RenderPassHandle  sceneTargetPass{};   ///< invalido = la escena vive en el backbuffer
        int   width = 1, height = 1;                ///< del target de escena (reducido si hay post)
        float rainOverride = -1.0f;                 ///< consola `rain`: fuerza precipitacion; <0 = auto
        glm::vec3 windVec{0.0f};                    ///< el UNICO viento del mundo (deriva del campo)
        glm::vec4 aerial{0.0f};                     ///< perspectiva aerea (lib/aerial.glsl)
        double dynamicWaterM3 = 0.0;                ///< solo para el log del ciclo del agua
    };

    ~CloudPass();
    void shutdown();   ///< suelta la GPU (el device sigue vivo)

    /// Pase apagado en ajustes. `enabled()` incluye ademas `HARUKA_CLOUD_VOL=0`.
    void setEnabled(bool on) { m_enabled = on; }
    bool enabled() const { return m_enabled && !envOff(); }
    /// `HARUKA_CLOUD_STEPS=N` (8..128; 48 por defecto) y `HARUKA_CLOUD_VOL=0`.
    static int  steps();
    /// La organización mesoescalar horneada (`World/CloudMeso.h`) como textura 3D RG8 con mips, para el binding 5 de
    /// `cloud_vol.frag`. Síncrona (hornea si nadie lo hizo): la usan los bancos; el pase la pide en un hilo.
    static RHI::TextureHandle createMesoTexture(RHI::Device* dev);
    /// 2×2×2 con la MEDIA del patrón: lo que se ata mientras el horneado no ha terminado (cielo sin células, no basura).
    static RHI::TextureHandle createMesoDummy(RHI::Device* dev);
    static bool envOff();

    /// Despues de toda la geometria y antes del post: hornea si toca, marcha y compone.
    void draw(const Frame& f);

    // ── LOS CÚMULOS DE MALLA (low-poly anime) ─────────────────────────────────────────────────
    // Andoni (17-10): "nubes mas tipo low-poly anime", con la panza plana. El cúmulo deja de ser un
    // medio que se marcha: son racimos de domos (tapa plana en el nivel de condensación) y esferas,
    // sembrados en la GPU (`World/Props/ShellScatter`) desde el MISMO horneado del clima (cobertura,
    // base, techo, lluvia) y dibujados con el pase de props. La retícula gira con el viento
    // (`World::CloudSpin`). Mientras están activos, la marcha volumétrica solo pinta el vapor en
    // altura (máscara 6): el cúmulo lo pone la malla. `HARUKA_CLUMPS=0` vuelve al cúmulo volumétrico.
    struct ClumpFrame {
        Core::Camera*                   camera  = nullptr;
        World::Planet::PlanetarySystem* planets = nullptr;
        glm::vec3 windVec{0.0f};   ///< el viento del mundo (m/s, superficie)
        World::ViewCull view;      ///< LA vista del frame (`Application::frameView()`)
    };
    /// Gira la retícula con el viento y siembra (compute: FUERA de cualquier render pass).
    void prepareClumps(RHI::Context* ctx, const ClumpFrame& f);
    /// Dibuja lo sembrado DENTRO del pase de escena.
    void drawClumps(RHI::Context* ctx, RHI::BufferHandle perFrameUBO, RHI::PipelineHandle restorePSO, float time);
    bool clumpsActive() const { return m_clumpsActive; }
    static bool clumpsEnvOff();
    /// Cota de ojo por encima de la cual el cúmulo vuelve a ser volumétrico. ⚠️ PROVISIONAL: desde
    /// órbita un racimo de 1,5 km mide 2 px y harían falta racimos jerárquicos (el siguiente paso).
    static constexpr double kClumpMaxEyeAltM = 30000.0;

    /// THE HORIZON BAND (12-12, test `CloudHorizonStreaks`). Far clouds near the horizon are smaller than a texel of the
    /// reduced march (1/8 x 1/4): its 8-px COLUMNS stretch them sideways and its 4-px ROWS blur their towers to mush
    /// (at 0.5-1.25° of elevation, x1.41 anisotropy over perspective and 19 % of the detail). A second march at
    /// 1/kBandDivX x 1/kBandDivY covers only that band and the composition blends it in.
    /// WHERE, by pixels: the band reaches the elevation at which one coarse COLUMN (`colAngleRad`) still spans the
    /// cloud detail `kBandDetailM` seen from `hbM` (the eye's height to the nearest boundary of the slab):
    /// sin e = colAngle * hb / D. Centred on the slab's horizon (0 from below or inside, the dip of its top from above).
    /// Returns (role 0, centre, inner, outer) in radians; outer = 0 = no band (from orbit, or a degenerate slab). The
    /// shaders make it asymmetric (`harukaCloudBandDist`: 15 % on the side of the slab's horizon without clouds).
    /// THE COARSE GRID ANCHORED TO THE WORLD. The coarse march (1/8 x 1/4 of the screen) samples the clouds at its
    /// texels' directions; glued to the screen, a turning head slides those directions over the clouds and the upsampled
    /// shape changes every frame: the clouds "swim" when turning (Andoni 12-12: "las nubes al girar como que se mueven";
    /// measured 6.4/255 between frames at 1.5°/frame against 1.0 of the full march, `CloudHorizonStreaks`).
    /// The grid is shifted `off` (NDC) so its texels keep marching the same directions: last frame's screen centre is
    /// projected with this frame's rotation, its displacement is how far the content moved, and it is added to the
    /// offset wrapped to one texel (a whole texel is the same grid re-indexed). Exact at the screen centre; the edges
    /// keep the perspective's share. Returns the new offset; `prevVPRot` = last frame's rotation-only view-projection.
    /// The offset in WHOLE TEXELS is kept too (`total`, unwrapped, double): the shader's per-texel jitter is hashed by the
    /// texel's WORLD index (`gl_FragCoord` + the whole texels the grid has moved), or a turning head would hand every
    /// direction a new jitter each frame (≈3 coarse texels a frame at 90°/s) and the march's noise would swim anyway.
    /// Returns (offset NDC in [0, texel), whole texels moved mod 65536).
    static glm::vec4 snapGridOffset(glm::dvec2& total, const glm::mat4& prevVPRot, const glm::mat4& vpRot, glm::vec2 texelNdc) {
        const glm::vec4 far = glm::inverse(prevVPRot) * glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
        bool ok = std::abs(far.w) >= 1e-12f && texelNdc.x > 0.0f && texelNdc.y > 0.0f;
        glm::vec4 c(0.0f);
        if (ok) {
            const glm::vec3 dir = glm::normalize(glm::vec3(far) / far.w);
            c = vpRot * glm::vec4(dir, 1.0f);
            ok = c.w > 1e-6f;                                     // turned more than 90° in a frame: start again
        }
        if (ok) total += glm::dvec2(c.x / c.w / texelNdc.x, c.y / c.w / texelNdc.y);
        if (!ok || !std::isfinite(total.x) || !std::isfinite(total.y)) total = glm::dvec2(0.0);
        const glm::dvec2 whole = glm::floor(total);
        if (std::abs(total.x) > 1.0e9 || std::abs(total.y) > 1.0e9) total -= whole;   // keep the fraction exact
        const glm::dvec2 frac = total - glm::floor(total);
        return glm::vec4((float)frac.x * texelNdc.x, (float)frac.y * texelNdc.y,
                         (float)std::fmod(whole.x, 65536.0), (float)std::fmod(whole.y, 65536.0));
    }

    /// THE SCALLOP FIXED TO THE FIELD (cloud_upsample.frag). The composition cuts the cloud's edge with cauliflower
    /// bumps of `kBillowM` metres. It took them on a plane facing WHERE THE CAMERA LOOKS: turning the head turned the
    /// plane and every edge was redrawn each frame (Andoni 12-12: "las nubes al girar como que se mueven"; measured in
    /// `CloudHorizonStreaks`: 6.4/255 between frames at 1.5°/frame, 1.6 without the scallop, 1.0 the full march).
    /// Now 3D bumps at the cloud point FIXED TO THE FIELD: point = ray·t + (camera − planet centre) − drift/scale.
    /// Those are millions of metres, which float cannot carry: the whole cells are taken out here in double,
    /// `local` = what is left (under one cell) and `cells` = the whole cells mod 8192 (the noise's hash wraps at 8192,
    /// so the noise is exactly the same). Returns (local metres, whole cells).
    static constexpr float kBillowM[2] = { 380.0f, 150.0f };
    static std::pair<glm::vec3, glm::vec3> billowAnchor(const glm::dvec3& camFromCentre, const glm::dvec3& drift,
                                                        double fieldScale, double bumpM) {
        const glm::dvec3 p = camFromCentre - drift / std::max(fieldScale, 1e-12);
        const glm::dvec3 cells = glm::floor(p / bumpM);
        const glm::dvec3 local = p - cells * bumpM;
        const glm::dvec3 wrapped = cells - 8192.0 * glm::floor(cells / 8192.0);
        return { glm::vec3(local), glm::vec3(wrapped) };
    }

    static constexpr int    kBandDivX = 4, kBandDivY = 2;
    // 125 m, not the bumps' 250 (12-12): with 250 the band ended at 1.6° and above it the coarse march stretched far
    // clouds x1.78 (1.2-2.5°, `CloudHorizonStreaks`), hidden until then by the camera-plane scallop. 125 m: band to
    // 3.2°, x1.09; cost +0.7 ms at 1080p (9.4 -> 10.1 ms, temporal band), accepted by Andoni.
    static constexpr double kBandDetailM = 125.0;
    static constexpr double kBandMaxRad  = 0.105;     // 6°: cost cap (the band is the most expensive rays)
    static constexpr double kBandMaxEyeM = 50000.0;   // above, the slab is a disc: no horizon band
    static glm::vec4 horizonBand(double R, double eyeAltM, double baseM, double topM, double colAngleRad) {
        if (R <= 0.0 || topM <= baseM || eyeAltM > kBandMaxEyeM || colAngleRad <= 0.0) return glm::vec4(0.0f);
        double centre = 0.0, hb;
        if (eyeAltM > topM) { centre = -std::acos(std::min(1.0, (R + topM) / (R + eyeAltM))); hb = eyeAltM - topM; }
        else if (eyeAltM < baseM) hb = baseM - eyeAltM;
        else hb = std::min(eyeAltM - baseM, topM - eyeAltM);
        hb = std::max(hb, 100.0);
        const double outer = std::min(std::asin(std::min(1.0, colAngleRad * hb / kBandDetailM)), kBandMaxRad);
        return glm::vec4(0.0f, (float)centre, (float)(0.75 * outer), (float)outer);
    }
    const World::Props::ShellScatter& clumps() const { return m_clumps; }

private:
    /// `mid` y `high`: las capas de vapor en ALTURA del clima (−10 °C y −40 °C, `World/CloudColumn.h`)
    /// en el mismo formato que `rgba` (cobertura, base, techo, oscurecer), con su banda de cotas.
    struct SkyBake {
        std::vector<float> rgba, hi, mid, high;
        float coverMax = 0, baseMin = 700, topMax = 1800;
        float midLo = 4000, midHi = 6000, highLo = 8000, highHi = 11000;
        double ms = 0; int w = 0, h = 0;
    };

    RHI::OwnedPipeline   m_cloudPSO{}, m_cloudUpPSO{};
    RHI::OwnedBuffer     m_cloudUBO{};
    /// Copia del depth de la escena: no se puede samplear la profundidad del MISMO target al que se
    /// dibuja (realimentacion). Su formato sigue al de la FUENTE del blit (backbuffer o target de post).
    RHI::OwnedRenderPass m_cloudDepthRT{};
    int m_cloudDepthW = 0, m_cloudDepthH = 0;
    RHI::Format m_cloudDepthFmt = RHI::Format::D32F;
    /// Target REDUCIDO donde se marcha la nube (1/N de lado): el coste manda por pixel, no por paso.
    RHI::OwnedRenderPass m_cloudRT{};
    int m_cloudRTW = 0, m_cloudRTH = 0;
    /// The HORIZON BAND's march (see `horizonBand`): 1/kBandDivX x 1/kBandDivY, only the band's texels march.
    /// The band, TEMPORAL (temporal_upscale.frag): marched at a quarter in the right half of the coarse target (the
    /// ATLAS, `m_cloudAtlas`: one draw for both, 1 texel of each 2x2, the phase rotates), resolved into one of the two
    /// full targets with the other (last frame's) as history.
    RHI::OwnedRenderPass m_cloudBandRT[2]{};
    bool m_cloudAtlas = false;            ///< m_cloudRT is [coarse | band quarter], 2 x m_cloudRTW wide
    RHI::OwnedPipeline   m_bandResolvePSO{};
    RHI::OwnedBuffer     m_bandResolveUBO{};
    int m_cloudBandW = 0, m_cloudBandH = 0;
    int m_bandCur = 0;                    ///< the full target written this frame
    uint32_t m_bandFrame = 0;             ///< the phase = frame & 3
    bool m_bandHist = false;              ///< last frame wrote a band that can be reprojected
    glm::mat4 m_bandPrevVP{ 1.0f };       ///< last frame's rotation-only view-projection
    glm::dvec2 m_gridTotal{ 0.0 };        ///< the coarse grid's world-anchored offset, in texels, unwrapped (`snapGridOffset`)
    glm::mat4 m_gridPrevVP{ 1.0f };
    bool      m_gridHave = false;
    glm::vec4 m_bandPrev{ 0.0f };         ///< last frame's band (a different band = no history)
    RHI::OwnedBuffer     m_cloudBandUBO{};   ///< its own UBO: another pixel angle (LOD) and role (VK: no mid-frame update)
    /// El cielo del planeta por direccion (equirect 256x128, RGBA32F): cobertura/base/techo/lluvia,
    /// y las capas altas aparte. Nuevo y ANTERIOR: el shader los funde con `blend.x`.
    RHI::OwnedTexture m_cloudCoverTex{}, m_cloudHiTex{}, m_cloudCoverTexPrev{}, m_cloudHiTexPrev{};
    RHI::OwnedTexture m_cloudCoverDummy{};   // 1x1: nunca un sampler sin atar en Vulkan
    float m_cloudCoverMax = 0.0f;
    float m_cloudBaseMin = 700.0f, m_cloudTopMax = 1800.0f;   // banda GLOBAL que marcha el pase
    /// Campos ESTATICOS del planeta (humedad, temperatura, mar, cota), horneados una vez cuando el
    /// clima ya existe. Vacios = aun no listos (un horneado degenerado no se cachea).
    std::vector<float> m_cloudHumField, m_cloudTempField, m_cloudWaterField, m_cloudGroundField;
    /// El horneado del cielo EN VUELO (134 ms medidos a 256x128: en el hilo de render eran 8 frames).
    std::future<SkyBake> m_skyBakeJob;
    RHI::OwnedTexture m_mesoTex{}, m_mesoDummy{};   // organización mesoescalar (binding 5) y su sustituto
    std::future<void>  m_mesoJob;                    // horneado en un hilo (~cientos de ms: no en el frame)
    std::vector<float>   m_lastSkyRGBA;   ///< ultimo cielo horneado, para el ciclo del agua
    std::vector<float>   m_lastMid, m_lastHigh;   ///< sus capas en altura (diagnóstico: qué pone el clima)
    int                  m_lastSkyW = 0, m_lastSkyH = 0;
    double               m_lastWeatherT = -1.0;
    World::CloudDrift3  m_cloudDrift;    ///< deriva del campo, INTEGRADA, UN vector 3D para todo el planeta (World/CloudMotion.h)
    World::CloudSpin    m_cloudSpin;     ///< giro de la retícula de cúmulos de malla con el viento
    World::Props::ShellScatter m_clumps;
    /// LAS CAPAS EN ALTURA, sembradas igual que el cúmulo. Ninguna se enciende ni se apaga aquí: hay
    /// nube donde el CLIMA pone vapor, a la cota de su temperatura. Para cambiar dónde o cuánta, se
    /// cambia el clima (`WeatherSystem`, `CloudColumn.h`), no el render.
    World::Props::ShellScatter m_clumpsMid, m_clumpsHigh;
    RHI::OwnedTexture m_cloudMidTex{}, m_cloudMidTexPrev{}, m_cloudHighTex{}, m_cloudHighTexPrev{};
    float  m_midLoM = 4000.0f, m_midHiM = 6000.0f, m_highLoM = 8000.0f, m_highHiM = 11000.0f;
    bool   m_clumpsTried = false, m_clumpsActive = false;
    float  m_cloudConvTopMax = 1800.0f;  ///< techo CONVECTIVO máximo del último horneado (sin el vapor en altura)
    World::BakeBlend    m_cloudBlend;    ///< fundido entre horneados
    bool m_enabled = true;
};

} // namespace Haruka::Renderer
