/**
 * @file cluster_cull.glsl
 * @brief Lo que comparten las dos pasadas del recorte por clusters (`Renderer/ClusterCull`): los parámetros de UN
 *        trabajo (una malla con sus instancias) y sus buffers. Gemelo de `CullUBO` (ClusterCull.cpp).
 *        Pasada 1 `cluster_cull.comp`: ¿se ve cada (instancia, cluster)? → `uVis`.
 *        Pasada 2 `cluster_compact.comp`: los visibles SEGUIDOS en un comando, compactados (`uCount`).
 */
#ifndef HARUKA_CLUSTER_CULL_GLSL
#define HARUKA_CLUSTER_CULL_GLSL

layout(std140, binding = 0) uniform ClusterCullParams {
    vec4  uPlane[4];     // los 4 planos laterales de la vista (relativos al ojo, `ViewCull::sidePlanes`)
    vec4  uFwd;          // xyz = adelante de la vista
    vec4  uPyrRight;     // pirámide de distancias: xyz = derecha de SU vista · w = tan del medio campo horizontal
    vec4  uPyrUp;        // xyz = arriba · w = tan vertical
    vec4  uPyrFwd;       // xyz = adelante · w = niveles construidos (0 = sin pirámide)
    vec4  uPyrShift;     // xyz = ojo de ahora − ojo de la pirámide (m) · w = 1: contar lo visto (uStats)
    ivec4 uLvl[8];       // por nivel: ancho, alto, desplazamiento
    uvec4 uJob;          // x = clusters de la malla · y = instancias · z = primera instancia (en uInst) · w = primer hilo/comando
    uvec4 uJob2;         // x = el trabajo (su contador en uCount)
};
layout(std430, binding = 1) readonly buffer Clusters { vec4 uCl[]; };   // por cluster: (centro, radio), (primero, cuántos, -, -)
layout(std430, binding = 2) readonly buffer Instances { uint uInst[]; }; // InstanceDataFloat: 10 palabras
layout(std430, binding = 6) buffer Visible { uint uVis[]; };             // 1 = se ve, por hilo (uJob.w + t)

/// El hilo → (instancia, cluster) del trabajo; false si sobra.
bool ccThread(out uint inst, out uint c) {
    const uint t = gl_GlobalInvocationID.x, nCl = uJob.x;
    inst = 0u; c = 0u;
    if (nCl == 0u || t >= nCl * uJob.y) return false;
    inst = t / nCl; c = t - inst * nCl;
    return true;
}

#endif
