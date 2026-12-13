#pragma once

#include <string>
#include <vector>
#include <memory>
#include <unordered_map>
#include <nlohmann/json.hpp>
#include "SceneManager.h" // Donde reside SceneObject
#include "SceneValidator.h"

namespace Haruka::Core::Scene {

    class SceneLoader {
    public:
        SceneLoader(SceneManager& manager) : m_manager(&manager) {}

        /**
         * @brief Carga una escena. Acepta .scene (JSON texto, dev) o .hmap
         *        (empaquetado/ofuscado, release). Decide por la extensión.
         */
        bool loadFromFile(const std::string& filepath);

        /**
         * @brief Empaqueta un .scene legible → .hmap ofuscado (lo usa la
         *        herramienta `mapc`). Estático: no necesita un SceneManager.
         */
        static bool packToFile(const std::string& sceneJsonPath,
                               const std::string& outHmapPath);

    private:
        SceneLoader() = default;   ///< no scene: only builds objects (an included file, on the job pool)
        /// An included file's objects, built (read, checked, templates merged, paths made relative to it). Runs on the pool.
        static SceneManager::IncludeObjects buildInclude(const std::string& path, const std::string& entryName);
        bool loadPacked(const std::string& filepath, nlohmann::json& out);

        SceneManager* m_manager = nullptr;
        nlohmann::json m_templates;

        // Procesamiento por etapas
        void parseTemplates(const nlohmann::json& data);
        void parseObjects(const nlohmann::json& objectsArray);
        /// The objects of the files the entries with `include` bring (`SceneObject::include`).
        void parseIncludes();
        
        // Resolución de herencia: Objeto <--- Template
        std::shared_ptr<SceneObject> createObjectFromJSON(nlohmann::json objJson);
        
        // Helper para mezclar JSON (Merge de propiedades de template y objeto)
        void applyTemplate(nlohmann::json& target, const std::string& templateName);
        
        // Parsers de tipos de datos
        glm::dvec3 parseDVec3(const nlohmann::json& j, const std::string& key, glm::dvec3 defaultValue);
    };

} // namespace Haruka::Core::Scene