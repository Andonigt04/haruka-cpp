#include "Haruka/Tools/ObjectTypes.h"

#include <unordered_map>

namespace Haruka::Tools {
namespace {
std::unordered_map<std::string, int>& customIds() { static std::unordered_map<std::string, int> m; return m; }
} // namespace
int registerCustomType(const std::string& name) {
    static int s_nextId = 1000;
    auto& ids = customIds();
    auto it = ids.find(name);
    if (it != ids.end()) return it->second;
    const int id = s_nextId++;
    ids[name] = id;
    return id;
}
int lookupCustomType(const std::string& name) {
    const auto& ids = customIds();
    auto it = ids.find(name);
    return it != ids.end() ? it->second : 0;
}
} // namespace Haruka::Tools
