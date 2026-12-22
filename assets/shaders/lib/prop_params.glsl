/**
 * @file prop_params.glsl
 * @brief El UBO de los pases de malla instanciada (binding 6), compartido por
 *        `prop_inst.vert/.frag`, `prop_burst.vert` y `mesh_inst.vert`. Gemelo de `PropParams` en
 *        PropGpu.h (std140, 224 B): un campo de más o de menos no da error de compilación, desplaza
 *        todo lo que viene detrás.
 */
#ifndef HARUKA_PROP_PARAMS_GLSL
#define HARUKA_PROP_PARAMS_GLSL

layout(std140, binding = 6) uniform PropParams {
    vec3  u_wind;   float u_time;      // viento del clima (mundo, m/s) · segundos
    vec4  u_matPBR;                    // x=metallic y=roughness z=ao w=máscara de texturas (bits)
    // ORIGEN del scatter relativo a la cámara. Las instancias van RELATIVAS AL ORIGEN (fijo hasta el
    // siguiente scatter), no a la cámara: así se construyen una vez y no por frame.
    vec4  u_originRel;
    vec4  u_material;   // toon: x = facetado (1 low-poly, 0 liso) · y = contraluz · z = difusión · w = libre
    // CLIMA que pesa sobre la vegetación: x = nieve acumulada · y = suelo mojado · z = lluvia ·
    // w = nevada (todo 0..1, integrado por SkyPass).
    vec4  u_weather;
    // x = 1 si el backend es Vulkan (gl_InstanceIndex YA incluye firstInstance; en GL no) ·
    // y = ganancia del rim · z = ganancia del especular (1 = vegetación/objetos; obra: 0,35 y 0) ·
    // w = frame del ajuste al suelo de los brotes (`prop_burst.vert`; 0 = ninguno).
    vec4  u_flags;
    // Fade by scatter LEVEL (`lib/instance_lod.glsl`): lodA = (k, ind0, ind1, range) · lodB = (lTop, lMax, -, -).
    // All zero = no fade (passes without a nested scatter).
    vec4  u_lodA;
    vec4  u_lodB;
    // EL VIENTO EN EL MUNDO (`lib/wind_sway.glsl`, gemelo World/Props/WindSway.h): xyz = hacia dónde sopla / su
    // perpendicular en el suelo · w = dónde cae la cámara en el campo de rachas (a lo largo / de lado, módulo el periodo).
    vec4  u_gustDir;
    vec4  u_gustSide;
    // EL CAMPO DE EMPUJE (Renderer/GroundField, rg = dirección · fuerza en kN; textura en el binding 21):
    // fieldO.xyz = su centro relativo a la cámara · w = m/téxel · fieldE/N.xyz = su marco Este/Norte · fieldE.w = lado
    // en téxeles (0 = no hay campo).
    vec4  u_fieldO;
    vec4  u_fieldE;
    vec4  u_fieldN;
    // LA PLANTA COMO VIGA (lib/plant_bend.glsl): x = altura (m, escala 1) · y = radio del tallo · z = módulo (Pa; 0 = rígido)
    // · w = plantado (1 = el viento mece sus hojas; 0 = un trozo suelto).
    vec4  u_bend;
};

#endif // HARUKA_PROP_PARAMS_GLSL
