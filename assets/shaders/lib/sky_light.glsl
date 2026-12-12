/**
 * @file sky_light.glsl
 * @brief LA LUZ DEL FRAME POR FISICA (binding 31): Sol y Luna con su irradiancia real, ya expuesta, y
 *        las dos funciones con las que TODO pase la lleva a pantalla.
 *
 * Gemelo de `SkyLightUBO` (Renderer/SkyLight.h). Lo llena la CPU con `World/Planet/Atmosphere.h` y
 * `SkyRadiometry.h`; aqui solo se lee.
 *
 * ── LA SALIDA A PANTALLA ─────────────────────────────────────────────────────────────────────────
 * La luz se calcula en LINEAL (irradiancia, radiancia). El motor escribe en un destino sin codificacion
 * sRGB y sus colores de material (terreno, props) estan pensados en espacio de PANTALLA. Las dos cosas
 * se casan con la gamma de la pantalla (2,2):
 *   · algo que EMITE o DISPERSA (cielo, disco del Sol): `harukaDisplay(radiancia)`;
 *   · una superficie con color de pantalla `c` bajo irradiancia `E`: la radiancia es `decode(c)·E`, y
 *     `encode(decode(c)·E) = c·E^(1/2,2)` EXACTO para una gamma potencia: `harukaLit(c, E)`.
 * Con `E = 1` (la luz de referencia) el color sale tal cual lo pinto quien lo eligio, y con menos luz
 * oscurece como oscurece la realidad, no como un multiplicador lineal sobre valores de pantalla.
 */
#ifndef HARUKA_SKY_LIGHT_GLSL
#define HARUKA_SKY_LIGHT_GLSL

layout(std140, binding = 31) uniform SkyLight {
    vec4 uSkySunDir;      // xyz hacia el Sol · w = radio angular del disco (rad)
    vec4 uSkySunE;        // rgb irradiancia solar en lo alto de la atmosfera, expuesta · w = exposicion
    vec4 uSkyMoonDir;     // xyz hacia la Luna · w = radio angular
    vec4 uSkyMoonE;       // rgb irradiancia de la Luna, expuesta · w = estrella de magnitud 0, expuesta
    vec4 uSkyPlanet;      // xyz centro del planeta MENOS el ojo (m) · w = radio (m)
    vec4 uSkySunGround;   // rgb el Sol que llega al ojo (tras el aire), expuesto
    vec4 uSkyMoonGround;  // rgb idem la Luna
    vec4 uSkyAmbientUp;   // rgb irradiancia del cielo sobre una cara que mira arriba
    vec4 uSkyAmbientDown; // rgb idem hacia abajo (lo que devuelve el suelo)
    vec4 uSkyUp;          // xyz vertical del ojo · w = altitud del ojo (m)
    vec4 uSkySunAtMoon;   // rgb el Sol en la Luna, por la transmitancia de la vista hasta ella, expuesto
    vec4 uSkyZenith;      // rgb radiancia del cielo al cenit (π·L), expuesta
    vec4 uSkyHorizon;     // rgb idem en el horizonte (media en acimut, a 3°)
    vec4 uLamp;           // LINTERNA en el ojo (solo este cliente): rgb irradiancia a 1 m en el eje, expuesta · w = cos del borde (0 = apagada)
    vec4 uLampDir;        // xyz hacia donde apunta · w = cos del centro pleno del haz
    vec4 uSkyFlash;       // rgb el destello del rayo (difuso, de arriba), expuesto
    vec4 uSkyLut[4 * 2 * 64];   // la luz del cielo EN CADA PUNTO por (coseno del Sol local, altura): ver SkyLight.h
};
const int   HARUKA_SKY_LUT_N   = 64;
const float HARUKA_SKY_LUT_S0  = -4.5267;   // −√20,49° (el Sol a coseno −0,35)
const float HARUKA_SKY_LUT_S1  = 9.4868;    // √90°
const float HARUKA_SKY_LUT_H1  = 3000.0;
/// Coordenada [0, N−1] del coseno `mu` del Sol sobre el horizonte LOCAL: uniforme en ±√(elevación en grados), densa en
/// el crepúsculo. Gemela de `skyLutCoord` (SkyLight.h).
float harukaSkyLutCoord(float mu) {
    const float e = asin(clamp(mu, -1.0, 1.0)) * 57.29578;
    const float s = sign(e) * sqrt(abs(e));
    return clamp((s - HARUKA_SKY_LUT_S0) / (HARUKA_SKY_LUT_S1 - HARUKA_SKY_LUT_S0), 0.0, 1.0) * float(HARUKA_SKY_LUT_N - 1);
}
/// Tabla `table` (0 cielo sobre cara horizontal · 1 cenit · 2 horizonte · 3 transmitancia al Sol) en la coordenada `f`
/// (`harukaSkyLutCoord`) y a la altura `h` (m), por unidad de irradiancia.
vec3 harukaSkyLutF(int table, float f, float h) {
    const int   i0 = min(int(f), HARUKA_SKY_LUT_N - 2);
    const float a = f - float(i0), w = clamp(h / HARUKA_SKY_LUT_H1, 0.0, 1.0);
    const int   b0 = (table * 2) * HARUKA_SKY_LUT_N + i0, b1 = b0 + HARUKA_SKY_LUT_N;
    // La tabla guarda el LOGARITMO (en el crepúsculo la luz cae exponencial): se interpola el log y un solo exp.
    return exp(mix(mix(uSkyLut[b0].rgb, uSkyLut[b0 + 1].rgb, a), mix(uSkyLut[b1].rgb, uSkyLut[b1 + 1].rgb, a), w));
}
vec3 harukaSkyLut(int table, float mu, float h) { return harukaSkyLutF(table, harukaSkyLutCoord(mu), h); }
/// Las coordenadas del Sol (x) y la Luna (y) en un punto de vertical `up`: una vez por punto.
vec2 harukaSkyCoords(vec3 up) {
    return vec2(harukaSkyLutCoord(dot(up, uSkySunDir.xyz)), harukaSkyLutCoord(dot(up, uSkyMoonDir.xyz)));
}
/// La tabla con el Sol Y la Luna de este frame, en un punto de coordenadas `f` (`harukaSkyCoords`).
/// ⚠️ POR PUNTO, no un valor del ojo: desde órbita se ven a la vez el día, el ocaso y la noche, y una luz de cielo
/// ÚNICA ponía la noche gris (con la del día) o todo negro (con la del espacio). Captura de Andoni, 11-12.
vec3 harukaSkyAtF(int table, vec2 f, float h) {
    return harukaSkyLutF(table, f.x, h) * uSkySunE.rgb + harukaSkyLutF(table, f.y, h) * uSkyMoonE.rgb;
}
vec3 harukaSkyAt(int table, vec3 up, float h) { return harukaSkyAtF(table, harukaSkyCoords(up), h); }
/// El Sol y la Luna DIRECTOS que llegan a un punto de vertical `up` (tras su aire) sobre una cara horizontal.
vec3 harukaSkyDirectUpAtF(vec3 up, vec2 f, float h) {
    return harukaSkyLutF(3, f.x, h) * uSkySunE.rgb * max(dot(up, uSkySunDir.xyz), 0.0)
         + harukaSkyLutF(3, f.y, h) * uSkyMoonE.rgb * max(dot(up, uSkyMoonDir.xyz), 0.0);
}

const float HARUKA_DISPLAY_GAMMA = 2.2;

/**
 * @brief Radiancia lineal (ya expuesta) -> valor de pantalla.
 *
 * ⚠️ NO RECORTA POR CANAL. Con `clamp(x, 0, 1)` el horizonte del crepusculo (5,1, 2,2, 1,7 veces el
 * blanco: es lo que da la fisica con la camara abierta para la luz de 7 lux) salia BLANCO-ROSA — el
 * rojo topaba primero y el tono viraba. Aqui se comprime el canal MAYOR y los otros con el, asi que el
 * tono se conserva (naranja brillante), con una rodilla a 0,8 como la de las nubes. Solo cuando la
 * sobreexposicion es extrema (de 8 a 200 veces el blanco: el disco del Sol, no una nube al ocaso) se va a blanco,
 * que es lo que hace un sensor saturado.
 */
vec3 harukaDisplay(vec3 linear) {
    linear = max(linear, vec3(0.0));
    const float m = max(linear.r, max(linear.g, linear.b));
    const float knee = 0.8;
    if (m > knee) {
        const float mc = knee + (1.0 - knee) * (1.0 - exp(-(m - knee) / (1.0 - knee)));
        linear = mix(linear * (mc / m), vec3(mc), smoothstep(8.0, 200.0, m));
    }
    return pow(linear, vec3(1.0 / HARUKA_DISPLAY_GAMMA));
}
/// De pantalla a lineal (para componer luz sobre un color ya en pantalla).
vec3 harukaLinear(vec3 display) { return pow(max(display, 0.0), vec3(HARUKA_DISPLAY_GAMMA)); }
/// Superficie con color de PANTALLA `c` bajo irradiancia lineal `E` (ver la cabecera).
/// ⚠️ CON HOMBRO: un color claro bajo el Sol de cara (E ~ 1,5) pasaba de 1 y se clavaba en blanco
/// plano con halo de bloom (el hacha en la mano, gris 0,85, salía blanca entera: Andoni, 18-10). Como
/// en `harukaDisplay`, se comprime el canal MAYOR y los otros con él (el tono no vira) desde 0,8;
/// por debajo, `c·E^(1/2,2)` exacto.
/// El hombro de pantalla: desde 0,8 comprime el canal mayor (y los otros con él) hacia 1.
vec3 harukaShoulder(vec3 o) {
    const float m = max(o.r, max(o.g, o.b)), knee = 0.8;
    if (m > knee) o *= (knee + (1.0 - knee) * (1.0 - exp(-(m - knee) / (1.0 - knee)))) / m;
    return o;
}
vec3 harukaLit(vec3 c, vec3 E) {
    return harukaShoulder(c * pow(max(E, 0.0), vec3(1.0 / HARUKA_DISPLAY_GAMMA)));
}

/// Irradiancia DIRECTA (Sol + Luna, tras el aire) sobre una cara de normal `n`.
vec3 harukaSkyDirect(vec3 n) {
    return uSkySunGround.rgb * max(dot(n, uSkySunDir.xyz), 0.0)
         + uSkyMoonGround.rgb * max(dot(n, uSkyMoonDir.xyz), 0.0);
}
/// El Sol y la Luna DIRECTOS en un punto de vertical `up` y altura `h` (m), sobre una cara de cara a ellos (tabla 3:
/// la transmitancia hacia cada uno desde ESE punto). ⚠️ POR PUNTO, como el cielo: `uSkySunGround` es un valor ÚNICO
/// del sitio bajo el ojo y desde órbita, con el ojo de noche, dejaba negro todo el terreno y el agua dibujados aunque
/// cerca del limbo el Sol estuviera alto (el borde de la malla salía como un polígono oscuro). Captura de Andoni, 11-12.
/// `f` = `harukaSkyCoords(up)` (una vez por punto: el ambiente usa las mismas).
vec3 harukaSunAtF(vec2 f, float h)  { return harukaSkyLutF(3, f.x, h) * uSkySunE.rgb; }
vec3 harukaMoonAtF(vec2 f, float h) { return harukaSkyLutF(3, f.y, h) * uSkyMoonE.rgb; }
vec3 harukaSunAt(vec3 up, float h)  { return harukaSunAtF(harukaSkyCoords(up), h); }
vec3 harukaMoonAt(vec3 up, float h) { return harukaMoonAtF(harukaSkyCoords(up), h); }

/// Irradiancia de la LINTERNA (consola `luz linterna`) sobre una cara de normal `n` en `fromEye` (posición
/// RELATIVA AL OJO: todos los pases con luz dibujan con el ojo en el origen). Foco con caída 1/d².
vec3 harukaLamp(vec3 n, vec3 fromEye) {
    if (uLamp.w <= 0.0) return vec3(0.0);
    const float d2 = max(dot(fromEye, fromEye), 0.04);
    const vec3  l = fromEye * inversesqrt(d2);
    const float cone = smoothstep(uLamp.w, uLampDir.w, dot(l, uLampDir.xyz));
    return uLamp.rgb * (cone * max(dot(n, -l), 0.0) / d2);
}

/// Irradiancia DIFUSA (cielo arriba, suelo abajo) sobre una cara de normal `n`, con vertical `up`.
vec3 harukaSkyAmbientAtF(vec3 n, vec3 up, vec2 f, float h) {
    const float t = 0.5 + 0.5 * dot(n, up);
    const vec3  skyUp = harukaSkyAtF(0, f, h) + uSkyFlash.rgb;
    const vec3  down  = 0.2 * (harukaSkyDirectUpAtF(up, f, h) + skyUp);   // el suelo (albedo 0,2) devuelve lo que recibe
    return mix(down, skyUp, t);
}
vec3 harukaSkyAmbientAt(vec3 n, vec3 up, float h) { return harukaSkyAmbientAtF(n, up, harukaSkyCoords(up), h); }
vec3 harukaSkyAmbient(vec3 n, vec3 up) { return harukaSkyAmbientAt(n, up, 0.0); }

/**
 * @brief Radiancia del cielo (π·L) en la direccion `d`, por su ELEVACION: del horizonte al cenit.
 * Lo que REFLEJA una superficie (el agua). Sin el acimut (el halo del Sol), que es luz directa y ya
 * entra por el brillo especular. Bajo el horizonte, el del horizonte (el suelo lejano lo tapa).
 */
vec3 harukaSkyRadiance(vec3 d, vec3 up) {
    const float e = max(dot(d, up), 0.0);
    const vec2 f = harukaSkyCoords(up);
    return mix(harukaSkyAtF(2, f, 0.0), harukaSkyAtF(1, f, 0.0) + uSkyFlash.rgb, sqrt(e));
}

#endif // HARUKA_SKY_LIGHT_GLSL
