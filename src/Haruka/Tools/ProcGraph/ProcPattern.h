#pragma once
/**
 * @file ProcPattern.h
 * @brief Pattern nodes for textures: laid pieces (bricks, ashlar, slabs, planks, paving), marks cut into a surface
 * (glyphs, runes, scratches) and a colour ramp. Generic: nothing in them knows which material uses them.
 *
 * Coordinates are the graph's (a texture bake evaluates them in pixels). Every node takes an optional `period`: > 0
 * makes it repeat every `period` in x and y — sizes are fitted so a whole number of pieces fills it — so a texture
 * baked at `period` pixels tiles without a seam.
 */
#include "ProcGraph.h"
#include "ProcNoise.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Haruka::Tools { namespace ProcGraph {

namespace pattern {
/// A hash of a cell (and a salt) to [0, 1).
inline float cellHash(int i, int j, int seed, int salt = 0) {
    return WhiteNode::hashFloat(i, j, salt, seed);
}
/// 0 at d ≤ a, 1 at d ≥ b, linear between (a hard step if b ≤ a).
inline float ramp01(float d, float a, float b) {
    if (b <= a) return d > a ? 1.0f : 0.0f;
    return std::clamp((d - a) / (b - a), 0.0f, 1.0f);
}
inline float segmentDistance(float px, float py, float ax, float ay, float bx, float by) {
    const float dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    const float t = l2 > 0.0f ? std::clamp(((px - ax) * dx + (py - ay) * dy) / l2, 0.0f, 1.0f) : 0.0f;
    const float qx = ax + t * dx - px, qy = ay + t * dy - py;
    return std::sqrt(qx * qx + qy * qy);
}
} // namespace pattern

// ===========================================================================
// Bricks — pieces laid in courses (rows): bricks, ashlar, slabs, planks, paving
// ===========================================================================
/**
 * Courses of `height`, pieces of `width`; each course shifted by `offset` × width more than the one below (0.5 =
 * running bond, 0 = stack bond), plus up to `jitter` × width at random (irregular ashlar). Joints `mortar` wide;
 * `bevel` softens the arris from the joint inwards.
 * Outputs: Mask (0 in the joint → 1 on the face), Cell (a random value per piece, for its tint), U and V (0..1 across
 * the piece), Edge (distance to the joint, in units).
 */
class BricksNode : public Node {
public:
    BricksNode(float width = 64.0f, float height = 32.0f, float offset = 0.5f, float jitter = 0.0f,
               float mortar = 2.0f, float bevel = 2.0f, int seed = 0, float period = 0.0f)
        : m_width(width), m_height(height), m_offset(offset), m_jitter(jitter), m_mortar(mortar), m_bevel(bevel),
          m_seed(seed), m_period(period) {}

    std::string name() const override { return "Bricks"; }
    std::vector<SocketDesc> inputs() const override { return {}; }
    std::vector<SocketDesc> outputs() const override {
        return {{"Mask", DataType::Float}, {"Cell", DataType::Float}, {"U", DataType::Float},
                {"V", DataType::Float}, {"Edge", DataType::Float}};
    }

    void evaluate(const Value*, int, Value* outputs, int numOutputs, float x, float y, float) override {
        float w = std::max(m_width, 1e-4f), h = std::max(m_height, 1e-4f);
        int cols = 0, rows = 0;
        if (m_period > 0.0f) {
            cols = periodCells(m_period, w); rows = periodCells(m_period, h);
            w = m_period / (float)cols; h = m_period / (float)rows;
        }
        const int r = (int)std::floor(y / h);
        const int rw = wrapCell(r, rows);
        float shift = m_offset * (float)rw + m_jitter * pattern::cellHash(rw, 0, m_seed, 1);
        shift = (shift - std::floor(shift)) * w;
        const float xs = x - shift;
        const int c = (int)std::floor(xs / w);
        const int cw = wrapCell(c, cols);
        const float u = xs - (float)c * w, v = y - (float)r * h;
        const float edge = std::min(std::min(u, w - u), std::min(v, h - v));
        const float half = 0.5f * std::max(m_mortar, 0.0f);
        const float mask = pattern::ramp01(edge, half, half + std::max(m_bevel, 0.0f));
        const Value out[5] = { Value::Float(mask), Value::Float(pattern::cellHash(cw, rw, m_seed)), Value::Float(u / w),
                               Value::Float(v / h), Value::Float(edge - half) };
        for (int i = 0; i < numOutputs && i < 5; ++i) outputs[i] = out[i];
    }

private:
    float m_width, m_height, m_offset, m_jitter, m_mortar, m_bevel;
    int   m_seed;
    float m_period;
};

// ===========================================================================
// Glyphs — marks cut into a surface: runes, letters, scratches
// ===========================================================================
/**
 * The plane in square cells of `cell`; a cell holds a glyph with probability `density`. A glyph is a walk of `strokes`
 * straight strokes between the points of a 3 × 3 grid inside the cell (to a neighbour, diagonals included) — angular
 * marks like runes. `width` is the stroke's width as a fraction of the cell.
 * Outputs: Ink (1 on a stroke → 0 off it, a soft edge of a quarter of the width), Cell (the cell's random value; 0
 * where there is no glyph).
 */
class GlyphsNode : public Node {
public:
    GlyphsNode(float cell = 32.0f, float density = 0.5f, int strokes = 4, float width = 0.08f, int seed = 0, float period = 0.0f)
        : m_cell(cell), m_density(density), m_strokes(strokes), m_width(width), m_seed(seed), m_period(period) {}

    std::string name() const override { return "Glyphs"; }
    std::vector<SocketDesc> inputs() const override { return {}; }
    std::vector<SocketDesc> outputs() const override { return {{"Ink", DataType::Float}, {"Cell", DataType::Float}}; }

    void evaluate(const Value*, int, Value* outputs, int numOutputs, float x, float y, float) override {
        float s = std::max(m_cell, 1e-4f);
        int n = 0;
        if (m_period > 0.0f) { n = periodCells(m_period, s); s = m_period / (float)n; }
        const int ci = (int)std::floor(x / s), cj = (int)std::floor(y / s);
        const int hi = wrapCell(ci, n), hj = wrapCell(cj, n);
        float ink = 0.0f, cellv = 0.0f;
        if (pattern::cellHash(hi, hj, m_seed, 7) < m_density) {
            cellv = pattern::cellHash(hi, hj, m_seed, 8);
            const float u = x / s - (float)ci, v = y / s - (float)cj;
            const float half = 0.5f * std::clamp(m_width, 0.0f, 0.5f), soft = 0.5f * half;
            float d = 1e9f;
            // The walk: from a random grid point, each step to a random neighbour (never straight back).
            int gx = (int)(pattern::cellHash(hi, hj, m_seed, 9) * 3.0f) % 3, gy = (int)(pattern::cellHash(hi, hj, m_seed, 10) * 3.0f) % 3;
            int px = -9, py = -9;
            auto at = [](int g) { return 0.2f + 0.3f * (float)g; };
            for (int k = 0; k < std::max(1, m_strokes); ++k) {
                int nx = gx, ny = gy;
                for (int tries = 0; tries < 8; ++tries) {
                    const int dir = (int)(pattern::cellHash(hi, hj, m_seed, 11 + k * 8 + tries) * 8.0f) % 8;
                    static const int DX[8] = { 1, 1, 0, -1, -1, -1, 0, 1 }, DY[8] = { 0, 1, 1, 1, 0, -1, -1, -1 };
                    nx = gx + DX[dir]; ny = gy + DY[dir];
                    if (nx >= 0 && nx < 3 && ny >= 0 && ny < 3 && !(nx == px && ny == py)) break;
                    nx = gx; ny = gy;
                }
                if (nx == gx && ny == gy) break;
                d = std::min(d, pattern::segmentDistance(u, v, at(gx), at(gy), at(nx), at(ny)));
                px = gx; py = gy; gx = nx; gy = ny;
            }
            ink = 1.0f - pattern::ramp01(d, half - soft, half);
        }
        if (numOutputs > 0) outputs[0] = Value::Float(ink);
        if (numOutputs > 1) outputs[1] = Value::Float(cellv);
    }

private:
    float m_cell, m_density;
    int   m_strokes;
    float m_width;
    int   m_seed;
    float m_period;
};

// ===========================================================================
// Colour ramp — a factor to an RGB colour through coloured stops
// ===========================================================================
struct ColorStopRGB {
    float position;   ///< 0..1
    float r, g, b;
};

class ColorRampRGBNode : public Node {
public:
    ColorRampRGBNode() { m_stops = { { 0.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } }; }
    explicit ColorRampRGBNode(std::vector<ColorStopRGB> stops) { setStops(std::move(stops)); }

    void setStops(std::vector<ColorStopRGB> stops) {
        std::sort(stops.begin(), stops.end(), [](const ColorStopRGB& a, const ColorStopRGB& b) { return a.position < b.position; });
        m_stops = std::move(stops);
    }

    std::string name() const override { return "Color Ramp RGB"; }
    std::vector<SocketDesc> inputs() const override { return {{"Factor", DataType::Float}}; }
    std::vector<SocketDesc> outputs() const override { return {{"Color", DataType::Vec3}}; }

    void evaluate(const Value* inputs, int, Value* outputs, int, float, float, float) override {
        if (m_stops.empty()) { outputs[0] = Value::Vec3(0, 0, 0); return; }
        const float t = std::clamp(inputs[0].asFloat(), 0.0f, 1.0f);
        const ColorStopRGB* a = &m_stops.front();
        const ColorStopRGB* b = a;
        for (const ColorStopRGB& s : m_stops) {
            if (s.position <= t) a = &s;
            if (s.position >= t) { b = &s; break; }
            b = &s;
        }
        const float span = b->position - a->position;
        const float f = span > 1e-6f ? (t - a->position) / span : 0.0f;
        outputs[0] = Value::Vec3(a->r + (b->r - a->r) * f, a->g + (b->g - a->g) * f, a->b + (b->b - a->b) * f);
    }

private:
    std::vector<ColorStopRGB> m_stops;
};

}} // namespace Haruka::Tools::ProcGraph
