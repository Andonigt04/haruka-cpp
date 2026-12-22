#pragma once
/**
 * @file Network/FieldEvent.h
 * @brief Lo que un jugador le hace al CAMPO DE SUELO (World/Materials/GroundField.h), en la red: prender fuego, echar
 *        material. Viaja como una acción `ACTION_INTERACT` del DGS con este payload; el punto es el de la acción. El
 *        validador la juzga SIN estado (`ZoneGround::sane`); aceptada, la zona se la pasa a su módulo
 *        (`ZoneField::fieldAction`), que mira lo que solo ella sabe (¿está cerca quien la pide?) y la aplica.
 *        ⚠️ La cantidad va AQUÍ y no en `ActionHeader::amount`: la zona pone ese campo a 1 para todas las acciones.
 *
 * El estado del campo NO viaja así: lo simula el nodo dueño de la zona y lo manda en `PKT_FIELD_STATE`
 * (`GroundField::serializeChunks`). Ver docs/guides/MATERIALES.md, "Reproducible en el dgs".
 */
#include <cstdint>
#include <cstring>

namespace Haruka::Network {

struct FieldEvent {
    uint32_t magic = 0;       ///< kFieldEventMagic: separa este payload de otros usos de ACT_INTERACT
    uint8_t  kind = 0;        ///< FieldEventKind
    uint8_t  pad = 0;
    uint16_t material = 0;    ///< para Deposit: id de la tabla de materiales (las dos puntas tienen la misma: huella)
    float    amount = 0.0f;   ///< °C (Heat) o metros (Deposit)
};
static_assert(sizeof(FieldEvent) == 12, "wire format");

constexpr uint32_t kFieldEventMagic = 0x56454647u;   // "GFEV"
enum FieldEventKind : uint8_t { FieldHeat = 0, FieldDeposit = 1 };

constexpr float  kFieldMaxHeatC    = 1500.0f;   ///< más que esto no lo hace nada del juego
constexpr float  kFieldMaxDepositM = 2.0f;      ///< ni echar más de una vez
constexpr double kFieldReachM      = 100.0;     ///< a más de esto del jugador no llega su mano (ni su antorcha)

inline bool readFieldEvent(const uint8_t* p, size_t n, FieldEvent& e) {
    if (!p || n < sizeof(FieldEvent)) return false;
    std::memcpy(&e, p, sizeof e);
    return e.magic == kFieldEventMagic && (e.kind == FieldHeat || e.kind == FieldDeposit);
}

} // namespace Haruka::Network
