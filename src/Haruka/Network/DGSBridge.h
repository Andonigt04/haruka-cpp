#pragma once
#ifdef HARUKA_NETWORK

#include "Haruka/Network/PlacedPiece.h"
#include "Haruka/Tools/MathTypes.h"
#include "include/dgs/types.h"
#include "include/dgs/perception.h"   // SoundPoint
#include "include/dgs/social_graph.h" // Social::Request (amigos, gremios, la Law)
#include "include/dgs/packet.h"
#include <cstdint>
#include <string>
#include <vector>

namespace Haruka::Network {
    /// LO QUE ESTE JUGADOR DICE DE SI MISMO, en una sola llamada.
    ///
    /// ⚠️ ERAN TRES —`sendTransform`, `sendStats`, `sendInventory`— y las tres mandaban el MISMO
    /// paquete con un campo distinto relleno. `data` es el payload del juego: vida, inventario, lo que
    /// cada juego tenga. `size = 0` es "sin cambios", no "vacio".
    void sendState(uint32_t uuid, const Tools::WorldPos& pos, const Tools::Rotation& rot,
                   const uint8_t* data = nullptr, uint16_t size = 0);





    /// Tells the engine which uuid is the local player, so the world feed does not spawn a second copy
    /// of them: the zone broadcasts the sender's own entity back along with everyone else's.
    void setLocalPlayerUuid(uint32_t uuid);
    /// `channel` picks the route: proximity through the zone, everything else through the social node.
    void sendChat(uint32_t uuid, const std::string& username, const std::string& text,
                  uint8_t channel = DGS::CHAT_GLOBAL);
    
    std::vector<DGS::ChatMessage> pollChats();

    /// EL PLANO SOCIAL (DGS social_graph.h / law.h): amistades, gremios y contratos. Una petición es
    /// una PREGUNTA al nodo social (devuelve su id; 0 = sin red); su respuesta y todo lo demás que el
    /// nodo cuente (avisos, cambios, contratos, plantillas) llega por `pollSocial`, en orden.
    uint32_t sendSocialRequest(const DGS::Social::Request& r);
    std::vector<DGS::Packet> pollSocial();

    /// WHAT YOUR CHARACTER ONLY HEARS. With a perception rule the zone does not send what you cannot
    /// see (a player behind a wall, a ship you have not detected); if you can hear it, you get an
    /// ANONYMOUS point instead — the centre of a ~10 m cell and a loudness, no uuid, no type, several
    /// sources in one cell merged into one. The latest whole set (empty = silence). Global metres.
    /// Where to play a footstep, not who it is: there is nothing else in it to read.
    std::vector<DGS::SoundPoint> soundPoints();

    /// THE WORLD'S CLOCK, if the cluster handed one out.
    ///
    /// The engine's simulation time starts at zero and accumulates the local frame delta, and every
    /// visible consequence of time is an analytic function of it — `orbitPositionAt(orbit, t)` places
    /// the planets, which is what makes the sun rise; the weather fronts move on the same number, and
    /// so does the tide. Two players who launched five minutes apart were therefore five minutes apart
    /// in the world: one at noon, one at midnight, in different weather.
    ///
    /// `false` means nobody handed out a clock; the caller must keep its own rather than pretend.
    bool   hasWorldTime();
    double worldTimeSeconds();

    /// El uuid que el cluster ha dado a ESTA sesion, o 0 si no hay red. Un juego debe identificarse
    /// con esto y no con una constante: dos clientes con el mismo uuid son la misma entidad y cada uno
    /// descarta al otro como su propio eco.
    uint32_t sessionUuid();

    /// Que ha decidido el servidor sobre lo que pediste. Vacio si no hay red o no ha llegado nada.
    /// Un juego coloca al instante —prediccion optimista, y hace bien— pero tiene que poder deshacerlo.
    std::vector<DGS::ActionAck> pollActionResults();

    /// VEHÍCULOS (DGS group.h). Un vehículo es UN objeto del mundo (sus piezas van en su payload); lo
    /// que une varios es un ENGANCHE (tractora + semirremolque). Todo esto lo DECIDE el servidor: cada
    /// llamada es una petición y su veredicto llega por `pollActionResults` (requestId = lo devuelto).
    ///   · joinObjects(a, b): enganchar b a a — `a` queda de RAÍZ del grupo (el grupo cruza zonas entero
    ///     cuando cruza a). Tienen que estar cerca (JOIN_MAX_M en la zona).
    ///   · splitObjects(a, b): desenganchar (b = 0: todo lo de a).
    ///   · takeControls(v) / releaseControls(v): los MANDOS de v y de su grupo. Con ellos, `sendState`
    ///     con el uuid del vehículo (o de cualquiera de su grupo) se acepta, juzgado con el límite de
    ///     VEHÍCULO; sin ellos el servidor rechaza esa actualización. Tu jugador tiene que estar junto a
    ///     los mandos (CONTROL_MAX_M).
    uint32_t joinObjects(uint32_t a, uint32_t b);
    uint32_t splitObjects(uint32_t a, uint32_t b = 0);
    uint32_t takeControls(uint32_t vehicle);
    uint32_t releaseControls(uint32_t vehicle);

    /// "Ese objeto del mundo ya lo dibujo yo": evita la copia duplicada y sin física de lo que
    /// tú mismo has tirado. Se llama con el uuid del acuse. Ver `Application::adoptWorldObject`.
    void adoptWorldObject(uint32_t uuid);

    /// PIDE colocar una pieza. No la coloca: lo pide.
    ///
    /// El servidor decide con la MISMA geometria que el cliente (`Game::Construction::validate`: que no
    /// solape otra pieza, que este anclada, que el apoyo sea el correcto) y solo entonces crea la
    /// entidad. Por eso viaja `typeId` y no un modelo: sin saber lo GRANDE que es la pieza no hay
    /// solape que comprobar, y el catalogo es lo que le da ese tamano al servidor.
    ///
    /// Sin modulo de reglas en el validador esto se RECHAZA, y esa es la conducta correcta.
    /// @return el `requestId` con el que reconocer el veredicto, o 0 si no se pudo pedir.
    uint32_t sendPlacePiece(uint32_t actor, uint16_t typeId,
                            const Tools::WorldPos& pos, const glm::dquat& orient);
    /// PIDE destruir un objeto del MUNDO (lo que colocaste y el servidor aceptó con ese uuid).
    uint32_t sendRemoveObject(uint32_t uuid);
    /// Piezas de construcción del mundo que han aparecido o desaparecido desde la última vez.
    std::vector<PlacedPiece> pollPlacedPieces();
    /// Cambios del suelo que el servidor no ha aceptado (ya deshechos aquí): el juego devuelve lo que movieron.
    std::vector<uint64_t> takeRejectedGround();

    /// PIDE tirar un objeto: sale de tu inventario y se convierte en objeto del MUNDO — lo ven los
    /// demas y sobrevive al reinicio. `kind` es su modelo, para que el vecino sepa que es.
    ///
    /// No es `sendPlacePiece`: colocar una pieza de construccion se valida con geometria (que no
    /// solape, que apoye) y tirar una piedra no tiene ni catalogo ni encaje.
    /// @return el `requestId` con el que reconocer el veredicto, o 0 si no se pudo pedir.
    uint32_t sendDropItem(uint32_t actor, const Tools::WorldPos& pos, const std::string& kind);

    /// PIDE tirar un objeto: sale de tu inventario y se convierte en objeto del MUNDO — lo ven los
    /// demas y sobrevive al reinicio. `kind` es su modelo, para que el vecino sepa que es.
    ///
    /// No es `sendPlacePiece`: colocar una pieza de construccion se valida con geometria (que no
    /// solape, que apoye) y tirar una piedra no tiene ni catalogo ni encaje.



}

#endif
