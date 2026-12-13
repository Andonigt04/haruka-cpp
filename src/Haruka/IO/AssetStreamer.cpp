#include "AssetStreamer.h"
#include "Haruka/Core/Jobs/JobSystem.h"
#include <new>
#include <iostream>
#include <fstream>
#include <chrono>
#include <filesystem>
#include <algorithm>

namespace Haruka { namespace IO {

namespace fs = std::filesystem;

AssetStreamer& AssetStreamer::getInstance() { static AssetStreamer instance; return instance; }

AssetStreamer::AssetStreamer() {}

AssetStreamer::~AssetStreamer() {
    shutdown();
}

void AssetStreamer::init(size_t maxCacheMemoryMB, int numWorkerThreads) {
    // The loads run on the engine's pool (`Core/Jobs`, Streaming priority): it owns the threads, this
    // streamer only queues. `numWorkerThreads` is kept in the signature for callers; the pool decides.
    maxCacheMemoryBytes = maxCacheMemoryMB * 1024 * 1024;
    numWorkers = numWorkerThreads;
    running = true;
    healthy = true;
    std::cout << "✓ Asset Streamer initialized (" << maxCacheMemoryMB << " MB, job pool)\n";
}

void AssetStreamer::shutdown() {
    running = false;
    // Jobs already queued see `running == false` and leave; wait for the ones running now.
    {
        std::unique_lock<std::mutex> lock(queueMutex);
        cv.wait(lock, [this] { return inFlight == 0; });
    }
    assetCache.clear();
    std::cout << "✓ Asset Streamer shutdown\n";
}

void AssetStreamer::requestAsset(
    const std::string& assetId,
    const std::string& assetPath,
    AssetType type,
    float importance,
    const glm::vec3& position) {

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (assetCache.count(assetId)) {
            assetCache[assetId]->lastAccessTime =
                std::chrono::system_clock::now().time_since_epoch().count();
            return;
        }
    }

    StreamRequest request{assetId, assetPath, type, position, importance};

    // If async workers are not available, load synchronously as fallback.
    if (!healthy) {
        HARUKA_ASSET_ERROR(Tools::ErrorCode::ASSET_STREAMER_INIT_FAILED,
            "async system unavailable, loading '" + assetId + "' synchronously");
        auto asset = loadAssetSync(request);
        if (asset) {
            std::lock_guard<std::mutex> lock(cacheMutex);
            makeRoomInCache(asset->sizeBytes);
            totalCacheMemory += asset->sizeBytes;
            assetCache[assetId] = std::move(asset);
        } else {
            HARUKA_ASSET_ERROR(Tools::ErrorCode::ASSET_NOT_FOUND,
                "sync fallback also failed for '" + assetId + "'");
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex);
        loadQueue.push(request);
        ++inFlight;
    }
    Core::Jobs::jobs().submit(Core::Jobs::Priority::Streaming, [this] { loadOne(); });
}

Asset* AssetStreamer::getAsset(const std::string& assetId, float timeoutMs) {
    auto startTime = std::chrono::high_resolution_clock::now();

    while (true) {
        {
            std::lock_guard<std::mutex> lock(cacheMutex);
            auto it = assetCache.find(assetId);
            if (it != assetCache.end() && it->second->loaded) {
                it->second->lastAccessTime = 
                    std::chrono::system_clock::now().time_since_epoch().count();
                return it->second.get();
            }
        }

        auto elapsed = std::chrono::duration<float, std::milli>(
            std::chrono::high_resolution_clock::now() - startTime
        ).count();

        if (elapsed > timeoutMs) {
            HARUKA_ASSET_ERROR(Tools::ErrorCode::ASSET_LOAD_TIMEOUT,
                "getAsset timeout for '" + assetId + "' after "
                + std::to_string(static_cast<int>(timeoutMs)) + " ms");
            return nullptr;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

Asset* AssetStreamer::tryGetAsset(const std::string& assetId) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    
    auto it = assetCache.find(assetId);
    if (it != assetCache.end() && it->second->loaded) {
        it->second->lastAccessTime = 
            std::chrono::system_clock::now().time_since_epoch().count();
        return it->second.get();
    }

    return nullptr;
}

void AssetStreamer::updateCameraPosition(const glm::vec3& position) {
    cameraPosition = position;
}

void AssetStreamer::unloadAsset(const std::string& assetId) {
    std::lock_guard<std::mutex> lock(cacheMutex);
    
    auto it = assetCache.find(assetId);
    if (it != assetCache.end()) {
        totalCacheMemory -= it->second->sizeBytes;
        assetCache.erase(it);
    }
}

size_t AssetStreamer::estimateAssetSize(const std::string& path) {
    try {
        if (fs::exists(path))
            return fs::file_size(path);
    } catch (const std::exception& e) {
        HARUKA_IO_ERROR(Tools::ErrorCode::FILE_READ_ERROR,
            std::string("estimateAssetSize failed for '") + path + "': " + e.what());
    }
    return 0;
}

void AssetStreamer::makeRoomInCache(size_t neededBytes) {
    while (totalCacheMemory + neededBytes > maxCacheMemoryBytes &&
           !assetCache.empty()) {
        evictLRU();
    }
    if (totalCacheMemory + neededBytes > maxCacheMemoryBytes) {
        HARUKA_ASSET_ERROR(Tools::ErrorCode::ASSET_CACHE_FULL,
            "cache full — could not evict enough assets to fit "
            + std::to_string(neededBytes / 1024) + " KB");
    }
}

void AssetStreamer::evictLRU() {
    std::string lruKey;
    long oldestTime = LLONG_MAX;

    for (auto& pair : assetCache) {
        if (pair.second->lastAccessTime < oldestTime) {
            oldestTime = pair.second->lastAccessTime;
            lruKey = pair.first;
        }
    }

    if (!lruKey.empty()) {
        totalCacheMemory -= assetCache[lruKey]->sizeBytes;
        assetCache.erase(lruKey);
        std::cout << "💾 Evicted LRU asset: " << lruKey << "\n";
    }
}

std::unique_ptr<Asset> AssetStreamer::loadAssetSync(const StreamRequest& request) {
    auto asset = std::make_unique<Asset>();
    asset->id = request.assetId;
    asset->path = request.assetPath;
    asset->type = request.type;
    asset->sizeBytes = estimateAssetSize(request.assetPath);

    try {
        if (!fs::exists(request.assetPath)) {
            HARUKA_ASSET_ERROR(Tools::ErrorCode::ASSET_NOT_FOUND,
                "asset not found: '" + request.assetPath + "'");
            failedAssets++;
            return nullptr;
        }

        std::ifstream file(request.assetPath, std::ios::binary | std::ios::ate);
        if (!file.is_open()) {
            HARUKA_IO_ERROR(Tools::ErrorCode::FILE_READ_ERROR,
                "cannot open asset: '" + request.assetPath + "'");
            failedAssets++;
            return nullptr;
        }

        asset->sizeBytes = static_cast<size_t>(file.tellg());
        file.seekg(0, std::ios::beg);
        asset->data.reset(new (std::nothrow) std::byte[asset->sizeBytes]);   // nothrow: la rama de abajo es la de "sin memoria"
        if (!asset->data) {
            HARUKA_IO_ERROR(Tools::ErrorCode::OUT_OF_MEMORY,
                "out of memory loading '" + request.assetPath
                + "' (" + std::to_string(asset->sizeBytes / 1024) + " KB)");
            failedAssets++;
            return nullptr;
        }
        file.read(reinterpret_cast<char*>(asset->data.get()), asset->sizeBytes);
        asset->loaded = true;
        std::cout << "✓ Loaded asset: " << request.assetId
                  << " (" << asset->sizeBytes / 1024 << " KB)\n";
        return asset;
    } catch (const std::exception& e) {
        HARUKA_ASSET_ERROR(Tools::ErrorCode::ASSET_CORRUPTED,
            std::string("exception loading '") + request.assetPath + "': " + e.what());
        failedAssets++;
        return nullptr;
    }
}

void AssetStreamer::loadOne() {
    // One queued request per job (the most recent requests are not reordered: FIFO, as before).
    StreamRequest request;
    bool have = false;
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        if (!loadQueue.empty()) { request = loadQueue.front(); loadQueue.pop(); have = true; }
    }
    try {
        if (have && running) {
            auto loadedAsset = loadAssetSync(request);
            if (loadedAsset) {
                std::lock_guard<std::mutex> lock(cacheMutex);
                makeRoomInCache(loadedAsset->sizeBytes);
                totalCacheMemory += loadedAsset->sizeBytes;
                Asset* ptr = loadedAsset.get();
                assetCache[request.assetId] = std::move(loadedAsset);
                if (assetLoadedCallback)
                    assetLoadedCallback(request.assetId, ptr);
            }
        }
    } catch (const std::exception& e) {
        healthy = false;
        HARUKA_ASSET_ERROR(Tools::ErrorCode::ASSET_STREAMER_INIT_FAILED,
            std::string("load job failed: ") + e.what() + " — future requests will use sync fallback");
    } catch (...) {
        healthy = false;
        HARUKA_ASSET_ERROR(Tools::ErrorCode::ASSET_STREAMER_INIT_FAILED,
            "load job failed (unknown exception) — future requests will use sync fallback");
    }
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        --inFlight;
    }
    cv.notify_all();
}

void AssetStreamer::trimCache() {
    std::lock_guard<std::mutex> lock(cacheMutex);

    // Remover assets no usados recientemente
    auto now = std::chrono::system_clock::now().time_since_epoch().count();
    const long TIMEOUT_NS = 30 * 1000000000LL;  // 30 segundos

    std::vector<std::string> toRemove;
    for (auto& pair : assetCache) {
        if (now - pair.second->lastAccessTime > TIMEOUT_NS) {
            toRemove.push_back(pair.first);
        }
    }

    for (const auto& key : toRemove) {
        totalCacheMemory -= assetCache[key]->sizeBytes;
        assetCache.erase(key);
    }

    std::cout << "💾 Cache trimmed: " << toRemove.size() << " assets removed\n";
}

AssetStreamer::StreamStats AssetStreamer::getStats() const {
    std::lock_guard<std::mutex> lock(cacheMutex);

    StreamStats stats;
    stats.totalCacheMemory = totalCacheMemory;
    stats.maxCacheMemory = maxCacheMemoryBytes;
    stats.loadedAssets = assetCache.size();
    
    {
        std::lock_guard<std::mutex> qLock(queueMutex);
        stats.pendingAssets = loadQueue.size();
    }
    
    stats.failedAssets = failedAssets;
    stats.cacheUtilization = static_cast<float>(totalCacheMemory) / maxCacheMemoryBytes;

    return stats;
}


}} // namespace Haruka::IO
