/**
 * @file SceneManager.h
 * @brief Gestión de escenas: carga, almacenamiento y acceso a objetos del universo.
 *
 * @par API Status — FROZEN
 * Breaking changes will not be made without a major version bump.
 */
#pragma once

#include <vector>
#include <string>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <functional>
#include <unordered_map>
#include <optional>
#include <nlohmann/json.hpp>
#include <memory>
#include <mutex>
#include <future>
#include <chrono>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <any>

#include "Haruka/Tools/MathTypes.h"
#include "Haruka/Tools/ObjectTypes.h"
#include "Haruka/Game/Prefab/Prefab.h"   // PrefabEdit: lo que se desvía del montaje en ESTE conjunto

namespace Haruka::Core::Components { class MeshRendererComponent; class MaterialComponent; }
namespace Haruka::Tools { class EventManager; }


namespace Haruka::Core::Scene {
    struct LODLayerSettings {
        double threshold = 0.0;
        std::string asset;
    };

    struct Flags {
        bool hasChunks = false;          // ¿Usa subdivisión QuadTree/Octree?
        bool isPersistent = false;       // ¿Debe estar siempre en RAM? (ej. el Sol)
        bool originShiftingTarget = false; // ¿Es un candidato para ser el centro del mundo?
        bool castLight = false;          // ¿Se comporta como una luz emisiva?
    };

    struct LODSettings {
        std::string type;
        int maxDepth = 0;
        double splitThreshold = 0.0;
        /// Model objects: the files of the model's levels of detail, finest first (`modelPath` is the finest). WHICH one
        /// is drawn is the engine's (`ScenePass::lodPx0`: size on screen + ms loop), never the object's.
        std::vector<std::string> assets;
        /// The model's bounding radius from its origin (m, unscaled), so it is culled and its level picked before
        /// any level is loaded. 0 = from the loaded model.
        double radius = 0.0;
    };

    struct StreamingSettings {
        std::string mode;
        std::string priority;
        bool enabled = true;
    };

    // (Aquí estaba `TerrainLayerSettings` {freq, octaves, strength} y el mapa `layers` de
    //  TerrainGeneratorSettings: los parámetros por capa de ruido del generador v1. Ese generador se
    //  borró —la altura sale de la cadena geología→erosión→campo— y con él el esquema entero. Lo que
    //  la escena sí sigue autorizando viaja en `rawConfig` sin filtrar.)

    struct TerrainGeneratorSettings {
        std::string type;
        std::string shader;
        int seed = 0;
        int chunkSize = 0;
        // Raw "config" JSON straight from the scene, UNFILTERED. The typed fields
        // above are a convenience subset; rawConfig preserves every parameter
        // (landHeight, oceanDepth, sharpness, belt, trench, future sandbox keys…)
        // so the generator/editor see exactly what the scene authored.
        nlohmann::json rawConfig;
    };

    /**
     * @brief Representación unificada de cualquier entidad en el universo.
     * Diseñado para soportar desde pequeñas naves hasta planetas procedurales.
     */
    /** @brief Id ÚNICO y creciente por objeto. Hace falta porque la cola de render guarda punteros a
     *  objetos que pueden DESTRUIRSE: comparar por puntero no vale (una dirección liberada se reutiliza
     *  para el objeto siguiente y se confundirían) y desreferenciarlo para comprobarlo sería peor. */
    inline uint64_t nextSceneObjectUid() {
        static std::atomic<uint64_t> s_next{1};
        return s_next.fetch_add(1, std::memory_order_relaxed);
    }

    struct SceneObject {
        // Identificación
        uint64_t    uid = nextSceneObjectUid();   // identidad estable (ver nextSceneObjectUid)
        std::string name;
        std::string type; // "CelestialBody", "Planet", "Spacecraft", "Camera", etc.
        Tools::ObjectType  objectType = Tools::ObjectType::UNKNOWN; // clasificación rápida para dispatch
        std::string templateName; // El arquetipo del que hereda (opcional)

        // Transformación con precisión astronómica (double precision)
        // Vital para evitar el jittering en escalas de KM
        Tools::WorldPos position = Tools::WorldPos(0.0);
        Tools::Rotation rotation = Tools::Rotation(); // Euler angles en grados
        Tools::DScale   scale    = Tools::DScale(1.0);
        // ORIENTACIÓN EXACTA (opcional). Quien ya tiene un cuaternión NO debe pasarlo por Euler: el
        // viaje quat→Euler→matriz se degrada en la singularidad del cardán y devuelve orientaciones
        // basura (síntoma: piezas de un muro entero desperdigadas y girando mal). Con `useOrientation`
        // el render usa este cuaternión tal cual y se salta `rotation`.
        glm::dquat orientation{1.0, 0.0, 0.0, 0.0};
        bool       useOrientation = false;

        
        glm::dvec3 color = glm::dvec3(1.0);
        double intensity = 1.0;
        int renderLayer = 1;
        std::string modelPath;
        std::shared_ptr<Components::MaterialComponent> material;
        std::shared_ptr<Components::MeshRendererComponent> meshRenderer;
        
        // Flags de sistema
        Flags flags;
        // Bloques tipados opcionales: solo existen cuando el tipo de objeto los necesita.
        // El resto de metadatos sigue viviendo en JSON para compatibilidad y extensibilidad.
        std::optional<LODSettings> lodSettings;      // Configuración de distancias o QuadTree
        std::optional<StreamingSettings> streamingSettings;// Modo (Disk/Procedural) y prioridad
        std::optional<TerrainGeneratorSettings> terrainSettings;  // Terreno procedural del objeto
        nlohmann::json surfaceConfig;       // Surface texture config (albedo/normal/height paths)
        nlohmann::json components;       // Luces, scripts, colisionadores
        nlohmann::json properties;       // Metadatos extra (velocidad, facción, etc.)

        // ── PREFABRICADO: UNA ENTRADA EN VEZ DE MIL OBJETOS ─────────────────────────────────────
        //
        // ⚠️ ESTO ES LO QUE HACE QUE UN PREFABRICADO SIRVA PARA ALGO. Un montaje son CIENTOS de
        // piezas (el casco del barco tiene 870 tablas); guardarlas una a una en la escena significa
        // 870 entradas con su malla, su material y su pose — un fichero enorme para describir algo
        // que ya está descrito en `assets/data/prefabs/<x>.json`. Con esto la escena dice "aquí va
        // el barco, en esta pose" y punto: **una entrada**.
        //
        // `prefabName` es el montaje del que sale este objeto. No es `templateName`: una plantilla
        // se FUNDE en un objeto (le pone valores por defecto) y esto EXPANDE a muchos.
        std::string prefabName;

        /// Esta pieza SALIÓ de expandir una entrada de prefabricado: es derivada, no dato.
        ///
        /// ⚠️ NO SE SERIALIZA, y es justo el motivo de existir: `SceneManager::save` se la salta,
        /// porque lo que describe a estas piezas es la ENTRADA del prefabricado, que sí se guarda.
        /// Guardarlas además sería guardar dos veces lo mismo — y la copia de la escena quedaría
        /// congelada, sin enterarse de que el montaje ha cambiado.
        bool fromPrefab = false;

        /// De QUÉ entrada salió esta pieza y CUÁL es dentro del montaje. Runtime, no se serializan.
        ///
        /// ⚠️ Hace falta el `uid` de la entrada y no su nombre: puede haber tres barcos colocados del
        /// mismo `barco.json`, y una tabla rota es de UNO de ellos. Con el nombre, romper una tabla
        /// en el primero se la rompería a los tres — que es justo lo que `prefabEdits` viene a evitar.
        uint64_t prefabOwnerUid = 0;
        int      prefabPieceIndex = -1;

        /// LO QUE LE HA PASADO A **ESTE** CONJUNTO: qué pieza cambió y cómo.
        ///
        /// Si a un barco se le parte una tabla no ha cambiado "el barco", ha cambiado ESE barco. Así
        /// que aquí van las desviaciones —pieza rota, movida, sustituida— y el `.json` del montaje se
        /// queda como está. Tres tablas rotas son tres entradas, no las 870 del casco. La regla de
        /// qué significa cada cambio vive en `applyPrefabEdits`, una sola vez para juego y editor.
        std::vector<Game::Prefab::PrefabEdit> prefabEdits;

        /// Esta ENTRADA ya se expandió en sus piezas. Runtime, no se serializa: al cargar de nuevo
        /// vuelve a false y la escena se expande otra vez. Existe para que `expandPrefabs()` se
        /// pueda llamar las veces que haga falta sin duplicar un montaje entero.
        bool prefabExpanded = false;

        /// A FILE OF OBJECTS this entry brings into the scene (`"include"` in the .scene: a file with an `objects`
        /// array, like a scene). Its objects are ordinary objects of the scene — drawn, collided, culled like any
        /// other — loaded right after the entry. Paths inside that file (`modelPath`, `lod.assets`,
        /// `components.collider.mesh`) are relative to the file. What a tool exported (a whole town: thousands of
        /// buildings, doors and terrain shapes) stays ONE line in the scene and is exported again without
        /// touching the scene.
        std::string include;
        /// This object CAME FROM an `include` file: derived, not data. Not saved (the entry is), like `fromPrefab`.
        bool fromInclude = false;

        // Jerarquía (Opcional para naves dentro de planetas o lunas)
        int parentIndex = -1;
        std::vector<int> childrenIndices;

        /**
         * @brief Helper para verificar si un objeto tiene un componente específico.
         */
        bool hasComponent(const std::string& componentName) const {
            return components.contains(componentName);
        }

        /**
         * @brief Helper rápido para obtener una propiedad sin lanzar excepciones.
         */
        template<typename T>
        T getProperty(const std::string& key, T defaultValue) const {
            if (properties.contains(key)) {
                return properties[key].get<T>();
            }
            return defaultValue;
        }

        /** @brief Dato arbitrario del juego asociado a este objeto (mineral data, AI state, etc.).
         *  No se serializa — es solo para runtime. */
        std::any userData;
    };

    /**
     * @brief Clase unificada para gestión de escenas.
     * Carga, Valida y Almacena en una sola unidad.
     */
    class SceneManager {
    public:
        SceneManager() = default;

        /**
         * @brief Registra un objeto cargado en el sistema.
         * Esta es la función que llama el SceneLoader.
         */
        void addLoadedObject(std::shared_ptr<SceneObject> obj) {
            if (!obj) return;

            std::lock_guard<std::mutex> lock(m_mutex);
            
            // Guardar en la lista principal
            m_objects.push_back(obj);
            
            // Registro por nombre para búsquedas rápidas O(1)
            m_registry[obj->name] = obj;
            
            // Registro por ID único (hash)
            uint64_t id = std::hash<std::string>{}(obj->name);
            m_idRegistry[id] = obj;
        }

        /// Many at once (a file's objects): one lock, the room reserved once.
        void addLoadedObjects(const std::vector<std::shared_ptr<SceneObject>>& objs) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_objects.reserve(m_objects.size() + objs.size());
            m_registry.reserve(m_registry.size() + objs.size());
            m_idRegistry.reserve(m_idRegistry.size() + objs.size());
            for (const auto& obj : objs) {
                if (!obj) continue;
                m_objects.push_back(obj);
                m_registry[obj->name] = obj;
                m_idRegistry[std::hash<std::string>{}(obj->name)] = obj;
            }
        }

        // ── THE FILES SCENE ENTRIES INCLUDE (`SceneObject::include`), loaded on the job pool ──────────────────────
        // The loader hands each one to the pool (read, check, build its objects) and the scene keeps going; the main
        // thread adds what is ready at the start of a frame (`pumpIncludes`, Application) — the scene opens without
        // waiting for a city of tens of thousands of objects. A scene cleared or loaded again drops what had not
        // arrived (the job only builds objects: it touches nothing of the scene).
        using IncludeObjects = std::vector<std::shared_ptr<SceneObject>>;
        void addPendingInclude(std::string entry, std::future<IncludeObjects> objects) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_pendingIncludes.push_back({ std::move(entry), std::move(objects) });
        }
        /// Adds the included objects that are ready (`wait`: all, waiting for them — tests, tools). Returns how many.
        size_t pumpIncludes(bool wait = false) {
            std::vector<std::future<IncludeObjects>> ready;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                for (size_t i = 0; i < m_pendingIncludes.size();) {
                    auto& f = m_pendingIncludes[i].objects;
                    if (wait || f.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                        ready.push_back(std::move(f));
                        m_pendingIncludes.erase(m_pendingIncludes.begin() + (long)i);
                    } else ++i;
                }
            }
            size_t n = 0;
            for (auto& f : ready) {
                IncludeObjects objs;
                try { objs = f.get(); } catch (...) { continue; }   // the job logs its own failure
                addLoadedObjects(objs);
                n += objs.size();
            }
            return n;
        }
        bool includesPending() const { std::lock_guard<std::mutex> lock(m_mutex); return !m_pendingIncludes.empty(); }

        void setName(const std::string& name) { m_name = name; }
        const std::string& getName() const { return m_name; }

        void setEventManager(Tools::EventManager* eventManager) { m_eventManager = eventManager; }
        Tools::EventManager* getEventManager() const { return m_eventManager; }

        std::vector<SceneObject> getObjects() const {
            std::vector<SceneObject> objects;
            objects.reserve(m_objects.size());
            for (const auto& obj : m_objects) {
                if (obj) objects.push_back(*obj);
            }
            return objects;
        }

        std::vector<std::shared_ptr<SceneObject>>& getObjectsMutable() { return m_objects; }
        const std::vector<std::shared_ptr<SceneObject>>& getObjectsMutable() const { return m_objects; }

        std::shared_ptr<SceneObject> getObject(const std::string& name) { return getObjectByName(name); }
        const std::shared_ptr<SceneObject> getObject(const std::string& name) const {
            auto it = m_registry.find(name);
            return (it != m_registry.end()) ? it->second : nullptr;
        }

        bool load(const std::string& filepath);
        bool save(const std::string& filepath) const;

        /**
         * @brief Quién convierte una entrada de PREFABRICADO en sus piezas.
         *
         * La escena guarda "aquí va el barco, en esta pose" — una entrada. Alguien tiene que leer
         * `assets/data/prefabs/barco.json` y poner las 870 tablas. **Ese alguien no puede ser el
         * motor**, porque expandir significa cosas distintas según quién mire:
         *
         *   · el JUEGO quiere piezas con su colisionador, su isla rígida y su sitio en la física
         *     (`Survival::spawnPrefab`), porque allí el barco se navega;
         *   · el EDITOR quiere mallas que se vean y se puedan mover con el gizmo, y nada más.
         *
         * Si el motor eligiera una, la otra tendría que deshacerla. Así que el motor pone el DATO
         * (la entrada, el fichero, la pose) y el anfitrión pone el QUÉ ES.
         *
         * Lo que el expansor cree tiene que llevar `fromPrefab = true`: así `save` no lo escribe y
         * la escena sigue siendo una entrada por montaje, que es todo el propósito.
         */
        using PrefabExpander = std::function<void(SceneManager&, const SceneObject&)>;
        void setPrefabExpander(PrefabExpander fn) { m_prefabExpander = std::move(fn); }

        /**
         * @brief Expande TODAS las entradas de prefabricado que haya en la escena.
         *
         * Se llama sola al terminar `load`. Es pública porque el anfitrión puede instalar su
         * expansor DESPUÉS de cargar (el editor no tiene proyecto abierto hasta más tarde) y
         * entonces hay que poder pedirla a mano; llamarla dos veces no duplica nada.
         */
        void expandPrefabs();

        void removeObject(const std::string& name) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_objects.erase(std::remove_if(m_objects.begin(), m_objects.end(),
                [&](auto& obj) { return obj->name == name; }), m_objects.end());
            m_registry.erase(name);
        }

        /**
         * @brief Busca un objeto por su nombre.
         */
        std::shared_ptr<SceneObject> getObjectByName(const std::string& name) {
            auto it = m_registry.find(name);
            return (it != m_registry.end()) ? it->second : nullptr;
        }

        /**
         * @brief Obtiene la lista completa para el renderizado o streaming.
         */
        const std::vector<std::shared_ptr<SceneObject>>& getAllObjects() const {
            return m_objects;
        }

        /**
         * @brief Crea un objeto con tipo inferido del string type.
         * El ObjectType se deduce automáticamente vía classifyObjectType().
         */
        std::shared_ptr<SceneObject> createObject(const std::string& name, const std::string& type) {
            auto obj = std::make_shared<SceneObject>();
            obj->name = name;
            obj->type = type;
            obj->objectType = Tools::classifyObjectType(type);
            return obj;
        }

        /**
         * @brief Thread-safe snapshot of current scene objects.
         */
        std::vector<std::shared_ptr<SceneObject>> getAllObjectsSnapshot() const {
            std::lock_guard<std::mutex> lock(m_mutex);
            return m_objects;
        }

        /**
         * @brief Limpia la escena actual.
         */
        void clear() {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_objects.clear();
            m_registry.clear();
            m_idRegistry.clear();
            m_pendingIncludes.clear();   // what had not arrived is dropped (the job still ends; nobody reads it)
        }

    private:
        std::vector<std::shared_ptr<SceneObject>> m_objects;
        std::unordered_map<std::string, std::shared_ptr<SceneObject>> m_registry;
        std::unordered_map<uint64_t, std::shared_ptr<SceneObject>> m_idRegistry;
        std::string m_name = "Untitled";
        Tools::EventManager* m_eventManager = nullptr;
        PrefabExpander m_prefabExpander;   ///< ver setPrefabExpander
        struct PendingInclude { std::string entry; std::future<IncludeObjects> objects; };
        std::vector<PendingInclude> m_pendingIncludes;   ///< ver addPendingInclude
        
        mutable std::mutex m_mutex; // Para que el StreamingSystem pueda leer mientras el Loader carga
    };
} // namespace Haruka::Core::Scene

