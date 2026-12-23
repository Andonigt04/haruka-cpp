/**
 * @file prop_inst.vert
 * @brief Vertex shader INSTANCIADO para props del mundo (árboles, rocas, objetos). Los prototipos
 *        se hornean con el node material graph del IDE (malla + UVs + material PBR), y el modelo
 *        va CAMERA-RELATIVO en el stream de instancia (binding 1) con `view` solo rotación.
 *
 * In (per-vertex, binding 0):  aPos (loc 0), aNormal (loc 1, 10/10/10/2), aColorPk (loc 2, RGBA8), aUv (loc 9)
 *                              — layout del prototipo prop (POS/NORMAL/COLOR/UV). El UV va a 9
 *                              para no chocar con el stream de instancia (loc 3..8, ver abajo).
 * In (per-instance, binding 1): ver lib/instance.glsl (pos 3, giro 4, escala 5, tinte 7, rotas 10)
 *                              — MISMO layout que GPUInstancing::appendInstanceLayout.
 * Out: Normal (0), FragPos (1), Color (2), TexCoord (3) → prop_inst.frag
 * UBOs: PerFrameData (binding 0, MISMO que mesh_inst) + PropParams (binding 6).
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aNormal;     // RGB10A2_SNORM: xyz = normal (w sin usar)
layout(location = 2) in vec4 aColorPk;    // RGBA8: rgb × (a·4) = color (escala en el alfa, ver PropVertex)
layout(location = 9) in vec2 aUv;

// Stream de instancia (divisor=1): posición + giro + escala + tinte + partes rotas (40 B).
#include "lib/instance.glsl"
layout(location = 11) in float aPart;      // parte del esqueleto de ESTE vértice (per-vertex)

#include "lib/frame_ubo.glsl"     // PerFrameData (binding 0)
#include "lib/aerial.glsl"        // el aire, por vértice

#include "lib/prop_params.glsl"   // PropParams (binding 6)
#include "lib/wind_sway.glsl"   // el viento en el mundo, con rachas (gemelo World/Props/WindSway.h)
#include "lib/plant_bend.glsl"  // lo que pisa el suelo dobla la planta como una viga (gemelo World/Props/PlantBend.h)

// EL CAMPO DE EMPUJE (Renderer/GroundField): rg = dirección (Este, Norte) · fuerza en kN. Ver `u_fieldO/E/N`.
layout(binding = 21) uniform sampler2D u_pushField;
#include "lib/instance_lod.glsl"  // harukaInstanceLodFade: fade by scatter level

layout(location = 0) out vec3 Normal;
layout(location = 1) out vec3 FragPos;
layout(location = 2) out vec3 Color;
layout(location = 3) out vec2 TexCoord;
// EL AIRE entre el ojo y el vértice (lib/aerial.glsl, por vértice: ver `harukaAerialTS`).
layout(location = 4) out vec3 AerialT;
layout(location = 5) out vec3 AerialS;
layout(location = 6) out float Fade;   // opacidad (solo la usa quien dibuja con mezcla)

void main() {
    const vec3 aColor = aColorPk.rgb * (aColorPk.a * 4.0);
    // PARTE ROTA (rama arrancada a hachazos): la malla prototipo se comparte entre TODAS las
    // instancias, así que una rama no se puede quitar del buffer — se quita por instancia aquí.
    //
    // ⚠️ SE COLAPSA A UN PUNTO, NO SE EMPUJA FUERA DEL NDC. Mandar el vértice a (2,2,2) parece
    // equivalente y no lo es: la GPU RECORTA el triángulo contra el frustum y rasteriza el trozo que
    // queda, ESTIRADO entre los vértices reales y los expulsados. Ese fue exactamente el origen de
    // las bandas negras del terreno (ver terrain.tesc). Colapsando los tres vértices al MISMO punto
    // el triángulo tiene área cero y no produce ni un fragmento — y vale porque ningún triángulo
    // cruza dos partes (cada cono emite los suyos; lo fija el test `prop_collider`).
    // The instance's opacity at THIS frame's distance (nested scatter). A mesh cannot be see-through: what is leaving is drawn
    // as a volume (`prop_prefilter`); only a prop with a broken part gets here half gone, and it goes whole.
    const float lodFade = harukaInstanceLodFade(length(iPos + u_originRel.xyz), u_lodA, u_lodB);
    Fade = harukaInstanceBlended() ? lodFade : 1.0;
    if (harukaInstancePartBroken(aPart) || (lodFade < 0.5 && !harukaInstanceBlended())) {
        gl_Position = projection * view * vec4(iPos + u_originRel.xyz, 1.0);
        Normal = vec3(0.0, 1.0, 0.0); FragPos = iPos + u_originRel.xyz; Color = vec3(0.0); TexCoord = vec2(0.0);
        AerialT = vec3(1.0); AerialS = vec3(0.0);
        return;
    }

    vec3 pos = aPos;
    const vec4 q = harukaInstanceQuat();
    vec3 camRel = harukaInstancePoint(q, pos) + u_originRel.xyz;   // prototipo → origen → cámara

    // LO QUE PISA EL SUELO: la fuerza que el campo guarda en la RAÍZ dobla la planta entera (tronco incluido) como una
    // viga con SU altura, SU radio y SU material. Una sola regla: la hierba se tumba, el árbol ni se entera, la roca es
    // rígida (`u_bend.z` = 0). `lib/plant_bend.glsl`.
    if (u_fieldE.w > 0.0 && u_bend.z > 0.0) {
        const vec3 rootRel = iPos + u_originRel.xyz;
        const vec4 push = harukaPushFieldAt(u_pushField, harukaPushFieldUv(rootRel, u_fieldO, u_fieldE, u_fieldN), u_fieldE, u_fieldN);
        if (push.w > 0.0) {
            const vec3 up = harukaQuatRotate(q, vec3(0.0, 1.0, 0.0));
            camRel = harukaPlantBend(camRel, rootRel, up, push.xyz, push.w,
                                     u_bend.x * iScale.y, u_bend.y * iScale.x, u_bend.z);
        }
    }

    // VIENTO, EN EL MUNDO (`lib/wind_sway.glsl`): solo las HOJAS (verde) ondean, más cuanto más alto sobre el pie
    // (aPos.y = arriba local, en metros con la escala de la instancia). Se doblan hacia donde sopla, con las rachas
    // del campo anclado al mundo: la fase es de la RAÍZ en el mundo, no del origen de las instancias ni de la cámara.
    const float leaf = (aColor.g > aColor.r + 0.02 && aColor.g > aColor.b + 0.02) ? 1.0 : 0.0;
    if (leaf > 0.0 && u_bend.w > 0.0) {   // solo lo PLANTADO: un árbol talado en el suelo no tiene "arriba" sobre su pie
        const vec3 rootRel = iPos + u_originRel.xyz;
        const vec3 up = harukaQuatRotate(q, vec3(0.0, 1.0, 0.0));
        const float hM = clamp(aPos.y, 0.0, 4.0) * iScale.y;
        camRel += harukaWindSway(u_wind, u_gustDir, u_gustSide, rootRel, up, hM, u_time);
    }
    FragPos  = camRel;
    // R·(n/s): exacta con escala no uniforme, sin inverse(). Lo que ensancha la siembra (`pxWiden`) no es su forma sino el
    // tamaño mínimo en pantalla: con la escala, una mata lejana ensanchada 10 veces se iluminaba como suelo llano.
    Normal   = harukaInstanceBlended() ? normalize(harukaQuatRotate(q, aNormal.xyz)) : harukaInstanceNormal(q, aNormal.xyz);
    Color    = aColor * harukaInstanceTint();
    TexCoord = aUv;
    harukaAerialTS(camRel, AerialT, AerialS);
    gl_Position = projection * view * vec4(camRel, 1.0);
}
