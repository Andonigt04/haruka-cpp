/**
 * @file world_noise.glsl
 * @brief RUIDO ANCLADO AL MUNDO en la GPU: valor 3D trilineal, su fbm de 3 octavas y el factor de MANCHA de una capa.
 *        Gemelo de `valueNoise3` / `fbmNoise3` / `PropLayer::clumpFactor` (World/Props/PropLayer.h) y del hash de
 *        `WhiteNode::hashFloat` (Tools/ProcGraph/ProcNoise.h): mismas operaciones, mismo orden, la división en doble.
 *        Necesita GL_ARB_gpu_shader_fp64.
 */
#ifndef HARUKA_WORLD_NOISE_GLSL
#define HARUKA_WORLD_NOISE_GLSL

uint harukaHash32(uint x) {
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15;
    x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}

/// `WhiteNode::hashFloat`: [0,1] de un punto entero de la retícula y una semilla.
float harukaHashFloat(int ix, int iy, int iz, int seed) {
    const uint h = harukaHash32(uint(ix) + 1024u * uint(iy) + 1048576u * uint(iz) + 8388608u * uint(seed));
    return float(double(h) / 4294967295.0LF);
}

float harukaValueNoise3(const vec3 p, const int seed) {
    precise vec3 f0 = floor(p);
    precise vec3 t  = p - f0;
    precise vec3 u  = t * t * (3.0 - 2.0 * t);
    const int ix = int(f0.x), iy = int(f0.y), iz = int(f0.z);
    precise float x00 = mix(harukaHashFloat(ix, iy, iz, seed),         harukaHashFloat(ix + 1, iy, iz, seed), u.x);
    precise float x10 = mix(harukaHashFloat(ix, iy + 1, iz, seed),     harukaHashFloat(ix + 1, iy + 1, iz, seed), u.x);
    precise float x01 = mix(harukaHashFloat(ix, iy, iz + 1, seed),     harukaHashFloat(ix + 1, iy, iz + 1, seed), u.x);
    precise float x11 = mix(harukaHashFloat(ix, iy + 1, iz + 1, seed), harukaHashFloat(ix + 1, iy + 1, iz + 1, seed), u.x);
    return mix(mix(x00, x10, u.y), mix(x01, x11, u.y), u.z);
}

float harukaFbmNoise3(const vec3 p, const int seed) {
    precise float a = 0.5, sum = 0.0, norm = 0.0;
    precise vec3 q = p;
    for (int o = 0; o < 3; ++o) {
        sum  += a * harukaValueNoise3(q, seed + o * 131);
        norm += a;
        a *= 0.5; q = q * 2.03 + vec3(17.1, 9.7, 3.3);
    }
    return sum / norm;
}

/// `PropLayer::clumpFactor`: `dir` unitario, `radiusM` del planeta, `seed` = semilla ^ (capa × 7919) ya mezclada.
float harukaClumpFactor(const vec3 dir, const double radiusM, const float clumpM, const float clumpAmount, const int seed) {
    if (clumpM <= 0.0) return 1.0;
    const vec3 p = dir * float(radiusM / double(clumpM));
    const float n = harukaFbmNoise3(p, seed);
    const float f = clamp((n - 0.5) * 3.0 + 0.5, 0.0, 1.0);
    return mix(1.0, f, clamp(clumpAmount, 0.0, 1.0));
}

#endif // HARUKA_WORLD_NOISE_GLSL
