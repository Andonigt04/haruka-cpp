#pragma once

#include "ProcGraph.h"
#include <random>

namespace Haruka::Tools {  namespace ProcGraph {

/// A lattice index wrapped into [0, n) (n ≤ 0: unwrapped). What makes a noise PERIODIC: its cells repeat every n.
inline int wrapCell(int i, int n) { return n > 0 ? ((i % n) + n) % n : i; }
/// The cells a period holds at a cell size, and the cell size that fits it exactly (period > 0).
inline int periodCells(float period, float cell) { return std::max(1, (int)std::lround(period / std::max(cell, 1e-6f))); }

// ===========================================================================
// Perlin noise node
// ===========================================================================
class PerlinNode : public Node {
public:
    /// period > 0: the noise repeats every `period` in x and y (the scale is fitted so a whole number of cells fills it).
    PerlinNode(int seed = 0, float scale = 2.0f, float period = 0.0f)
        : m_seed(seed), m_scale(scale), m_period(period) {}

    std::string name() const override { return "Perlin Noise"; }
    std::vector<SocketDesc> inputs() const override {
        return {{"Scale", DataType::Float, Value::Float(m_scale)},
                {"Seed",  DataType::Int,   Value::Int(m_seed)}};
    }
    std::vector<SocketDesc> outputs() const override {
        return {{"Value", DataType::Float}};
    }

    void evaluate(const Value* inputs, int, Value* outputs, int,
                  float x, float y, float z) override {
        float s = inputs[0].asFloat();
        float sx = s == 0 ? 1.0f : s;
        int se = (int)((uint32_t)m_seed + (uint32_t)inputs[1].asInt());  // suma con vuelta (sin UB)
        if (m_period > 0.0f) {
            const int P = periodCells(m_period, sx);
            const float c = m_period / (float)P;
            outputs[0] = Value::Float(perlinPeriodic(x / c, y / c, z / c, se, P, P));
            return;
        }
        outputs[0] = Value::Float(perlin(x / sx, y / sx, z / sx, se));
    }

    static float perlin(float x, float y, float z, int seed = 0);
    /// perlin() whose lattice repeats every px cells in x and py in y (≤ 0: not in that axis).
    static float perlinPeriodic(float x, float y, float z, int seed, int px, int py);

private:
    int m_seed;
    float m_scale;
    float m_period = 0.0f;
};

// ===========================================================================
// Voronoi node
// ===========================================================================
class VoronoiNode : public Node {
public:
    enum class Metric { Euclidean, Manhattan, Chebyshev };
    enum class Output { F1, F2, F1F2, Cell, Edge };

    VoronoiNode(int seed = 0, float scale = 2.0f,
                Metric metric = Metric::Euclidean, Output output = Output::F1, float period = 0.0f)
        : m_seed(seed), m_scale(scale), m_metric(metric), m_output(output), m_period(period) {}

    std::string name() const override { return "Voronoi"; }
    std::vector<SocketDesc> inputs() const override {
        return {{"Scale", DataType::Float, Value::Float(m_scale)},
                {"Seed",  DataType::Int,   Value::Int(m_seed)}};
    }
    std::vector<SocketDesc> outputs() const override {
        return {{"Distance", DataType::Float}, {"Cell", DataType::Float}};
    }

    void evaluate(const Value* inputs, int, Value* outputs, int,
                  float x, float y, float z) override;

private:
    template <bool Periodic> void evaluateImpl(Value* outputs, float x, float y, float z, float s, int se, int P);

    int m_seed, m_permSeed = 0;
    float m_scale;
    Metric m_metric;
    Output m_output;
    float m_period = 0.0f;   ///< > 0: repeats every `period` in x and y
};

// ===========================================================================
// FBM — wraps any noise type into fractal Brownian motion
// ===========================================================================
class FBMNode : public Node {
public:
    enum class Mode { Sum, Max, Min, AbsSum };

    FBMNode(int octaves = 4, float lacunarity = 2.0f, float gain = 0.5f,
            Mode mode = Mode::Sum, int seed = 0)
        : m_octaves(octaves), m_lacunarity(lacunarity), m_gain(gain)
        , m_mode(mode), m_seed(seed), m_permSeed(seed) {}

    void setNoiseFn(std::function<float(float, float, float, int)> fn) {
        m_noiseFn = std::move(fn);
    }
    /// Periodic: every octave repeats every `period` in x and y (its frequency fitted to a whole number of cells), with
    /// `fn(x, y, z, seed, cellsX, cellsY)` — e.g. PerlinNode::perlinPeriodic. period ≤ 0 or no fn: as before.
    void setPeriodic(float period, std::function<float(float, float, float, int, int, int)> fn) {
        m_period = period;
        m_periodicFn = std::move(fn);
    }

    /// The Scale input's value when nothing is connected to it (the base frequency; 1 by default).
    void setScale(float s) { m_scaleDefault = s; }

    std::string name() const override { return "FBM"; }
    std::vector<SocketDesc> inputs() const override {
        return {{"Scale", DataType::Float, Value::Float(m_scaleDefault)},
                {"Octaves", DataType::Int, Value::Int((float)m_octaves)},
                {"Lacunarity", DataType::Float, Value::Float(m_lacunarity)},
                {"Gain", DataType::Float, Value::Float(m_gain)},
                {"Seed", DataType::Int, Value::Int(m_seed)}};
    }
    std::vector<SocketDesc> outputs() const override {
        return {{"Value", DataType::Float}};
    }

    void evaluate(const Value* inputs, int, Value* outputs, int,
                  float x, float y, float z) override {
        if (!m_noiseFn) { outputs[0] = Value::Float(0); return; }
        float s = inputs[0].asFloat();
        int oct = std::max(1, inputs[1].asInt());
        float lac = inputs[2].asFloat();
        float gain = inputs[3].asFloat();
        int se = (int)((uint32_t)m_seed + (uint32_t)inputs[4].asInt());  // suma con vuelta (sin UB)
        if (m_period > 0.0f && m_periodicFn) { outputs[0] = Value::Float(periodicSum(x, y, z, s, oct, lac, gain, se)); return; }
        float amp = 1.0f, freq = s, result = 0.0f, maxAmp = 0.0f;
        for (int i = 0; i < oct; i++) {
            float n = m_noiseFn(x * freq, y * freq, z * freq, se + i * 137);
            switch (m_mode) {
                case Mode::Sum:    result += amp * n; maxAmp += amp; break;
                case Mode::Max:    if (amp * n > result) result = amp * n; break;
                case Mode::Min:    if (amp * n < result) result = amp * n; break;
                case Mode::AbsSum: result += amp * std::abs(n); maxAmp += amp; break;
            }
            freq *= lac;
            amp  *= gain;
        }
        outputs[0] = Value::Float((m_mode == Mode::Sum || m_mode == Mode::AbsSum) && maxAmp > 0
                                   ? result / maxAmp : result);
    }

private:
    // The same sum, each octave's frequency fitted to a whole number of cells in the period (kept apart: the plain path
    // stays exactly what it was).
    float periodicSum(float x, float y, float z, float s, int oct, float lac, float gain, int se) const {
        float amp = 1.0f, freq = s, result = 0.0f, maxAmp = 0.0f;
        for (int i = 0; i < oct; i++) {
            const int P = std::max(1, (int)std::lround(m_period * freq));
            const float f = (float)P / m_period;
            const float n = m_periodicFn(x * f, y * f, z * f, se + i * 137, P, P);
            switch (m_mode) {
                case Mode::Sum:    result += amp * n; maxAmp += amp; break;
                case Mode::Max:    if (amp * n > result) result = amp * n; break;
                case Mode::Min:    if (amp * n < result) result = amp * n; break;
                case Mode::AbsSum: result += amp * std::abs(n); maxAmp += amp; break;
            }
            freq *= lac;
            amp  *= gain;
        }
        return (m_mode == Mode::Sum || m_mode == Mode::AbsSum) && maxAmp > 0 ? result / maxAmp : result;
    }

    int m_octaves;
    float m_lacunarity, m_gain;
    Mode m_mode;
    int m_seed, m_permSeed;
    std::function<float(float, float, float, int)> m_noiseFn;
    float m_period = 0.0f;
    std::function<float(float, float, float, int, int, int)> m_periodicFn;
    float m_scaleDefault = 1.0f;
};

// ===========================================================================
// White noise node
// ===========================================================================
class WhiteNode : public Node {
public:
    WhiteNode(int seed = 0, float scale = 2.0f)
        : m_seed(seed), m_scale(scale) {}

    std::string name() const override { return "White Noise"; }
    std::vector<SocketDesc> inputs() const override {
        return {{"Scale", DataType::Float, Value::Float(m_scale)},
                {"Seed",  DataType::Int,   Value::Int(m_seed)}};
    }
    std::vector<SocketDesc> outputs() const override {
        return {{"Value", DataType::Float}};
    }

    void evaluate(const Value* inputs, int, Value* outputs, int,
                  float x, float y, float z) override {
        float s = inputs[0].asFloat();
        if (s == 0) s = 1;
        int se = (int)((uint32_t)m_seed + (uint32_t)inputs[1].asInt());  // suma con vuelta (sin UB)
        outputs[0] = Value::Float(hashFloat((int)std::floor(x / s),
                                            (int)std::floor(y / s),
                                            (int)std::floor(z / s), se));
    }

    static float hashFloat(int ix, int iy, int iz, int seed);

private:
    int m_seed;
    float m_scale;
};

// ===========================================================================
// Inline implementations
// ===========================================================================

inline uint32_t hash32(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15;
    x *= 0x846ca68b; x ^= x >> 16;
    return x;
}

inline float WhiteNode::hashFloat(int ix, int iy, int iz, int seed) {
    uint32_t h = hash32((uint32_t)ix + 1024u * (uint32_t)iy + 1024u * 1024u * (uint32_t)iz + 1024u * 1024u * 8u * (uint32_t)seed);
    return (float)((double)h / (double)UINT32_MAX);
}

inline float grad3d(int h, float x, float y, float z) {
    int h3 = h & 15;
    float u = h3 < 8 ? x : y;
    float v = h3 < 4 ? y : (h3 == 12 || h3 == 14 ? x : z);
    return ((h3 & 1) == 0 ? u : -u) + ((h3 & 2) == 0 ? v : -v);
}

inline float PerlinNode::perlin(float x, float y, float z, int seed) {
    int ix = (int)std::floor(x);
    int iy = (int)std::floor(y);
    int iz = (int)std::floor(z);
    float fx = x - ix, fy = y - iy, fz = z - iz;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    fz = fz * fz * (3 - 2 * fz);
    float n000 = grad3d((int)(WhiteNode::hashFloat(ix, iy, iz, seed) * 255), fx, fy, fz);
    float n001 = grad3d((int)(WhiteNode::hashFloat(ix, iy, iz+1, seed) * 255), fx, fy, fz-1);
    float n010 = grad3d((int)(WhiteNode::hashFloat(ix, iy+1, iz, seed) * 255), fx, fy-1, fz);
    float n011 = grad3d((int)(WhiteNode::hashFloat(ix, iy+1, iz+1, seed) * 255), fx, fy-1, fz-1);
    float n100 = grad3d((int)(WhiteNode::hashFloat(ix+1, iy, iz, seed) * 255), fx-1, fy, fz);
    float n101 = grad3d((int)(WhiteNode::hashFloat(ix+1, iy, iz+1, seed) * 255), fx-1, fy, fz-1);
    float n110 = grad3d((int)(WhiteNode::hashFloat(ix+1, iy+1, iz, seed) * 255), fx-1, fy-1, fz);
    float n111 = grad3d((int)(WhiteNode::hashFloat(ix+1, iy+1, iz+1, seed) * 255), fx-1, fy-1, fz-1);
    float nx00 = n000 + (n100 - n000) * fx;
    float nx01 = n001 + (n101 - n001) * fx;
    float nx10 = n010 + (n110 - n010) * fx;
    float nx11 = n011 + (n111 - n011) * fx;
    float nxy0 = nx00 + (nx10 - nx00) * fy;
    float nxy1 = nx01 + (nx11 - nx01) * fy;
    return nxy0 + (nxy1 - nxy0) * fz;
}

inline float PerlinNode::perlinPeriodic(float x, float y, float z, int seed, int px, int py) {
    int ix = (int)std::floor(x);
    int iy = (int)std::floor(y);
    int iz = (int)std::floor(z);
    float fx = x - ix, fy = y - iy, fz = z - iz;
    const int x0 = wrapCell(ix, px), x1 = wrapCell(ix + 1, px), y0 = wrapCell(iy, py), y1 = wrapCell(iy + 1, py);
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    fz = fz * fz * (3 - 2 * fz);
    // Exactly perlin() (offsets included, as it takes them after the fade): only the corners' hashes wrap.
    const float gx = fx, gy = fy, gz = fz;
    float n000 = grad3d((int)(WhiteNode::hashFloat(x0, y0, iz, seed) * 255), gx, gy, gz);
    float n001 = grad3d((int)(WhiteNode::hashFloat(x0, y0, iz+1, seed) * 255), gx, gy, gz-1);
    float n010 = grad3d((int)(WhiteNode::hashFloat(x0, y1, iz, seed) * 255), gx, gy-1, gz);
    float n011 = grad3d((int)(WhiteNode::hashFloat(x0, y1, iz+1, seed) * 255), gx, gy-1, gz-1);
    float n100 = grad3d((int)(WhiteNode::hashFloat(x1, y0, iz, seed) * 255), gx-1, gy, gz);
    float n101 = grad3d((int)(WhiteNode::hashFloat(x1, y0, iz+1, seed) * 255), gx-1, gy, gz-1);
    float n110 = grad3d((int)(WhiteNode::hashFloat(x1, y1, iz, seed) * 255), gx-1, gy-1, gz);
    float n111 = grad3d((int)(WhiteNode::hashFloat(x1, y1, iz+1, seed) * 255), gx-1, gy-1, gz-1);
    float nx00 = n000 + (n100 - n000) * fx;
    float nx01 = n001 + (n101 - n001) * fx;
    float nx10 = n010 + (n110 - n010) * fx;
    float nx11 = n011 + (n111 - n011) * fx;
    float nxy0 = nx00 + (nx10 - nx00) * fy;
    float nxy1 = nx01 + (nx11 - nx01) * fy;
    return nxy0 + (nxy1 - nxy0) * fz;
}

inline void VoronoiNode::evaluate(const Value* inputs, int, Value* outputs, int,
                                   float x, float y, float z) {
    float s = inputs[0].asFloat();
    if (s == 0) s = 1;
    int se = (int)((uint32_t)m_seed + (uint32_t)inputs[1].asInt());  // suma con vuelta (sin UB)
    if (m_period > 0.0f) {
        const int P = periodCells(m_period, s);
        evaluateImpl<true>(outputs, x, y, z, m_period / (float)P, se, P);
    } else evaluateImpl<false>(outputs, x, y, z, s, se, 0);
}

template <bool Periodic>
inline void VoronoiNode::evaluateImpl(Value* outputs, float x, float y, float z, float s, int se, int P) {
    x /= s; y /= s; z /= s;
    int ix = (int)std::floor(x);
    int iy = (int)std::floor(y);
    int iz = (int)std::floor(z);
    float f1 = 1e10f, f2 = 1e10f;
    float cellVal = 0;
    for (int di = -1; di <= 1; di++) {
        for (int dj = -1; dj <= 1; dj++) {
            for (int dk = -1; dk <= 1; dk++) {
                int ci = ix + di, cj = iy + dj, ck = iz + dk;
                const int hi = Periodic ? wrapCell(ci, P) : ci, hj = Periodic ? wrapCell(cj, P) : cj;
                float cx = ci + WhiteNode::hashFloat(hi, hj, ck, se);
                float cy = cj + WhiteNode::hashFloat(hi, hj, ck, se + 1);
                float cz = ck + WhiteNode::hashFloat(hi, hj, ck, se + 2);
                float dx = x - cx, dy = y - cy, dz = z - cz;
                float d;
                switch (m_metric) {
                    case Metric::Manhattan:  d = std::abs(dx) + std::abs(dy) + std::abs(dz); break;
                    case Metric::Chebyshev:  d = std::max({std::abs(dx), std::abs(dy), std::abs(dz)}); break;
                    default:         d = dx*dx + dy*dy + dz*dz; break;
                }
                if (d < f1) { f2 = f1; f1 = d; cellVal = WhiteNode::hashFloat(hi, hj, ck, se + 3); }
                else if (d < f2) f2 = d;
            }
        }
    }
    switch (m_output) {
        case Output::F1:   outputs[0] = Value::Float(f1); break;
        case Output::F2:   outputs[0] = Value::Float(f2); break;
        case Output::F1F2: outputs[0] = Value::Float(f1 - f2); break;
        case Output::Cell: outputs[0] = Value::Float(cellVal); break;
        case Output::Edge: { float e = f1 - f2; outputs[0] = Value::Float(e < 0.1f ? e / 0.1f : 1.0f); } break;
    }
    outputs[1] = Value::Float(cellVal);
}

// ===========================================================================
// Voronoi Edge node — distance to nearest edge (crackle)
// ===========================================================================
class VoronoiEdgeNode : public Node {
public:
    VoronoiEdgeNode(int seed = 0, float scale = 2.0f, VoronoiNode::Metric metric = VoronoiNode::Metric::Euclidean, float period = 0.0f)
        : m_seed(seed), m_permSeed(seed), m_scale(scale), m_metric(metric), m_period(period) {}

    std::string name() const override { return "Voronoi Edge"; }
    std::vector<SocketDesc> inputs() const override {
        return {{"Scale", DataType::Float, Value::Float(m_scale)},
                {"Seed",  DataType::Int,   Value::Int(m_seed)}};
    }
    std::vector<SocketDesc> outputs() const override {
        return {{"Edge", DataType::Float}};
    }

    void evaluate(const Value* inputs, int, Value* outputs, int,
                  float x, float y, float z) override {
        float s = inputs[0].asFloat();
        if (s == 0) s = 1;
        int se = (int)((uint32_t)m_seed + (uint32_t)inputs[1].asInt());  // suma con vuelta (sin UB)
        if (se != 0) m_permSeed = se;
        int P = 0;
        if (m_period > 0.0f) { P = periodCells(m_period, s); s = m_period / (float)P; }

        float sx = x / s, sy = y / s, sz = z / s;
        int ix = (int)std::floor(sx);
        int iy = (int)std::floor(sy);
        int iz = (int)std::floor(sz);

        float nearest = 999, second = 999;
        for (int dz = -1; dz <= 1; dz++) {
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    int cx = ix + dx, cy = iy + dy, cz = iz + dz;
                    const int hx = wrapCell(cx, P), hy = wrapCell(cy, P);   // P = 0: not periodic
                    float fx = cx + WhiteNode::hashFloat(hx, hy, cz, m_permSeed);
                    float fy = cy + WhiteNode::hashFloat(hx, hy, cz, m_permSeed + 1);
                    float fz = cz + WhiteNode::hashFloat(hx, hy, cz, m_permSeed + 2);
                    float ox = sx - fx, oy = sy - fy, oz = sz - fz;
                    float d;
                    switch (m_metric) {
                        case VoronoiNode::Metric::Euclidean: d = ox*ox + oy*oy + oz*oz; break;
                        case VoronoiNode::Metric::Manhattan: d = std::abs(ox) + std::abs(oy) + std::abs(oz); break;
                        case VoronoiNode::Metric::Chebyshev: d = std::max({std::abs(ox), std::abs(oy), std::abs(oz)}); break;
                    }
                    if (d < nearest) { second = nearest; nearest = d; }
                    else if (d < second) { second = d; }
                }
            }
        }
        outputs[0] = Value::Float(std::sqrt(second) - std::sqrt(nearest));
    }

private:
    int m_seed, m_permSeed;
    float m_scale;
    VoronoiNode::Metric m_metric;
    float m_period = 0.0f;
};

}} // namespace Haruka::Tools