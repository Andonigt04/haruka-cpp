/**
 * @file post_present.frag
 * @brief Final present pass for the standalone post-processing stack.
 *
 * Samples the offscreen HDR scene target and writes it to the screen. This is
 * the upscale point for Render Scale (the scene texture may be smaller than the
 * window; linear filtering upscales it here) and the place where screen-space
 * post effects compose:
 *   - Bloom: add a blurred bright-pass texture (u_bloom != 0).
 *   - FXAA:  luma-based edge anti-aliasing on the resolved image (u_fxaa != 0).
 *
 * Kept look-preserving by default: with every toggle off it is a plain copy, so
 * routing the scene through the offscreen target does not change the image.
 */
#version 450 core

layout(location = 0) out vec4 FragColor;
layout(location = 0) in  vec2 TexCoords;

layout(binding = 0) uniform sampler2D u_scene;   // HDR scene color
layout(binding = 1) uniform sampler2D u_bloomTex; // blurred bright-pass
layout(binding = 2) uniform sampler2D u_depth;    // EL MEDIO: copia de la profundidad de la escena (solo se lee con u_medium.x > 0,5)

// UBO (binding 3) — antes eran uniforms sueltos (glUniform1i/2f/1f). Los glUniform* NO existen en
// Vulkan → los parámetros van por UBO (ruta PSO/RHI). Los flags son FLOAT (no int/bool): el
// empaquetado de int/bool en std140 es una fuente clásica de bugs entre GL y Vulkan.
// std140 redondea el bloque a múltiplo de 16 → 5 floats = 32 B (ver PresentParams en C++).
layout(std140, binding = 3) uniform PresentParams {
    vec2  u_texel;          // 1.0 / sceneResolution
    float u_bloomStrength;
    float u_fxaa;           // >0.5 = on
    float u_bloom;          // >0.5 = on
    vec4  u_medium;         // EL OJO DENTRO DE UN MEDIO (`PostPass::setMedium`): x = on · y = extinción (1/m) · z = plano cercano · w = tan(fov/2)
    vec4  u_mediumColor;    // rgb = color del medio (de pantalla) · a = aspecto
};

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

// Compact luma-based FXAA (NVIDIA-style edge blend). Operates on resolved color.
vec3 fxaa(vec2 uv) {
    vec3 rgbM  = texture(u_scene, uv).rgb;
    vec3 rgbNW = texture(u_scene, uv + vec2(-u_texel.x, -u_texel.y)).rgb;
    vec3 rgbNE = texture(u_scene, uv + vec2( u_texel.x, -u_texel.y)).rgb;
    vec3 rgbSW = texture(u_scene, uv + vec2(-u_texel.x,  u_texel.y)).rgb;
    vec3 rgbSE = texture(u_scene, uv + vec2( u_texel.x,  u_texel.y)).rgb;

    float lM = luma(rgbM), lNW = luma(rgbNW), lNE = luma(rgbNE),
          lSW = luma(rgbSW), lSE = luma(rgbSE);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));

    // Skip flat regions — no edge to soften.
    if (lMax - lMin < 0.0625) return rgbM;

    vec2 dir;
    dir.x = -((lNW + lNE) - (lSW + lSE));
    dir.y =  ((lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * 0.03125, 0.0078125);
    float rcpMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcpMin, vec2(-8.0), vec2(8.0)) * u_texel;

    vec3 a = 0.5 * (texture(u_scene, uv + dir * (1.0/3.0 - 0.5)).rgb +
                    texture(u_scene, uv + dir * (2.0/3.0 - 0.5)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(u_scene, uv + dir * -0.5).rgb +
                               texture(u_scene, uv + dir *  0.5).rgb);
    float lB = luma(b);
    return (lB < lMin || lB > lMax) ? a : b;
}

void main() {
    vec3 color = (u_fxaa > 0.5) ? fxaa(TexCoords) : texture(u_scene, TexCoords).rgb;

    if (u_bloom > 0.5)
        color += texture(u_bloomTex, TexCoords).rgb * u_bloomStrength;

    // EL OJO DENTRO DE UN MEDIO (21-11, la vista bajo el agua): lo que se ve se funde hacia el color del medio con la distancia a la
    // que está (Beer-Lambert, 1 − e^(−d·k)). Z invertida y lejano infinito: z de vista = cerca / depth; la distancia, a lo largo del rayo.
    // Sin nada detrás (depth 0, el cielo) = el medio entero.
    if (u_medium.x > 0.5) {
        const float d = texture(u_depth, TexCoords).r;
        const vec2 ndc = TexCoords * 2.0 - 1.0;
        const float ray = length(vec3(ndc.x * u_medium.w * u_mediumColor.a, ndc.y * u_medium.w, 1.0));
        const float dist = d > 1e-7 ? (u_medium.z / d) * ray : 1e6;
        color = mix(color, u_mediumColor.rgb, 1.0 - exp(-dist * u_medium.y));
    }

    FragColor = vec4(color, 1.0);
}
