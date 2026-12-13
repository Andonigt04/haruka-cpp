// Application — asset/GL caches.
// Owns the model cache and the shared primitive meshes (the GL-owning statics), plus the
// transform helper and the model-bounds query. Kept apart from rendering and
// lifecycle so those files read as orchestration, not asset bookkeeping.

#include "Application.h"
#include "ApplicationInternal.h"

#include <unordered_map>
#include <memory>

#include <glm/gtx/euler_angles.hpp>
#include <glm/gtc/quaternion.hpp>   // mat4_cast
#include <glm/gtx/quaternion.hpp>   // glm::rotation (eje→cuaternion) para el personaje de pie

#include "Haruka/Renderer/Model.h"
#include "Haruka/Core/Jobs/JobSystem.h"   // getModelIfReady: the CPU half of a model on a worker
#include <chrono>
#include <future>
#include "Haruka/Renderer/SimpleMesh.h"
#include "Haruka/Renderer/PrimitiveShapes.h"
#include "Haruka/Core/Scene/SceneManager.h"   // Haruka::Core::Scene::SceneObject
#include "Haruka/World/Planet/PlanetarySystem.h"      // radio real de un planeta (getObjectBoundingRadius)
#include "Haruka/Core/AssetPaths.h"
#include "Haruka/Core/Logger.h"
#include "Haruka/RHI/RHIDevice.h"
#include <stb_image.h>
#include <cstdio>
#include <algorithm>
#include <cmath>

namespace Haruka::Core::AppInternal {

std::vector<Haruka::Core::Scene::RenderCommand> g_sceneRenderQueue;

namespace {
// GL-owning caches at namespace scope so cleanupGLStatics() can reset them
// before the GL context is destroyed. Function-local statics would destruct
// at program exit (after main() returns), which is after the context is gone.
std::unordered_map<std::string, std::shared_ptr<Haruka::Renderer::Model>> g_modelCache;
// Models whose CPU half (Assimp, piece bake, PNG decoding) is being built on a worker (getModelIfReady).
std::unordered_map<std::string, std::future<std::unique_ptr<Haruka::Renderer::ModelCpu>>> g_modelPending;
// Models built and going up to the GPU in slices (`Model::uploadStep`), published to `g_modelCache` once all of it is up.
std::unordered_map<std::string, std::unique_ptr<Haruka::Renderer::Model>> g_modelUploading;
std::unique_ptr<Renderer::Mesh> g_sphereMesh;
std::unique_ptr<Renderer::Mesh> g_cubeMesh;
std::unique_ptr<Renderer::Mesh> g_capsuleMesh;
std::unique_ptr<Renderer::Mesh> g_characterMesh;
std::unique_ptr<Renderer::Mesh> g_planeMesh;
std::unique_ptr<Renderer::Mesh> g_cylinderMesh;
std::unique_ptr<Renderer::Mesh> g_triangleMesh;

// Texturas de MATERIAL por ruta. Cachea también los FALLOS (handle inválido): sin eso, un
// material que apunta a un PNG que no existe reintentaría el stbi_load de cada objeto y de
// cada frame — un fallo de carga se paga una vez, no 60 veces por segundo.
std::unordered_map<std::string, Haruka::RHI::TextureHandle> g_materialTexCache;
} // namespace

void cleanupGLStatics() {
    if (Haruka::RHI::Device* dev = Haruka::RHI::device()) {
        for (auto& [path, tex] : g_materialTexCache)
            if (Haruka::RHI::valid(tex)) dev->destroy(tex);
    }
    g_materialTexCache.clear();
    g_modelCache.clear();
    g_modelUploading.clear();
    g_modelPending.clear();   // a job still running finishes into a future nobody reads (it holds no GPU resource)
    g_sphereMesh.reset();
    g_cubeMesh.reset();
    g_capsuleMesh.reset();
    g_characterMesh.reset();
    g_planeMesh.reset();
    g_cylinderMesh.reset();
    g_triangleMesh.reset();
}

glm::mat4 getTransformMatrix(const Haruka::Core::Scene::SceneObject& obj, const Haruka::Tools::WorldPos& camPos) {
    // Camera-relative in DOUBLE precision: the position-minus-camera subtraction is done
    // in double and ONLY the offset (small near the camera) is cast to float. Avoids the
    // ~0.5 m jitter that appeared when casting surface positions (millions of m) to float.
    glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(obj.position - camPos));

    // Orientación EXACTA si el objeto la trae como cuaternión: el rodeo por Euler se degrada en la
    // singularidad del cardán (una pieza con una orientación perfectamente válida sale girada al azar).
    glm::mat4 rotation = obj.useOrientation
        ? glm::mat4_cast(glm::quat(obj.orientation))
        : glm::eulerAngleXYZ(
            glm::radians(static_cast<float>(obj.rotation.x)),
            glm::radians(static_cast<float>(obj.rotation.y)),
            glm::radians(static_cast<float>(obj.rotation.z))
        );

    transform *= rotation;
    return glm::scale(transform, glm::vec3(obj.scale));
}

glm::mat4 getCharacterTransform(const Haruka::Core::Scene::SceneObject& obj, const Haruka::Tools::WorldPos& camPos, const glm::dvec3& up) {
    glm::mat4 transform = glm::translate(glm::mat4(1.0f), glm::vec3(obj.position - camPos));
    // Marco local: Y = arriba del planeta. `glm::rotation` lleva +Y a `up`; el yaw gira alrededor de
    // ese Y LOCAL (post-multiplicado), como en el pase de props.
    const glm::vec3 upF = glm::normalize(glm::vec3(up));
    transform *= glm::mat4_cast(glm::rotation(glm::vec3(0.0f, 1.0f, 0.0f), upF));
    transform  = glm::rotate(transform, glm::radians(static_cast<float>(obj.rotation.y)), glm::vec3(0.0f, 1.0f, 0.0f));
    return glm::scale(transform, glm::vec3(obj.scale));
}

Haruka::Renderer::Model* getOrLoadModelCached(const std::string& path) {
    if (path.empty()) return nullptr;   // item sin modelo (p.ej. minerales) → no cargar ""
    auto it = g_modelCache.find(path);
    if (it != g_modelCache.end()) {
        return it->second.get();
    }
    // Already going up in slices: the rest, now (this caller needs it whole on this frame).
    if (auto uit = g_modelUploading.find(path); uit != g_modelUploading.end()) {
        uit->second->uploadStep(1e30);
        std::shared_ptr<Haruka::Renderer::Model> model = std::move(uit->second);
        g_modelUploading.erase(uit);
        g_modelPending.erase(path);   // (its future already taken)
        Haruka::Renderer::Model* modelPtr = model.get();
        g_modelCache.emplace(path, std::move(model));
        return modelPtr;
    }
    // Already being built on a worker: wait for that one rather than loading it twice.
    if (auto pit = g_modelPending.find(path); pit != g_modelPending.end()) {
        std::unique_ptr<Haruka::Renderer::ModelCpu> cpu = pit->second.get();
        g_modelPending.erase(pit);
        auto model = std::make_shared<Haruka::Renderer::Model>(std::move(*cpu));
        Haruka::Renderer::Model* modelPtr = model.get();
        g_modelCache.emplace(path, std::move(model));
        return modelPtr;
    }

    auto model = std::make_shared<Haruka::Renderer::Model>(path);
    Haruka::Renderer::Model* modelPtr = model.get();
    g_modelCache.emplace(path, std::move(model));
    return modelPtr;
}

// ⚠️ THE UPLOAD IS BUDGETED BY TIME: models baked on workers finish in bursts (a street comes into view and
// eight buildings are ready in the same frame); uploading them all at once was 25-90 ms in one frame
// (measured 12-12, capital). The rest wait for the next frames, still drawn with a coarser ready level.
namespace { constexpr double kModelUploadBudgetMs = 2.0; double g_modelUploadMs = 0.0; int g_modelUploads = 0; }
void beginModelUploadFrame() { g_modelUploadMs = 0.0; g_modelUploads = 0; }

Haruka::Renderer::Model* getModelIfReady(const std::string& path, bool request) {
    if (path.empty()) return nullptr;
    if (auto it = g_modelCache.find(path); it != g_modelCache.end()) return it->second.get();
    auto pit = g_modelPending.find(path);
    if (pit == g_modelPending.end()) {
        if (!request) return nullptr;
        g_modelPending.emplace(path, Haruka::Core::Jobs::jobs().submit(Haruka::Core::Jobs::Priority::Streaming,
                                                                         [path] { return Haruka::Renderer::Model::loadCpu(path); }));
        return nullptr;
    }
    if (g_modelUploads > 0 && g_modelUploadMs >= kModelUploadBudgetMs) return nullptr;
    // 13-12: the GPU half goes up IN SLICES within the frame's budget (`Model::uploadStep`): one building's finest level
    // is a million triangles, ~100 ms uploaded whole — the hitches when playing in the capital. Until it is all up the
    // caller draws a coarser level.
    auto uit = g_modelUploading.find(path);
    if (uit == g_modelUploading.end()) {
        if (pit->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
        std::unique_ptr<Haruka::Renderer::ModelCpu> cpu = pit->second.get();
        uit = g_modelUploading.emplace(path, Haruka::Renderer::Model::deferred(std::move(*cpu))).first;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const bool done = uit->second->uploadStep(kModelUploadBudgetMs - g_modelUploadMs);
    g_modelUploadMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    ++g_modelUploads;
    if (!done) return nullptr;
    std::shared_ptr<Haruka::Renderer::Model> model = std::move(uit->second);
    g_modelUploading.erase(uit);
    g_modelPending.erase(pit);
    Haruka::Renderer::Model* modelPtr = model.get();
    g_modelCache.emplace(path, std::move(model));
    return modelPtr;
}

Haruka::RHI::TextureHandle getOrLoadMaterialTexture(const std::string& path) {
    using namespace Haruka;
    if (path.empty()) return {};
    auto it = g_materialTexCache.find(path);
    if (it != g_materialTexCache.end()) return it->second;   // incluido el fallo cacheado

    Haruka::RHI::Device* dev = Haruka::RHI::device();
    if (!dev) return {};

    // Las rutas de material vienen del JSON de la escena y las escribe el IDE como
    // "assets/textures/<obj>_<slot>.png" (relativa a la raíz del proyecto). Se prueban las
    // formas en las que puede llegar antes de darla por perdida: tal cual (cwd), contra la
    // raíz de assets del MOTOR (el IDE la fija a la suya) y contra la del PROYECTO abierto.
    const std::string candidates[] = {
        path,
        Haruka::Core::AssetPaths::assetsDir() + path,
        Haruka::Core::AssetPaths::textures() + path,
        Haruka::Core::AssetPaths::projectRoot() + path,
    };
    int w = 0, h = 0, n = 0;
    unsigned char* pixels = nullptr;
    for (const std::string& candidate : candidates) {
        if (candidate.empty()) continue;
        pixels = stbi_load(candidate.c_str(), &w, &h, &n, 4);
        if (pixels) break;
    }
    if (!pixels) {
        HARUKA_LOGW("Material", "textura no encontrada: %s", path.c_str());
        g_materialTexCache.emplace(path, Haruka::RHI::TextureHandle{});
        return {};
    }

    Haruka::RHI::TextureDesc td;
    td.width = (uint32_t)w; td.height = (uint32_t)h;
    td.format = Haruka::RHI::Format::RGBA8;
    td.mipmaps = true;
    td.maxAnisotropy = 8.0f;
    td.initialData = pixels;
    Haruka::RHI::TextureHandle handle = dev->createTexture(td);
    stbi_image_free(pixels);

    g_materialTexCache.emplace(path, handle);
    return handle;
}

Renderer::Mesh* getPrimitiveMesh(Haruka::Tools::PrimitiveType primitive) {
    switch (primitive) {
        case Haruka::Tools::PrimitiveType::CUBE:
            if (!g_cubeMesh) {
                std::vector<glm::vec3> vertices;
                std::vector<glm::vec3> normals;
                std::vector<unsigned int> indices;
                Haruka::Renderer::PrimitiveShapes::createCube(1.0f, vertices, normals, indices);
                g_cubeMesh = std::make_unique<Renderer::Mesh>(vertices, normals, indices);
            }
            return g_cubeMesh.get();
        case Haruka::Tools::PrimitiveType::SPHERE:
            if (!g_sphereMesh) {
                std::vector<glm::vec3> vertices;
                std::vector<glm::vec3> normals;
                std::vector<unsigned int> indices;
                Haruka::Renderer::PrimitiveShapes::createSphereLOD(1.0f, 24, 16, vertices, normals, indices);
                g_sphereMesh = std::make_unique<Renderer::Mesh>(vertices, normals, indices);
            }
            return g_sphereMesh.get();
        case Haruka::Tools::PrimitiveType::CAPSULE:
            if (!g_capsuleMesh) {
                std::vector<glm::vec3> vertices;
                std::vector<glm::vec3> normals;
                std::vector<unsigned int> indices;
                Haruka::Renderer::PrimitiveShapes::createCapsule(0.5f, 1.5f, 24, 12, vertices, normals, indices);
                g_capsuleMesh = std::make_unique<Renderer::Mesh>(vertices, normals, indices);
            }
            return g_capsuleMesh.get();
        case Haruka::Tools::PrimitiveType::CHARACTER:
            if (!g_characterMesh) {
                std::vector<glm::vec3> vertices;
                std::vector<glm::vec3> normals;
                std::vector<unsigned int> indices;
                // Las MISMAS cifras que la capsula de Jolt del jugador (player.cpp: 1,9 m de pie,
                // radio 0,35): lo que se ve es lo que choca. Se sube 0,95 m para que la base sea el pie.
                Haruka::Renderer::PrimitiveShapes::createCapsule(0.35f, 1.9f, 24, 12, vertices, normals, indices);
                for (auto& v : vertices) v.y += 0.95f;
                g_characterMesh = std::make_unique<Renderer::Mesh>(vertices, normals, indices);
            }
            return g_characterMesh.get();
        case Haruka::Tools::PrimitiveType::PLANE:
            if (!g_planeMesh) {
                std::vector<glm::vec3> vertices;
                std::vector<glm::vec3> normals;
                std::vector<unsigned int> indices;
                Haruka::Renderer::PrimitiveShapes::createPlane(1.0f, 1.0f, 1, vertices, normals, indices);
                g_planeMesh = std::make_unique<Renderer::Mesh>(vertices, normals, indices);
            }
            return g_planeMesh.get();
        case Haruka::Tools::PrimitiveType::CILINDER:
            if (!g_cylinderMesh) {
                std::vector<glm::vec3> vertices;
                std::vector<glm::vec3> normals;
                std::vector<unsigned int> indices;
                Haruka::Renderer::PrimitiveShapes::createCylinder(0.5f, 1.0f, 24, vertices, normals, indices);
                g_cylinderMesh = std::make_unique<Renderer::Mesh>(vertices, normals, indices);
            }
            return g_cylinderMesh.get();
        case Haruka::Tools::PrimitiveType::TRIANGLE:
            if (!g_triangleMesh) {
                std::vector<glm::vec3> vertices;
                std::vector<glm::vec3> normals;
                std::vector<unsigned int> indices;
                Haruka::Renderer::PrimitiveShapes::createTriangle(0.5f, vertices, normals, indices);
                g_triangleMesh = std::make_unique<Renderer::Mesh>(vertices, normals, indices);
            }
            return g_triangleMesh.get();
        default:
            return nullptr;
    }
}

} // namespace Haruka::Core::AppInternal

// Model bounds (AABB) — an ASSET query (Application owns the model cache).
// Not collision logic: the physics module uses these bounds for its collider.
namespace Haruka { namespace Core {
Haruka::Renderer::Model* Application::getModel(const std::string& path) {
    return AppInternal::getOrLoadModelCached(path);   // misma caché perezosa que getModelBounds
}

bool Application::getModelBounds(const std::string& path, glm::vec3& outMin, glm::vec3& outMax) {
    Renderer::Model* m = AppInternal::getOrLoadModelCached(path);
    if (!m || !m->hasBounds()) return false;
    outMin = m->boundsMin();
    outMax = m->boundsMax();
    return true;
}

double Application::getObjectBoundingRadius(const Scene::SceneObject& obj) {
    const double maxScale = std::max({ std::abs(obj.scale.x),
                                       std::abs(obj.scale.y),
                                       std::abs(obj.scale.z) });

    // 1. ¿Es un planeta? Lo sabe el PlanetarySystem, no el objeto: en el JSON de escena un planeta
    //    es un SceneObject más y su radio vive en la configuración que interpreta el motor.
    if (_planetarySystem) {
        for (const auto& pl : _planetarySystem->getPlanets())
            if (pl.name == obj.name) return pl.radius;
        for (size_t i = 0; i < _planetarySystem->getSimplePlanetCount(); ++i) {
            const auto& sp = _planetarySystem->getSimplePlanet(i);
            if (sp.name == obj.name) return sp.radius;
        }
    }

    // 2. ¿Tiene modelo? Media diagonal de su AABB local, escalada.
    if (!obj.modelPath.empty()) {
        glm::vec3 mn, mx;
        if (getModelBounds(obj.modelPath, mn, mx)) {
            const double halfDiag = glm::length(glm::dvec3(mx) - glm::dvec3(mn)) * 0.5;
            if (halfDiag > 0.0) return halfDiag * maxScale;
        }
    }

    // 3. Primitivas y objetos sin geometría (luces, spawns, entidades). `PrimitiveShapes` las genera
    //    de tamaño UNIDAD centradas en el origen → media diagonal del cubo unidad = √3/2.
    const double kUnitPrimitiveRadius = 0.8660254;
    const double r = kUnitPrimitiveRadius * maxScale;
    return (r > 1e-6) ? r : kUnitPrimitiveRadius;   // nunca 0: sería la cámara DENTRO del objeto
}
}} // namespace Haruka::Core
