#include "SceneLoader.h"
#include "Haruka/IO/BlobCodec.h"
#include "Haruka/Core/Components/MaterialComponent.h"

#include <fstream>
#include <iostream>
#include <filesystem>
#include <cstring>

namespace {

using Haruka::Core::Scene::LODSettings;
using Haruka::Core::Scene::StreamingSettings;
using Haruka::Core::Scene::TerrainGeneratorSettings;

bool parseBoolField(const nlohmann::json& value, const char* key, bool defaultValue) {
    if (value.contains(key) && value[key].is_boolean()) {
        return value[key].get<bool>();
    }
    return defaultValue;
}

Haruka::Core::Scene::Flags parseFlags(const nlohmann::json& value) {
    Haruka::Core::Scene::Flags flags;
    if (value.is_object()) {
        flags.hasChunks = parseBoolField(value, "hasChunks", flags.hasChunks);
        flags.isPersistent = parseBoolField(value, "isPersistent", flags.isPersistent);
        flags.originShiftingTarget = parseBoolField(value, "originShiftingTarget", flags.originShiftingTarget);
        flags.castLight = parseBoolField(value, "castLight", flags.castLight);
        return flags;
    }

    if (value.is_array() && value.size() == 4) {
        flags.hasChunks = value[0].is_boolean() ? value[0].get<bool>() : flags.hasChunks;
        flags.isPersistent = value[1].is_boolean() ? value[1].get<bool>() : flags.isPersistent;
        flags.originShiftingTarget = value[2].is_boolean() ? value[2].get<bool>() : flags.originShiftingTarget;
        flags.castLight = value[3].is_boolean() ? value[3].get<bool>() : flags.castLight;
    }

    return flags;
}

Haruka::Tools::Rotation parseRotation(const nlohmann::json& value) {
    if (value.is_array()) {
        if (value.size() == 4) {
            const double x = value[0].get<double>();
            const double y = value[1].get<double>();
            const double z = value[2].get<double>();
            const double w = value[3].get<double>();
            return Haruka::Tools::Rotation(w, x, y, z);
        }
        if (value.size() == 3) {
            return Haruka::Tools::Rotation(glm::radians(glm::dvec3(
                value[0].get<double>(),
                value[1].get<double>(),
                value[2].get<double>()
            )));
        }
    }

    return Haruka::Tools::Rotation(1.0, 0.0, 0.0, 0.0);
}

Haruka::Core::Scene::LODSettings parseLodSettings(const nlohmann::json& value) {
    Haruka::Core::Scene::LODSettings settings;
    settings.type = value.value("type", "");
    settings.maxDepth = value.value("maxDepth", 0);
    settings.splitThreshold = value.value("splitThreshold", 0.0);
    if (value.contains("thresholds") && value["thresholds"].is_array()) {
        for (const auto& item : value["thresholds"]) {
            if (item.is_number()) settings.thresholds.push_back(item.get<double>());
        }
    }
    if (value.contains("assets") && value["assets"].is_array()) {
        for (const auto& item : value["assets"]) {
            if (item.is_string()) settings.assets.push_back(item.get<std::string>());
        }
    }
    return settings;
}

Haruka::Core::Scene::StreamingSettings parseStreamingSettings(const nlohmann::json& value) {
    Haruka::Core::Scene::StreamingSettings settings;
    settings.mode = value.value("mode", "");
    settings.priority = value.value("priority", "");
    settings.enabled = value.value("enabled", true);
    return settings;
}

Haruka::Core::Scene::TerrainGeneratorSettings parseTerrainSettings(const nlohmann::json& value) {
    Haruka::Core::Scene::TerrainGeneratorSettings settings;
    settings.type = value.value("type", "");
    settings.shader = value.value("shader", "");
    if (value.contains("config") && value["config"].is_object()) {
        const auto& config = value["config"];
        settings.seed = config.value("seed", 0);
        settings.chunkSize = config.value("chunkSize", 0);
        settings.rawConfig = config; // keep the full, unfiltered config
        // (`config.layers` se parseaba aquí a un mapa tipado para el generador v1. Ese generador ya no
        //  existe; si una escena antigua trae el bloque, sigue viajando intacto en rawConfig y
        //  simplemente no lo lee nadie.)
    }
    return settings;
}

nlohmann::json toJson(const Haruka::Core::Scene::LODSettings& settings) {
    nlohmann::json value;
    if (!settings.type.empty()) value["type"] = settings.type;
    if (settings.maxDepth != 0) value["maxDepth"] = settings.maxDepth;
    if (settings.splitThreshold != 0.0) value["splitThreshold"] = settings.splitThreshold;
    if (!settings.thresholds.empty()) value["thresholds"] = settings.thresholds;
    if (!settings.assets.empty()) value["assets"] = settings.assets;
    return value;
}

nlohmann::json toJson(const Haruka::Core::Scene::StreamingSettings& settings) {
    nlohmann::json value;
    if (!settings.mode.empty()) value["mode"] = settings.mode;
    if (!settings.priority.empty()) value["priority"] = settings.priority;
    value["enabled"] = settings.enabled;
    return value;
}

nlohmann::json toJson(const Haruka::Core::Scene::TerrainGeneratorSettings& settings) {
    nlohmann::json value;
    if (!settings.type.empty()) value["type"] = settings.type;
    if (!settings.shader.empty()) value["shader"] = settings.shader;
    nlohmann::json config;
    if (settings.seed != 0) config["seed"] = settings.seed;
    if (settings.chunkSize != 0) config["chunkSize"] = settings.chunkSize;
    if (!config.empty()) value["config"] = std::move(config);
    return value;
}

}

namespace Haruka::Core::Scene {

// Map obfuscation key. The .hmap codec uses this; ships in the binary (same
// honest scope as saves: stops casual reading/editing, not strong DRM).
static const char* kMapKey = "haruka.map.v1";

bool SceneLoader::loadFromFile(const std::string& filepath) {
    nlohmann::json data;

    // A packed .hmap is binary (zstd+XOR). A .scene is plain JSON text. Decide by
    // extension; for any other path try plain text first, then packed.
    auto endsWith = [](const std::string& s, const char* suf) {
        size_t n = std::strlen(suf);
        return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
    };

    if (endsWith(filepath, ".hmap")) {
        if (!loadPacked(filepath, data)) return false;
    } else {
        std::ifstream file(filepath);
        if (!file.is_open()) {
            std::cerr << "[Loader] Error: No se pudo abrir " << filepath << std::endl;
            return false;
        }
        try { file >> data; }
        catch (const std::exception& e) {
            std::cerr << "[Loader] Error JSON: " << e.what() << std::endl;
            return false;
        }
    }

    // 1. Validar antes de hacer nada
    auto report = SceneValidator::validate(data);
    if (!report.isValid) {
        std::cerr << "[Loader] La escena no es válida:" << std::endl;
        for (const auto& err : report.errors) std::cerr << " - " << err << std::endl;
        return false;
    }

    // 2. Cargar templates en memoria temporal
    parseTemplates(data);

    // 3. Cargar objetos
    parseObjects(data["objects"]);

    // 4. Los asentamientos (carpetas exportadas por el editor de planos; ver World/Settlement).
    if (data.contains("settlements") && data["settlements"].is_array()) {
        std::vector<std::string> s;
        for (const auto& v : data["settlements"]) if (v.is_string()) s.push_back(v.get<std::string>());
        m_manager.setSettlements(std::move(s));
    }

    return true;
}

bool SceneLoader::loadPacked(const std::string& filepath, nlohmann::json& out) {
    std::ifstream f(filepath, std::ios::binary);
    if (!f.is_open()) {
        std::cerr << "[Loader] Error: No se pudo abrir " << filepath << std::endl;
        return false;
    }
    IO::codec::Bytes blob((std::istreambuf_iterator<char>(f)),
                               std::istreambuf_iterator<char>());
    std::string text;
    if (!IO::codec::decodeString(blob, kMapKey, text)) {
        std::cerr << "[Loader] Error: .hmap corrupto o clave incorrecta" << std::endl;
        return false;
    }
    try { out = nlohmann::json::parse(text); }
    catch (const std::exception& e) {
        std::cerr << "[Loader] Error JSON en .hmap: " << e.what() << std::endl;
        return false;
    }
    return true;
}

// Packs a plain .scene JSON file into an obfuscated .hmap. Used by the `mapc` tool.
bool SceneLoader::packToFile(const std::string& sceneJsonPath, const std::string& outHmapPath) {
    std::ifstream in(sceneJsonPath);
    if (!in.is_open()) return false;
    std::string text((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
    // Validate it's parseable JSON before packing (accept() checks syntax without
    // building the DOM and returns a bool, so there's no nodiscard to ignore).
    if (!nlohmann::json::accept(text)) return false;

    IO::codec::Bytes blob = IO::codec::encodeString(text, kMapKey);
    if (blob.empty()) return false;
    std::ofstream out(outHmapPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out.write(reinterpret_cast<const char*>(blob.data()), (std::streamsize)blob.size());
    return out.good();
}

void SceneLoader::parseTemplates(const nlohmann::json& data) {
    if (data.contains("templates")) {
        m_templates = data["templates"];
    }
}

void SceneLoader::parseObjects(const nlohmann::json& objectsArray) {
    for (const auto& objJson : objectsArray) {
        auto obj = createObjectFromJSON(objJson);
        if (obj) {
            // Aquí el manager lo guarda en su registro O(1) y lista global
            m_manager.addLoadedObject(obj);
        }
    }
}

std::shared_ptr<SceneObject> SceneLoader::createObjectFromJSON(const nlohmann::json& objJson) {
    // Clonamos el JSON del objeto para poder modificarlo sin romper el original
    nlohmann::json mergedJson = objJson;

    // Lógica de Herencia: Si el objeto tiene un template, mezclamos los datos
    if (objJson.contains("template")) {
        const std::string templateName = objJson.value("template", "");
        if (!templateName.empty()) {
            applyTemplate(mergedJson, templateName);
        }
    }

    auto obj = std::make_shared<SceneObject>();
    
    // Asignación de campos básicos (ya validados por el SceneValidator)
    obj->name = mergedJson.at("name").get<std::string>();
    obj->type = mergedJson.at("type").get<std::string>();
    obj->objectType = Tools::classifyObjectType(obj->type);
    obj->templateName = mergedJson.value("template", "");
    // La entrada de un PREFABRICADO: un nombre y una pose. Quien la expande en piezas es el
    // anfitrión (ver `SceneManager::setPrefabExpander`), porque expandir significa cosas distintas
    // — el juego quiere física y colisionadores, el editor sólo mallas que mover.
    obj->prefabName = mergedJson.value("prefab", "");
    // Los cambios de ESTE conjunto (ver `SceneObject::prefabEdits`). Sólo lo que se desvía.
    if (mergedJson.contains("prefabEdits") && mergedJson["prefabEdits"].is_array()) {
        for (const auto& e : mergedJson["prefabEdits"]) {
            if (!e.is_object()) continue;
            Game::Prefab::PrefabEdit ed;
            ed.index   = e.value("piece", -1);
            ed.removed = e.value("removed", false);
            ed.item    = e.value("item", std::string{});
            if (e.contains("pos") && e["pos"].is_array() && e["pos"].size() == 3) {
                ed.hasPos = true;
                ed.pos = glm::dvec3(e["pos"][0].get<double>(), e["pos"][1].get<double>(),
                                    e["pos"][2].get<double>());
            }
            if (e.contains("rot") && e["rot"].is_array() && e["rot"].size() == 4) {
                ed.hasRot = true;
                ed.rot = glm::dquat(e["rot"][0].get<double>(), e["rot"][1].get<double>(),
                                    e["rot"][2].get<double>(), e["rot"][3].get<double>());
            }
            if (ed.index >= 0) obj->prefabEdits.push_back(ed);
        }
    }
    
    // Transformaciones
    obj->position = parseDVec3(mergedJson, "position", {0,0,0});
    obj->scale    = parseDVec3(mergedJson, "scale",    {1,1,1});
    obj->rotation = parseRotation(mergedJson.contains("rotation") ? mergedJson["rotation"] : nlohmann::json());

    // Flags block is mandatory - read from flags object and assign to struct
    if (mergedJson.contains("flags")) {
        obj->flags = parseFlags(mergedJson["flags"]);
    }

    // Bloques de datos complejos
    if (mergedJson.contains("lod") && mergedJson["lod"].is_object()) {
        obj->lodSettings = parseLodSettings(mergedJson["lod"]);
    }
    if (mergedJson.contains("streaming") && mergedJson["streaming"].is_object()) {
        obj->streamingSettings = parseStreamingSettings(mergedJson["streaming"]);
    }
    if (mergedJson.contains("terrainSettings") && mergedJson["terrainSettings"].is_object()) {
        obj->terrainSettings = parseTerrainSettings(mergedJson["terrainSettings"]);
    }
    if (mergedJson.contains("surface") && mergedJson["surface"].is_object()) {
        obj->surfaceConfig = mergedJson["surface"];
    }
    if (mergedJson.contains("components"))       obj->components = mergedJson["components"];
    if (mergedJson.contains("properties"))       obj->properties = mergedJson["properties"];
    if (mergedJson.contains("modelPath"))        obj->modelPath  = mergedJson["modelPath"].get<std::string>();
    // `material` (MaterialComponent) también es parte del objeto y se serializa en save(). Sin esto,
    // las texturas que hornea el editor de node graph (y cualquier material asignado por código) se
    // perdían al recargar la escena: el loader lo ignoraba y `save()` no lo escribía.
    if (mergedJson.contains("material") && mergedJson["material"].is_object()) {
        obj->material = std::make_shared<Components::MaterialComponent>();
        obj->material->fromJSON(mergedJson["material"]);
    }

    // Sol/estrella: material PROPIO y dedicado (no reutiliza uno genérico). Un cuerpo luminoso
    // (`castLight`) sin terreno emite su propia luz: el disco del sol (sun_disc.png) + emisión
    // hacen que brille desde el shader. Vale en el IDE y en el juego, sin editar la escena.
    if (obj->flags.castLight &&
        (obj->objectType == Tools::ObjectType::PLANET || obj->objectType == Tools::ObjectType::STAR)) {
        glm::vec3 sunColor(1.0f, 0.9f, 0.7f);
        if (obj->components.is_object() && obj->components.contains("light") &&
            obj->components["light"].is_object()) {
            const auto& lc = obj->components["light"];
            if (lc.contains("color") && lc["color"].is_array() && lc["color"].size() >= 3)
                sunColor = glm::vec3(lc["color"][0].get<float>(),
                                     lc["color"][1].get<float>(),
                                     lc["color"][2].get<float>());
        }
        obj->material = std::make_shared<Components::MaterialComponent>();
        obj->material->name = obj->name + "_SunMaterial";
        obj->material->albedo    = glm::vec3(1.0f);
        obj->material->emission  = sunColor;
        obj->material->roughness = 0.15f;
        obj->material->textures.clear();
        obj->material->textures["albedo"] = "assets/textures/sun_disc.png";
    }

    return obj;
}

void SceneLoader::applyTemplate(nlohmann::json& target, const std::string& templateName) {
    if (m_templates.contains(templateName)) {
        const auto& templ = m_templates[templateName];
        
        // Mezclamos recursivamente: el objeto (target) tiene prioridad sobre el template
        // Esto permite que el objeto "sobreescriba" solo lo que necesite
        for (auto it = templ.begin(); it != templ.end(); ++it) {
            if (!target.contains(it.key())) {
                target[it.key()] = it.value();
            } else if (target[it.key()].is_object() && it.value().is_object()) {
                // Si ambos son objetos (ej: lod_settings), mezclamos sus campos internos
                target[it.key()].merge_patch(it.value());
            }
        }
    }
}

glm::dvec3 SceneLoader::parseDVec3(const nlohmann::json& j, const std::string& key, glm::dvec3 defaultValue) {
    if (j.contains(key) && j[key].is_array() && j[key].size() == 3) {
        return glm::dvec3(j[key][0], j[key][1], j[key][2]);
    }
    return defaultValue;
}

bool SceneManager::load(const std::string& filepath) {
    clear();
    m_name = std::filesystem::path(filepath).stem().string();
    SceneLoader loader(*this);
    if (!loader.loadFromFile(filepath)) return false;
    expandPrefabs();
    return true;
}

void SceneManager::expandPrefabs() {
    if (!m_prefabExpander) return;
    // ⚠️ SE COPIAN LAS ENTRADAS ANTES DE EXPANDIR. El expansor AÑADE objetos a esta misma escena, y
    // recorrer `m_objects` mientras crece es un puntero colgando en cuanto el vector se realoja.
    std::vector<SceneObject> entries;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& o : m_objects)
            if (o && !o->prefabName.empty() && !o->fromPrefab && !o->prefabExpanded) {
                o->prefabExpanded = true;      // marcar ANTES: el expansor añade objetos a la lista
                entries.push_back(*o);
            }
    }
    for (const SceneObject& e : entries) m_prefabExpander(*this, e);
}

bool SceneManager::save(const std::string& filepath) const {
    nlohmann::json root;
    root["sceneName"] = m_name;
    root["version"] = "2.0";
    root["objects"] = nlohmann::json::array();
    if (!m_settlements.empty()) root["settlements"] = m_settlements;

    // ── REMAPEO DE LA JERARQUÍA ─────────────────────────────────────────────────────────────────
    //
    // ⚠️ `parentIndex` y `childrenIndices` son POSICIONES en el array que se escribe, y aquí se
    // SALTAN objetos (las piezas de un prefabricado). Sin remapear, todo lo que viniera detrás de
    // una pieza saltada quedaría apuntando a otro objeto: un hijo colgando de quien no es, y en
    // silencio. Primero se decide quién se escribe y con qué índice; luego se traduce.
    std::vector<int> remap(m_objects.size(), -1);
    {
        int w = 0;
        for (size_t i = 0; i < m_objects.size(); ++i) {
            const auto& o = m_objects[i];
            if (!o || o->fromPrefab) continue;
            remap[i] = w++;
        }
    }
    size_t srcIndex = 0;
    for (const auto& objPtr : m_objects) {
        const size_t myIndex = srcIndex++;
        if (!objPtr) continue;
        const auto& obj = *objPtr;
        // ── LAS PIEZAS DE UN PREFABRICADO NO SE GUARDAN: SE GUARDA EL PREFABRICADO ───────────────
        //
        // Es LA razón de ser de un prefabricado. El casco del barco son 870 tablas; escribirlas una
        // a una convierte "aquí va el barco" en 870 entradas con su malla, su material y su pose —
        // y además congela una copia que no se entera de que el montaje ha cambiado. Lo que describe
        // a estas piezas es la ENTRADA (`prefabName` + pose), que sí se escribe unas líneas abajo.
        //
        // ⚠️ Esto NO es "objetos temporales del editor". Una pieza colocada es un objeto de verdad
        // mientras vive —se dibuja, se toca, la física la usa—; lo que no es, es DATO: es derivada.
        if (obj.fromPrefab) continue;
        nlohmann::json item;
        item["name"] = obj.name;
        item["type"] = obj.type;
        item["template"] = obj.templateName;
        item["position"] = {obj.position.x, obj.position.y, obj.position.z};
        item["rotation"] = {obj.rotation.x, obj.rotation.y, obj.rotation.z, obj.rotation.w};
        item["scale"] = {obj.scale.x, obj.scale.y, obj.scale.z};
        item["flags"] = nlohmann::json::object({
            {"hasChunks", obj.flags.hasChunks},
            {"isPersistent", obj.flags.isPersistent},
            {"originShiftingTarget", obj.flags.originShiftingTarget},
            {"castLight", obj.flags.castLight}
        });
        if (obj.lodSettings) item["lod"] = toJson(*obj.lodSettings);
        if (obj.streamingSettings) item["streaming"] = toJson(*obj.streamingSettings);
        if (obj.terrainSettings) item["terrainSettings"] = toJson(*obj.terrainSettings);
        // `surface` y `modelPath` los LEE el loader pero no los escribía nadie: cada guardado
        // BORRABA la configuración de superficie de los planetas y la malla de los objetos con
        // modelo. Y un planeta sin `surface` es INVISIBLE por construcción — `classifySceneObject`
        // no le da comando de dibujo (delega en el terreno) y `buildFromScene` no lo adopta (exige
        // `surfaceConfig`), así que nadie lo pinta y no hay error que lo diga. Guardar una escena
        // desde el IDE bastaba para perder los planetas para siempre.
        if (!obj.surfaceConfig.is_null() && !obj.surfaceConfig.empty()) item["surface"] = obj.surfaceConfig;
        if (!obj.modelPath.empty()) item["modelPath"] = obj.modelPath;
        if (!obj.prefabName.empty()) item["prefab"] = obj.prefabName;
        if (!obj.prefabEdits.empty()) {
            nlohmann::json eds = nlohmann::json::array();
            for (const Game::Prefab::PrefabEdit& ed : obj.prefabEdits) {
                nlohmann::json e;
                e["piece"] = ed.index;
                if (ed.removed)      e["removed"] = true;
                if (ed.hasPos)       e["pos"] = { ed.pos.x, ed.pos.y, ed.pos.z };
                if (ed.hasRot)       e["rot"] = { ed.rot.w, ed.rot.x, ed.rot.y, ed.rot.z };
                if (!ed.item.empty()) e["item"] = ed.item;
                eds.push_back(std::move(e));
            }
            item["prefabEdits"] = std::move(eds);
        }
        if (obj.material) item["material"] = obj.material->toJSON();
        if (!obj.components.is_null() && !obj.components.empty()) item["components"] = obj.components;
        if (!obj.properties.is_null() && !obj.properties.empty()) item["properties"] = obj.properties;
        // Los enlaces, traducidos al array que se escribe. Un padre que no se escribe (una pieza de
        // prefabricado) deja al hijo suelto, y los hijos derivados se caen de la lista: lo que los
        // describe es la entrada del montaje, no un índice.
        if (obj.parentIndex >= 0 && obj.parentIndex < (int)remap.size() && remap[obj.parentIndex] >= 0)
            item["parentIndex"] = remap[obj.parentIndex];
        if (!obj.childrenIndices.empty()) {
            std::vector<int> hijos;
            hijos.reserve(obj.childrenIndices.size());
            for (int c : obj.childrenIndices)
                if (c >= 0 && c < (int)remap.size() && remap[c] >= 0) hijos.push_back(remap[c]);
            if (!hijos.empty()) item["childrenIndices"] = hijos;
        }
        (void)myIndex;
        root["objects"].push_back(std::move(item));
    }

    std::ofstream out(filepath);
    if (!out.is_open()) {
        return false;
    }
    out << root.dump(4);
    return true;
}

} // namespace Haruka::Core::Scene