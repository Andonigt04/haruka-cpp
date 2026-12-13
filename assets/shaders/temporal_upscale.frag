#version 450 core
#extension GL_GOOGLE_include_directive : require
/**
 * @file temporal_upscale.frag
 * @brief CHECKERBOARD TEMPORAL UPSCALE by view direction: a target marched at a QUARTER of its texels (half width, half
 *        height; each frame a different texel of every 2x2, `u_tu.phase`) becomes the whole target with last frame's.
 *
 * Generic: any effect FAR from the eye (sky, clouds, distant volumes) whose texel depends only on the view DIRECTION,
 * so last frame's value of a texel is found by reprojecting its direction with last frame's rotation-only
 * view-projection (the eye's translation in one frame is nothing at that distance; a turning camera is exact).
 *
 *  - The texel of this frame's phase: the fresh sample, exact.
 *  - The other three: the history at the same direction, CLAMPED to the range of the 2x2 nearest fresh samples
 *    (neighbourhood clamp: no ghost where the content changed, and no grid where the history was blurred by the
 *    reprojection's bilinear tap). Without history (first frame, off screen last frame): the fresh samples, bilinear.
 *
 * The marching pass must place its quarter texel k at the full texel 2k + phase (CloudPass: `u_bandT`, jitter of the
 * ray). Vertex: fullscreen_tri.vert (vUv = NDC·0.5+0.5). Bindings: 0 = fresh (W/2 x H/2) · 1 = history (W x H, last
 * frame's output; anything when history = 0) · UBO 6. The fresh samples may live in an ATLAS: from texel `u_tu.w` in x
 * (CloudPass: the right half of its coarse target).
 */
#include "lib/fullscreen.glsl"

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;

layout(binding = 0) uniform sampler2D u_fresh;
layout(binding = 1) uniform sampler2D u_history;

layout(std140, binding = 6) uniform TemporalUpscaleParams {
    mat4 u_invViewProjRot;    // THIS frame: inverse of (projection · rotation-only view)
    mat4 u_prevViewProjRot;   // LAST frame: projection · rotation-only view
    vec4 u_tu;                // xy = phase (0/1, which texel of each 2x2 was marched) · z = 1 history valid · w = x offset of the fresh
};

void main() {
    const ivec2 c  = ivec2(gl_FragCoord.xy);
    const ivec2 ph = ivec2(u_tu.xy + 0.5);
    const ivec2 off  = ivec2(int(u_tu.w + 0.5), 0);
    const ivec2 qMax = textureSize(u_fresh, 0) - 1 - off;
    if ((c & 1) == ph) { FragColor = texelFetch(u_fresh, clamp(c >> 1, ivec2(0), qMax) + off, 0); return; }

    // The 2x2 fresh samples around c: quarter texel k sits at full texel 2k + ph (arithmetic shift = floor).
    const ivec2 k0 = (c - ph) >> 1;
    const vec2  fw = vec2(c - (2 * k0 + ph)) * 0.5;          // 0 or 0.5 per axis
    const vec4 s00 = texelFetch(u_fresh, clamp(k0,               ivec2(0), qMax) + off, 0);
    const vec4 s10 = texelFetch(u_fresh, clamp(k0 + ivec2(1, 0), ivec2(0), qMax) + off, 0);
    const vec4 s01 = texelFetch(u_fresh, clamp(k0 + ivec2(0, 1), ivec2(0), qMax) + off, 0);
    const vec4 s11 = texelFetch(u_fresh, clamp(k0 + ivec2(1, 1), ivec2(0), qMax) + off, 0);
    const vec4 mn = min(min(s00, s10), min(s01, s11));
    const vec4 mx = max(max(s00, s10), max(s01, s11));
    const vec4 up = mix(mix(s00, s10, fw.x), mix(s01, s11, fw.x), fw.y);

    if (u_tu.z > 0.5) {
        const vec3 dir = harukaFullscreenRay(u_invViewProjRot, vUv * 2.0 - 1.0);
        const vec4 cp  = u_prevViewProjRot * vec4(dir, 1.0);
        if (cp.w > 1.0e-6) {
            const vec2 uvP = cp.xy / cp.w * 0.5 + 0.5;
            const vec2 hp  = 0.5 / vec2(textureSize(u_history, 0));
            if (all(greaterThanEqual(uvP, hp)) && all(lessThanEqual(uvP, 1.0 - hp))) {
                FragColor = clamp(texture(u_history, uvP), mn, mx);
                return;
            }
        }
    }
    FragColor = up;
}
