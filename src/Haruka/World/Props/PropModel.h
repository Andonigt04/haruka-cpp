/**
 * @file PropModel.h
 * @brief A prop whose shape is a FILE of the game, not engine code: `assets/models/props/<name>.glb` (+ `_lod1`, `_lod2`)
 *        and `<name>.collider.json`, made by `Survival/tools/models/make_model.py`.
 *
 * There is no switch and nothing to register: a layer or variant whose `mesh` is `oak` uses the file if it is there, and the
 * engine's own generator if it is not. Everything that asks about a prop (mesh, collider, how it bends, how it breaks) asks
 * here first, so what is drawn, what you bump into and what you chop is one and the same tree.
 *
 * PARTS: 0 = the trunk, 1..15 = the branches one can reach (`solid` in the json), the same identity as `TreeSkeleton::parts`.
 * Each separate piece of the mesh (a branch, a twig, a leaf) goes with the branch nearest to it, so breaking a branch takes
 * its leaves along; what hangs from branches out of reach goes with the trunk.
 */
#pragma once

#include "Haruka/Tools/ProcGraph/TreeMesh.h"

#include <future>
#include <memory>
#include <string>
#include <vector>

namespace Haruka::World::Props {

class PropModel {
public:
    static constexpr int kLods = 3;                 ///< the levels a file brings (= PrototypeGpu::kLods)
    static constexpr int kMaxParts = 16;            ///< the instance's mask of broken parts has 16 bits

    float height = 0.0f, trunkR = 0.0f;             ///< metres, from the json: known at once, without the mesh
    float youngPa = 8.0e9f;                         ///< how stiff it is (Pa): green wood unless the json says `young_pa`
    Tools::ProcGraph::TreeSkeleton skeleton;        ///< trunk + reachable branches

    /// Read by a worker since the model was first asked for. `mesh` waits for it; ask `ready` first where a frame is at stake.
    bool ready() const;
    const Tools::ProcGraph::TreeMeshData& mesh(int lod) const;

    /** @brief The model of a prototype (`oak`, `oak#2`: a seed is the same file), or nullptr if the game has no file for it.
     *  Any thread. The pointer lives as long as the program. */
    static const PropModel* find(const std::string& protoName);

    /** @brief Reads one from `dir` (with its final '/'), waiting for all of it. nullptr + a log line if something is wrong. */
    static std::unique_ptr<PropModel> load(const std::string& dir, const std::string& name);

private:
    struct Branch { std::vector<std::pair<glm::vec3, glm::vec3>> lines; int part = 0; };
    std::vector<Branch> m_branches;
    Tools::ProcGraph::TreeMeshData m_mesh[kLods];
    mutable std::shared_future<void> m_loading;

    bool readShape(const std::string& path);
    void readMeshes(const std::string& dir, const std::string& name);
    void givePieces(Tools::ProcGraph::TreeMeshData& m) const;
};

} // namespace Haruka::World::Props
