#pragma once
// GLSL -> SPIR-V INSIDE THE ENGINE (glslang as a library).
//
// Until 21-12-2026 both backends ran `glslangValidator` through std::system with files in $TMPDIR or /tmp. A
// shipped game has neither the program nor /tmp on Windows, so 11 shaders failed there and the game crashed
// after entering the world. Compiled in-process it needs nothing installed, starts no process per shader and
// works the same on every OS. The output is the same SPIR-V `glslangValidator -V` (Vulkan) / `-G` (OpenGL)
// gave with the options each backend passed: same glslang version (cmake/HarukaDependencies.cmake), same
// client/target, same binding shifts, auto-mapped locations.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Haruka::RHI
{
    enum class SpvTarget { Vulkan, OpenGL };   // -V / -G

    /// Base binding of each resource kind (Vulkan's single binding space, VKCommon.h); 0 = no shift.
    struct SpvShifts { int ssbo = 0, combinedSampler = 0, texture = 0; };

    /// @param stage "vert", "frag", "geom", "tesc", "tese" or "comp" (glslangValidator's -S).
    /// @return true and `spirv` filled; false and `log` holds glslang's messages (also its warnings on success).
    bool compileGlslToSpirv(const std::string& source, const char* stage, SpvTarget target,
                            const SpvShifts& shifts, std::vector<uint32_t>& spirv, std::string& log);

    /// Where compiled SPIR-V is kept between runs: the OS temporary folder (TMPDIR, %TEMP%) / "haruka-spv",
    /// created on first use. Empty if it cannot be created (then nothing is cached on disk).
    const std::filesystem::path& shaderCacheDir();
}
