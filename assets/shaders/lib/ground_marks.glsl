#ifndef HARUKA_GROUND_MARKS_GLSL
#define HARUKA_GROUND_MARKS_GLSL
// ================================================================================================
// LAS MARCAS DEL SUELO (huellas, rodadas) sobre el terreno: ventana cenital alrededor de la cámara (`GroundMarks.h`, la pinta
// `ground_field.frag`). No mueve la superficie: inclina la normal y oscurece el hueco, así lo que se pisa no cambia.
// ================================================================================================
layout(std140, binding = 6) uniform GroundMarksUBO {
    vec4 uMarkAnchor;   // xyz = centro de la ventana relativo a la cámara (m) · w = lado (m), 0 = sin marcas
    vec4 uMarkEast;     // xyz = eje de la u · w = metros de hondo con la marca a 1
    vec4 uMarkNorth;    // xyz = eje de la v · w = tamaño del téxel en uv
};
layout(binding = 9) uniform sampler2D uMarkTex;

float harukaMarkHeight(vec2 uv) {   // m sobre la superficie: el hueco baja, el reborde sube
    const vec2 f = textureLod(uMarkTex, uv, 0.0).ba;
    return (0.4 * f.y * (1.0 - f.x) - f.x) * uMarkEast.w;
}

/// Inclina `n` con las marcas en `fragP` (relativa a la cámara) y devuelve cuánta luz deja el hueco (1 = sin marca).
float harukaGroundMarks(vec3 fragP, inout vec3 n) {
    if (uMarkAnchor.w <= 0.0) return 1.0;
    const vec3 d  = fragP - uMarkAnchor.xyz;
    const vec2 uv = vec2(dot(d, uMarkEast.xyz), dot(d, uMarkNorth.xyz)) / uMarkAnchor.w;   // -0,5..0,5
    const float edge = 1.0 - smoothstep(0.42, 0.49, max(abs(uv.x), abs(uv.y)));           // la ventana no se corta de golpe
    if (edge <= 0.0) return 1.0;
    const vec2  c = uv + 0.5;
    const float t = uMarkNorth.w, h = harukaMarkHeight(c);
    // Pendiente entre téxeles vecinos (no `dFdx`: de cerca la textura va ampliada y saldría a bloques).
    const vec2 g = vec2(harukaMarkHeight(c + vec2(t, 0.0)) - harukaMarkHeight(c - vec2(t, 0.0)),
                        harukaMarkHeight(c + vec2(0.0, t)) - harukaMarkHeight(c - vec2(0.0, t))) / (2.0 * t * uMarkAnchor.w);
    n = normalize(n - edge * (uMarkEast.xyz * g.x + uMarkNorth.xyz * g.y));
    return 1.0 - edge * clamp(-h * 4.0, 0.0, 0.45);                                       // al fondo del hueco llega menos cielo
}

#endif // HARUKA_GROUND_MARKS_GLSL
