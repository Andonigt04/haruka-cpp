#version 460 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNorm;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec3 aColor;
layout(location = 4) in vec3 aClimate;
layout(std140, binding = 0) uniform SimplePlanetUBO {
    mat4 uMVP;
    vec4 uCenter;
    vec4 uLightDir;
    vec4 uLightColor;
    vec4 uAmbient;
    vec4 uExtra; // x = hasTex, y = tiling
    vec4 uDebug; // x = vista de depuración (ver TerrestrialPlanet::debugView)
    vec4 uTexAnchor;   // ancla planetaria de las UV de terreno (la usa biome.frag; ver Planet.cpp)
};
layout(location = 0) out vec3 vNorm; layout(location = 1) out vec3 vFragPos; layout(location = 2) out vec3 vColor; layout(location = 3) out vec2 vUv; layout(location = 4) out vec3 vClimate;
// `vSurfKind` (location 5) must be declared for the stage interface to link. 1.0: this draws the BASE
// mesh.
layout(location = 5) out float vSurfKind;
void main() {
    vec3 worldPos = aPos + uCenter.xyz;
    vFragPos = worldPos; vNorm = aNorm; vColor = aColor; vUv = aUv; vClimate = aClimate;
    vSurfKind = 1.0;
    gl_Position = uMVP * vec4(worldPos, 1.0);
}
