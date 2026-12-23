#pragma once
/**
 * @file GpuHosOcean.h
 * @brief EL MAR ABIERTO (HOS) EN LA GPU: el paso de `Physics::Fluid::HosOcean` (Zakharov con W del
 *        desarrollo HOS, RK4 con factor integrante, sumidero de la cola) en `assets/shaders/hos_ocean.comp`
 *        + la FFT genérica `assets/shaders/fft2d.comp`.
 *
 * Andoni, 2026-10-27: "HOS sería mejor completo ... por ms ... opciones/parámetros para acotarlo". En la CPU
 * no cabe (~0,9 s de CPU por segundo de mar a N 256). La CPU (`HosOcean`) sigue siendo la REFERENCIA (tests,
 * el arranque del mar, el servidor por la envolvente): de ella sale el estado inicial y los parámetros.
 * Aquí, en FLOAT (ver la nota de `hos_ocean.comp`).
 *
 * H1: núcleo sin aire ni roturas. El paso entero se arma UNA vez por malla y orden como lista de pases (un
 * UBO estático por pase distinto) y se repite por subpaso; lo que cambia (h, el exponente del sumidero) va
 * en un UBO de parámetros que se escribe una vez por `launch`. Por eso: un `launch` por frame como mucho.
 */
#include <array>
#include <complex>
#include <cstdint>
#include <map>
#include <vector>

#include <glm/glm.hpp>

#include "Haruka/RHI/RHIOwned.h"
#include "Haruka/RHI/RHIResources.h"

namespace Haruka { namespace RHI { class Context; class Device; } }
namespace Haruka::Physics::Fluid { class HosOcean; }

namespace Haruka::Renderer {

class GpuHosOcean {
public:
    using Hos = Physics::Fluid::HosOcean;
    GpuHosOcean() = default;
    GpuHosOcean(const GpuHosOcean&) = delete;
    GpuHosOcean& operator=(const GpuHosOcean&) = delete;
    ~GpuHosOcean() { shutdown(); }

    bool init(RHI::Device* dev);
    void shutdown();
    bool ready() const { return m_dev && RHI::valid(m_hosPipe) && RHI::valid(m_fftPipe) && RHI::valid(m_gS); }

    /// Toma la malla, el orden, el trozo, el fondo, el sumidero y el ESTADO de `ref` (la referencia de CPU).
    /// Rehace los buffers y el programa del paso. Sin aire ni roturas todavía (H1): si `ref` los tiene
    /// encendidos, aquí no cuentan.
    bool load(const Hos& ref);
    /// EL AIRE (H2), como `HosOcean::setWind`: viento uniforme a 10 m, abrigo de Jeffreys y ráfagas de
    /// Phillips con las mismas cuentas (y el mismo ruido) que la CPU. `load` toma el de `ref`.
    void setWind(const glm::dvec2& U, double sheltering, double phillips);
    bool windOn() const { return glm::length(m_U) >= 0.5; }
    /// LA ROTURA (H3), como `HosOcean::detectBreaking` al principio de cada subpaso: Barthelemy + el respaldo
    /// de Tian, viscosidad de Tian donde rompe. `load` la toma de `ref`. Las cifras son las del último `collect`.
    void setBreaking(bool on);
    /// F4b, LA BANDA QUE MANDA OTRO, como `HosOcean::setForeignBand`/`setBandRates`: en |k| ∈ [kLo, kHi] sin ráfagas
    /// ni abrigo, y las tasas de fuera ola a ola (por modo del estado, N×N; otro tamaño = sin tasas). La viscosidad de
    /// rotura en la banda sí va (la CPU la quita; medido ~0 en la banda, F3). `load` toma las de `ref`.
    void setForeignBand(double kLo, double kHi);
    void setBandRates(const std::vector<double>& rateA, const std::vector<double>& rateB);
    bool bandRatesOn() const { return m_ratesOn; }
    /// 1×/frame, antes de grabar pases: vuelve a subir las tasas (el buffer es Dynamic, ver el .cpp).
    void refreshRates();
    bool breakingOn() const { return m_breakOn; }
    int  activeBreakers() const { return m_brkActive; }
    long breakingEvents() const { return m_brkEvents; }
    long breakingByKinematic() const { return m_brkB; }
    long breakingBySlope() const { return m_brkS; }
    /// Subpasos por `launch` como mucho (ω·h ≤ 2): con más, `launch` devuelve false (pasos más cortos).
    static constexpr int kMaxSubsteps = 4;
    /// Avanza `dt` segundos, SÍNCRONO (abre y cierra sus frames y espera): tests y herramientas.
    bool step(double dt);
    /// EN EL FRAME DEL JUEGO, sin pararlo: graba los subpasos de `dt` y las copias de vuelta en el frame de
    /// `c` (fuera de un render pass) y pide una fence que salta detrás de ese frame.
    bool launch(RHI::Context* c, double dt);
    /// A GOTEO (el juego): un subpaso de `h` (ω·h ≤ 2) grabado en trozos de `recordPasses` en frames
    /// seguidos (el estado vive en la GPU entre frames); `display` cada frame lleva el último estado entero a
    /// la hora del frame con la parte lineal (exacta) y deja la cota en `dst`. Así ni un frame paga el paso
    /// entero (~5 ms a N 256) y las olas se mueven suaves aunque la física vaya a pasos de décimas.
    bool beginSubstep(double h);
    bool inSubstep() const { return m_inSub; }
    /// Graba hasta `maxPasses` pases del subpaso en curso; al acabar, `time()` avanza h. Devuelve cuántos.
    int  recordPasses(RHI::Context* c, int maxPasses);
    int  passesLeft() const { return m_inSub ? (int)(m_sub[0].size() - m_cursor) : 0; }
    /// La cota a la hora `t` en `dst` desde `dstOffset`: np×np vec2 (x = η, fila mayor) y detrás otras np×np vec2
    /// con el CAUDAL de la columna (Qx, Qy, m²/s: lo que pasa por metro de ancho). Mezcla los DOS
    /// últimos estados enteros (el de `previousTime()` y el de `time()`), cada uno llevado a `t` con la parte
    /// lineal: en los extremos es el de la física, así que no salta cuando llega el siguiente. Con `t` entre
    /// los dos, lo mejor (la física va un paso por delante de lo que se ve). Sin `dst`, solo en R_ETA.
    bool display(RHI::Context* c, double t, RHI::BufferHandle dst, size_t dstOffset);
    enum class Poll { Idle, Pending, Done, Failed };
    /// ¿Acabó lo lanzado? Done = `elevation()` (y el estado, si se pidió) ya son los del final del paso.
    Poll collect(RHI::Context* c, bool wait);
    bool pending() const { return RHI::valid(m_fence); }
    /// Devolver también el estado en Fourier al recoger (para carear con la CPU; el juego no lo necesita).
    void setReadState(bool on) { m_readState = on; }
    /// El estado devuelto en el último `collect` (con `setReadState`): η̂ y φ̂s, N×N.
    void state(std::vector<std::complex<double>>& eh, std::vector<std::complex<double>>& ph) const;

    /// EL ESTADO DE VUELTA EN EL JUEGO (para cambiar la malla, `OpenSea`): `requestState` graba la copia de η̂ y φ̂s
    /// en el frame de `c` (no con un subpaso a medias) y `pollState` la recoge frames después sin esperar: 1 hecho
    /// (con la hora del estado), 0 aún no, −1 nada pedido.
    bool requestState(RHI::Context* c);
    int  pollState(RHI::Context* c, std::vector<std::complex<double>>& eh, std::vector<std::complex<double>>& ph, double& time);
    /// DEPURAR: copia la rejilla `g` de la malla rellenada tal como quedó (vec2 por punto, x e y seguidos).
    /// Síncrono (abre sus frames). false si no se pudo.
    bool readGrid(int g, std::vector<float>& out);
    /// La cota en los np×np puntos de la malla RELLENADA (fila mayor, x más rápido): la misma superficie que
    /// la de N×N, interpolada exacta en Fourier (np = N con orden 1, 2N con 2-3).
    const std::vector<float>& elevation() const { return m_eta; }
    int    n() const { return m_n; }
    int    paddedN() const { return m_np; }
    double length() const { return m_L; }
    double time() const { return m_time; }
    double previousTime() const { return m_timeK; }
    int    lastSubsteps() const { return m_lastSub; }
    /// Pases despachados por subpaso (FFT incluidas) y UBOs estáticos distintos del programa.
    int    passesPerSubstep() const { return (int)m_sub[0].size(); }
    int    staticUbos() const { return (int)m_uboCache.size(); }
    double launchMs() const { return m_launchMs; }
    double lastMs() const { return m_lastMs; }

    // Las rejillas fijas de la malla rellenada (mismo orden y contenido que `hos_ocean.comp`: los campos en
    // puntos van por PAREJAS, dos reales en cada rejilla compleja).
    enum Grid { R_A0 = 0, R_A1, R_A2, R_A3, R_PHI2, R_B0, R_PHI3, R_C0, R_ACC, R_ETA, R_LAT, R_A4, R_NU, R_Q, kPGrids };
    // Las del estado: η̂, φ̂s y los temporales del RK4.
    enum State { S_EH = 0, S_PH, S_E1, S_P1, S_E2, S_P2, S_E3, S_P3, S_E4, S_P4, S_ET, S_PT, S_EA, S_PA,
                 S_E3P, S_P3P, S_EF, S_PF, S_ED, S_PD, S_EK, S_PK, S_EE, S_PE, kSGrids };

private:
    struct Pass { bool fft; RHI::BufferHandle ubo; uint32_t gx, gz; };
    using Key = std::array<int32_t, 12>;
    RHI::BufferHandle ubo(const Key& k);
    // Emitir pases en `out`.
    void hos(std::vector<Pass>& out, int op, int y, int z, int w, std::array<int32_t, 4> arg = {}, std::array<float, 4> coef = {});
    void fft(std::vector<Pass>& out, std::initializer_list<int> grids, bool inverse);
    void rhs(std::vector<Pass>& out, int e, int p, int de, int dp, int ev);
    void buildSubstep(std::vector<Pass>& out, int ev0);
    void lin(std::vector<Pass>& out, int dst, int a, float ca, int b, float cb, bool useH);
    void buildProgram();
    void record(RHI::Context* c, const std::vector<Pass>& prog, RHI::BufferHandle params);
    void fillParams(void* out, double h, int sub);
    bool alloc(const std::vector<float>& sInit);
    void freeBuffers();

    RHI::Device*        m_dev = nullptr;
    RHI::OwnedPipeline m_hosPipe{}, m_fftPipe{};
    RHI::OwnedBuffer   m_params{}, m_tw{}, m_gP{}, m_gS{}, m_rEta{}, m_rState{}, m_brk{}, m_rBrk{}, m_rates{};
    double m_fLo = 0.0, m_fHi = 0.0;
    bool   m_ratesOn = false;
    std::vector<float> m_rateHost;   ///< las tasas que se resuben cada frame (`refreshRates`)
    uint64_t m_frame = 0, m_ratesFrame = ~0ull;
    std::map<Key, RHI::OwnedBuffer> m_uboCache;
    std::vector<Pass>   m_sub[kMaxSubsteps], m_tail, m_disp;   ///< cada subpaso · la cota tras ellos · la vista del juego
    RHI::OwnedBuffer   m_dispParams{};
    std::vector<uint64_t> m_subParams;   ///< los parámetros del subpaso a goteo (se reescriben cada frame)
    bool   m_inSub = false;
    size_t m_cursor = 0, m_atomicFrom = 0;
    double m_timeK = 0.0, m_pendTimeK = 0.0;   ///< la hora del estado de ANTES (S_EK, S_PK)
    RHI::FenceHandle m_stateFence{};
    double m_stateTime = 0.0;
    double m_subH = 0.0;

    int    m_n = 0, m_np = 0, m_order = 3;
    double m_L = 0.0, m_depth = 0.0, m_g = 9.81, m_maxOmega = 0.0, m_sinkRate = 0.0;
    bool   m_sinkOn = true;
    glm::dvec2 m_U{ 0.0 };
    double m_shelter = 0.0, m_phillips = 0.0, m_gustT = -1e300;
    bool   m_breakOn = false;
    int    m_brkActive = 0;
    long   m_brkEvents = 0, m_brkB = 0, m_brkS = 0;
    double m_time = 0.0, m_pendTime = 0.0;
    int    m_lastSub = 0;
    bool   m_readState = false, m_pendState = false;
    std::vector<float>  m_eta;
    std::vector<std::complex<double>> m_eh, m_ph;
    RHI::FenceHandle    m_fence{};
    RHI::Context*       m_ctx = nullptr;
    double m_launchMs = 0.0, m_lastMs = 0.0;
};

} // namespace Haruka::Renderer
