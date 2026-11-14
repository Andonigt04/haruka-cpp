#include "Haruka/Physics/Fluid/HosOcean.h"

#include <algorithm>
#include <atomic>
#include <type_traits>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace Haruka::Physics::Fluid {

namespace {
constexpr double kPi = 3.141592653589793;
int nextPow2(int v) { int p = 1; while (p < v) p <<= 1; return p; }

/// Ruido de valor 2D PERIÓDICO (periodo `P` celdas de red) con semilla, solo enteros y double IEEE.
inline double hashUnit(int64_t x, int64_t y, uint64_t seed) {
    uint64_t h = (uint64_t)x * 0x9E3779B97F4A7C15ull ^ (uint64_t)y * 0xC2B2AE3D27D4EB4Full ^ seed * 0xD6E8FEB86659FD93ull;
    h ^= h >> 30; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 27; h *= 0x94D049BB133111EBull; h ^= h >> 31;
    return (double)(h >> 11) * (2.0 / 9007199254740992.0) - 1.0;
}
inline double periodicNoise(double x, double y, int P, uint64_t seed) {
    const double fx = std::floor(x), fy = std::floor(y);
    auto wrap = [P](int64_t v) { v %= P; return v < 0 ? v + P : v; };
    const int64_t x0 = wrap((int64_t)fx), y0 = wrap((int64_t)fy), x1 = wrap(x0 + 1), y1 = wrap(y0 + 1);
    auto s = [](double t) { return t * t * (3.0 - 2.0 * t); };
    const double u = s(x - fx), v = s(y - fy);
    const double a = hashUnit(x0, y0, seed) + (hashUnit(x1, y0, seed) - hashUnit(x0, y0, seed)) * u;
    const double b = hashUnit(x0, y1, seed) + (hashUnit(x1, y1, seed) - hashUnit(x0, y1, seed)) * u;
    return a + (b - a) * v;
}
/// `fn(b, e)` sobre [0, n) a trozos de 4 096, repartido si hay pool. Cada trozo solo escribe lo suyo.
template <class Par, class F>
void forRange(const Par* par, size_t n, F&& fn) {
    constexpr size_t kChunk = 4096;
    const size_t chunks = (n + kChunk - 1) / kChunk;
    auto run = [&](size_t ch) { const size_t b = ch * kChunk; fn(b, std::min(n, b + kChunk)); };
    if (par && *par && chunks > 1) (*par)(chunks, run);
    else for (size_t ch = 0; ch < chunks; ++ch) run(ch);
}
}

// ── FFT ─────────────────────────────────────────────────────────────────────────────────────────
void HosOcean::Fft2::init(int nn) {
    n = nn; logn = 0;
    while ((1 << logn) < n) ++logn;
    tw.resize(n / 2); twi.resize(n / 2);
    for (int k = 0; k < n / 2; ++k) { tw[k] = std::polar(1.0, -2.0 * kPi * k / n); twi[k] = std::conj(tw[k]); }
    // Los de cada etapa SEGUIDOS (len = 2, 4, …, n: half valores, tw[k·n/len]): los mismos números sin saltos.
    st.clear(); sti.clear();
    for (int len = 2; len <= n; len <<= 1)
        for (int k = 0; k < len / 2; ++k) { st.push_back(tw[(size_t)k * (n / len)]); sti.push_back(twi[(size_t)k * (n / len)]); }
    rev.resize(n);
    for (int i = 0; i < n; ++i) {
        int r = 0;
        for (int b = 0; b < logn; ++b) if (i & (1 << b)) r |= 1 << (logn - 1 - b);
        rev[i] = r;
    }
}
namespace {
// Una mariposa radix 2 sobre `w` columnas (x, y: filas), y = x − w·y, x = x + w·y; con `one`, w = 1 sin multiplicar.
// Las mismas cuentas que en `HosOcean::Fft2::cols` de una etapa a la vez.
inline __attribute__((always_inline)) void bfly(double& xr, double& xi, double& yr, double& yi, double wr, double wi, bool one) {
    double tr, ti;
    if (one) { tr = yr; ti = yi; }
    else { tr = wr * yr - wi * yi; ti = wr * yi + wi * yr; }
    yr = xr - tr; yi = xi - ti;
    xr += tr; xi += ti;
}
}
// Las COLUMNAS [c0, c1) a la vez, radix 2 en el sitio, fila contra fila: cada mariposa recorre memoria seguida
// (vectorizada) con aritmética real; la de w = 1 (k = 0: polar(1, 0) = (1, 0) exacto) sin multiplicar. LAS ETAPAS DE
// DOS EN DOS: cada 4 filas se cargan una vez, se hacen sus 4 mariposas de las dos etapas (mismos twiddles, mismo
// orden: los mismos números que de una en una) y se guardan: la mitad de pasadas por memoria.
__attribute__((optimize("tree-vectorize", "vect-cost-model=dynamic")))
void HosOcean::Fft2::cols(cplx* a, int c0, int c1, bool inverse, bool permuted) const {
    if (c1 <= c0) return;
    if (!permuted)   // las filas en orden de bits invertido (si no lo hizo ya `transposeRev`)
        for (int i = 0; i < n; ++i) {
            const int j = rev[i];
            if (i < j) std::swap_ranges(a + (size_t)i * n + c0, a + (size_t)i * n + c1, a + (size_t)j * n + c0);
        }
    const cplx* T = inverse ? sti.data() : st.data();
    const int w = c1 - c0;
    auto rowp = [&](int r) { return reinterpret_cast<double*>(a + (size_t)r * n + c0); };
    int len = 2;
    for (; 2 * len <= n; len <<= 2) {   // etapas len y 2·len juntas
        const int half = len >> 1;
        const cplx* T1 = T;           // los de la etapa len (half)
        const cplx* T2 = T + half;    // los de la etapa 2·len (len)
        for (int s = 0; s < n; s += 2 * len)
            for (int k = 0; k < half; ++k) {
                double* r0 = rowp(s + k); double* r1 = rowp(s + k + half);
                double* r2 = rowp(s + len + k); double* r3 = rowp(s + len + k + half);
                const double w1r = T1[k].real(), w1i = T1[k].imag();
                const double w2r = T2[k].real(), w2i = T2[k].imag();
                const double w3r = T2[k + half].real(), w3i = T2[k + half].imag();
                // Dos bucles sin ramas dentro (con la rama, GCC no lo vectorizaba): k = 0 (w = 1 en las de k) y los demás.
                auto body = [&](auto oneTag) {
                    constexpr bool one = decltype(oneTag)::value;
#pragma GCC ivdep
                    for (int c = 0; c < w; ++c) {
                        double ar = r0[2 * c], ai = r0[2 * c + 1], br = r1[2 * c], bi = r1[2 * c + 1];
                        double cr = r2[2 * c], ci = r2[2 * c + 1], dr = r3[2 * c], di = r3[2 * c + 1];
                        bfly(ar, ai, br, bi, w1r, w1i, one);   // etapa len: (r0, r1) y (r2, r3)
                        bfly(cr, ci, dr, di, w1r, w1i, one);
                        bfly(ar, ai, cr, ci, w2r, w2i, one);   // etapa 2·len: (r0, r2) con k, (r1, r3) con k + half
                        bfly(br, bi, dr, di, w3r, w3i, false);
                        r0[2 * c] = ar; r0[2 * c + 1] = ai; r1[2 * c] = br; r1[2 * c + 1] = bi;
                        r2[2 * c] = cr; r2[2 * c + 1] = ci; r3[2 * c] = dr; r3[2 * c + 1] = di;
                    }
                };
                if (k == 0) body(std::true_type{}); else body(std::false_type{});
            }
        T += half + len;
    }
    if (len <= n) {   // la etapa que queda sola (log₂ n impar)
        const int half = len >> 1;
        for (int s = 0; s < n; s += len)
            for (int k = 0; k < half; ++k) {
                double* x = rowp(s + k); double* y = rowp(s + k + half);
                const double wr = T[k].real(), wi = T[k].imag();
                if (k == 0) {
#pragma GCC ivdep
                    for (int c = 0; c < w; ++c) bfly(x[2 * c], x[2 * c + 1], y[2 * c], y[2 * c + 1], wr, wi, true);
                } else {
#pragma GCC ivdep
                    for (int c = 0; c < w; ++c) bfly(x[2 * c], x[2 * c + 1], y[2 * c], y[2 * c + 1], wr, wi, false);
                }
            }
    }
}
// TRASPONER Y PERMUTAR EN UNA PASADA: out[rev[j]][i] = a[i][j] (las filas pasan a columnas, ya en el orden de bits
// invertido que pide el pase de columnas siguiente: ni pasada de trasponer aparte ni permutación aparte; solo se mueve
// memoria). En el borrador, que luego se cambia por `a`. Por bloques de 8×8; franjas de j repartidas si hay pool
// (cada una escribe sus filas de salida).
void HosOcean::Fft2::transposeRev(std::vector<cplx>& a) const {
    constexpr int B = 8;
    scratch.resize((size_t)n * n);
    const int nb = (n + B - 1) / B;
    cplx* out = scratch.data();
    const cplx* in = a.data();
    auto run = [&](size_t bj) {
        const int j0 = (int)bj * B, j1 = std::min(n, j0 + B);
        for (int i0 = 0; i0 < n; i0 += B) {
            const int i1 = std::min(n, i0 + B);
            for (int j = j0; j < j1; ++j) {
                cplx* o = out + (size_t)rev[j] * n;
                for (int i = i0; i < i1; ++i) o[i] = in[(size_t)i * n + j];
            }
        }
    };
    if (parallel()) (*par)((size_t)nb, run);
    else for (int b = 0; b < nb; ++b) run((size_t)b);
    a.swap(scratch);
}
// Las columnas de índice |l| < kmax: dos tramos seguidos, [0, kmax) y (n − kmax, n), a bloques de 16.
void HosOcean::Fft2::colsBand(cplx* a, int kmax, bool inverse, bool permuted) const {
    int seg[2][2] = { { 0, n }, { n, n } };
    if (2 * kmax - 1 < n) { seg[0][1] = kmax; seg[1][0] = n - kmax + 1; }
    constexpr int kBlock = 16;
    std::vector<std::pair<int, int>> blocks;
    for (auto& sg : seg) for (int c = sg[0]; c < sg[1]; c += kBlock) blocks.push_back({ c, std::min(sg[1], c + kBlock) });
    auto run = [&](size_t i) { cols(a, blocks[i].first, blocks[i].second, inverse, permuted); };
    if (parallel()) (*par)(blocks.size(), run);
    else for (size_t i = 0; i < blocks.size(); ++i) run(i);
}
void HosOcean::Fft2::forward(std::vector<cplx>& a) { forwardBand(a, n); }
void HosOcean::Fft2::inverse(std::vector<cplx>& a) { inverseBand(a, n); }
void HosOcean::Fft2::inverseBand(std::vector<cplx>& a, int kmax) {
    // Las filas con algo (las demás son cero y lo siguen siendo), como columnas; luego todas las columnas. Cada
    // trasposición deja ya las filas en el orden que pide el pase siguiente. (Ojo: `a` cambia de buffer.)
    transposeRev(a);
    colsBand(a.data(), kmax, true, true);
    transposeRev(a);
    colsBand(a.data(), n, true, true);
}
void HosOcean::Fft2::forwardBand(std::vector<cplx>& a, int kmax) {
    transposeRev(a);
    colsBand(a.data(), n, false, true);     // todas las filas
    transposeRev(a);
    colsBand(a.data(), kmax, false, true);  // solo las columnas que se quedan
    const double s = 1.0 / ((double)n * n);
    forRange(par, a.size(), [&](size_t b, size_t e) { for (size_t c = b; c < e; ++c) a[c] *= s; });
}
void HosOcean::forRows(int rows, const std::function<void(int)>& fn) const {
    constexpr int kChunk = 8;
    const int chunks = (rows + kChunk - 1) / kChunk;
    auto run = [&](size_t ch) {
        const int b = (int)ch * kChunk, e = std::min(rows, b + kChunk);
        for (int r = b; r < e; ++r) fn(r);
    };
    if (m_parallel && chunks > 1) m_parallel((size_t)chunks, run);
    else for (int ch = 0; ch < chunks; ++ch) run((size_t)ch);
}

// ── MALLA ───────────────────────────────────────────────────────────────────────────────────────
void HosOcean::init(const Params& p) {
    m_p = p;
    m_p.n = nextPow2(std::max(4, p.n));
    m_p.order = std::clamp(p.order, 1, 4);
    const int n = m_p.n;
    // Con el truncamiento consistente ningún producto pasa de M+1 factores: (M+1)/2·N los desdobla.
    m_np = nextPow2((int)std::ceil(0.5 * (m_p.order + 1) * n));
    m_fN.init(n); m_fP.init(m_np);
    m_fN.par = &m_parallel; m_fP.par = &m_parallel;   // (también tras mover el objeto)
    const size_t NP = (size_t)m_np * m_np;
    m_kx.assign(NP, 0.0); m_ky.assign(NP, 0.0); m_kk.assign(NP, 0.0); m_keep.assign(NP, 0);
    m_lnSx = m_lnSy = 0.0; m_ride = nullptr;
    for (int j = 0; j < m_np; ++j) for (int i = 0; i < m_np; ++i) {
        const int ii = i < m_np / 2 ? i : i - m_np, jj = j < m_np / 2 ? j : j - m_np;
        // Los modos del estado: |índice| < N/2 (sin Nyquist, que no tiene pareja conjugada).
        m_keep[(size_t)j * m_np + i] = std::abs(ii) < n / 2 && std::abs(jj) < n / 2;
    }
    // Las tablas fijas de la malla: −k de cada modo de la rellenada, y dónde va cada modo del estado (sin Nyquist).
    m_negIdx.resize(NP);
    for (int j = 0; j < m_np; ++j) for (int i = 0; i < m_np; ++i)
        m_negIdx[(size_t)j * m_np + i] = (uint32_t)(((m_np - j) % m_np) * m_np + (m_np - i) % m_np);
    m_padIdx.assign((size_t)n * n, -1);
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i)
        if (i != n / 2 && j != n / 2) m_padIdx[(size_t)j * n + i] = (int32_t)((size_t)idxP(j) * m_np + idxP(i));
    rebuildWavenumbers();
    m_eh.assign((size_t)n * n, 0.0); m_ph.assign((size_t)n * n, 0.0);
    m_eta.assign((size_t)n * n, 0.0);
    m_buf.assign(NP, 0.0);
    for (auto* v : { &m_e, &m_ex, &m_ey, &m_fx, &m_fy, &m_W, &m_acc, &m_d, &m_air, &m_d2, &m_acc2 }) v->assign(NP, 0.0);
    m_bufB.assign(NP, 0.0);
    for (auto& v : m_Wn) v.assign(NP, 0.0);
    for (auto* v : { &m_Wlo, &m_W2, &m_W2lo }) v->assign(NP, 0.0);
    m_D.assign((size_t)m_p.order * (m_p.order + 1) / 2, std::vector<double>(NP, 0.0));
    for (auto& v : m_epow) v.assign(NP, 0.0);
    m_gust.assign(NP, 0.0);
    m_nu.assign(NP, 0.0); m_breakers.clear(); m_nuCount = 0; m_breakTotal = 0; m_breakB = 0; m_breakS = 0;
    m_sink.clear(); m_dz.clear();
    m_phiM.assign((size_t)m_p.order + 1, std::vector<cplx>(NP, 0.0));
    m_time = 0.0; m_gustT = -1e300; m_windOn = false; m_U = glm::dvec2(0.0);
    linearOp(n);
}

void HosOcean::rebuildWavenumbers() {
    // Los números de onda con el lado de AHORA (Lx, Ly: el trozo se estira con el marco, ver `setRide`).
    const double dkx = 2.0 * kPi / lengthX(), dky = 2.0 * kPi / lengthY();
    for (int j = 0; j < m_np; ++j) for (int i = 0; i < m_np; ++i) {
        const int ii = i < m_np / 2 ? i : i - m_np, jj = j < m_np / 2 ? j : j - m_np;
        const size_t c = (size_t)j * m_np + i;
        m_kx[c] = dkx * ii; m_ky[c] = dky * jj; m_kk[c] = std::hypot(m_kx[c], m_ky[c]);
    }
    m_maxOmCache = -1.0;
    m_negK2.resize(m_kk.size());
    for (size_t c = 0; c < m_kk.size(); ++c) m_negK2[c] = -m_kk[c] * m_kk[c];
    m_dz.clear();   // ∂ⁿ/∂zⁿ por modo: dependen de |k|
}

void HosOcean::setRide(RideFn fn) { m_ride = std::move(fn); }

HosOcean::SurfaceFrame HosOcean::frameAt(double x, double y, double kMax) const {
    SurfaceFrame f;
    const int n = m_p.n;
    const Ride r = m_ride ? m_ride(m_time) : Ride{ m_p.gravity, 0.0, 0.0 };
    const double g = r.gEff;
    f.g = g;
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const size_t c = (size_t)j * n + i;
        const double k = m_kN[c];
        if (!(k > 0.0) || k > kMax) continue;
        const double kx = m_kxN[c], ky = m_kyN[c];
        const cplx e = std::polar(1.0, kx * x + ky * y);
        const cplx p = m_ph[c] * e, h = m_eh[c] * e;
        // Re(i·k·φ̂·e^{ik·x}) = −Im(k·φ̂ e) ; Re(−k_i k_j φ̂ e) ; Re(−g·Kt·η̂ e)
        f.u.x -= kx * p.imag(); f.u.y -= ky * p.imag();
        f.exx -= kx * kx * p.real(); f.eyy -= ky * ky * p.real(); f.exy -= kx * ky * p.real();
        f.az -= g * m_kt[c] * h.real();
    }
    if (m_ride) {   // el marco de este mar (lupa sobre lupa, ver `SurfaceFrame`)
        f.exx += r.exx; f.eyy += r.eyy;
        f.u.x += r.exx * x; f.u.y += r.eyy * y;
    }
    return f;
}

double HosOcean::doubleDomain() {
    // EL TROZO SE DOBLA, el estado sigue: un campo periódico en L lo es en 2L. El modo de número de
    // onda 2π·i/L es el 2i de la malla nueva; los que no caben (|2i| ≥ N/2) son olas que la malla nueva
    // ya no resuelve y se quitan. Devuelve la fracción de energía que se lleva eso.
    Params q = m_p; q.length = 2.0 * m_p.length;
    return remesh(q, 2);
}
void HosOcean::refine() {
    // LA MALLA SE AFINA, el trozo sigue: los coeficientes no dependen de la malla (FFT ÷n²), así que el
    // modo i es el mismo i en la malla de 2N. Exacto: no se pierde ni se inventa nada; solo caben modos
    // más cortos, que el viento ya puede empujar (`windKMax`).
    Params q = m_p; q.n = 2 * m_p.n;
    remesh(q, 1);
}
double HosOcean::coarsen() {
    if (m_p.n < 8) return 0.0;
    Params q = m_p; q.n = m_p.n / 2;
    return remesh(q, 1);
}
double HosOcean::remesh(const Params& q, int kMul) {
    const int n = m_p.n, n2 = q.n;
    const double E0 = energy();
    std::vector<cplx> e((size_t)n2 * n2, 0.0), p((size_t)n2 * n2, 0.0);
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
        const int ni = kMul * ii, nj = kMul * jj;
        if (std::abs(ni) >= n2 / 2 || std::abs(nj) >= n2 / 2) continue;
        const size_t to = (size_t)(nj < 0 ? nj + n2 : nj) * n2 + (ni < 0 ? ni + n2 : ni);
        e[to] = m_eh[(size_t)j * n + i]; p[to] = m_ph[(size_t)j * n + i];
    }
    const double t = m_time;
    const glm::dvec2 U = m_U; const double sh = m_shelter, ph = m_phillips; const bool wind = m_windOn;
    const bool brk = m_breakOn, sink = m_filterOn;
    // El marco y el estiramiento (un trozo pegado a otro mar, `setRide`) siguen: es el mismo trozo con otra malla.
    RideFn ride = std::move(m_ride);
    const double lnSx = m_lnSx, lnSy = m_lnSy;
    init(q);
    if (ride) {
        m_ride = std::move(ride); m_lnSx = lnSx; m_lnSy = lnSy;
        rebuildWavenumbers(); linearOp(m_p.n);
    }
    m_eh = std::move(e); m_ph = std::move(p);
    m_time = t; m_breakOn = brk; m_filterOn = sink;
    if (wind) setWind(U, sh, ph);
    refreshEta();
    return E0 > 0.0 ? 1.0 - energy() / E0 : 0.0;
}

void HosOcean::froudeScale(double s) {
    if (!(s > 0.0) || s == 1.0) return;
    const double s2 = s * s, s3 = s2 * s;
    Params q = m_p; q.length *= s2; q.depth *= s2;
    std::vector<cplx> e = m_eh, p = m_ph;
    for (auto& v : e) v *= s2;
    for (auto& v : p) v *= s3;
    const double t = m_time * s;
    const glm::dvec2 U = m_U * s; const double sh = m_shelter, ph = m_phillips; const bool wind = m_windOn;
    const bool brk = m_breakOn, sink = m_filterOn; const double sinkMul = m_sinkMul;
    init(q);
    m_eh = std::move(e); m_ph = std::move(p);
    m_time = t; m_breakOn = brk; m_filterOn = sink; m_sinkMul = sinkMul;
    if (wind) setWind(U, sh, ph);
    refreshEta();
}

namespace { constexpr uint32_t kSaveMagic = 0x31534F48u; }   // "HOS1"
bool HosOcean::save(const char* path) const {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const uint32_t magic = kSaveMagic;
    const int32_t n = m_p.n, order = m_p.order;
    const double hdr[8] = { m_p.length, m_p.depth, m_p.gravity, m_time, m_U.x, m_U.y, m_shelter, m_phillips };
    bool ok = std::fwrite(&magic, 4, 1, f) == 1 && std::fwrite(&n, 4, 1, f) == 1 && std::fwrite(&order, 4, 1, f) == 1
           && std::fwrite(hdr, sizeof hdr, 1, f) == 1
           && std::fwrite(m_eh.data(), sizeof(cplx), m_eh.size(), f) == m_eh.size()
           && std::fwrite(m_ph.data(), sizeof(cplx), m_ph.size(), f) == m_ph.size();
    ok = (std::fclose(f) == 0) && ok;
    return ok;
}
bool HosOcean::load(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    uint32_t magic = 0; int32_t n = 0, order = 0; double hdr[8];
    bool ok = std::fread(&magic, 4, 1, f) == 1 && magic == kSaveMagic && std::fread(&n, 4, 1, f) == 1
           && std::fread(&order, 4, 1, f) == 1 && std::fread(hdr, sizeof hdr, 1, f) == 1 && n >= 4 && n <= 8192;
    std::vector<cplx> e, p;
    if (ok) {
        e.resize((size_t)n * n); p.resize((size_t)n * n);
        ok = std::fread(e.data(), sizeof(cplx), e.size(), f) == e.size() && std::fread(p.data(), sizeof(cplx), p.size(), f) == p.size();
    }
    std::fclose(f);
    if (!ok) return false;
    Params q; q.n = n; q.order = order; q.length = hdr[0]; q.depth = hdr[1]; q.gravity = hdr[2];
    const bool brk = m_breakOn, sink = m_filterOn;
    init(q);
    m_breakOn = brk; m_filterOn = sink;
    m_eh = std::move(e); m_ph = std::move(p);
    m_time = hdr[3];
    setWind(glm::dvec2(hdr[4], hdr[5]), hdr[6], hdr[7]);
    refreshEta();
    return true;
}

int HosOcean::idxP(int i) const {
    const int n = m_p.n;
    const int ii = i < n / 2 ? i : i - n;
    return ii >= 0 ? ii : ii + m_np;
}
void HosOcean::pad(const std::vector<cplx>& sN, std::vector<cplx>& sP) const {
    sP.assign((size_t)m_np * m_np, 0.0);
    for (size_t c = 0; c < sN.size(); ++c) if (m_padIdx[c] >= 0) sP[(size_t)m_padIdx[c]] = sN[c];
}
void HosOcean::unpad(const std::vector<cplx>& sP, std::vector<cplx>& sN) const {
    sN.resize(m_padIdx.size());
    for (size_t c = 0; c < sN.size(); ++c) sN[c] = m_padIdx[c] >= 0 ? sP[(size_t)m_padIdx[c]] : cplx(0.0);
}
double HosOcean::dzMult(double k, int nz) const {
    // ∂ⁿ/∂zⁿ en z = 0 de cosh(k(z+h))/cosh(kh)·e^{ik·x} (o e^{kz} en agua honda): kⁿ, por tanh(kh) si
    // n es impar.
    if (nz == 0) return 1.0;
    const double kn = nz == 1 ? k : std::pow(k, nz);   // pow(k, 1) = k exacto (y era la mitad del coste de `linearOp`)
    if (m_p.depth > 0.0 && (nz & 1)) return kn * std::tanh(k * m_p.depth);
    return kn;
}
template <class Mult>
void HosOcean::toPhys(const std::vector<cplx>& s, Mult mult, std::vector<double>& out) {
    const size_t NP = s.size();
    forRange(&m_parallel, NP, [&](size_t b, size_t e) {
        for (size_t c = b; c < e; ++c) m_buf[c] = s[c] == cplx(0.0) ? cplx(0.0) : s[c] * mult(c);
    });
    m_fP.inverseBand(m_buf, m_p.n / 2);   // la entrada es un espectro del estado relleno: cero fuera de |índice| < N/2
    forRange(&m_parallel, NP, [&](size_t b, size_t e) { for (size_t c = b; c < e; ++c) out[c] = m_buf[c].real(); });
}
void HosOcean::toSpecP(const std::vector<double>& phys, std::vector<cplx>& out) {
    const size_t NP = phys.size();
    forRange(&m_parallel, NP, [&](size_t b, size_t e) { for (size_t c = b; c < e; ++c) m_buf[c] = phys[c]; });
    m_fP.forwardBand(m_buf, m_p.n / 2);
    out.resize(NP);
    // Truncar a los modos del estado: lo que un producto echa por encima no existe en esta malla.
    forRange(&m_parallel, NP, [&](size_t b, size_t e) { for (size_t c = b; c < e; ++c) out[c] = m_keep[c] ? m_buf[c] : cplx(0.0); });
}
__attribute__((optimize("tree-vectorize", "vect-cost-model=dynamic")))
void HosOcean::toPhys2(const std::vector<cplx>& sA, Mul ma, std::vector<double>& outA,
                       const std::vector<cplx>& sB, Mul mb, std::vector<double>& outB) {
    // A + i·B: los dos campos son reales (espectros hermíticos), así que la parte real es A y la imaginaria B.
    // s·r = (re·r, im·r); s·(i·r) = (−im·r, re·r); A + i·B = (A.re − B.im, A.im + B.re).
    const size_t NP = sA.size();
    const double* a = reinterpret_cast<const double*>(sA.data());
    const double* b = reinterpret_cast<const double*>(sB.data());
    double* o = reinterpret_cast<double*>(m_buf.data());
    forRange(&m_parallel, NP, [&](size_t lo, size_t hi) {
        for (size_t c = lo; c < hi; ++c) {
            const double ar = a[2 * c], ai = a[2 * c + 1], br = b[2 * c], bi = b[2 * c + 1];
            const double fa = ma.v ? ma.v[c] : 1.0, fb = mb.v ? mb.v[c] : 1.0;
            const double Ar = ma.imag ? -ai * fa : ar * fa, Ai = ma.imag ? ar * fa : ai * fa;
            const double Br = mb.imag ? -bi * fb : br * fb, Bi = mb.imag ? br * fb : bi * fb;
            o[2 * c] = Ar - Bi; o[2 * c + 1] = Ai + Br;
        }
    });
    m_fP.inverseBand(m_buf, m_p.n / 2);
    const double* r = reinterpret_cast<const double*>(m_buf.data());
    forRange(&m_parallel, NP, [&](size_t lo, size_t hi) {
        for (size_t c = lo; c < hi; ++c) { outA[c] = r[2 * c]; outB[c] = r[2 * c + 1]; }
    });
}
void HosOcean::toSpecP2(const std::vector<double>& physA, std::vector<cplx>& outA,
                        const std::vector<double>& physB, std::vector<cplx>& outB) {
    // Z = F(A + i·B): Â(k) = (Z(k) + Z(−k)*)/2, B̂(k) = (Z(k) − Z(−k)*)/(2i). Truncado como `toSpecP`.
    const size_t NP = physA.size();
    forRange(&m_parallel, NP, [&](size_t b, size_t e) { for (size_t c = b; c < e; ++c) m_buf[c] = cplx(physA[c], physB[c]); });
    m_fP.forwardBand(m_buf, m_p.n / 2);
    outA.resize(NP); outB.resize(NP);
    forRange(&m_parallel, NP, [&](size_t b, size_t e) {
        for (size_t c = b; c < e; ++c) {
            if (!m_keep[c]) { outA[c] = outB[c] = 0.0; continue; }
            const cplx z = m_buf[c], zm = std::conj(m_buf[m_negIdx[c]]);
            outA[c] = 0.5 * (z + zm);
            outB[c] = cplx(0.0, -0.5) * (z - zm);
        }
    });
}

// ── ESTADO ──────────────────────────────────────────────────────────────────────────────────────
void HosOcean::setState(const Field& eta, const Field& phiS) {
    const int n = m_p.n;
    const double dx = m_p.length / n;
    std::vector<cplx> a((size_t)n * n), b((size_t)n * n);
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        a[(size_t)j * n + i] = eta ? eta(i * dx, j * dx) : 0.0;
        b[(size_t)j * n + i] = phiS ? phiS(i * dx, j * dx) : 0.0;
    }
    m_fN.forward(a); m_fN.forward(b);
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i)
        if (i == n / 2 || j == n / 2) a[(size_t)j * n + i] = b[(size_t)j * n + i] = 0.0;
    m_eh = std::move(a); m_ph = std::move(b);
    refreshEta();
}
void HosOcean::setSpectralState(const std::vector<cplx>& eh, const std::vector<cplx>& ph, double time, bool refresh) {
    if (eh.size() != m_eh.size() || ph.size() != m_ph.size()) return;
    m_eh = eh; m_ph = ph; m_time = time;
    if (refresh) refreshEta();
}
void HosOcean::refreshEta() {
    std::vector<cplx> a = m_eh;
    m_fN.inverse(a);
    for (size_t c = 0; c < a.size(); ++c) m_eta[c] = a[c].real();
}

void HosOcean::setWind(const glm::dvec2& U, double sheltering, double phillips) {
    m_U = U; m_shelter = sheltering; m_phillips = phillips;
    m_windOn = glm::length(U) >= 0.5;
    m_gustT = -1e300;
}

void HosOcean::refreshGusts(double t) {
    // PHILLIPS, como en `WaterColumns::refreshGusts`, pero periódico en el trozo: cada octava tiene
    // un número entero de celdas de red a lo largo de L (la más cercana a 4·U²/g / 2^o).
    const double g = m_p.gravity, Us = glm::length(m_U), L = m_p.length;
    const double life = std::max(HosOcean::kGustLife * Us / g, 1e-3);
    const double kf = std::floor(t / life), wB = t / life - kf, wA = 1.0 - wB;
    const double norm = 1.0 / std::sqrt(wA * wA + wB * wB);
    const int64_t k0 = (int64_t)kf;
    const glm::dvec2 Uc = 0.8 * m_U;
    const double L0 = 4.0 * Us * Us / g, dxN = L / m_p.n, dxP = L / m_np;
    const double amp = m_phillips * kRhoAir / kRhoWater * 1.3e-3 * Us * Us;
    // Octavas de 4·U²/g hacia abajo HASTA LA MALLA (Andoni, 2026-10-24: la turbulencia tiene remolinos
    // de todos los tamaños; con 3 octavas las olas cortas no recibían semilla). Pesos 1/2^o, normados
    // con la serie entera (suma 2): la amplitud de cada octava no depende de la malla.
    const double wsum = 2.0;
    std::fill(m_gust.begin(), m_gust.end(), 0.0);
    m_gustT = t;
    if (amp == 0.0) return;   // sin ráfagas (Phillips 0): nada que hacer (antes se hacía el ruido y se multiplicaba por 0)
    // MISMOS NÚMEROS QUE `periodicNoise` PUNTO A PUNTO, más barato: x solo depende de i e y solo de j (la celda, la
    // fracción suavizada, por columna y por fila), los hashes de los P×P nodos en una tabla, y una octava con P = 1
    // (más larga que el trozo: el ruido es su único nodo, constante) sin recorrer los puntos.
    std::vector<int> xi0, xi1, yj0, yj1;
    std::vector<double> xu, yv, tab;
    auto wrap = [](int64_t v, int P) { v %= P; return v < 0 ? v + P : v; };
    auto smooth = [](double t) { return t * t * (3.0 - 2.0 * t); };
    for (int o = 0; o < 40; ++o) {
        const double Lo = L0 / std::ldexp(1.0, o), wo = 1.0 / std::ldexp(1.0, o);
        if (Lo < 2.0 * dxN) break;   // lo que no cabe en dos puntos no se pone (se doblaría)
        const int P = std::max(1, (int)std::lround(L / Lo));
        const double cell = L / P;
        for (int s = 0; s < 2; ++s) {
            const int64_t kk = k0 + s;
            const uint64_t seed = (uint64_t)(kk * 4 + o);
            const double ws = (s == 0 ? wA : wB) * norm * wo;
            if (P == 1) {   // a = h + (h − h)·u = h, b = h, a + (b − a)·v = h: exacto
                const double add = ws * hashUnit(0, 0, seed);
                for (double& v : m_gust) v += add;
                continue;
            }
            const glm::dvec2 shift = Uc * (t - (double)kk * life);
            tab.resize((size_t)P * P);
            for (int y = 0; y < P; ++y) for (int x = 0; x < P; ++x) tab[(size_t)y * P + x] = hashUnit(x, y, seed);
            xi0.resize((size_t)m_np); xi1.resize((size_t)m_np); xu.resize((size_t)m_np);
            yj0.resize((size_t)m_np); yj1.resize((size_t)m_np); yv.resize((size_t)m_np);
            for (int i = 0; i < m_np; ++i) {
                const double x = (i * dxP - shift.x) / cell, fx = std::floor(x);
                const int64_t x0 = wrap((int64_t)fx, P);
                xi0[(size_t)i] = (int)x0; xi1[(size_t)i] = (int)wrap(x0 + 1, P); xu[(size_t)i] = smooth(x - fx);
                const double y = (i * dxP - shift.y) / cell, fy = std::floor(y);
                const int64_t y0 = wrap((int64_t)fy, P);
                yj0[(size_t)i] = (int)y0; yj1[(size_t)i] = (int)wrap(y0 + 1, P); yv[(size_t)i] = smooth(y - fy);
            }
            forRows(m_np, [&](int j) {
                const double* r0 = tab.data() + (size_t)yj0[(size_t)j] * P;
                const double* r1 = tab.data() + (size_t)yj1[(size_t)j] * P;
                const double v = yv[(size_t)j];
                double* out = m_gust.data() + (size_t)j * m_np;
                for (int i = 0; i < m_np; ++i) {
                    const int a0 = xi0[(size_t)i], a1 = xi1[(size_t)i];
                    const double u = xu[(size_t)i];
                    const double a = r0[a0] + (r0[a1] - r0[a0]) * u;
                    const double b = r1[a0] + (r1[a1] - r1[a0]) * u;
                    out[i] += ws * (a + (b - a) * v);
                }
            });
        }
    }
    for (double& v : m_gust) v *= amp / wsum;
    // El aire solo empuja lo RESUELTO (ver kWindPointsPerWave): fuera los modos más cortos (solo hacen falta los
    // modos del estado: FFT por banda, mismos números).
    for (size_t c = 0; c < m_gust.size(); ++c) m_buf[c] = m_gust[c];
    m_fP.forwardBand(m_buf, m_p.n / 2);
    for (size_t c = 0; c < m_buf.size(); ++c) if (!(m_keep[c] && m_kk[c] <= windKMax()) || foreign(m_kk[c])) m_buf[c] = 0.0;
    m_fP.inverseBand(m_buf, m_p.n / 2);
    for (size_t c = 0; c < m_gust.size(); ++c) m_gust[c] = m_buf[c].real();
}

void HosOcean::airPressure(double t) {
    // p/ρw de las ráfagas (el abrigo va en Fourier: `shelter`). Cambian a la escala U/g: se rehacen
    // cada décima de ella (como en las columnas), no en cada evaluación.
    const double Us = glm::length(m_U);
    if (t - m_gustT >= kGustRefresh * Us / m_p.gravity || t < m_gustT) refreshGusts(t);
    std::copy(m_gust.begin(), m_gust.end(), m_air.begin());
}
void HosOcean::shelter(const std::vector<cplx>& eh, const std::vector<cplx>& ph, std::vector<cplx>& dph) const {
    // EL AIRE EMPUJA LAS OLAS, CON LA LEY MEDIDA (`AirOnWater::kPlant`, Plant 1982): γ/ω = β·(u*/c)²·cos θ para la
    // energía de cada ola, mientras vaya más despacio que el viento en su dirección; freno si va contra él. Como PRESIÓN
    // en fase con la pendiente, modo a modo: p̂ = X·(i·k)·A da a la ola A una tasa γ_A = (ω·k/g)·X, así que
    // X = β·u*²·cos θ·g·k/ω² (en agua honda g·k/ω² = 1: una presión de β·u*²·cos θ por la pendiente, sin depender de c).
    // Cada modo de Fourier lleva DOS olas, la que va hacia +k y la que va hacia −k: A = ½(η̂ + i·(ω/g)·φ̂) y
    // B = ½(η̂ − i·(ω/g)·φ̂). `m_shelter` escala la ley (kShelter = ×1). (Antes: Jeffreys, ver `AirOnWater`.)
    const double g = m_p.gravity, Us = glm::length(m_U), kMaxW = windKMax();
    if (!(Us > 0.0)) return;
    const double beta = AirOnWater::kPlant * (m_shelter / AirOnWater::kShelter);
    const double us2 = AirOnWater::dragCd(Us) * Us * Us;
    const cplx I(0.0, 1.0);
    for (size_t c = 0; c < eh.size(); ++c) {
        const double w = m_om[c], k = m_kN[c];
        if (!(w > 0.0) || !(k > 0.0) || k > kMaxW || foreign(k)) continue;   // solo lo resuelto (y lo propio)
        const double cp = w / k, Ua = m_U.x * m_ux[c] + m_U.y * m_uy[c], cosA = Ua / Us, fk = k / m_kt[c];   // g·k/ω²
        // A va hacia +k (cos θ = cosA), B hacia −k (−cosA). Con el viento: hasta que la ola lo alcanza.
        const double xa = (cosA > 0.0 && cp >= Ua) ? 0.0 : beta * us2 * cosA * fk;
        const double xb = (cosA < 0.0 && cp >= -Ua) ? 0.0 : -beta * us2 * cosA * fk;
        if (xa == 0.0 && xb == 0.0) continue;
        const cplx A = 0.5 * (eh[c] + I * (w / g) * ph[c]), B = 0.5 * (eh[c] - I * (w / g) * ph[c]);
        dph[c] -= xa * (I * k) * A + xb * (-I * k) * B;
    }
}

// ── EL LADO DERECHO: Zakharov con W del desarrollo HOS ────────────────────────────────────────
__attribute__((optimize("tree-vectorize", "vect-cost-model=dynamic")))
void HosOcean::rhs(const std::vector<cplx>& eh, const std::vector<cplx>& ph, double t,
                   std::vector<cplx>& deh, std::vector<cplx>& dph) {
    const int M = m_p.order;
    const size_t NP = (size_t)m_np * m_np;
    const double g = m_p.gravity;
    std::vector<cplx>& EP = m_phiM[0];   // η̂ rellenado (el hueco 0 de φ^(m) no se usa para φ)
    pad(eh, EP);
    pad(ph, m_phiM[1]);
    const cplx I(0.0, 1.0);
    if (m_dz.size() != (size_t)M + 2) {   // ∂ⁿ/∂zⁿ por modo, n = 0..M+1, de una vez (antes `pow` en cada evaluación)
        // Se rehace cada vez que el trozo se estira (`rebuildWavenumbers`: cada subpaso con marco): kⁿ por productos
        // (con `pow` era la mitad del subpaso de un nivel pequeño), por tanh(kh) si n es impar, como `dzMult`.
        m_dz.assign((size_t)M + 2, std::vector<double>(NP, 0.0));
        const bool finite = m_p.depth > 0.0;
        for (size_t c = 0; c < NP; ++c) {
            const double k = m_kk[c], th = finite ? std::tanh(k * m_p.depth) : 1.0;
            double kn = 1.0;
            m_dz[0][c] = 1.0;
            for (int nz = 1; nz <= M + 1; ++nz) { kn *= k; m_dz[nz][c] = (nz & 1) ? kn * th : kn; }
        }
    }
    // LOS CAMPOS EN PUNTOS, DE DOS EN DOS (dos reales por FFT compleja, como la GPU): η, ∇η, ∇φs y ∂zφs.
    toPhys2(EP, Mul{}, m_e, EP, Mul{ m_kx.data(), true }, m_ex);
    toPhys2(EP, Mul{ m_ky.data(), true }, m_ey, m_phiM[1], Mul{ m_kx.data(), true }, m_fx);
    {
        const std::vector<double>& dz1 = m_dz[1];
        toPhys2(m_phiM[1], Mul{ m_ky.data(), true }, m_fy, m_phiM[1], Mul{ dz1.data(), false }, m_D[dIdx(1, 0)]);
    }
    // ηᵏ/k!
    forRange(&m_parallel, NP, [&](size_t b, size_t e) {
        for (int k = 1; k <= M; ++k)
            for (size_t c = b; c < e; ++c) m_epow[k][c] = (k == 1 ? m_e[c] : m_epow[k - 1][c] * m_e[c] / k);
    });
    // LAS DERIVADAS EN z DE CADA φ^(m), UNA VEZ: D(m, k) = ∂^{k+1}φ^(m)/∂z^{k+1} (m + k ≤ M). Las piden W y también
    // los φ^(m) siguientes:
    //   φ^(m) = −Σ_{k=1}^{m−1} ηᵏ/k! · ∂ᵏφ^(m−k)/∂zᵏ = −Σ ηᵏ/k! · D(m−k, k−1)   (en z = 0)
    for (int m = 1; m <= M; ++m) {
        if (m >= 2) {
            forRange(&m_parallel, NP, [&](size_t b, size_t e) {
                for (size_t c = b; c < e; ++c) m_acc[c] = 0.0;
                for (int k = 1; k <= m - 1; ++k) {
                    const std::vector<double>& d = m_D[dIdx(m - k, k - 1)];
                    for (size_t c = b; c < e; ++c) m_acc[c] -= m_epow[k][c] * d[c];
                }
            });
            toSpecP(m_acc, m_phiM[m]);
        }
        // Las D(m, k) que faltan, de dos en dos (la D(1, 0) ya va con los campos de arriba).
        int k = m == 1 ? 1 : 0;
        for (; k + 1 <= M - m; k += 2) {
            const std::vector<double>& da = m_dz[k + 1];
            const std::vector<double>& db = m_dz[k + 2];
            toPhys2(m_phiM[m], Mul{ da.data(), false }, m_D[dIdx(m, k)], m_phiM[m], Mul{ db.data(), false }, m_D[dIdx(m, k + 1)]);
        }
        if (k <= M - m) {
            const std::vector<double>& da = m_dz[k + 1];
            toPhys(m_phiM[m], [&](size_t c) { return cplx(da[c]); }, m_D[dIdx(m, k)]);
        }
    }
    if (m_windOn) airPressure(t);
    // LA ROTURA (ver `detectBreaking`): 2·ν·∇² en las dos ecuaciones donde una cresta rompe. Con banda ajena
    // (`setForeignBand`) va aparte, para quitarle esa banda (ahí la pone otro).
    const bool visc = !m_breakers.empty();
    const bool viscSplit = visc && m_fHi > m_fLo;
    auto addOwnVisc = [&](std::vector<cplx>& spec, const std::vector<double>& lap) {
        const size_t NPv = m_acc.size();
        for (size_t c = 0; c < NPv; ++c) m_acc[c] = 2.0 * m_nu[c] * lap[c];
        toSpecP(m_acc, m_buf3);
        for (size_t c = 0; c < NPv; ++c) if (!foreign(m_kk[c])) spec[c] += m_buf3[c];
    };
    // ∇²η y ∇²φs para la rotura (m_d, m_d2), juntos.
    if (visc) toPhys2(EP, Mul{ m_negK2.data(), false }, m_d, m_phiM[1], Mul{ m_negK2.data(), false }, m_d2);
    // EN CADA PUNTO, DE UNA PASADA (repartida):
    // W POR ÓRDENES: W^(n) = Σ_{m+k=n} ηᵏ/k! · ∂^{k+1}φ^(m)/∂z^{k+1}. Por órdenes porque las
    // ecuaciones se truncan de forma CONSISTENTE (West et al. 1987): cada producto, hasta el orden M.
    // ⚠️ Con las ecuaciones enteras ((1 + |∇η|²)·W² con W de orden M) había productos de hasta 8
    // factores: la malla 2N no los desdobla, y la ola baja perdía un 0,3 % de energía en 60 periodos
    // sin romper; la empinada reventaba igual con rotura que sin ella (medido).
    // Las sumas que piden las ecuaciones: W hasta M y hasta M−2; W² hasta M y hasta M−2. Y con ellas
    // ∂η/∂t = −∇η·∇φs + W + |∇η|²·W, y ∂φs/∂t = −g·η − ½|∇φs|² + ½·W² + ½|∇η|²·W², cada término hasta el orden M.
    // (Las mismas pasadas vectorizables de siempre, cada una sobre el tramo de puntos de cada hilo: los mismos números.)
    const double nl = M >= 2 ? 1.0 : 0.0;
    forRange(&m_parallel, NP, [&](size_t b, size_t e) {
        for (int n = 1; n <= M; ++n) std::fill(m_Wn[n].begin() + (long)b, m_Wn[n].begin() + (long)e, 0.0);
        for (int m = 1; m <= M; ++m)
            for (int k = 0; k <= M - m; ++k) {
                const double* d = m_D[dIdx(m, k)].data();
                double* Wn = m_Wn[m + k].data();
                if (k == 0) for (size_t c = b; c < e; ++c) Wn[c] += d[c];
                else { const double* ek = m_epow[k].data(); for (size_t c = b; c < e; ++c) Wn[c] += ek[c] * d[c]; }
            }
        std::fill(m_W.begin() + (long)b, m_W.begin() + (long)e, 0.0);
        std::fill(m_Wlo.begin() + (long)b, m_Wlo.begin() + (long)e, 0.0);
        std::fill(m_W2.begin() + (long)b, m_W2.begin() + (long)e, 0.0);
        std::fill(m_W2lo.begin() + (long)b, m_W2lo.begin() + (long)e, 0.0);
        for (int n = 1; n <= M; ++n)
            for (size_t c = b; c < e; ++c) { m_W[c] += m_Wn[n][c]; if (n <= M - 2) m_Wlo[c] += m_Wn[n][c]; }
        for (int a = 1; a <= M; ++a) for (int bb = 1; a + bb <= M; ++bb)
            for (size_t c = b; c < e; ++c) {
                const double w2 = m_Wn[a][c] * m_Wn[bb][c];
                m_W2[c] += w2;
                if (a + bb <= M - 2) m_W2lo[c] += w2;
            }
        for (size_t c = b; c < e; ++c) {
            const double sl = m_ex[c] * m_ex[c] + m_ey[c] * m_ey[c];
            m_acc[c] = -nl * (m_ex[c] * m_fx[c] + m_ey[c] * m_fy[c]) + m_W[c] + sl * m_Wlo[c]
                     + (visc && !viscSplit ? 2.0 * m_nu[c] * m_d[c] : 0.0);
            m_acc2[c] = -g * m_e[c] - 0.5 * nl * (m_fx[c] * m_fx[c] + m_fy[c] * m_fy[c]) + 0.5 * m_W2[c] + 0.5 * sl * m_W2lo[c]
                      - (m_windOn ? m_air[c] : 0.0) + (visc && !viscSplit ? 2.0 * m_nu[c] * m_d2[c] : 0.0);
        }
    });
    toSpecP2(m_acc, m_buf2, m_acc2, m_bufB);
    if (viscSplit) { addOwnVisc(m_buf2, m_d); addOwnVisc(m_bufB, m_d2); }
    unpad(m_buf2, deh);
    unpad(m_bufB, dph);
    if (m_windOn && m_shelter > 0.0) shelter(eh, ph, dph);
}

double HosOcean::maxOmega() const {
    if (m_maxOmCache >= 0.0) return m_maxOmCache;   // hasta que cambien los k (`rebuildWavenumbers`, `linearOp`)
    double w = 0.0;
    for (size_t c = 0; c < m_kk.size(); ++c) {
        if (!m_keep[c]) continue;
        const double k = m_kk[c];
        w = std::max(w, std::sqrt(m_p.gravity * (m_p.depth > 0.0 ? k * std::tanh(k * m_p.depth) : k)));
    }
    m_maxOmCache = w;
    return w;
}

void HosOcean::linearOp(int n) {
    // Kt = ∂φ/∂z por unidad de φ en la superficie (|k| o |k|·tanh(|k|h)) y ω = √(g·Kt) de cada modo.
    const size_t NN = (size_t)n * n;
    m_kt.assign(NN, 0.0); m_om.assign(NN, 0.0); m_kN.assign(NN, 0.0); m_ux.assign(NN, 0.0); m_uy.assign(NN, 0.0);
    m_kxN.assign(NN, 0.0); m_kyN.assign(NN, 0.0);
    ++m_omVer; m_maxOmCache = -1.0;   // las ω cambian: fuera lo guardado (`propagate`, `maxOmega`)
    const double dkx = 2.0 * kPi / lengthX(), dky = 2.0 * kPi / lengthY();
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const int ii = i < n / 2 ? i : i - n, jj = j < n / 2 ? j : j - n;
        const size_t c = (size_t)j * n + i;
        // Sin estirar, la cuenta de siempre (bit a bit: estados guardados, la GPU, el servidor).
        const double k = dkx == dky ? dkx * std::hypot((double)ii, (double)jj) : std::hypot(dkx * ii, dky * jj);
        const double kt = dzMult(k, 1);
        m_kt[c] = kt; m_om[c] = std::sqrt(m_p.gravity * kt); m_kN[c] = k;
        m_kxN[c] = dkx * ii; m_kyN[c] = dky * jj;
        if (k > 0.0) { m_ux[c] = dkx * ii / k; m_uy[c] = dky * jj / k; }
    }
}
void HosOcean::propagate(double tau, std::vector<cplx>& e, std::vector<cplx>& p) const {
    // La parte LINEAL, exacta: cada modo gira en su (η, φ) a su ω. Con ω = 0 (el modo medio), el límite.
    // Los coeficientes de cada τ se guardan mientras no cambien las ω (`linearOp`): el RK4 usa solo h/2 y h, 6 veces
    // por subpaso. Los mismos números (las mismas cuentas, hechas una vez).
    PropCache* pc = nullptr;
    for (auto& q : m_prop) if (q.tau == tau && q.ver == m_omVer && q.cs.size() == e.size()) pc = &q;
    if (!pc) {
        pc = &m_prop[m_propNext]; m_propNext = (m_propNext + 1) % 2;
        const double g = m_p.gravity;
        pc->tau = tau; pc->ver = m_omVer;
        pc->cs.resize(e.size()); pc->a.resize(e.size()); pc->b.resize(e.size());
        for (size_t c = 0; c < e.size(); ++c) {
            const double w = m_om[c], cs = std::cos(w * tau), sn = std::sin(w * tau);
            pc->cs[c] = cs;
            pc->a[c] = w > 0.0 ? m_kt[c] / w * sn : 0.0;
            pc->b[c] = w > 0.0 ? g / w * sn : g * tau;
        }
    }
    const double* C = pc->cs.data(); const double* A = pc->a.data(); const double* B = pc->b.data();
    for (size_t c = 0; c < e.size(); ++c) {
        const cplx en = C[c] * e[c] + A[c] * p[c], pn = -B[c] * e[c] + C[c] * p[c];
        e[c] = en; p[c] = pn;
    }
}
void HosOcean::carryLinear(double dt, double kMax) {
    if (!(dt != 0.0)) return;
    const double g = m_p.gravity;
    for (size_t c = 0; c < m_eh.size(); ++c) {
        if (m_kN[c] > kMax) continue;
        const double w = m_om[c], cs = std::cos(w * dt), sn = std::sin(w * dt);
        const double a = w > 0.0 ? m_kt[c] / w * sn : 0.0, b = w > 0.0 ? g / w * sn : g * dt;
        const cplx en = cs * m_eh[c] + a * m_ph[c], pn = -b * m_eh[c] + cs * m_ph[c];
        m_eh[c] = en; m_ph[c] = pn;
    }
    m_time += dt;
}
void HosOcean::nonlinear(const std::vector<cplx>& eh, const std::vector<cplx>& ph, double t,
                         std::vector<cplx>& de, std::vector<cplx>& dp) {
    rhs(eh, ph, t, de, dp);
    const double g = m_p.gravity;
    for (size_t c = 0; c < de.size(); ++c) { de[c] -= m_kt[c] * ph[c]; dp[c] += g * eh[c]; }
    // EL MARCO (ver `setRide`): el agua del trozo se aplasta con el estiramiento y siente otra gravedad.
    if (m_ride) {
        const Ride r = m_ride(t);
        const double D = r.exx + r.eyy, dg = r.gEff - g;
        for (size_t c = 0; c < de.size(); ++c) { de[c] -= D * eh[c]; dp[c] -= dg * eh[c]; }
    }
    // F3: las fuentes que pone otro en la banda ajena (ver `setForeignBand`), ola a ola.
    if (m_rateA.size() == de.size()) {   // (otra malla tras `coarsen`/`refine`: tasas viejas, fuera)
        const cplx I(0.0, 1.0);
        for (size_t c = 0; c < de.size(); ++c) {
            const double gA = m_rateA[c], gB = m_rateB[c], w = m_om[c];
            if ((gA == 0.0 && gB == 0.0) || !(w > 0.0)) continue;
            const cplx dA = 0.25 * gA * (eh[c] + I * (w / g) * ph[c]), dB = 0.25 * gB * (eh[c] - I * (w / g) * ph[c]);
            de[c] += dA + dB; dp[c] += -I * (g / w) * (dA - dB);
        }
    }
}

void HosOcean::setForeignBand(double kLo, double kHi) {
    if (kLo == m_fLo && kHi == m_fHi) return;
    m_fLo = kLo; m_fHi = kHi;
    m_gustT = -1e300;   // las ráfagas se rehacen sin la banda
}
void HosOcean::setBandRates(std::vector<double> rateA, std::vector<double> rateB) {
    ++m_rateVer;
    if (rateA.size() != m_eh.size() || rateB.size() != m_eh.size()) { m_rateA.clear(); m_rateB.clear(); return; }
    m_rateA = std::move(rateA); m_rateB = std::move(rateB);
}
void HosOcean::nonlinearTendency(const std::vector<cplx>& eh, const std::vector<cplx>& ph, std::vector<cplx>& deh,
                                 std::vector<cplx>& dph) {
    const bool wind = m_windOn;
    std::vector<Breaker> br;
    br.swap(m_breakers);   // sin rotura (rhs la mira por `m_breakers`)
    m_windOn = false;
    rhs(eh, ph, m_time, deh, dph);
    m_windOn = wind;
    br.swap(m_breakers);
    const double g = m_p.gravity;
    for (size_t c = 0; c < deh.size(); ++c) { deh[c] -= m_kt[c] * ph[c]; dph[c] += g * eh[c]; }
}
void HosOcean::sourceTendency(std::vector<cplx>& deh, std::vector<cplx>& dph) {
    const size_t NN = m_eh.size(), NP = (size_t)m_np * m_np;
    deh.assign(NN, 0.0); dph.assign(NN, 0.0);
    std::vector<cplx> tmp;
    if (m_windOn) {
        airPressure(m_time);
        for (size_t c = 0; c < NP; ++c) m_acc[c] = -m_air[c];
        toSpecP(m_acc, m_buf2); unpad(m_buf2, dph);
    }
    if (!m_breakers.empty()) {
        std::vector<cplx>& P = m_phiM[0];
        for (int f = 0; f < 2; ++f) {
            pad(f == 0 ? m_eh : m_ph, P);
            toPhys(P, [&](size_t c) { return cplx(-m_kk[c] * m_kk[c]); }, m_d);
            for (size_t c = 0; c < NP; ++c) m_acc[c] = 2.0 * m_nu[c] * m_d[c];
            toSpecP(m_acc, m_buf2);
            for (size_t c = 0; c < NP; ++c) if (foreign(m_kk[c])) m_buf2[c] = 0.0;
            unpad(m_buf2, tmp);
            std::vector<cplx>& out = f == 0 ? deh : dph;
            for (size_t c = 0; c < NN; ++c) out[c] += tmp[c];
        }
    }
    if (m_windOn && m_shelter > 0.0) shelter(m_eh, m_ph, dph);
    if (m_satOn) {   // la saturación: dA/dt = −½Γ_A·A, dB/dt = −½Γ_B·B
        std::vector<double> gA, gB;
        saturationRates(gA, gB);
        const double g = m_p.gravity;
        for (size_t c = 0; c < NN; ++c) {
            const double w = m_om[c];
            if (!(w > 0.0) || (gA[c] == 0.0 && gB[c] == 0.0)) continue;
            const cplx I(0.0, 1.0);
            const cplx A = 0.5 * (m_eh[c] + I * (w / g) * m_ph[c]), B = 0.5 * (m_eh[c] - I * (w / g) * m_ph[c]);
            const cplx dA = -0.5 * gA[c] * A, dB = -0.5 * gB[c] * B;
            deh[c] += dA + dB; dph[c] += -I * (g / w) * (dA - dB);
        }
    }
}

void HosOcean::saturationRates(std::vector<double>& gA, std::vector<double>& gB) {
    // Intervalos de |k| en razón kR (los de los modelos espectrales, ~1,1-1,25) y de dirección de 10°. La varianza de
    // cada ola (|A|², la de A va hacia +k, la de B hacia −k: sumadas dan ⟨η²⟩) a su intervalo; F·k·dk·dθ = esa
    // varianza, así que B = k²/Δk · Σ_θ' V(k, θ')·cos²(θ − θ'), en ±80°.
    // (Las mismas cuentas, más baratas: las olas con aritmética real, sin reservar memoria, el peso direccional una vez
    // y la suma sin los pesos cero —sumar +0 a algo ≥ 0 no cambia nada—. Ver `saturationBins`.)
    saturationBins();
    const size_t NN = m_eh.size();
    gA.assign(NN, 0.0); gB.assign(NN, 0.0);
    m_satMax = 0.0;
    SatScratch& S = m_sat;
    if (S.nr <= 0) return;
    constexpr int nd = SatScratch::kDirs;
    const double g = m_p.gravity;
    const int nr = S.nr;
    S.V.assign((size_t)nr * nd, 0.0);
    for (size_t c = 0; c < NN; ++c) {
        if (S.binA[c] < 0) continue;
        const double w = m_om[c], q = w / g;
        const double er = m_eh[c].real(), ei = m_eh[c].imag(), pr = m_ph[c].real(), pi = m_ph[c].imag();
        const double Ar = 0.5 * (er - q * pi), Ai = 0.5 * (ei + q * pr), Br = 0.5 * (er + q * pi), Bi = 0.5 * (ei - q * pr);
        // std::norm, no re² + im²: en libstdc++ (sin fast-math) es |z|², y así salen los mismos números de siempre.
        S.V[(size_t)S.binA[c]] += std::norm(cplx(Ar, Ai)); S.V[(size_t)S.binB[c]] += std::norm(cplx(Br, Bi));
    }
    S.rate.assign((size_t)nr * nd, 0.0);
    for (int r = 0; r < nr; ++r) {
        const double k0 = S.kMin * std::exp(r * S.lr), kc = k0 * std::sqrt(kSatR), dk = k0 * (kSatR - 1.0);
        const double wc = std::sqrt(g * dzMult(kc, 1));
        const double* Vr = S.V.data() + (size_t)r * nd;
        for (int d = 0; d < nd; ++d) {
            double s = 0.0;
            for (int e = 0; e < nd; ++e) {
                const double cw = S.cw[(size_t)((d - e + nd) % nd)];
                if (cw != 0.0) s += cw * Vr[e];
            }
            const double Bs = kc * kc / dk * s;
            m_satMax = std::max(m_satMax, Bs / kSatBr);
            const double x = std::max(Bs - kSatBr, 0.0) / kSatBr;
            S.rate[(size_t)r * nd + d] = kSatC * wc * x * x;
        }
    }
    for (size_t c = 0; c < NN; ++c) {
        if (S.binA[c] < 0 || foreign(m_kN[c])) continue;
        gA[c] = S.rate[(size_t)S.binA[c]]; gB[c] = S.rate[(size_t)S.binB[c]];
    }
}
std::atomic<long> HosOcean::s_satVerifyBad{ 0 };
void HosOcean::saturationBins() {
    // Los intervalos de cada modo: dependen solo de los k (se rehacen cuando cambian: `linearOp`, cada subpaso si el
    // trozo va con un marco).
    SatScratch& S = m_sat;
    const size_t NN = m_eh.size();
    if (S.ver == m_omVer && S.binA.size() == NN) return;
    S.ver = m_omVer;
    constexpr int nd = SatScratch::kDirs;
    if (S.cw.empty()) {
        S.cw.assign(nd, 0.0);
        for (int d = 0; d < nd; ++d) {
            double a = 2.0 * kPi * d / nd;
            if (a > kPi) a -= 2.0 * kPi;
            S.cw[(size_t)d] = std::abs(a) <= kSatHalfAngle + 1e-9 ? std::cos(a) * std::cos(a) : 0.0;
        }
    }
    S.binA.assign(NN, -1); S.binB.assign(NN, -1);
    double kMin = 1e300, kMax = 0.0;
    for (size_t c = 0; c < NN; ++c) if (m_om[c] > 0.0) { kMin = std::min(kMin, m_kN[c]); kMax = std::max(kMax, m_kN[c]); }
    S.nr = 0;
    if (!(kMax > kMin)) return;
    const double lr = std::log(kSatR);
    const int nr = (int)std::floor(std::log(kMax / kMin) / lr) + 1;
    S.kMin = kMin; S.lr = lr; S.nr = nr;
    auto rBin = [&](double k) { return std::clamp((int)std::floor(std::log(k / kMin) / lr), 0, nr - 1); };
    auto dBin = [&](double th) { th /= 2.0 * kPi; th -= std::floor(th); return (int)std::floor(th * nd) % nd; };
    // EL ANILLO, una vez por (|i|, |j|): |k| = hypot(dkx·i, dky·j) es el MISMO double para (±i, ±j) (4× menos log).
    // LA DIRECCIÓN, SIN atan2 casi nunca: solo hace falta el intervalo de 10°. El cuadrante por los signos (0°, 90°,
    // 180° y 270° son bordes) y dentro, el último borde θ_d con sin(θ − θ_d)·|k| = u_d × k ≥ 0. Se fía solo si el modo
    // queda a más de kSatEdge rad de los dos bordes de su intervalo: la cuenta de siempre (atan2, /2π, ×36) yerra
    // ~1e-14 rad, así que ahí dan el mismo intervalo; si no (los ejes, o pegado a un borde), atan2 como siempre. Con
    // ese margen, la ola B (θ + 180°, y 180° es borde) va al intervalo de la A + 18.
    const int n = m_p.n, h = n / 2;
    S.rTab.assign((size_t)(h + 1) * (h + 1), -1);
    if (S.ux.empty()) {
        S.ux.resize(nd + 1); S.uy.resize(nd + 1);
        for (int d = 0; d <= nd; ++d) { S.ux[(size_t)d] = std::cos(2.0 * kPi * d / nd); S.uy[(size_t)d] = std::sin(2.0 * kPi * d / nd); }
    }
    {   // los intervalos de los cuatro ejes (ver abajo), con la cuenta de siempre
        const double ax[4][2] = { { 1.0, 0.0 }, { -1.0, 0.0 }, { 0.0, 1.0 }, { 0.0, -1.0 } };   // (y, x)
        for (int a = 0; a < 4; ++a) {
            const double th = std::atan2(ax[a][0], ax[a][1]);
            S.axisA[a] = dBin(th); S.axisB[a] = dBin(th + kPi);
        }
    }
    constexpr double kSatEdge = 1e-9;
    // EL ANILLO SIN log casi nunca, igual: el último borde kMin·kRʳ ≤ k, si queda a más de kSatEdge (relativo) de los
    // dos bordes de su anillo (los de los extremos no cuentan: ahí manda el clamp); si no, el log de siempre.
    S.edge.resize((size_t)nr + 1);
    for (int r = 0; r <= nr; ++r) S.edge[(size_t)r] = kMin * std::exp(r * lr);
    auto ring = [&](double k) {
        int r = 0;
        while (r + 1 < nr && S.edge[(size_t)r + 1] <= k) ++r;
        const bool loOk = r == 0 || k / S.edge[(size_t)r] - 1.0 > kSatEdge;
        const bool hiOk = r == nr - 1 || 1.0 - k / S.edge[(size_t)r + 1] > kSatEdge;
        int out;
        if (loOk && hiOk) {
            out = r;
            static const bool verify = std::getenv("HOS_SAT_VERIFY") != nullptr;
            if (verify && out != rBin(k)) { std::fprintf(stderr, "HOS_SAT_VERIFY: anillo distinto (k %.17g)\n", k); ++s_satVerifyBad; }
        } else { out = rBin(k); ++S.fallbacks; }
        return out;
    };
    constexpr int perQ = nd / 4;
    S.fallbacks = 0;
    for (int j = 0; j < n; ++j) {
        const int jj = j < h ? j : j - n;
        for (int i = 0; i < n; ++i) {
            const size_t c = (size_t)j * n + i;
            if (!(m_om[c] > 0.0)) continue;
            const int ii = i < h ? i : i - n;
            int& rr = S.rTab[(size_t)std::abs(jj) * (h + 1) + (size_t)std::abs(ii)];
            if (rr < 0) rr = ring(m_kN[c]);
            const int r = rr;
            const double x = m_kxN[c], y = m_kyN[c], k = m_kN[c];
            int dA = -1;
            if (x == 0.0 || y == 0.0) {
                // SOBRE UN EJE: atan2 da lo mismo sea cual sea |k| (π/2, −π/2, +0 o π), así que sus intervalos son cuatro
                // constantes, con la cuenta de siempre (y +π de la ola B tal cual: ahí el redondeo puede caer a un lado).
                const int ax = x == 0.0 ? (y > 0.0 ? 0 : 1) : (x > 0.0 ? 2 : 3);
                S.binA[c] = r * nd + S.axisA[ax]; S.binB[c] = r * nd + S.axisB[ax];
                static const bool verifyAx = std::getenv("HOS_SAT_VERIFY") != nullptr;
                if (verifyAx) {
                    const double th = std::atan2(y, x);
                    if (S.binA[c] != r * nd + dBin(th) || S.binB[c] != r * nd + dBin(th + kPi)) {
                        std::fprintf(stderr, "HOS_SAT_VERIFY: intervalo distinto en el eje (%d, %d)\n", ii, jj);
                        ++s_satVerifyBad;
                    }
                }
                continue;
            }
            {
                const int q = y > 0.0 ? (x > 0.0 ? 0 : 1) : (x < 0.0 ? 2 : 3);
                int d = q * perQ;
                double sLo = 1.0, sHi = 1.0;   // distancia (seno) al borde de abajo y al de arriba; 1 = borde de cuadrante
                for (int e = q * perQ + 1; e < (q + 1) * perQ; ++e) {
                    const double sd = (S.ux[(size_t)e] * y - S.uy[(size_t)e] * x) / k;
                    if (sd >= 0.0) { d = e; sLo = sd; } else { sHi = -sd; break; }
                }
                if (sLo > kSatEdge && sHi > kSatEdge) dA = d;
            }
            if (dA >= 0) {
                S.binA[c] = r * nd + dA; S.binB[c] = r * nd + (dA + nd / 2) % nd;
                static const bool verify = std::getenv("HOS_SAT_VERIFY") != nullptr;   // contraprueba: lo de siempre
                if (verify) {
                    const double th = std::atan2(y, x);
                    if (S.binA[c] != r * nd + dBin(th) || S.binB[c] != r * nd + dBin(th + kPi)) {
                        std::fprintf(stderr, "HOS_SAT_VERIFY: intervalo distinto en el modo (%d, %d)\n", ii, jj);
                        ++s_satVerifyBad;
                    }
                }
                continue;
            }
            ++S.fallbacks;
            const double th = std::atan2(y, x);
            S.binA[c] = r * nd + dBin(th); S.binB[c] = r * nd + dBin(th + kPi);
        }
    }
}

void HosOcean::saturationSink(double h) {
    // Exacta en el subpaso con las tasas del principio (como el sumidero de la cola). El factor de cada intervalo una
    // vez (la tasa de un modo ES la de su intervalo: el mismo número que con una exp por modo).
    std::vector<double>& gA = m_sat.gA;
    std::vector<double>& gB = m_sat.gB;
    saturationRates(gA, gB);
    SatScratch& S = m_sat;
    S.fac.resize(S.rate.size());
    for (size_t i = 0; i < S.rate.size(); ++i) S.fac[i] = std::exp(-0.5 * S.rate[i] * h);
    const double g = m_p.gravity;
    const cplx I(0.0, 1.0);
    for (size_t c = 0; c < m_eh.size(); ++c) {
        if (gA[c] == 0.0 && gB[c] == 0.0) continue;
        const double w = m_om[c];
        const cplx A = 0.5 * (m_eh[c] + I * (w / g) * m_ph[c]) * S.fac[(size_t)S.binA[c]];
        const cplx B = 0.5 * (m_eh[c] - I * (w / g) * m_ph[c]) * S.fac[(size_t)S.binB[c]];
        m_eh[c] = A + B; m_ph[c] = -I * (g / w) * (A - B);
    }
}

void HosOcean::detectBreaking(double t) {
    // ── DÓNDE ROMPE: el agua de la cresta adelanta a su cresta ──────────────────────────────────
    // Barthelemy et al. (2018), el que usa el HOS de Seiffert y Ducrozet (2018): una cresta rompe
    // cuando la velocidad horizontal del agua en ella pasa de 0,85 veces la velocidad de la cresta.
    // El flujo potencial no puede volcar: es dónde el modelo deja de valer (como el frente hidrostático
    // de las columnas). La cresta y su velocidad, de la SEÑAL ANALÍTICA del campo: Z = Σ A(k)·e^{ik·x}
    // (cada ola una vez, la que va hacia +k̂, ver `shelter`), fase θ = arg Z, número de onda local
    // ∇θ, frecuencia local −∂θ/∂t, y c = ω/|k| hacia ∇θ.
    // ── CUÁNTO DISIPA: Tian, Perlin y Choi (2012) ──────────────────────────────────────────────────
    // Medido en canal: con la pendiente S_b, el número de onda k_b y la frecuencia ω_b en el arranque,
    // k_b·L = 24,3·S_b − 1,5, ω_b·T = 18,4·S_b + 1,4, k_b·H = 0,87·R_b − 0,3 (R_b ≥ 0,5, el de una ola
    // simétrica: el que se toma). Viscosidad ν = 0,02·H·L/T, en L por delante de la cresta, durante T.
    refreshEta();   // la cota de AHORA (la de `m_eta` es la del final del último `step`)
    m_breakers.erase(std::remove_if(m_breakers.begin(), m_breakers.end(), [t](const Breaker& b) { return t >= b.tEnd; }),
                     m_breakers.end());
    const int n = m_p.n;
    const size_t NN = (size_t)n * n;
    const double g = m_p.gravity, L = m_p.length, dx = L / n;
    const cplx I(0.0, 1.0);
    std::vector<cplx> Z(NN), Zx(NN), Zy(NN), Zw(NN), Fx(NN), Fy(NN), Ex(NN), Ey(NN);
    for (size_t c = 0; c < NN; ++c) {
        const double w = m_om[c];
        const cplx A = w > 0.0 ? 0.5 * (m_eh[c] + I * (w / g) * m_ph[c]) : cplx(0.0);
        Z[c] = A; Zx[c] = I * m_kxN[c] * A; Zy[c] = I * m_kyN[c] * A; Zw[c] = w * A;
        Fx[c] = I * m_kxN[c] * m_ph[c]; Fy[c] = I * m_kyN[c] * m_ph[c];
        Ex[c] = I * m_kxN[c] * m_eh[c]; Ey[c] = I * m_kyN[c] * m_eh[c];
    }
    for (auto* v : { &Z, &Zx, &Zy, &Zw, &Fx, &Fy, &Ex, &Ey }) m_fN.inverse(*v);
    const size_t before = m_breakers.size();
    auto inside = [&](double x, double y) {
        for (const Breaker& b : m_breakers) {
            double rx = x - b.x, ry = y - b.y;
            rx -= L * std::round(rx / L); ry -= L * std::round(ry / L);
            const double along = rx * b.dx + ry * b.dy, across = -rx * b.dy + ry * b.dx;
            if (along > -b.halfW && along < b.len && std::abs(across) < b.halfW) return true;
        }
        return false;
    };
    // ω de la ola que rompe: la de la señal analítica, pero DENTRO de un factor 2 de la de su k por la
    // dispersión. Donde las olas se cruzan la fase casi se para y la señal da ω ≈ 0: con ella la rotura
    // duraba T = (18,4·S + 1,4)/ω — medido, 7 800 s — y en minutos la mitad del trozo tenía viscosidad
    // de rotura, no se detectaba ninguna nueva y el mar se apagaba (`hos_breaking_diag`, HOS_DIAG_EVERY).
    auto omegaOf = [&](double kl) { return std::sqrt(g * dzMult(kl, 1)); };
    auto add = [&](double x, double y, double ddx, double ddy, double kl, double wl, double Sb) {
        const double w0 = omegaOf(kl);
        wl = std::clamp(wl, 0.5 * w0, 2.0 * w0);
        Breaker b;
        b.x = x; b.y = y; b.dx = ddx; b.dy = ddy;
        b.len = std::max(24.3 * Sb - 1.5, 1.0) / kl;
        const double T = (18.4 * Sb + 1.4) / wl, H = (0.87 * 0.5 - 0.3) / kl;
        b.nu = 0.02 * H * b.len / T;
        b.halfW = kPi / kl;   // medio largo de onda a cada lado: la cresta que rompe, no el mar entero
        b.tEnd = t + T;
        m_breakers.push_back(b);
        ++m_breakTotal;
    };
    // EL RESPALDO DE TIAN (Andoni, 2026-10-24): su propio criterio, pendiente S = −∂η/∂ξ ≥ 0,95, el que
    // diseñaron para que la cara que se pone vertical rompa antes del "desastre numérico". En un mar
    // ancho de olas cortas la señal analítica da crestas y c poco fiables y B llegaba tarde (medido:
    // reventaba en g·t/U ≈ 860 con 550 roturas). k y ω, los de la señal analítica en ese punto si
    // valen; si no, los de la ola más corta que empuja el viento.
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const size_t c = (size_t)j * n + i;
        const double ex = Ex[c].real(), ey = Ey[c].real(), sl = std::hypot(ex, ey);
        if (!m_useS || sl < kBreakSlope) continue;
        const double x = i * dx, y = j * dx;
        if (inside(x, y)) continue;
        const double z2 = std::norm(Z[c]);
        double kl = 0.0, wl = 0.0;
        if (z2 > 0.0) {
            kl = std::hypot((std::conj(Z[c]) * Zx[c]).imag(), (std::conj(Z[c]) * Zy[c]).imag()) / z2;
            wl = (std::conj(Z[c]) * Zw[c]).real() / z2;
        }
        if (!(kl > 0.0) || !(wl > 0.0) || kl > 2.0 * kPi / (2.0 * dx)) { kl = windKMax(); wl = std::sqrt(g * dzMult(kl, 1)); }
        // La cara de delante baja hacia −∇η: la cresta queda medio cuarto de onda detrás.
        const double ddx = -ex / sl, ddy = -ey / sl, back = 0.25 * kPi / kl;
        add(x - back * ddx, y - back * ddy, ddx, ddy, kl, wl, sl);
        ++m_breakS;
    }
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const size_t c = (size_t)j * n + i;
        const double z2 = std::norm(Z[c]);
        if (!m_useB || !(z2 > 0.0) || m_eta[c] <= 0.0) continue;
        // Solo la cresta (±π/8 de fase): cos(arg Z) ≥ 0,92. Sin atan2 ni cos: Re Z < 0 queda fuera, y si no, cos² =
        // (Re Z)²/|Z|² frente a 0,92² con margen (las dos cuentas yerran ~1e-16); dentro del margen, la de siempre. El
        // mismo resultado (era el último atan2 por punto del paso).
        {
            const double re = Z[c].real();
            if (re < 0.0) continue;
            const double q = re * re / z2;
            constexpr double kC2 = 0.92 * 0.92, kM = 1e-8;
            if (q < kC2 - kM) continue;
            if (q <= kC2 + kM && std::cos(std::arg(Z[c])) < 0.92) continue;
        }
        const double kx = (std::conj(Z[c]) * Zx[c]).imag() / z2, ky = (std::conj(Z[c]) * Zy[c]).imag() / z2;
        const double kl = std::hypot(kx, ky), wl = (std::conj(Z[c]) * Zw[c]).real() / z2;
        if (!(kl > 0.0) || !(wl > 0.0)) continue;
        // Sin una cresta que se pueda leer (ω de la señal lejos de la de su k), c = ω/k no es la
        // velocidad de ninguna cresta y "u > 0,85·c" se cumplía en falso: no se mira.
        if (const double w0 = omegaOf(kl); wl < 0.5 * w0 || wl > 2.0 * w0) continue;
        const double ddx = kx / kl, ddy = ky / kl, cl = wl / kl;
        // Velocidad del agua en la superficie hacia donde va la ola: ∇φs − W·∇η, con W lineal (en la
        // cresta ∇η ≈ 0: la corrección es pequeña).
        const double u = Fx[c].real() * ddx + Fy[c].real() * ddy;
        if (u <= kBreakB * cl) continue;
        const double x = i * dx, y = j * dx;
        if (inside(x, y)) continue;
        // La pendiente de la cara de delante (S = −∂η/∂ξ), la mayor en un cuarto de onda por delante.
        double Sb = 0.0;
        const double quarter = 0.5 * kPi / kl;
        for (double a = 0.0; a <= quarter; a += 0.5 * dx) {
            const double s0 = surfaceAt(x + (a - 0.5 * dx) * ddx, y + (a - 0.5 * dx) * ddy);
            const double s1 = surfaceAt(x + (a + 0.5 * dx) * ddx, y + (a + 0.5 * dx) * ddy);
            Sb = std::max(Sb, -(s1 - s0) / dx);
        }
        add(x, y, ddx, ddy, kl, wl, Sb);
        ++m_breakB;
    }
    if (m_breakers.size() == before && m_breakers.size() == m_nuCount) return;
    // ν en la malla rellenada (la máxima de las roturas que tocan cada punto). Cada rotura solo
    // recorre su caja (periódica): recorrer la malla entera por rotura era un cuarto del paso con
    // ~1 000 roturas (medido con perf).
    std::fill(m_nu.begin(), m_nu.end(), 0.0);
    const double dxP = L / m_np;
    for (const Breaker& b : m_breakers) {
        const double R = std::hypot(std::max(b.len, b.halfW), b.halfW);
        const int r = std::min(m_np / 2, (int)std::ceil(R / dxP) + 1);
        const int ci = (int)std::floor(b.x / dxP), cj = (int)std::floor(b.y / dxP);
        for (int dj = -r; dj <= r; ++dj) for (int di = -r; di <= r; ++di) {
            const double rx = (ci + di) * dxP - b.x, ry = (cj + dj) * dxP - b.y;
            const double along = rx * b.dx + ry * b.dy, across = -rx * b.dy + ry * b.dx;
            if (!(along > -b.halfW && along < b.len && std::abs(across) < b.halfW)) continue;
            const int i = ((ci + di) % m_np + m_np) % m_np, j = ((cj + dj) % m_np + m_np) % m_np;
            double& v = m_nu[(size_t)j * m_np + i];
            v = std::max(v, b.nu);
        }
    }
    m_nuCount = m_breakers.size();
}

HosOcean::BreakerStats HosOcean::breakerStats() const {
    BreakerStats st;
    st.active = (int)m_breakers.size();
    for (const Breaker& b : m_breakers) { st.maxLifeS = std::max(st.maxLifeS, b.tEnd - m_time); st.maxLenM = std::max(st.maxLenM, std::max(b.len, 2.0 * b.halfW)); }
    size_t on = 0;
    for (double v : m_nu) { on += v > 0.0; st.maxNu = std::max(st.maxNu, v); }
    st.viscousFraction = m_nu.empty() ? 0.0 : (double)on / (double)m_nu.size();
    double k2 = 0.0;
    for (double k : m_kN) k2 = std::max(k2, k * k);   // los modos del estado (lo demás se tira al volver)
    st.diffNumber = 2.0 * st.maxNu * k2 * m_lastH;
    return st;
}

void HosOcean::tailSink(double h) {
    // ── EL SUMIDERO DE LA COLA: lo que la cascada no lineal empuja por debajo de la malla sale ─────
    // En la Tierra la energía sigue bajando a olas más cortas y se va (microrrotura, capilaridad). Aquí
    // la última ola que cabe no tiene a quién dársela y se amontona ("bloqueo espectral"). Filtro de
    // Hou y Li (2007), σ(κ) = exp(−36·κ³⁶) por dirección (κ = |índice|/(N/2)): no toca el 80 % de los
    // modos (σ > 0,99) y se come el último tramo. Aplicado como TASA (σ elevado a ω_máx·h): el mismo
    // efecto por segundo sea cual sea el subpaso.
    const int n = m_p.n;
    const double e = m_sinkMul * maxOmega() * h;
    if (m_sink.size() != m_eh.size()) {
        m_sink.assign(m_eh.size(), 1.0);
        for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
            const double ki = std::abs((double)(i < n / 2 ? i : i - n)) / (0.5 * n);
            const double kj = std::abs((double)(j < n / 2 ? j : j - n)) / (0.5 * n);
            m_sink[(size_t)j * n + i] = -36.0 * (std::pow(ki, 36.0) + std::pow(kj, 36.0));   // ln σ
        }
    }
    for (size_t c = 0; c < m_eh.size(); ++c) {
        if (m_sink[c] > -1e-12) continue;
        const double f = std::exp(m_sink[c] * e);
        m_eh[c] *= f; m_ph[c] *= f;
    }
}

void HosOcean::step(double dt) {
    m_lastSub = 0;
    if (!(dt > 0.0)) return;
    // RK4 con FACTOR INTEGRANTE: la parte lineal (cada ola a su ω) se integra EXACTA y el RK4 solo
    // lleva lo no lineal. Con RK4 a secas la ola de pico perdía (ω·h)⁶/72 de energía por subpaso
    // (medido: −1,7e-4 en 20 periodos; en el arranque, 10⁴ periodos, un 8 % falso).
    // El subpaso lo pone la ola más corta: ω·h ≤ 2 (lo lineal va exacto; el RK4 aguanta hasta ~2,8 y
    // lo no lineal es más lento). Medido (2026-10-24, Andoni: "avanzando el tiempo"): ω·h 1 / 2 / 3 →
    // Stokes igual (+2,18 %), ola sola sin viento −3e-6 / −8e-5 / −5e-4 de energía en 100 s, mar con
    // viento Hs 0,0784 / 0,0784 / 0,0783 m; el 2 es la mitad de tiempo que el 1.
    const int sub = std::max(1, (int)std::ceil(dt * maxOmega() / 2.0));
    const double h = dt / sub;
    m_lastH = h;
    const size_t NN = m_eh.size();
    // Los del RK4, de la casa (sin reservar memoria en cada paso).
    auto& W = m_rk;
    for (auto* v : { &W.et, &W.pt, &W.ea, &W.pa }) v->resize(NN);
    auto &e1 = W.e1, &p1 = W.p1, &e2 = W.e2, &p2 = W.p2, &e3 = W.e3, &p3 = W.p3, &e4 = W.e4, &p4 = W.p4;
    auto &et = W.et, &pt = W.pt, &ea = W.ea, &pa = W.pa, &e3p = W.e3p, &p3p = W.p3p, &eF = W.eF, &pF = W.pF;
    for (int s = 0; s < sub; ++s) {
        const double t = m_time;
        // EL TROZO SE ESTIRA (ver `setRide`): los k del subpaso, con el lado a medio subpaso (segundo orden en
        // e·h; e ~ pendiente larga·ω larga, e·h ≪ 1); al acabar, el lado del final.
        Ride rm;
        if (m_ride) {
            rm = m_ride(t + 0.5 * h);
            const double lx = m_lnSx, ly = m_lnSy;
            m_lnSx = lx + 0.5 * h * rm.exx; m_lnSy = ly + 0.5 * h * rm.eyy;
            rebuildWavenumbers(); linearOp(m_p.n);
            m_lnSx = lx; m_lnSy = ly;
        }
        if (m_breakOn) detectBreaking(t);
        nonlinear(m_eh, m_ph, t, e1, p1);
        // y2 = E(h/2)·(y + h/2·k1)
        for (size_t c = 0; c < NN; ++c) { et[c] = m_eh[c] + 0.5 * h * e1[c]; pt[c] = m_ph[c] + 0.5 * h * p1[c]; }
        propagate(0.5 * h, et, pt);
        nonlinear(et, pt, t + 0.5 * h, e2, p2);
        // y3 = E(h/2)·y + h/2·k2
        ea = m_eh; pa = m_ph; propagate(0.5 * h, ea, pa);
        for (size_t c = 0; c < NN; ++c) { et[c] = ea[c] + 0.5 * h * e2[c]; pt[c] = pa[c] + 0.5 * h * p2[c]; }
        nonlinear(et, pt, t + 0.5 * h, e3, p3);
        // y4 = E(h)·y + h·E(h/2)·k3
        e3p = e3; p3p = p3; propagate(0.5 * h, e3p, p3p);
        eF = m_eh; pF = m_ph; propagate(h, eF, pF);
        for (size_t c = 0; c < NN; ++c) { et[c] = eF[c] + h * e3p[c]; pt[c] = pF[c] + h * p3p[c]; }
        nonlinear(et, pt, t + h, e4, p4);
        // y' = E(h)·y + h/6·(E(h)·k1 + 2·E(h/2)·(k2 + k3) + k4)
        propagate(h, e1, p1);
        for (size_t c = 0; c < NN; ++c) { e2[c] += e3[c]; p2[c] += p3[c]; }
        propagate(0.5 * h, e2, p2);
        for (size_t c = 0; c < NN; ++c) {
            m_eh[c] = eF[c] + h / 6.0 * (e1[c] + 2.0 * e2[c] + e4[c]);
            m_ph[c] = pF[c] + h / 6.0 * (p1[c] + 2.0 * p2[c] + p4[c]);
        }
        if (m_filterOn) tailSink(h);
        if (m_satOn) saturationSink(h);
        if (m_ride) { m_lnSx += h * rm.exx; m_lnSy += h * rm.eyy; }
        m_time += h;
        ++m_lastSub;
    }
    if (m_ride) { rebuildWavenumbers(); linearOp(m_p.n); }   // los k del lado de ahora (para quien consulte)
    refreshEta();
}

// ── CONSULTAS ───────────────────────────────────────────────────────────────────────────────────
double HosOcean::surfaceAt(double x, double y) const {
    const int n = m_p.n;
    const double dx = m_p.length / n;
    const double fx = x / dx, fy = y / dx;
    const double ix = std::floor(fx), iy = std::floor(fy);
    auto w = [n](int64_t v) { v %= n; return (int)(v < 0 ? v + n : v); };
    const int x0 = w((int64_t)ix), y0 = w((int64_t)iy), x1 = w(x0 + 1), y1 = w(y0 + 1);
    const double u = fx - ix, v = fy - iy;
    auto at = [&](int i, int j) { return m_eta[(size_t)j * n + i]; };
    return (at(x0, y0) * (1 - u) + at(x1, y0) * u) * (1 - v) + (at(x0, y1) * (1 - u) + at(x1, y1) * u) * v;
}
double HosOcean::significantHeight() const {
    double s = 0.0, s2 = 0.0;
    for (double e : m_eta) { s += e; s2 += e * e; }
    const double n = (double)m_eta.size(), m = s / n;
    if (!std::isfinite(s2)) return s2;   // que un estado roto se vea (max(0, NaN) da 0)
    return 4.0 * std::sqrt(std::max(0.0, s2 / n - m * m));
}
double HosOcean::energy() {
    // Potencial ½·g·⟨η²⟩ + cinética: la integral de ½|∇φ|² en el volumen es, por Green, ½ de la de
    // φ·∂φ/∂n sobre la superficie, y ∂φ/∂n·dS = ∂η/∂t·dx (la condición cinemática): ½·⟨φs·∂η/∂t⟩.
    // Exacta también con olas empinadas (½·⟨φs·W⟩ solo lo es en lineal). En Fourier (Parseval).
    std::vector<cplx> de, dp;
    const bool wind = m_windOn;
    m_windOn = false;   // el aire no entra en ∂η/∂t, pero así no toca las ráfagas
    rhs(m_eh, m_ph, m_time, de, dp);
    m_windOn = wind;
    double ep = 0.0, ek = 0.0;
    for (size_t c = 0; c < m_eh.size(); ++c) { ep += std::norm(m_eh[c]); ek += (std::conj(m_ph[c]) * de[c]).real(); }
    return 0.5 * m_p.gravity * ep + 0.5 * ek;
}
std::vector<double> HosOcean::spectrum() const {
    std::vector<double> s(m_eh.size());
    for (size_t c = 0; c < s.size(); ++c) s[c] = std::norm(m_eh[c]);
    return s;
}
bool HosOcean::needsDoubling(double peakModes, double khLimit, bool* tooFineOut) const {
    return needsDoublingOf(m_eh, m_p.n, m_p.length, peakModes, khLimit, tooFineOut);
}
bool HosOcean::needsDoublingOf(const std::vector<cplx>& eh, int n, double length, double peakModes, double khLimit,
                               bool* tooFineOut) {
    // Las mismas cuentas que el arranque (`hos_spinup`): el modo de más |η̂|² (sin el 0).
    // Hs DEL ESPECTRO (Parseval: con la FFT ÷N², ⟨η²⟩ − ⟨η⟩² = Σ|η̂|² sin el modo 0), no de η en la malla: quien
    // lleva solo los coeficientes (el espejo de `OpenSea`, el estado que vuelve de la GPU) no tiene η al día.
    if (eh.size() != (size_t)n * n || n <= 0) return false;
    int bi = 0, bj = 0; double best = 0.0, var = 0.0;
    for (int j = 0; j < n; ++j) for (int i = 0; i < n; ++i) {
        const double v = std::norm(eh[(size_t)j * n + i]);
        if (i || j) var += v;
        if (v > best && (i || j)) { best = v; bi = i; bj = j; }
    }
    const double kk = std::hypot((double)(bi < n / 2 ? bi : bi - n), (double)(bj < n / 2 ? bj : bj - n));
    const double kPi = 3.141592653589793;
    const double hs = 4.0 * std::sqrt(var);
    const double kp = 2.0 * kPi * kk / length;
    const bool tooFine = kPi * n / length * hs > khLimit;
    if (tooFineOut) *tooFineOut = tooFine && kk > peakModes;
    return kk > 0.0 && (kk <= peakModes || tooFine) && hs * kp > 0.01;
}

} // namespace Haruka::Physics::Fluid
