#pragma once
/**
 * @file TerrainPadObject.h
 * @brief A scene's TERRAIN SHAPES as the scene writes them: `TerrainPad` objects (`properties {heightM, marginM,
 * polygon:[[x,z]...], slope:[sx,sz], surface:"stone"}`, the polygon in the object's own XZ plane; `slope`, optional, = metres of rise
 * per metre along the object's x and z: a RAMP, `heightM` being the ground at the object's point; `surface`, optional, = the
 * name of what lies ON it in the materials table, the paving of a road or the floor of a house: what grows there). ONE decoding, shared by whoever needs the ground:
 * the engine (`PlanetarySystem::buildFromScene`, from the loaded scene) and a server that has no engine
 * (`padsFromSceneFile`, from the scene file and the files it includes). GL-free.
 *
 * And its RELIEF (`TerrainRelief.h`): `TerrainRelief` objects, one per line, `properties {kind:"ridge"|"valley"|"cliff", widthM,
 * rough, points:[[x,z,h]...]}`: x and z in the object's own horizontal plane (each point stands under the ray from the planet's
 * centre through it), `h` = the crest's or the valley's height over the sea, or how much the cliff drops (to the RIGHT of the line).
 */
#include "Haruka/World/Terrain/TerrainPads.h"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <fstream>
#include <string>
#include <vector>

namespace Haruka::World::Terrain {

/// The pad of one `TerrainPad` object: its place, its turn and its `properties`. `surfaceId`: the materials table's id of
/// a `surface` name (0 = not in the table); without it (a server that only needs the ground's height) `surface` stays 0.
inline TerrainPad padFromProperties(const glm::dvec3& position, const glm::dquat& orientation, const glm::dvec3& planetCenter,
                                    const nlohmann::json& properties,
                                    const std::function<uint16_t(const std::string&)>& surfaceId = {}) {
    std::vector<glm::dvec2> poly;
    if (properties.is_object())
        for (const auto& v : properties.value("polygon", nlohmann::json::array()))
            if (v.is_array() && v.size() >= 2 && v[0].is_number() && v[1].is_number()) poly.emplace_back(v[0].get<double>(), v[1].get<double>());
    const double h = properties.is_object() ? properties.value("heightM", 0.0) : 0.0;
    const double m = properties.is_object() ? properties.value("marginM", 4.0) : 4.0;
    TerrainPad pad = padFromLocalPolygon(position, orientation, planetCenter, poly, h, m);
    if (properties.is_object() && properties.contains("slope") && properties["slope"].is_array() && properties["slope"].size() >= 2
        && properties["slope"][0].is_number() && properties["slope"][1].is_number()) {
        // A gradient in the object's horizontal plane, seen along the pad's east and north (a turn in that plane).
        const glm::dvec3 g = orientation * glm::dvec3(properties["slope"][0].get<double>(), 0.0, properties["slope"][1].get<double>());
        pad.slope = { glm::dot(g, pad.east), glm::dot(g, pad.north) };
    }
    if (surfaceId && properties.is_object() && properties.contains("surface") && properties["surface"].is_string())
        pad.surface = surfaceId(properties["surface"].get<std::string>());
    return pad;
}

/// The strokes of one `TerrainRelief` object appended to `out` (false = nothing usable in it).
inline bool reliefFromProperties(const glm::dvec3& position, const glm::dquat& orientation, const glm::dvec3& planetCenter, double radiusM,
                                 const nlohmann::json& properties, std::vector<ReliefStroke>& out) {
    if (!properties.is_object() || !(radiusM > 0.0)) return false;
    const std::string kind = properties.value("kind", std::string("ridge"));
    ReliefStroke base;
    if (kind == "ridge") base.kind = ReliefKind::Ridge;
    else if (kind == "valley") base.kind = ReliefKind::Valley;
    else if (kind == "cliff") base.kind = ReliefKind::Cliff;
    else return false;
    base.widthM = properties.value("widthM", 1000.0);
    base.rough = properties.value("rough", 1.0);
    bool any = false, have = false;
    glm::dvec3 prev(0.0);
    double prevH = 0.0;
    for (const auto& v : properties.value("points", nlohmann::json::array())) {
        if (!v.is_array() || v.size() < 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number()) continue;
        const glm::dvec3 d = glm::normalize(position + orientation * glm::dvec3(v[0].get<double>(), 0.0, v[1].get<double>()) - planetCenter);
        const double h = v[2].get<double>();
        if (have && glm::length(d - prev) * radiusM > 0.01) {
            ReliefStroke s = base;
            s.center = glm::normalize(prev + d);
            tangentFrame(s.center, s.east, s.north);
            s.a = glm::dvec2(glm::dot(prev - s.center, s.east), glm::dot(prev - s.center, s.north)) * radiusM;
            s.b = glm::dvec2(glm::dot(d - s.center, s.east), glm::dot(d - s.center, s.north)) * radiusM;
            s.heightA = prevH; s.heightB = h;
            out.push_back(s);
            any = true;
        }
        prev = d; prevH = h; have = true;
    }
    return any;
}

/**
 * @brief Every terrain shape of a scene FILE, in scene order, the entries it brings with `"include"` expanded in
 * place (one level, paths as the engine's loader resolves them: as written, then from the scene's project).
 * With `relief` (and the planet's radius) also the relief lines, as strokes. A shape's type may come from its template (`templates`, the file's own). Returns how many it read.
 */
inline size_t padsFromSceneFile(const std::string& scenePath, const glm::dvec3& planetCenter, std::vector<TerrainPad>& out,
                                std::string* error = nullptr, std::vector<ReliefStroke>* relief = nullptr, double radiusM = 0.0) {
    namespace fs = std::filesystem;
    auto read = [](const fs::path& p, nlohmann::json& j) {
        std::ifstream in(p, std::ios::binary);
        if (!in) return false;
        j = nlohmann::json::parse(in, nullptr, false);
        return !j.is_discarded() && j.is_object();
    };
    nlohmann::json scene;
    if (!read(scenePath, scene)) { if (error) *error = "cannot read " + scenePath; return 0; }
    const fs::path sceneDir = fs::path(scenePath).parent_path();
    const size_t before = out.size();
    auto take = [&](const nlohmann::json& file, const nlohmann::json& o) {
        std::string type = o.value("type", std::string());
        if (type.empty() && o.contains("template") && o["template"].is_string() && file.contains("templates")) {
            const auto& t = file["templates"];
            if (auto it = t.find(o["template"].get<std::string>()); it != t.end() && it->is_object()) type = it->value("type", std::string());
        }
        if ((type != "TerrainPad" && !(relief && type == "TerrainRelief")) || !o.contains("position") || !o["position"].is_array() || o["position"].size() < 3) return;
        const glm::dvec3 pos(o["position"][0].get<double>(), o["position"][1].get<double>(), o["position"][2].get<double>());
        glm::dquat q(1.0, 0.0, 0.0, 0.0);
        if (o.contains("orientation") && o["orientation"].is_array() && o["orientation"].size() == 4)
            q = glm::dquat(o["orientation"][0].get<double>(), o["orientation"][1].get<double>(), o["orientation"][2].get<double>(), o["orientation"][3].get<double>());
        if (type == "TerrainRelief") { reliefFromProperties(pos, q, planetCenter, radiusM, o.value("properties", nlohmann::json::object()), *relief); return; }
        const TerrainPad pad = padFromProperties(pos, q, planetCenter, o.value("properties", nlohmann::json::object()));
        if (pad.count >= 3) out.push_back(pad);
    };
    for (const auto& o : scene.value("objects", nlohmann::json::array())) {
        if (!o.is_object()) continue;
        take(scene, o);
        const std::string inc = o.value("include", std::string());
        if (inc.empty()) continue;
        fs::path file(inc);
        if (file.is_relative() && !fs::exists(file)) {   // the engine: as written, then from the project (the scene's parent)
            if (fs::exists(sceneDir.parent_path() / inc)) file = sceneDir.parent_path() / inc;
            else if (fs::exists(sceneDir / inc)) file = sceneDir / inc;
        }
        nlohmann::json sub;
        if (!read(file, sub)) { if (error) *error = "cannot read include " + file.string(); continue; }
        for (const auto& so : sub.value("objects", nlohmann::json::array())) if (so.is_object()) take(sub, so);
    }
    return out.size() - before;
}

} // namespace Haruka::World::Terrain
