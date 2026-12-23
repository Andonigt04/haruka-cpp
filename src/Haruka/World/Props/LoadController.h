#pragma once
/**
 * @file LoadController.h
 * @brief EL LAZO CERRADO "DETALLE CONTRA MS DE GPU", sin GPU: entra un tiempo medido y sale un
 *        detalle en [detailMin, detailMax]. GL-free y con reloj explícito, para probarlo en CPU.
 *
 * Es la ley de `PropSystem` (media exponencial del pase, paso integral cada `stepS` con banda
 * muerta, arranque en equilibrio `budget/ms`) sacada a una pieza que cualquier pase usa tal cual. El
 * presupuesto lo pone quien la usa; aquí no hay ninguna distancia.
 *
 * Además admite un TOPE DURO aparte del tiempo (`over`): si un pase tiene un buffer de instancias finito,
 * desbordarlo deja huecos aleatorios aunque sobren ms. Con `over = true` el detalle
 * baja aunque el tiempo diga que hay holgura.
 *
 * ── CON MEMORIA (`costPerDetail` > 0) ────────────────────────────────────────────────────────────
 * Los ms son de lo que se MIRA, y mirar a la ciudad no abarata el prado: la cubierta subía a detalle 1 de espaldas y al
 * volver sembraba 350 000 matas (5 ms), caía a una cuarta parte y tardaba segundos en asentarse (partida del 23-12). Con
 * memoria se decide con el PICO, que se olvida al irse de allí (`forgetM`) o despacio (`forgetS`), y el paso sale de cuánto
 * cambia el coste con el detalle: va directo al que cabe, y lo medido se corrige a lo que costará.
 */
#include <algorithm>
#include <cmath>

namespace Haruka::World::Props {

struct LoadController {
    double budgetMs  = 3.0;     ///< lo que puede costar el pase (ms de GPU)
    double ki        = 0.25;    ///< paso de detalle por unidad de error relativo
    double stepS     = 0.5;     ///< cada cuánto da un paso (s)
    double deadband  = 0.06;    ///< error relativo que no mueve nada (evita bailar en el sitio)
    float  detailMin = 0.0f, detailMax = 1.0f;

    double costPerDetail = 0.0; ///< ln(ms) que añade cada unidad de detalle · 0 = sin memoria, la ley de siempre
    double forgetS = 120.0, forgetM = 400.0;
    double peakMs  = 0.0;       ///< lo más que ha costado por aquí, a este detalle
    double lastNow = -1e300;

    float  detail    = 1.0f;    ///< la salida
    double msSmooth  = 0.0;     ///< media exponencial de lo medido (τ ≈ 1 s a 60 fps)
    double lastStep  = -1e300;
    bool   seeded    = false;

    /** @brief Un frame medido. `ms <= 0` = sin medida (GL sin timestamps): solo actúa el tope duro.
     *  @return true si el detalle cambió. */
    bool update(double ms, double now, bool over = false, double movedM = 0.0) {
        const float before = detail;
        if (costPerDetail > 0.0 && ms > 0.0) return remember(ms, now, over, movedM);
        if (ms <= 0.0) {
            if (!over || now - lastStep < stepS) return false;
            lastStep = now;
            detail = std::clamp(detail - (float)(ki * 0.25), detailMin, detailMax);
            return detail != before;
        }
        if (!seeded) {
            // EL PRIMER MUESTREO ES EL ESTADO: se arranca en equilibrio (el coste va ~lineal con el
            // detalle), no en el máximo — un primer frame a tope sería un pico que luego se paga.
            seeded   = true;
            msSmooth = ms;
            detail   = (float)std::clamp((double)detail * budgetMs / std::max(ms, 1e-3),
                                         (double)detailMin, (double)detailMax);
            lastStep = now;
            return detail != before;
        }
        msSmooth += (ms - msSmooth) * 0.05;
        if (now - lastStep < stepS) return false;
        lastStep = now;
        double err = (msSmooth - budgetMs) / budgetMs;    // > 0 = sobre presupuesto
        if (over) err = std::max(err, 0.25);              // el tope duro manda sobre la holgura
        if (std::abs(err) > deadband)
            detail = std::clamp(detail - (float)(ki * err), detailMin, detailMax);
        return detail != before;
    }

private:
    bool remember(double ms, double now, bool over, double movedM) {
        const float before = detail;
        // Cambiar el detalle cambia lo que costará: lo apuntado se lleva a ese detalle, no se cuenta dos veces.
        auto to = [&](double want) {
            const float d = std::clamp((float)want, detailMin, detailMax);
            const double k = std::exp(costPerDetail * (double)(d - detail));
            detail = d; msSmooth *= k; peakMs *= k; lastStep = now;
        };
        if (!seeded) {
            seeded = true; msSmooth = peakMs = ms; lastNow = now;
            to(detail - std::log(ms / budgetMs) / costPerDetail);
            return detail != before;
        }
        msSmooth += (ms - msSmooth) * 0.05;
        const double dt = std::max(now - lastNow, 0.0);
        lastNow = now;
        peakMs = std::max(msSmooth, peakMs * std::exp(-dt / forgetS - movedM / forgetM));
        if (now - lastStep < stepS) return false;
        lastStep = now;
        double err = std::log(std::max(peakMs, 1e-3) / budgetMs);   // > 0 = no cabe
        if (over) err = std::max(err, 0.25);
        // Bajar, casi todo de una vez; subir, poco a poco (una octava de coste cada ~3 s): si sobra sitio, no hay prisa.
        if (std::abs(err) > 1.5 * deadband) to((double)detail - std::max(0.8 * err, -0.12) / costPerDetail);
        return detail != before;
    }
};

} // namespace Haruka::World::Props
