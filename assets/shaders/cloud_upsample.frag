/**
 * @file cloud_upsample.frag
 * @brief Compone el pase volumétrico de nubes, dibujado a resolución REDUCIDA, sobre la escena.
 *
 * ── POR QUÉ EXISTE ──────────────────────────────────────────────────────────────────────────────
 * El pase volumétrico cuesta ~80 hashes de ruido POR PASO y ~88 pasos por píxel. Medido en el banco
 * (`cloud_volume_draws`), eso son 8,76 ms a 256x256 — del orden de 150-280 ms a 1920x1080, y bajar
 * los pasos no lo arregla: de 64 a 24 pasos el coste solo cae al 58 %. El término que manda es el
 * PÍXEL, así que lo que hay que bajar es la resolución del pase, no la marcha.
 *
 * ── POR QUÉ NO VALE LA BILINEAL DEL SAMPLER ─────────────────────────────────────────────────────
 * El pase escribe alfa RECTO (`vec4(col, alpha)`), y donde no hay nube el color es NEGRO con alfa 0.
 * Un `texture()` bilineal mezcla ese negro con el blanco de la nube vecina y deja un ribete OSCURO
 * en cada borde. El RHI solo ofrece `BlendMode::Alpha`/`Additive`, así que tampoco se puede pasar a
 * alfa premultiplicado y componer con `One`. La salida: interpolar el color PONDERADO POR ALFA —los
 * téxeles vacíos no aportan color, solo bajan la opacidad— que es lo mismo que haría el premultiplicado
 * pero hecho a mano en cuatro lecturas.
 */
#version 450 core
#extension GL_GOOGLE_include_directive : require

#include "lib/cloud_volume.glsl"   // harukaCloudBillows: la coliflor
#include "lib/cloud_meso.glsl"     // harukaCloudScaleLog2: the cumulus size by its convective depth
#include "lib/detail_redistribute.glsl"

layout(binding = 0) uniform sampler2D u_cloudLo;
/// ⚠️ LA PROFUNDIDAD DE LA ESCENA, A RESOLUCION COMPLETA — la MISMA copia que leyo el pase de nubes.
/// Con ella la composicion sabe, para cada texel de nube, CONTRA QUE recorto su marcha: basta
/// muestrearla en el centro del texel, que es exactamente donde la leyo el pase. No hace falta que
/// el pase escriba nada mas.
layout(binding = 1) uniform sampler2D u_sceneDepth;
/// THE HORIZON BAND's march (CloudPass::horizonBand), finer than `u_cloudLo`: blended in by elevation. Always bound.
layout(binding = 2) uniform sampler2D u_cloudBand;
/// The weather equirect (the march's binding 1): the cumulus size (x1, x2, x4) at the cloud point, so the detail
/// put back here is the march's own field. 1x1 = no field (the slab of the UBO).
layout(binding = 3) uniform sampler2D u_coverTex;

// El rayo de vista de cada píxel (`cloud_vol.vert`) y el UBO de la marcha: con ellos el borde y el
// pincel se anclan a la NUBE (el punto de la capa donde cae el píxel, con la deriva del viento).
layout(location = 0) in vec3 vRayDir;
layout(location = 1) in vec2 vNdc;
layout(location = 0) out vec4 FragColor;

layout(std140, binding = 5) uniform CloudParams {   // ⚠️ el MISMO bloque que `cloud_vol.vert/.frag`
    mat4  u_invViewProjRot;
    vec4  u_planetC;   // xyz = centro del planeta relativo a la cámara · w = radio
    vec4  u_slab;      // x = base · y = techo · z = cobertura · w = precipitación
    vec4  u_sun;       // xyz = hacia el Sol · w = elevación
    vec4  u_sunColor;
    vec4  u_wind;      // xy = deriva · z = tiempo · w = altitud del ojo
    vec4  u_misc;      // z = escala del campo
    vec4  u_vortexPos[4];
    vec4  u_vortexInfo[4];
    vec4  u_vortexN;
    vec4  u_aerial;
    vec4  u_blend;
    vec4  u_vortexEmit[4];
    vec4  u_drift;          // xyz = DERIVA del campo con el viento: UN vector 3D para todos los puntos (ver CloudPass.cpp)
    vec4  u_band;           // HORIZON BAND (CloudPass::horizonBand): x role (0 coarse, 1 band) · y centre · z inner · w outer (rad; w 0 = off)
    vec4  u_bandT;          // ATLAS [coarse | band at a quarter] (temporal_upscale.frag): xy = phase (0/1) · z = 1 this
                            // draw marches both halves · w = the coarse's share of the target's width (0.5 atlas, 0 = 1)
    vec4  u_grid;           // xy = offset of the COARSE grid (NDC), world-anchored: its texels march the same directions
                            // while the camera turns (CloudPass::snapGridOffset) · zw = whole texels it has moved (jitter)
    vec4  u_billow[4];      // THE SCALLOP ANCHORED TO THE FIELD (CloudPass::billowAnchor), per bump size (380 m, 150 m):
                            // [2k] xyz = camera − drift − whole cells (m, small) · [2k+1] xyz = whole cells mod 8192
};

/// The point of the cumulus layer the ray hits, RELATIVE TO THE CAMERA (ray·t, small numbers). The layer is a sphere
/// at the base + 800 m: the scallop only needs a point that moves with the cloud; the composition does not have the exact
/// distance (the march does not write it). Fixing it to the field is `u_billow` (CloudPass::billowAnchor).
bool cloudAnchor(out vec3 pr) {
    const vec3 rd = normalize(vRayDir);
    const vec3 C = u_planetC.xyz;
    const float Rs = u_planetC.w + u_slab.x + 800.0;
    const float b = dot(rd, C), c = dot(C, C) - Rs * Rs;
    const float disc = b * b - c;
    if (disc < 0.0) return false;
    const float sq = sqrt(disc);
    const float t = (c < 0.0) ? b + sq : b - sq;   // dentro de la esfera: la salida · fuera: la entrada
    if (t <= 0.0) return false;
    pr = rd * t;
    return true;
}

// ── POR QUE HAY QUE MIRAR LA PROFUNDIDAD AL SUBIR LA RESOLUCION ────────────────────────────────
//
// El pase corre a 1/4 de lado y recorta la marcha contra la escena (`tExit = min(tExit, sceneT)`),
// asi que cada texel de nube tapa 4x4 pixeles de pantalla y decide "cortar o no cortar" con UNA
// muestra de profundidad. En el borde del terreno esa decision es cara o cruz, y como la silueta del
// horizonte es casi horizontal, el recorte de la capa salia en ESCALERA de bloques de 4 px, rectos y
// paralelos al horizonte (Andoni: "se recorta con recortes rectos y parece que estan mas cerca"; su
// hipotesis, correcta: lo recorta el relieve del terreno).
//
// El arreglo es de la COMPOSICION, no del pase: cada pixel de pantalla se queda con las muestras de
// nube que se marcharon contra SU MISMA escena y descarta las del otro lado del borde. Se probo
// arreglarlo en el pase (tomar la profundidad mas lejana o la mas cercana de la huella) y las dos
// fallan por construccion: la lejana deja de cortar (la cordillera pasa de 0 % a 99,3 % de nube
// delante) y la cercana agranda el escalon.
//
// `d` es reversed-Z (`near/dist`), asi que `dTap/dPix` es la razon de DISTANCIAS: comparar asi es
// relativo y no depende de la escala de la escena.
float depthAffinity(float dTap, float dPix) {
    const bool skyTap = (dTap < 1.0e-7), skyPix = (dPix < 1.0e-7);
    if (skyTap != skyPix) return 0.0;   // uno es cielo y el otro escena: lados distintos del borde
    if (skyTap) return 1.0;             // los dos cielo: nada que distinguir
    const float rel = abs(dTap / dPix - 1.0);
    return 1.0 - smoothstep(0.05, 0.35, rel);
}

// ── POR QUÉ CÚBICA Y NO BILINEAL ────────────────────────────────────────────────────────────────
// Reportado: "las nubes se ven como píxeles". A 1/4 de lado el borde de la nube pasa de 0 a 1 en UN
// téxel (la extinción satura Beer-Lambert en dos o tres pasos), y el jitter de arranque es ruido
// blanco por téxel: al subirlo x4 salen bloques de 4 px en el borde y grano de 4 px dentro. La
// bilineal une cuatro téxeles con pesos lineales y deja la escalera intacta. Una B-spline cúbica de
// 4x4 es un filtro PASO BAJO de verdad: cada píxel promedia 16 téxeles con pesos suaves, la
// escalera se convierte en un degradado y el grano del jitter baja ~4x. Lo que se pierde (el
// detalle por debajo de ~4 px) no existe a esa resolución de todos modos.
float bspline(float x) {
    x = abs(x);
    if (x < 1.0) return (4.0 - 6.0 * x * x + 3.0 * x * x * x) / 6.0;
    if (x < 2.0) { const float t = 2.0 - x; return t * t * t / 6.0; }
    return 0.0;
}

/// One reduced march at this pixel: alpha-weighted cubic B-spline, guided by the scene depth (see the notes above
/// `main`). Returns (colour, opacity).
vec4 harukaCloudTap(sampler2D tex, vec2 vUV, float xShare, vec2 offUv) {
    // `offUv`: the march's grid offset (screen uv; CloudPass::snapGridOffset): texel uv `u` marched the screen point
    // `u + offUv`, so screen point `vUV` is texel uv `vUV − offUv`, and each texel's depth is read at `u + offUv`.
    // `xShare`: the march's share of the texture's width (0.5 = the atlas' left half, CloudPass). Its taps are clamped
    // to that share, as the texture's edge clamps the whole one.
    const vec2  sz = vec2(textureSize(tex, 0)) * vec2(xShare, 1.0);
    if (sz.x < 2.0 || sz.y < 2.0) return vec4(0.0);

    const vec2 t  = (vUV - offUv) * sz - 0.5;
    const vec2 i  = floor(t);
    const vec2 f  = t - i;
    const vec2 duv = 1.0 / sz;

    float wx[4], wy[4];
    for (int k = 0; k < 4; ++k) {
        wx[k] = bspline(f.x - float(k - 1));
        wy[k] = bspline(f.y - float(k - 1));
    }

    // Color PONDERADO POR ALFA: los téxeles vacíos (negros, alfa 0) solo bajan la opacidad, no
    // oscurecen el color — el ribete oscuro del borde que tenía la bilineal a secas.
    // La profundidad de ESTE pixel de pantalla: contra ella se juzga cada muestra de nube.
    const bool haveDepth = (textureSize(u_sceneDepth, 0).x > 1);
    const float dPix = haveDepth ? texture(u_sceneDepth, vUV).r : 0.0;

    float a = 0.0, wa = 0.0, wSum = 0.0;          // con el peso de profundidad
    float aP = 0.0, waP = 0.0;                    // sin el: respaldo si ninguna muestra casa
    vec3  c = vec3(0.0), cP = vec3(0.0);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            const float wb = wx[x] * wy[y];
            const vec2  uv = (i + vec2(float(x - 1), float(y - 1)) + 0.5) * duv;
            const vec4  s  = texture(tex, vec2(clamp(uv.x, 0.5 * duv.x, 1.0 - 0.5 * duv.x) * xShare, uv.y));
            aP  += wb * s.a; waP += wb * s.a; cP += wb * s.a * s.rgb;
            // El texel de nube leyo la profundidad en SU centro, que es este mismo `uv`.
            const float w = haveDepth ? wb * depthAffinity(texture(u_sceneDepth, uv + offUv).r, dPix) : wb;
            a  += w * s.a;
            wa += w * s.a;
            wSum += w;
            c  += w * s.a * s.rgb;
        }
    // Si ninguna muestra se marcho contra la misma escena (un pixel aislado del otro lado del borde),
    // se cae al filtro de siempre: mejor la nube de al lado que un agujero.
    if (wSum < 0.02) { a = aP; wa = waP; c = cP; wSum = 1.0; }
    a /= max(wSum, 1.0e-4);
    return vec4(c / max(wa, 1e-4), a);
}

void main()
{
    const vec2  vUV = vNdc * 0.5 + 0.5;
    vec4 lo = harukaCloudTap(u_cloudLo, vUV, u_bandT.w > 0.0 ? u_bandT.w : 1.0, u_grid.xy * 0.5);
    // THE HORIZON BAND: inside `inner` only the band (the coarse pass did not march there), out to `outer` a blend.
    float wB = 0.0;   // the band's share here (it brings its own finer detail: the redistribution below skips it)
    if (u_band.w > 0.0) {
        const float eb  = harukaCloudBandDist(normalize(vRayDir), normalize(-u_planetC.xyz), u_band, u_wind.w, u_slab.xy);
        wB  = 1.0 - smoothstep(u_band.z, u_band.w, eb);
        if (wB > 0.0) {
            const vec4 bd = harukaCloudTap(u_cloudBand, vUV, 1.0, vec2(0.0));
            const float aM = mix(lo.a, bd.a, wB);
            lo.rgb = (lo.rgb * lo.a * (1.0 - wB) + bd.rgb * bd.a * wB) / max(aM, 1.0e-4);
            lo.a = aM;
        }
    }
    float a = lo.a;
    if (a <= 0.002) { FragColor = vec4(0.0); return; }
    vec3 col = lo.rgb;

    // ── THE DETAIL THE COARSE MARCH COULD NOT HOLD (12-12) ──────────────────────────────────────────────────────
    // The march runs at 1/8 x 1/4: from high up a coarse texel covers kilometres and holds only the FRACTION of cloud
    // there; the B-spline spread it as a smooth smudge (Andoni: "desde órbita queda como un manchurrón difuminado";
    // `CloudHorizonStreaks` "DESDE ORBITA": 20-58 % of the edges kept from 250-1000 km). Here the march's cumulus field
    // is evaluated again at the cloud point at TWO footprints — the pixel's and the coarse texel's — and the coarse
    // fraction is redistributed by it keeping its mean (`lib/detail_redistribute.glsl`). Where the coarse texel loses
    // no shape the pixel would see (near: both footprints far below a cloud), nothing is evaluated.
    // dbg 65536 = off (counterproof).
    {
        vec3 prD;
        const int dbgU = (u_vortexN.w > 0.5) ? int(u_vortexN.w) : 0;
        if ((dbgU & 65536) == 0 && wB < 0.5 && cloudAnchor(prD)) {
            const vec3  rdN    = normalize(vRayDir);
            const float pixAng = max(max(length(dFdx(rdN)), length(dFdy(rdN))), 1.0e-7);   // a screen pixel (rad)
            const float mppD   = max(max(length(dFdx(prD)), length(dFdy(prD))), 1.0e-3);   // ... on the cloud (m)
            // The coarse texel in screen pixels: u_vortexN.z is its angle per ROW (4 px); it is 8 px wide (x2) and the
            // B-spline spreads it over ~1.5 texels: x3. Measured (orbit block of `CloudHorizonStreaks`, 250 km): x1
            // keeps 0.72 of the edges at 60°, x1.5 0.80, x3 0.90 with the mean within 8 %.
            const float ratio  = u_vortexN.z / pixAng;
            if (ratio > 1.5) {
                const float footC  = mppD * ratio * 3.0;
                const vec3  p      = prD - u_planetC.xyz;
                const float Rp     = u_planetC.w, alt = length(p) - Rp;
                const float fscale = u_misc.z;
                vec2 slab = u_slab.xy;
                if (textureSize(u_coverTex, 0).x > 1) {
                    const vec3 d = p / max(length(p), 1.0);
                    slab = textureLod(u_coverTex, vec2(0.5 + atan(d.z, d.x) * 0.1591549, 0.5 - asin(clamp(d.y, -1.0, 1.0)) * 0.3183099), 0.0).yz;
                }
                const float csL  = harukaCloudScaleLog2(slab.y - slab.x);
                const float csK0 = floor(csL);
                const float cs   = exp2(-csL);
                const float kF   = fscale * HARUKA_CLOUD_HORIZ_SCALE;
                // Only where the coarse texel has lost the SHAPE (the fundamental, `harukaCloudLod0Weight`): the finer
                // octaves near are the scallop's job. Without this gate, from the ground every cloud a few km away paid
                // the two fields (+0.7 ms at 1080p looking at the horizon) for 100-300 m features.
                if (harukaCloudLod0Weight(footC * kF * cs * 1.3) > 0.9) { /* the coarse march holds the shape */ } else {
                const float sC = HARUKA_CLOUD_SIGMA_CUMULO * harukaCloudLodSigmaFrac(footC * kF * cs * 1.3, footC * kF * cs * 1.3, 4);
                const float sF = HARUKA_CLOUD_SIGMA_CUMULO * harukaCloudLodSigmaFrac(mppD * kF * cs * 1.3, mppD * kF * cs * 1.3, 4);
                if (sC - sF > 0.02 * HARUKA_CLOUD_SIGMA_CUMULO) {
                    // the march's pfC: squashed position, minus the cumulus drift (harukaCloudDriftFor: g_wind · HORIZ)
                    const vec3 pfC = harukaCloudSquashedPos(p, Rp, alt, fscale) - u_drift.xyz * HARUKA_CLOUD_HORIZ_SCALE;
                    const float fC = harukaCloudField3Scaled(pfC, footC * kF, footC * kF, csK0, csL - csK0);
                    const float fF = harukaCloudField3Scaled(pfC, mppD * kF, mppD * kF, csK0, csL - csK0);
                    a = harukaRedistributeFraction(a, fC, sC, fF, sF);
                }
                }
            }
        }
    }

    // EL VOLUMEN, EN MANCHAS (anime "sólido"): tres tonos planos — luz, medio tono y sombra azulada —
    // con un paso corto entre ellos. Las fronteras las pone la LUZ de la marcha (la sombra de un bulto
    // sobre otro, la panza, el núcleo a contraluz), así que dibujan la forma de la nube.
    // ⚠️ Antes: una S suave (se leía plana) y pinceladas encima (ruido estirado y luego sellos: "como
    // estirado", "sin trazos"). En las mallas el posterizado dibujaba ANILLOS porque su luz era un
    // degradado liso en círculo; aquí sale de la sombra marchada de cada bulto.
    {
        const float lum = dot(col, vec3(0.2126, 0.7152, 0.0722));
        const float t   = clamp((lum - 0.25) / 0.65, 0.0, 1.0);          // 0 sombra honda · 1 luz plena
        // Pasos ANCHOS y la mancha a medias con el degradado: con pasos de 0,08 era "muy agresivo y
        // no progresivo", y en las partes pequeñas (donde la luz no cruza ninguna frontera) no había
        // sombreado ninguno. El degradado mantiene el volumen de lo pequeño; la mancha, el estilo.
        const float qc  = 0.5 * smoothstep(0.22, 0.44, t) + 0.5 * smoothstep(0.60, 0.84, t);
        const float q   = mix(t, qc, 0.55);
        const float want = mix(0.36, 0.92, q);                            // sombra · medio · luz (techo 0,92)
        col *= want / max(lum, 1.0e-3);
        col  = mix(col, col * vec3(0.80, 0.89, 1.10), (1.0 - q) * 0.6);   // la sombra, al azul del cielo
    }

    // ── EL ACABADO, A RESOLUCIÓN COMPLETA ───────────────────────────────────────────────────────
    // La marcha va a 1/8: un bulto de 400 m a 20 km le cabe en 2-3 de sus píxeles y la subida lo
    // difumina — la nube era una MANCHA LISA. Aquí, anclado a la nube, el borde se recorta en FESTÓN:
    // las cúpulas de la coliflor mueven el umbral solo donde la opacidad es de borde; el interior
    // opaco no cambia.
    vec3 pr;
    float edgeShift = 0.0;
    if (cloudAnchor(pr)) {
        // THE SCALLOP FIXED TO THE FIELD (CloudPass::billowAnchor). It used to live on ONE plane facing where the camera
        // looked: turning the head turned the plane, every edge was redrawn each frame and the clouds "moved when
        // turning" (Andoni 12-12; `CloudHorizonStreaks`: 6.4/255 between frames at 1.5°/frame against 1.0 of the full
        // march). Seen from above, that plane was horizontal and drew every edge as a ring of discs.
        // Now 3D bumps AT THE CLOUD POINT, fixed to the field: (ray·t + camera − drift)/size, with the millions of metres
        // taken out in double (whole cells, `u_billow[2k+1]`) and only the small remainder in float (`u_billow[2k]`).
        // ⚠️ THE STRIPES that plane had been chosen against: on the layer seen at a grazing angle one screen row covers
        // hundreds of metres. The footprint is the WORST screen axis of the point, so there the bump fades out (its
        // mean) instead of being squeezed into rows. Near the horizon the edge detail comes from the band's march.
        const float mpp = max(max(length(dFdx(pr)), length(dFdy(pr))), 1.0e-3);   // the worst screen axis (m/px)
        const float B0 = 380.0, B1 = 150.0;                       // bultos de la coliflor (m): CloudPass::kBillowM
        // A bump needs ~10 px on its WORST axis to read round; with 2-6 (the old plane's rule) the grazing layer squeezed
        // it into rows: x1.78 anisotropy at 1.2-2.5° of elevation (`CloudHorizonStreaks`).
        const float w0 = smoothstep(5.0, 12.0, B0 / mpp), w1 = smoothstep(5.0, 12.0, B1 / mpp);
        const float bil = (w0 + w1 > 0.001)
            ? (0.65 * w0 * harukaCloudBillowsCells((pr + u_billow[0].xyz) / B0, u_billow[1].xyz)
             + 0.35 * w1 * harukaCloudBillowsCells((pr + u_billow[2].xyz) / B1 + 23.7, u_billow[3].xyz)) / (0.65 * w0 + 0.35 * w1)
            : 0.55;
        // Solo donde YA hay borde de nube: el festón recorta, no crea nube. ⚠️ Sin esto, delante de un
        // objeto cercano (el hacha en la mano) el respaldo del filtro deja una opacidad pequeña de la
        // nube de detrás, y el festón la subía por encima del umbral: el hacha salía pintada de nube.
        edgeShift = 0.50 * (bil - 0.55) * smoothstep(0.08, 0.22, a);
    }

    // EL BORDE NÍTIDO (estilo anime / Tenki no Ko): la opacidad suave de la marcha se ENDURECE (con
    // el festón de arriba). A 1/8 de lado el borde era un degradado de 8-16 px; con la
    // curva pasa a ~2 px. Endurecer aquí cuesta una curva por píxel; marchar a más resolución, 4-16
    // veces más.
    a = smoothstep(0.18, 0.55, a + edgeShift);
    if (a <= 0.002) { FragColor = vec4(0.0); return; }
    FragColor = vec4(col, a);
}
