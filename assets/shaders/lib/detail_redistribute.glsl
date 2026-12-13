#ifndef HARUKA_DETAIL_REDISTRIBUTE_GLSL
#define HARUKA_DETAIL_REDISTRIBUTE_GLSL
// ═══════════════════════════════════════════════════════════════════════════════════════════════
//  DETAIL BACK AT THE PIXEL, KEEPING THE MEAN — for anything solved COARSE (a reduced march, a coarse grid) whose
//  detail comes from a field that can be evaluated again at the pixel's footprint.
//
//  The model (the clouds' "local fraction", `harukaCloudLocalFraction`): a field filtered over a footprint has the
//  filtered value `f` and the variance it lost is ~gaussian with sigma `s`; the covered fraction is P(field > lo) =
//  1 − Φ((lo − f)/s). The COARSE solve gives the fraction `aC` over its footprint (fC, sC): that fixes `lo`. With
//  that `lo` and the field at the PIXEL's footprint (fF, sF) the pixel gets its own fraction. When the pixel sees no
//  more than the coarse cell (fF = fC, sF = sC) it returns `aC` unchanged; averaged over the cell it returns `aC`
//  (exact in the gaussian model). Andoni (12-12): from orbit the clouds were "un manchurrón difuminado" — the march
//  at 1/8 x 1/4 kept 20-58 % of the edges (`CloudHorizonStreaks`, "DESDE ORBITA").
// ═══════════════════════════════════════════════════════════════════════════════════════════════

/// Φ(z) of the standard normal (Abramowitz-Stegun 7.1.26, error < 1.5e-7).
float harukaNormalCdf(float z) {
    const float x = abs(z) * 0.7071068;
    const float t = 1.0 / (1.0 + 0.3275911 * x);
    const float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-x * x);
    return 0.5 * (1.0 + ((z < 0.0) ? -y : y));
}

/// Φ⁻¹(p) (Acklam's rational approximation, relative error < 1.2e-9 in double; float here). p in (0, 1).
float harukaNormalCdfInv(float p) {
    p = clamp(p, 1.0e-6, 1.0 - 1.0e-6);
    const float pl = 0.02425;
    if (p < pl || p > 1.0 - pl) {
        const float q = sqrt(-2.0 * log(p < pl ? p : 1.0 - p));
        const float x = (((((-7.784894002430293e-03 * q - 3.223964580411365e-01) * q - 2.400758277161838e+00) * q
                         - 2.549732539343734e+00) * q + 4.374664141464968e+00) * q + 2.938163982698783e+00)
                      / ((((7.784695709041462e-03 * q + 3.224671290700398e-01) * q + 2.445134137142996e+00) * q
                         + 3.754408661907416e+00) * q + 1.0);
        return (p < pl) ? x : -x;
    }
    const float q = p - 0.5, r = q * q;
    return (((((-3.969683028665376e+01 * r + 2.209460984245205e+02) * r - 2.759285104469687e+02) * r
             + 1.383577518672690e+02) * r - 3.066479806614716e+01) * r + 2.506628277459239e+00) * q
         / (((((-5.447609879822406e+01 * r + 1.615858368580409e+02) * r - 1.556989798598866e+02) * r
             + 6.680131188771972e+01) * r - 1.328068155288572e+01) * r + 1.0);
}

/// The fraction at the PIXEL from the coarse fraction `aC` (see the note above). `sF` may be ~0 (the pixel resolves
/// the field): the result is then the hard cut field > lo.
float harukaRedistributeFraction(float aC, float fC, float sC, float fF, float sF) {
    const float a = clamp(aC, 1.0e-4, 1.0 - 1.0e-4);
    const float lo = fC + sC * harukaNormalCdfInv(1.0 - a);
    return clamp(1.0 - harukaNormalCdf((lo - fF) / max(sF, 1.0e-4)), 0.0, 1.0);
}

#endif // HARUKA_DETAIL_REDISTRIBUTE_GLSL
