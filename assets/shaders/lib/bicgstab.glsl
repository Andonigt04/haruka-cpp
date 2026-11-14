/**
 * @file bicgstab.glsl
 * @brief BiCGSTAB CON JACOBI (precondicionado por la derecha), en double, PASE A PASE. GENÉRICO: no sabe
 *        de qué es el sistema ni cómo se guarda A; quien lo incluye da el producto.
 *        Lo usan `sparse_bicgstab.comp` (A en CSR) y `water_columns_nh.comp` (A sin montar, desde las
 *        tuberías). El mismo algoritmo, paso a paso, que el de la CPU en `WaterColumns::nhProject`.
 *
 * CINCO PASES POR VUELTA (A … E), cada uno hasta donde hace falta una suma de TODOS (una reducción):
 *   A  ¿convergió la vuelta anterior? (|r|, ρ_nuevo = r0·r) · β = (ρ_nuevo/ρ)(α/ω) · p = r + β(p − ω·v), p̂ = p/diag
 *   B  v = A·p̂ · sumas de r0·v
 *   C  α = ρ_nuevo/(r0·v) · s = r − α·v (en R), ŝ = s/diag
 *   D  y = A·ŝ · sumas de y·y, y·s
 *   E  ω = (y·s)/(y·y) · x += α·p̂ + ω·ŝ · r = s − ω·y · sumas de r·r y r0·r (las de la A siguiente)
 * y FINAL (un grupo) tras la última vuelta: lo de A sobre la última (|r|, ¿converge?).
 * Antes eran 11 pases por vuelta, cuatro de ellos de UN grupo para los escalares: el NH de las columnas
 * despachaba ~640 por paso y su coste lo marcaba el número de despachos, no los hilos (medido en el juego,
 * 30-10). Ahora CADA grupo suma los parciales de todos (pocos cientos) y saca el escalar él mismo; el grupo
 * 0 lo guarda en `bicgS` para los pases siguientes. Para que no haya carreras entre grupos de un mismo pase,
 * cada escalar se escribe en un pase en el que nadie lo lee (ρ_nuevo en A, ρ y α en C, ω en E) y cada
 * reducción tiene su hueco de parciales (`BICG_PART_*`).
 * Las sumas: por GRUPO con memoria compartida y árbol fijo; las de los grupos, cada hilo los g ≡ l (mod
 * 256) en orden y el mismo árbol. Fijo: el mismo resultado en cada ejecución (determinista en la misma
 * GPU) y el mismo en todos los grupos (todos deciden igual si ha convergido).
 * No hay ida y vuelta a la CPU en cada vuelta: cuando converge se levanta `done` y los pases siguientes
 * salen al principio (se despachan igual: así la CPU no espera para saber cuándo parar).
 *
 * QUIEN LO INCLUYE define antes (local_size_x = 256):
 *   int    bicgN();                      // incógnitas
 *   int    bicgGroups();                 // grupos de 256 despachados en los pases por incógnita
 *   double bicgTol();                    // tolerancia en |r|
 *   double bicgGet(int vec, int i);      // los vectores BICG_V_* (8)
 *   void   bicgSet(int vec, int i, double v);
 *   double bicgDiag(int i);              // la diagonal (Jacobi); ≠ 0 en toda fila viva
 *   double bicgApply(int vec, int i);    // (A·vec)_i
 *   buffer … { double bicgS[]; };        // escalares: 0 ρ · 1 α · 2 ω · 3 ρ_nuevo · 4 β · 5 |r| · 6 done ·
 *                                        // 7 vueltas (8+ libres para quien lo incluye)
 *   buffer … { double bicgPart[]; };     // 2·BICG_PART_SLOTS por grupo (`bicgGroupSum` sin hueco: el 0)
 * Arranque: x de partida en X, b en R; pases SPMV(X → Y), INIT_R, INIT_S; luego vueltas A … E; FINAL.
 * ⚠️ Antes del arranque `done` (bicgS[6]) tiene que estar a 0: el primer SPMV no hace nada si está levantado
 * (y lo deja así el solve anterior que convergió). Quien encadena solves lo baja antes.
 * ⚠️ Todos los pases salvo SPMV necesitan a TODO el grupo (reducciones y sumas de los grupos): llamar
 * `bicgRun` antes de cualquier `return` del hilo. INIT_S y FINAL van con UN grupo (despacho de 1 hilo).
 */
#ifndef HARUKA_BICGSTAB_GLSL
#define HARUKA_BICGSTAB_GLSL

const int BICG_V_X = 0, BICG_V_R = 1, BICG_V_R0 = 2, BICG_V_P = 3, BICG_V_V = 4, BICG_V_PH = 5, BICG_V_SH = 6, BICG_V_Y = 7;
const int BICG_SPMV = 0, BICG_INIT_R = 1, BICG_INIT_S = 2, BICG_A = 3, BICG_B = 4, BICG_C = 5, BICG_D = 6, BICG_E = 7,
          BICG_FINAL = 8;
const int BICG_PASSES = 9;
// Los huecos de parciales: r·r y r0·r (E, INIT_R; los lee A/FINAL) · r0·v (B → C) · y·y, y·s (D → E).
const int BICG_PART_R = 0, BICG_PART_V = 1, BICG_PART_Y = 2, BICG_PART_SLOTS = 3;

shared double bicgSA[256];
shared double bicgSB[256];

/// El árbol fijo del grupo sobre bicgSA/bicgSB (todos los hilos llegan aquí).
void bicgTree() {
    const uint l = gl_LocalInvocationID.x;
    barrier();
    for (uint s = 128u; s > 0u; s >>= 1) {
        if (l < s) { bicgSA[l] += bicgSA[l + s]; bicgSB[l] += bicgSB[l + s]; }
        barrier();
    }
}
/// Suma por grupo de (a, b) → hueco `slot` de bicgPart. Todos los hilos llegan aquí.
void bicgGroupSumAt(int slot, double a, double b) {
    const uint l = gl_LocalInvocationID.x;
    bicgSA[l] = a; bicgSB[l] = b;
    bicgTree();
    if (l == 0u) {
        const uint o = 2u * (uint(slot) * uint(bicgGroups()) + gl_WorkGroupID.x);
        bicgPart[o] = bicgSA[0]; bicgPart[o + 1u] = bicgSB[0];
    }
}
void bicgGroupSum(double a, double b) { bicgGroupSumAt(0, a, b); }
/// La suma de los grupos del hueco `slot` (la llama TODO el grupo; el resultado, en todos sus hilos). Igual en
/// cada grupo que la calcule.
void bicgTotalsAt(int slot, out double a, out double b) {
    const uint l = gl_LocalInvocationID.x;
    const int base = 2 * slot * bicgGroups();
    double sa = 0.0, sb = 0.0;
    for (int g = int(l); g < bicgGroups(); g += 256) { sa += bicgPart[base + 2 * g]; sb += bicgPart[base + 2 * g + 1]; }
    bicgSA[l] = sa; bicgSB[l] = sb;
    bicgTree();
    a = bicgSA[0]; b = bicgSB[0];
    barrier();   // bicgSA/SB se reusan enseguida (la reducción del mismo pase)
}
void bicgTotals(out double a, out double b) { bicgTotalsAt(0, a, b); }
/// ¿Es este hilo del grupo que guarda los escalares? (escribe solo su hilo 0)
bool bicgWriter() { return gl_WorkGroupID.x == 0u && gl_LocalInvocationID.x == 0u; }
bool bicgScalarGroup() { return gl_WorkGroupID.x == 0u; }

#ifdef BICG_TILE_T
// ── PRECONDICIONADOR POR TESELA (opcional) ─────────────────────────────────────────────────────────
// Si quien lo incluye define `BICG_TILE_T` (lado de una tesela de T×T incógnitas CONTIGUAS en el solve, una fila de
// 5 puntos: vecinas i ± 1, i ± T) y `double bicgTileCoef(int i, int d)` (el acoplamiento con la vecina d: 0 +1,
// 1 −1, 2 +T, 3 −T; 0 = ninguna; la fila es (A·x)_i = diag_i·x_i − Σ c_d·x_vecina), M⁻¹ es GAUSS-SEIDEL ROJO-NEGRO de la tesela (BICG_TILE_SWEEPS barridos desde 0,
// lo de fuera de la tesela no cuenta) en vez de Jacobi. Los pases A y C van entonces UN GRUPO POR TESELA (despacho
// de teselas·256 hilos, BICG_TILE_PER celdas por hilo) y los barridos en memoria compartida: sin despachos de más.
// Medido en la CPU (`columns_nh_parallel`): 2 barridos, 445 → 240 vueltas; 3 no bajan más.
#ifndef BICG_TILE_SWEEPS
#define BICG_TILE_SWEEPS 2
#endif
const int BICG_TILE_CELLS = BICG_TILE_T * BICG_TILE_T, BICG_TILE_PER = BICG_TILE_CELLS / 256;
shared double bicgZ[BICG_TILE_CELLS];
/// z = M⁻¹·src de la tesela del grupo (src: las BICG_TILE_PER celdas del hilo, c = l + 256·q) → `vecOut`.
void bicgTileSolve(double src[BICG_TILE_PER], int vecOut) {
    const int l = int(gl_LocalInvocationID.x), base = int(gl_WorkGroupID.x) * BICG_TILE_CELLS;
    double dg[BICG_TILE_PER], cE[BICG_TILE_PER], cW[BICG_TILE_PER], cN[BICG_TILE_PER], cS[BICG_TILE_PER];
    for (int q = 0; q < BICG_TILE_PER; ++q) {
        const int c = l + 256 * q, i = base + c;
        dg[q] = bicgDiag(i);
        cE[q] = bicgTileCoef(i, 0); cW[q] = bicgTileCoef(i, 1); cN[q] = bicgTileCoef(i, 2); cS[q] = bicgTileCoef(i, 3);
        bicgZ[c] = 0.0;
    }
    barrier();
    for (int sw = 0; sw < BICG_TILE_SWEEPS; ++sw)
        for (int color = 0; color < 2; ++color) {
            for (int q = 0; q < BICG_TILE_PER; ++q) {
                const int c = l + 256 * q;
                if ((((c % BICG_TILE_T) + (c / BICG_TILE_T)) & 1) != color) continue;
                double acc = src[q];
                if (cE[q] != 0.0) acc += cE[q] * bicgZ[c + 1];   // la fila es diag·x − c·x_vecina: ver abajo
                if (cW[q] != 0.0) acc += cW[q] * bicgZ[c - 1];
                if (cN[q] != 0.0) acc += cN[q] * bicgZ[c + BICG_TILE_T];
                if (cS[q] != 0.0) acc += cS[q] * bicgZ[c - BICG_TILE_T];
                bicgZ[c] = acc / dg[q];
            }
            barrier();
        }
    for (int q = 0; q < BICG_TILE_PER; ++q) bicgSet(vecOut, base + l + 256 * q, bicgZ[l + 256 * q]);
}
#endif

/// Un pase. `spmvIn`/`spmvOut`: los vectores del producto (solo BICG_SPMV).
void bicgRun(int pass, int i, int spmvIn, int spmvOut) {
    const bool done = bicgS[6] > 0.5;
    const bool live = i < bicgN();   // los hilos de más suman 0 en las reducciones
    if (pass == BICG_SPMV) {                 // y = A·x
        if (!live || done) return;
        bicgSet(spmvOut, i, bicgApply(spmvIn, i));
    } else if (pass == BICG_INIT_R) {        // r = b − A·x0 (b en R, A·x0 en Y) · r0 = r · p = v = 0
        double rr = 0.0;
        if (live) {
            const double r = bicgGet(BICG_V_R, i) - bicgGet(BICG_V_Y, i);
            bicgSet(BICG_V_R, i, r); bicgSet(BICG_V_R0, i, r); bicgSet(BICG_V_P, i, 0.0); bicgSet(BICG_V_V, i, 0.0);
            rr = r * r;
        }
        bicgGroupSumAt(BICG_PART_R, rr, rr);   // r·r y r0·r (= r·r): lo que A lee en la primera vuelta
    } else if (pass == BICG_INIT_S) {        // ρ = α = ω = 1 · ρ_nuevo = r0·r = r·r · |r|
        if (!bicgScalarGroup()) return;
        double rr, unused; bicgTotalsAt(BICG_PART_R, rr, unused);
        if (!bicgWriter()) return;
        bicgS[0] = 1.0; bicgS[1] = 1.0; bicgS[2] = 1.0; bicgS[3] = rr; bicgS[5] = sqrt(rr); bicgS[7] = 0.0;
        bicgS[6] = (sqrt(rr) <= bicgTol()) ? 1.0 : 0.0;
    } else if (pass == BICG_A || pass == BICG_FINAL) {
        if (done || (pass == BICG_FINAL && !bicgScalarGroup())) return;
        // La vuelta anterior: |r| y ρ_nuevo (lo del pase RES de antes).
        double r2, r0r; bicgTotalsAt(BICG_PART_R, r2, r0r);
        const double rn = sqrt(r2);
        if (bicgWriter()) { bicgS[5] = rn; bicgS[3] = r0r; }
        if (rn <= bicgTol() || bicgS[2] == 0.0) { if (bicgWriter()) bicgS[6] = 1.0; return; }
        if (pass == BICG_FINAL) return;
        // β (lo de BETA): ρ, α, ω son de la vuelta anterior (C y E los escribieron).
        if (abs(r0r) < 1e-300) { if (bicgWriter()) bicgS[6] = 1.0; return; }
        const double beta = (r0r / bicgS[0]) * (bicgS[1] / bicgS[2]);
        if (bicgWriter()) bicgS[4] = beta;
#ifdef BICG_TILE_T
        {   // por tesela (ver arriba): p de las celdas del hilo y p̂ = M⁻¹·p
            const int base = int(gl_WorkGroupID.x) * BICG_TILE_CELLS, l = int(gl_LocalInvocationID.x);
            double src[BICG_TILE_PER];
            for (int q = 0; q < BICG_TILE_PER; ++q) {
                const int k = base + l + 256 * q;
                src[q] = bicgGet(BICG_V_R, k) + beta * (bicgGet(BICG_V_P, k) - bicgS[2] * bicgGet(BICG_V_V, k));
                bicgSet(BICG_V_P, k, src[q]);
            }
            bicgTileSolve(src, BICG_V_PH);
            return;
        }
#endif
        if (!live) return;
        const double p = bicgGet(BICG_V_R, i) + beta * (bicgGet(BICG_V_P, i) - bicgS[2] * bicgGet(BICG_V_V, i));
        bicgSet(BICG_V_P, i, p); bicgSet(BICG_V_PH, i, p / bicgDiag(i));
    } else if (pass == BICG_B) {             // v = A·p̂ · r0·v
        if (done) return;
        double r0v = 0.0;
        if (live) { const double v = bicgApply(BICG_V_PH, i); bicgSet(BICG_V_V, i, v); r0v = bicgGet(BICG_V_R0, i) * v; }
        bicgGroupSumAt(BICG_PART_V, r0v, 0.0);
    } else if (pass == BICG_C) {             // α = ρ_nuevo/(r0·v) · s = r − α·v (en R) · ŝ = s/diag
        if (done) return;
        double r0v, unused; bicgTotalsAt(BICG_PART_V, r0v, unused);
        if (abs(r0v) < 1e-300) { if (bicgWriter()) bicgS[6] = 1.0; return; }
        const double rho = bicgS[3], alpha = rho / r0v;
        if (bicgWriter()) { bicgS[0] = rho; bicgS[1] = alpha; }   // nadie los lee en este pase (A: bicgS[0] en la siguiente)
#ifdef BICG_TILE_T
        {   // por tesela: s de las celdas del hilo y ŝ = M⁻¹·s
            const int base = int(gl_WorkGroupID.x) * BICG_TILE_CELLS, l = int(gl_LocalInvocationID.x);
            double src[BICG_TILE_PER];
            for (int q = 0; q < BICG_TILE_PER; ++q) {
                const int k = base + l + 256 * q;
                src[q] = bicgGet(BICG_V_R, k) - alpha * bicgGet(BICG_V_V, k);
                bicgSet(BICG_V_R, k, src[q]);
            }
            bicgTileSolve(src, BICG_V_SH);
            return;
        }
#endif
        if (!live) return;
        const double s = bicgGet(BICG_V_R, i) - alpha * bicgGet(BICG_V_V, i);
        bicgSet(BICG_V_R, i, s); bicgSet(BICG_V_SH, i, s / bicgDiag(i));
    } else if (pass == BICG_D) {             // y = A·ŝ · y·y, y·s
        if (done) return;
        double yy = 0.0, ys = 0.0;
        if (live) { const double y = bicgApply(BICG_V_SH, i); bicgSet(BICG_V_Y, i, y); yy = y * y; ys = y * bicgGet(BICG_V_R, i); }
        bicgGroupSumAt(BICG_PART_Y, yy, ys);
    } else if (pass == BICG_E) {             // ω · x += α·p̂ + ω·ŝ · r = s − ω·y · sumas de r·r y r0·r
        if (done) return;
        double yy, ys; bicgTotalsAt(BICG_PART_Y, yy, ys);
        const double omega = yy > 0.0 ? ys / yy : 0.0;
        if (bicgWriter()) { bicgS[2] = omega; bicgS[7] += 1.0; }   // nadie lee ω ni las vueltas en este pase
        double r2 = 0.0, r0r = 0.0;
        if (live) {
            bicgSet(BICG_V_X, i, bicgGet(BICG_V_X, i) + bicgS[1] * bicgGet(BICG_V_PH, i) + omega * bicgGet(BICG_V_SH, i));
            const double r = bicgGet(BICG_V_R, i) - omega * bicgGet(BICG_V_Y, i);
            bicgSet(BICG_V_R, i, r);
            r2 = r * r; r0r = bicgGet(BICG_V_R0, i) * r;
        }
        bicgGroupSumAt(BICG_PART_R, r2, r0r);
    }
}

#endif
