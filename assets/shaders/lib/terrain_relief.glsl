/**
 * @file terrain_relief.glsl
 * @brief EL RELIEVE DIBUJADO (crestas, valles, cortados): gemelo GPU de `World/Terrain/TerrainRelief.h`, y la altura
 *        completa sobre el bake: `harukaTerrainGround` = plataformas( relieve( h ) ), gemelo de `TerrainPads::apply`.
 *
 * ⚠️ MISMAS OPERACIONES Y MISMO ORDEN que el .h, en double y sobre el MISMO buffer (`TerrainPads::packed()`; la palabra 3 de la
 * cabecera dice dónde empieza el relieve, 0 = no hay). Antes: `uPads[]`, `lib/terrain_pads.glsl`, `lib/terrain_detail.glsl`.
 */
#ifndef HARUKA_TERRAIN_RELIEF_GLSL
#define HARUKA_TERRAIN_RELIEF_GLSL
#include "lib/terrain_detail.glsl"   // harukaDetailNoise, harukaOctaveWeight, harukaSqrtD
#include "lib/terrain_pads.glsl"

struct HarukaRelief {
    double lift, rough, valleyW, valleyH, cliffU2, cliffSide, cliffDrop;
};

dvec3 harukaReliefWarp(dvec3 p) {
    const dvec3 q = p * (1.0LF / 45000.0LF);
    return dvec3(double(harukaDetailNoise(q + dvec3(11.0LF, 3.0LF, 7.0LF))), double(harukaDetailNoise(q + dvec3(5.0LF, 23.0LF, 2.0LF))),
                 double(harukaDetailNoise(q + dvec3(17.0LF, 9.0LF, 31.0LF)))) * 2.0LF - dvec3(1.0LF);
}

void harukaReliefStroke(uint S, dvec3 dir, dvec3 wv, double radiusM, double h, inout HarukaRelief st) {
    const double W = double(uPads[S + 19u]);
    double amp = W * 0.15LF;
    if (amp > 5000.0LF) amp = 5000.0LF;
    precise dvec3 q = (dir - harukaPadD(S)) * radiusM + wv * amp;
    precise double lx = q.x * double(uPads[S + 6u]) + q.y * double(uPads[S + 7u]) + q.z * double(uPads[S + 8u]);
    precise double ly = q.x * double(uPads[S + 9u]) + q.y * double(uPads[S + 10u]) + q.z * double(uPads[S + 11u]);
    precise double px = lx - double(uPads[S + 12u]);
    precise double py = ly - double(uPads[S + 13u]);
    const double dx = double(uPads[S + 14u]), dy = double(uPads[S + 15u]), inv = double(uPads[S + 16u]);
    precise double t = (px * dx + py * dy) * inv;
    t = t < 0.0LF ? 0.0LF : (t > 1.0LF ? 1.0LF : t);
    precise double ex = px - t * dx;
    precise double ey = py - t * dy;
    precise double d2 = ex * ex + ey * ey;
    const uint kind = harukaPadU(S + 20u);
    precise double H = double(uPads[S + 17u]) + (double(uPads[S + 18u]) - double(uPads[S + 17u])) * t;
    if (kind == 2u) {
        precise double side = (dx * py - dy * px) * harukaSqrtD(inv);
        precise double u2 = d2 / (W * W);
        if (u2 >= 1.0LF) return;
        const bool closer = u2 < st.cliffU2 * (1.0LF - 1e-6LF), same = !closer && u2 <= st.cliffU2 * (1.0LF + 1e-6LF);
        if (closer || (same && abs(side) > abs(st.cliffSide))) { st.cliffSide = side; st.cliffDrop = H; }
        if (u2 < st.cliffU2) st.cliffU2 = u2;
        return;
    }
    if (d2 >= W * W) return;
    precise double u = harukaSqrtD(d2) / W;
    if (kind == 1u) {
        precise double k = 1.0LF - u * u;
        precise double w = k * k * (1.0LF + 2.0LF * u * u);
        if (w > st.valleyW) { st.valleyW = w; st.valleyH = H; }
        return;
    }
    precise double a = 1.0LF - u;
    precise double a2 = a * a;
    precise double a4 = a2 * a2;
    precise double lift = (H - h) * a * (0.60LF * (1.0LF - 0.45LF * u) + 0.40LF * a4 * a2);
    if (lift > st.lift) { st.lift = lift; st.rough = double(uPads[S + 21u]); }
}

float harukaReliefSpurs(dvec3 p, float minFeatureM) {
    double freq = 1.0LF / 6500.0LF, bend = 0.0LF;
    float lambda = 6500.0, amp = 1.0, prev = 1.0, sum = 0.0, tot = 0.0;
    for (int k = 0; k < 8; ++k) {
        const float w = harukaOctaveWeight(lambda, minFeatureM);
        float n = 0.33;
        if (w > 0.0) {
            float r = harukaDetailNoise(p * freq + dvec3(3.7LF * double(k) + bend, 1.9LF * double(k) - bend, 5.3LF * double(k) + bend * 0.5LF)) * 2.0 - 1.0;
            bend = bend * 0.5LF + double(r * 0.5);
            r = 1.0 - abs(r);
            n = 0.33 + (r * r - 0.33) * w;
        }
        sum = sum + n * amp * prev;
        tot = tot + amp;
        prev = min(n * 1.8, 1.0);
        amp = amp * 0.55; lambda = lambda * 0.47; freq = freq * (1.0LF / 0.47LF);
    }
    return min(sum / tot * 1.35, 1.0);
}

double harukaReliefSmooth(double x) { x = x < 0.0LF ? 0.0LF : (x > 1.0LF ? 1.0LF : x); return x * x * (3.0LF - 2.0LF * x); }

double harukaReliefFinish(HarukaRelief st, dvec3 p, double h, float minFeatureM) {
    precise double r = h;
    if (st.lift > 0.0LF) {
        const double sp = double(harukaReliefSpurs(p, minFeatureM));
        r = h + st.lift * ((1.0LF - 0.72LF * st.rough) + st.rough * 0.95LF * sp);
        const double tall = harukaReliefSmooth((st.lift - 250.0LF) * (1.0LF / 500.0LF)) * st.rough;
        if (tall > 0.0LF && minFeatureM < 200.0) {
            const double where = harukaReliefSmooth((double(harukaDetailNoise(p * (1.0LF / 3300.0LF) + dvec3(41.0LF, 13.0LF, 29.0LF))) - 0.57LF) * 5.0LF);
            const double k = 0.5LF * tall * where * double(harukaOctaveWeight(400.0, minFeatureM));
            if (k > 0.0LF) {
                const double step_ = 170.0LF;
                const double wob = (double(harukaDetailNoise(p * (1.0LF / 1100.0LF) + dvec3(7.0LF, 37.0LF, 19.0LF))) - 0.5LF) * 1.6LF;
                precise double x = r * (1.0LF / step_) + wob;
                const double f = floor(x);
                precise double u = x - f;
                precise double g = 0.30LF * u + 0.70LF * harukaReliefSmooth((u - 0.60LF) * (1.0LF / 0.26LF));
                r = r + ((f + g - wob) * step_ - r) * k;
            }
        }
    }
    if (st.valleyW > 0.0LF && st.valleyH < r) r = r + (st.valleyH - r) * st.valleyW;
    if (st.cliffU2 < 1.0LF && st.cliffDrop > 0.0LF) {
        const double D = st.cliffDrop;
        const double n1 = double(harukaDetailNoise(p * (1.0LF / 700.0LF) + dvec3(2.0LF, 47.0LF, 11.0LF))) - 0.5LF;
        const double n2 = double(harukaDetailNoise(p * (1.0LF / 95.0LF) + dvec3(53.0LF, 4.0LF, 8.0LF))) - 0.5LF;
        precise double o = -st.cliffSide + D * (0.5LF * n1 + 0.12LF * n2);
        if (o > 0.0LF) {
            precise double wall = 0.78LF * harukaReliefSmooth(o / (0.20LF * D)) + 0.22LF * harukaReliefSmooth(o / (1.3LF * D));
            precise double back = 1.0LF - harukaSqrtD(st.cliffU2);
            r = r - D * wall * back * back;
        }
    }
    return r;
}

/// La altura `h` (m, bake + detalle) en `dir` con el relieve dibujado y las plataformas. `minFeatureM` = el triángulo que la lleva.
float harukaTerrainGround(dvec3 dir, double radiusM, float h, float minFeatureM) {
    const uint base = harukaPadU(3u);
    if (base != 0u) {
        HarukaRelief st = HarukaRelief(0.0LF, 0.0LF, 0.0LF, 0.0LF, 1.0LF, 0.0LF, 0.0LF);
        dvec3 p = dvec3(0.0LF), wv = dvec3(0.0LF);
        bool any = false;
        const uint n = harukaPadU(base);
        for (uint g = 0u; g < n; ++g) {
            uint list, cnt;
            if (!harukaPadCell(base + 4u + 20u * g, dir, radiusM, list, cnt)) continue;
            if (cnt > 0u && !any) { any = true; p = dir * radiusM; wv = harukaReliefWarp(p); }
            for (uint k = 0u; k < cnt; ++k) harukaReliefStroke(harukaPadU(list + k), dir, wv, radiusM, double(h), st);
        }
        if (any) h = float(harukaReliefFinish(st, p, double(h), minFeatureM));
    }
    return harukaTerrainPads(dir, radiusM, h);
}
#endif // HARUKA_TERRAIN_RELIEF_GLSL
