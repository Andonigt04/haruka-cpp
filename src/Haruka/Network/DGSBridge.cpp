#ifdef HARUKA_NETWORK

#include "Haruka/Network/DGSBridge.h"
#include "Haruka/Renderer/MotorInstance.h"
#include "Haruka/Core/Application.h"

namespace Haruka::Network {

void sendState(uint32_t uuid, const Tools::WorldPos& pos, const Tools::Rotation& rot,
               const uint8_t* data, uint16_t size) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    if (!app) return;
    app->sendPlayerState(uuid, pos, rot, data, size);
}



uint32_t joinObjects(uint32_t a, uint32_t b) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->sendEntityAction(DGS::ACTION_JOIN, a, b) : 0u;
}
uint32_t splitObjects(uint32_t a, uint32_t b) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->sendEntityAction(DGS::ACTION_SPLIT, a, b) : 0u;
}
uint32_t takeControls(uint32_t vehicle) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->sendEntityAction(DGS::ACTION_CONTROL, vehicle, 0) : 0u;
}
uint32_t releaseControls(uint32_t vehicle) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->sendEntityAction(DGS::ACTION_RELEASE, vehicle, 0) : 0u;
}

void setLocalPlayerUuid(uint32_t uuid) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    if (!app) return;
    app->setLocalPlayerUuid(uuid);
}

void sendChat(uint32_t uuid, const std::string& username, const std::string& text, uint8_t channel) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    if (!app) return;
    app->sendPlayerChat(uuid, username, text, channel);
}

bool hasWorldTime() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app && app->networkHasWorldTime();
}

double worldTimeSeconds() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->networkWorldTimeSeconds() : 0.0;
}


uint32_t sendPlacePiece(uint32_t actor, uint16_t typeId,
                        const Tools::WorldPos& pos, const glm::dquat& orient) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->sendPlacePiece(actor, typeId, pos, orient) : 0u;
}
uint32_t sendRemoveObject(uint32_t uuid) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->sendRemoveObject(uuid) : 0u;
}
std::vector<uint64_t> takeRejectedGround() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->takeRejectedGround() : std::vector<uint64_t>{};
}
std::vector<PlacedPiece> pollPlacedPieces() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->pollPlacedPieces() : std::vector<PlacedPiece>{};
}

uint32_t sendDropItem(uint32_t actor, const Tools::WorldPos& pos, const std::string& kind) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    if (!app) return 0;
    return app->sendDropItem(actor, pos, kind);
}


std::vector<DGS::ActionAck> pollActionResults() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    if (!app) return {};
    return app->pollActionResults();
}

void adoptWorldObject(uint32_t uuid) {
    if (auto* app = Renderer::MotorInstance::getInstance().getApplication()) app->adoptWorldObject(uuid);
}

uint32_t sessionUuid() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->networkSessionUuid() : 0u;
}

std::vector<DGS::SoundPoint> soundPoints() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    if (!app) return {};
    return app->networkSoundPoints();
}

uint32_t sendSocialRequest(const DGS::Social::Request& r) {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->sendSocialRequest(r) : 0u;
}

std::vector<DGS::Packet> pollSocial() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    return app ? app->pollSocial() : std::vector<DGS::Packet>{};
}

std::vector<DGS::ChatMessage> pollChats() {
    auto* app = Renderer::MotorInstance::getInstance().getApplication();
    if (!app) return {};
    return app->pollPlayerChats();
}

}

#endif
