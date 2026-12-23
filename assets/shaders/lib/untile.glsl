#ifndef HARUKA_UNTILE_GLSL
#define HARUKA_UNTILE_GLSL
/**
 * @file untile.glsl
 * @brief Triplanar sobre una capa de un array SIN QUE SE VEA LA REPETICIÓN, y con detalle a cada distancia.
 *
 * Una textura repetida en cuadrícula se delata por dos cosas, y cada una tiene su arreglo:
 *   · EL PATRÓN: el plano se parte en triángulos y cada vértice lee la textura en un sitio al azar (hash de su celda). Cada
 *     punto mezcla los tres vértices de su triángulo, con los pesos afilados para no emborronar.
 *   · EL TAMAÑO: con uno solo, de cerca faltan texeles y de lejos la baldosa mide pocos píxeles. Hay tres tamaños (1/16, 1 y 8
 *     baldosas) y a cada distancia mandan uno o dos.
 *
 * ⚠️ `wp` tiene que venir reducida módulo HARUKA_UNTILE_PERIOD baldosas (no una): las celdas se numeran con ese periodo, y con
 * menos el dibujo saltaría al dar la vuelta el ancla. Gemelo en CPU: `kUntilePeriod` (World/Terrain/TerrainMaterial.h).
 * Las derivadas salen de la posición relativa a la cámara (`fragP`), que no pierde precisión, y se toman FUERA de las ramas.
 */
const float HARUKA_UNTILE_PERIOD = 64.0;

vec2 harukaUntileHash(vec2 cell, float period, float layer) {
    const uvec2 c = uvec2(ivec2(mod(cell, period)));
    uint h = c.x * 0x9E3779B1u ^ c.y * 0x85EBCA77u ^ uint(layer + 1.0) * 0xC2B2AE3Du ^ uint(period) * 0x27D4EB2Fu;
    h ^= h >> 15u; h *= 0x2C1B3C6Du; h ^= h >> 12u; h *= 0x297A2D39u; h ^= h >> 15u;
    return vec2(float(h & 0xFFFFu), float(h >> 16u)) / 65536.0;
}

/// Una muestra sin repetición en `uv` (en baldosas), cuya cuadrícula se cierra cada `tiles` baldosas (entero).
vec3 harukaUntile(sampler2DArray tex, float layer, vec2 uv, vec2 dx, vec2 dy, float tiles) {
    const vec2  g  = uv * 2.0, c = floor(g), f = g - c;       // celdas de media baldosa
    const float period = tiles * 2.0;
    const bool  up = f.x + f.y > 1.0;
    const vec2  a = c + vec2(1.0, 0.0), b = c + vec2(0.0, 1.0), o = up ? c + 1.0 : c;
    vec3 w = up ? vec3(f.x + f.y - 1.0, 1.0 - f.y, 1.0 - f.x) : vec3(1.0 - f.x - f.y, f.x, f.y);
    w = w * w * w; w *= w;                                     // ^6: manda uno casi siempre
    w /= w.x + w.y + w.z;
    w = max(w - 0.02, 0.0); w /= w.x + w.y + w.z;              // lo que no se nota no se lee
    vec3 s = vec3(0.0);
    if (w.x > 0.0) s += w.x * textureGrad(tex, vec3(uv + harukaUntileHash(o, period, layer), layer), dx, dy).rgb;
    if (w.y > 0.0) s += w.y * textureGrad(tex, vec3(uv + harukaUntileHash(a, period, layer), layer), dx, dy).rgb;
    if (w.z > 0.0) s += w.z * textureGrad(tex, vec3(uv + harukaUntileHash(b, period, layer), layer), dx, dy).rgb;
    return s;
}

/// Lo que hace falta de un punto para leer sus texturas: se calcula UNA vez por píxel, fuera de toda rama.
struct HarukaUntileAt { vec3 wp; vec3 dx; vec3 dy; vec3 bw; float s; float near; float far; float px; };

HarukaUntileAt harukaUntileAt(vec3 fragP, vec3 anchor, vec3 n, float tileScale) {
    HarukaUntileAt p;
    p.wp = fragP + anchor; p.dx = dFdx(fragP); p.dy = dFdy(fragP); p.s = tileScale;
    vec3 bw = pow(abs(n), vec3(4.0)); bw /= max(bw.x + bw.y + bw.z, 1e-6);
    bw = max(bw - 0.03, 0.0); p.bw = bw / max(bw.x + bw.y + bw.z, 1e-6);
    // El tamaño lo decide lo que mide un píxel en baldosas, no la distancia: con otro zoom u otra pantalla sale lo mismo.
    const float px = sqrt(max(dot(p.dx, p.dx), dot(p.dy, p.dy))) * tileScale;
    p.px = px;
    p.near = 1.0 - smoothstep(0.0006, 0.0030, px);             // la pequeña, hasta que su dibujo mide un par de píxeles
    p.far  = smoothstep(0.0040, 0.0200, px);                   // la grande, cuando la baldosa ya solo mide unas decenas
    return p;
}

vec3 harukaUntilePlanes(sampler2DArray tex, float layer, HarukaUntileAt p, float k, float tiles) {
    const float s = p.s * k;
    vec3 c = vec3(0.0);
    if (p.bw.x > 0.0) c += p.bw.x * harukaUntile(tex, layer, p.wp.zy * s, p.dx.zy * s, p.dy.zy * s, tiles);
    if (p.bw.y > 0.0) c += p.bw.y * harukaUntile(tex, layer, p.wp.xz * s, p.dx.xz * s, p.dy.xz * s, tiles);
    if (p.bw.z > 0.0) c += p.bw.z * harukaUntile(tex, layer, p.wp.xy * s, p.dx.xy * s, p.dy.xy * s, tiles);
    return c;
}

/// Color de la capa. `mean` = la media con la que están hechas las texturas: los tamaños se MULTIPLICAN alrededor de ella.
/// `reliefM` = el RELIEVE que sugiere el dibujo (m): lo oscuro, hundido, en proporción al tamaño de cada baldosa. Los mapas de
/// normales solo traen grano: no siguen las piedras ni las grietas del color, y la textura se leía como una foto plana.
const float HARUKA_UNTILE_RELIEF = 0.02;   // metros de hondo por metro de baldosa, de negro a la media
vec3 harukaUntiledColor(sampler2DArray tex, float layer, HarukaUntileAt p, float mean, out float reliefM) {
    // El tamaño normal pone el color; los otros dos, solo claro y oscuro (multiplicar colores los satura). El grande, a medias:
    // entero, las piedras de la textura se leían como losas de 100 m.
    const vec3 luma = vec3(0.2126, 0.7152, 0.0722) / mean;
    vec3 c = harukaUntilePlanes(tex, layer, p, 1.0, HARUKA_UNTILE_PERIOD);
    // ⚠️ Cada tamaño da relieve solo si un píxel mide al menos medio texel: ampliada, la pendiente de una textura es constante
    // dentro de cada texel y el suelo salía a bloques.
    const float texels = p.px * float(textureSize(tex, 0).x);
    reliefM = (dot(c, luma) - 1.0) * HARUKA_UNTILE_RELIEF / p.s * smoothstep(0.5, 1.5, texels);
    if (p.far > 0.0)  c *= mix(1.0, dot(harukaUntilePlanes(tex, layer, p, 0.125, HARUKA_UNTILE_PERIOD * 0.125), luma), 0.45 * p.far);
    if (p.near > 0.0) {
        const float l = mix(1.0, dot(harukaUntilePlanes(tex, layer, p, 16.0, HARUKA_UNTILE_PERIOD * 16.0), luma), p.near);
        c *= l; reliefM += (l - 1.0) * HARUKA_UNTILE_RELIEF / (16.0 * p.s) * smoothstep(0.5, 1.5, 16.0 * texels);
    }
    return c;
}

/// La desviación de la normal, en el mundo (como `harukaTriplanarArrNrm`): el tamaño pequeño de cerca, el normal después.
vec3 harukaUntiledNormal(sampler2DArray tex, float layer, HarukaUntileAt p, vec3 n) {
    vec3 sum = vec3(0.0);
    for (int i = 0; i < 2; ++i) {
        const float k = i == 0 ? 1.0 : 16.0, w = i == 0 ? 1.0 - 0.5 * p.near : p.near;
        if (w <= 0.0) continue;
        const float s = p.s * k, t = HARUKA_UNTILE_PERIOD * k;
        vec3 d = vec3(0.0);
        if (p.bw.x > 0.0) { const vec3 m = harukaUntile(tex, layer, p.wp.zy * s, p.dx.zy * s, p.dy.zy * s, t) * 2.0 - 1.0; d += vec3(0.0, m.y, m.x) * sign(n.x) * p.bw.x; }
        if (p.bw.y > 0.0) { const vec3 m = harukaUntile(tex, layer, p.wp.xz * s, p.dx.xz * s, p.dy.xz * s, t) * 2.0 - 1.0; d += vec3(m.x, 0.0, m.y) * sign(n.y) * p.bw.y; }
        if (p.bw.z > 0.0) { const vec3 m = harukaUntile(tex, layer, p.wp.xy * s, p.dx.xy * s, p.dy.xy * s, t) * 2.0 - 1.0; d += vec3(m.x, m.y, 0.0) * sign(n.z) * p.bw.z; }
        sum += w * d;
    }
    return sum;
}

/// La normal `n` inclinada por un relieve de altura `h` (m) sobre la superficie (Mikkelsen: por derivadas de pantalla, sin leer
/// más texturas). ⚠️ Fuera de toda rama no uniforme.
vec3 harukaBumpNormal(vec3 n, vec3 dpdx, vec3 dpdy, float h) {
    const vec3  rx = cross(dpdy, n), ry = cross(n, dpdx);
    const float det = dot(dpdx, rx);
    const vec3  g = sign(det) * (dFdx(h) * rx + dFdy(h) * ry);
    const vec3  o = g / max(abs(det), 1e-12);                       // pendiente del relieve, en el plano
    return normalize(n - o * min(1.0, 1.2 / max(length(o), 1e-6))); // tope: 50 grados
}

#endif // HARUKA_UNTILE_GLSL
