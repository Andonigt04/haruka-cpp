// ================================================================================================
// SHADERS COMPILED INSIDE THE ENGINE (RHI/ShaderCompiler, glslang as a library). Here and not in tests/RHI:
// that folder is the GPU suite (it needs a window); this one needs no GPU.
//
// Until 21-12-2026 both backends ran `glslangValidator` with std::system and files in /tmp. A Windows
// package has neither: 11 shaders failed and the game crashed after entering the world. The engine now
// compiles in-process; this checks that nothing changed for the shaders themselves:
//   A. Every shader of the engine compiles in-process, for OpenGL (-G) and for Vulkan (-V + the binding
//      shifts of VKCommon.h), with no program and no /tmp involved.
//   B. Where `glslangValidator` is installed (a dev machine), its SPIR-V and ours are the SAME BYTES, for
//      both targets. Different bytes would mean a different shader on screen, not just another compiler.
//   C. The disk cache lives in the OS temporary folder (TMPDIR / %TEMP%), never a hardcoded /tmp.
// ================================================================================================
#include "Common/TestCommon.h"

#include "Haruka/RHI/ShaderCompiler.h"
#include "Haruka/RHI/Vulkan/VKCommon.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string readText(const fs::path& p)
{
    std::ifstream f(p);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/// The same textual #include the backends do (GLDevice resolveIncludes): relative to the shader folder,
/// the GL_GOOGLE_include_directive line dropped.
std::string resolveIncludes(const std::string& src, const fs::path& dir, int depth = 0)
{
    if (src.find("#include") == std::string::npos || depth > 8) return src;
    std::string out;
    size_t pos = 0;
    while (pos < src.size()) {
        size_t eol = src.find('\n', pos);
        if (eol == std::string::npos) eol = src.size();
        const std::string line = src.substr(pos, eol - pos);
        pos = eol + 1;
        if (line.find("GL_GOOGLE_include_directive") != std::string::npos) continue;
        const size_t h = line.find("#include");
        if (h != std::string::npos && line.find_first_not_of(" \t") == h) {
            const size_t q0 = line.find('"', h), q1 = q0 == std::string::npos ? q0 : line.find('"', q0 + 1);
            if (q1 != std::string::npos) {
                out += resolveIncludes(readText(dir / line.substr(q0 + 1, q1 - q0 - 1)), dir, depth + 1) + "\n";
                continue;
            }
        }
        out += line + "\n";
    }
    return out;
}

std::string vulkanize(std::string s)   // VKPipeline's vulkanizeGlsl
{
    for (auto [a, b] : { std::pair<std::string, std::string>{"gl_VertexID", "gl_VertexIndex"},
                         {"gl_InstanceID", "gl_InstanceIndex"} })
        for (size_t p = 0; (p = s.find(a, p)) != std::string::npos; p += b.size()) s.replace(p, a.size(), b);
    return s;
}

bool onPath(const char* prog)
{
    const char* path = std::getenv("PATH");
    if (!path) return false;
    std::string p(path);
    for (size_t a = 0; a <= p.size();) {
        size_t b = p.find(':', a);
        if (b == std::string::npos) b = p.size();
        if (b > a && fs::exists(fs::path(p.substr(a, b - a)) / prog)) return true;
        a = b + 1;
    }
    return false;
}

/// The external compiler, as the backends called it until 21-12; empty if it failed.
std::vector<uint32_t> external(const std::string& src, const std::string& stage, bool vk, const fs::path& tmp)
{
    const fs::path in = tmp / ("in." + stage), out = tmp / "out.spv";
    { std::ofstream f(in); f << src; }
    fs::remove(out);
    std::string cmd = std::string("glslangValidator ") + (vk ? "-V" : "-G") + " -S " + stage + " --auto-map-locations";
    if (vk)
        cmd += " --shift-ssbo-binding " + std::to_string(Haruka::RHI::Vulkan::kSsboBindingBase) +
               " --shift-combined-sampler-binding " + std::to_string(Haruka::RHI::Vulkan::kTextureBindingBase) +
               " --shift-texture-binding " + std::to_string(Haruka::RHI::Vulkan::kTextureBindingBase);
    cmd += " \"" + in.string() + "\" -o \"" + out.string() + "\" >/dev/null 2>&1";
    if (std::system(cmd.c_str()) != 0) return {};
    std::ifstream f(out, std::ios::binary | std::ios::ate);
    if (!f) return {};
    const auto n = (size_t)f.tellg();
    std::vector<uint32_t> v(n / 4);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(v.data()), (std::streamsize)(v.size() * 4));
    return v;
}

void test_shader_compiler_in_process()
{
    const fs::path dir = fs::path(HARUKA_TEST_ASSET_DIR) / "shaders";
    CHECK(fs::is_directory(dir), "the engine's shader folder is there");
    const bool haveExternal = onPath("glslangValidator");
    const fs::path tmp = fs::temp_directory_path() / "haruka-shadercompiler-test";
    fs::create_directories(tmp);

    int glOk = 0, vkOk = 0, total = 0, compared = 0, sameBytes = 0, externalOnly = 0;
    std::string firstDiff, firstFail;
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string ext = e.path().extension().string();
        if (ext != ".vert" && ext != ".frag" && ext != ".comp" && ext != ".geom" && ext != ".tesc" && ext != ".tese")
            continue;
        const std::string stage = ext.substr(1);
        const std::string src = resolveIncludes(readText(e.path()), dir.string() + "/");
        ++total;
        for (bool vk : {false, true}) {
            const std::string s = vk ? vulkanize(src) : src;
            const Haruka::RHI::SpvShifts shifts = vk
                ? Haruka::RHI::SpvShifts{ (int)Haruka::RHI::Vulkan::kSsboBindingBase,
                                          (int)Haruka::RHI::Vulkan::kTextureBindingBase,
                                          (int)Haruka::RHI::Vulkan::kTextureBindingBase }
                : Haruka::RHI::SpvShifts{};
            std::vector<uint32_t> ours;
            std::string log;
            const bool ok = Haruka::RHI::compileGlslToSpirv(s, stage.c_str(),
                vk ? Haruka::RHI::SpvTarget::Vulkan : Haruka::RHI::SpvTarget::OpenGL, shifts, ours, log);
            (vk ? vkOk : glOk) += ok;
            if (!haveExternal) {
                if (!ok && firstFail.empty()) firstFail = e.path().filename().string() + (vk ? " -V: " : " -G: ") + log.substr(0, 300);
                continue;
            }
            const std::vector<uint32_t> theirs = external(s, stage, vk, tmp);
            if (theirs.empty() && !ok) continue;   // neither compiles it for this target: nothing changed
            if (!theirs.empty() && !ok) {
                ++externalOnly;
                if (firstFail.empty()) firstFail = e.path().filename().string() + (vk ? " -V: " : " -G: ") + log.substr(0, 300);
                continue;
            }
            ++compared;
            if (ours == theirs) ++sameBytes;
            else if (firstDiff.empty())
                firstDiff = e.path().filename().string() + (vk ? " -V" : " -G") + " (" + std::to_string(ours.size()) +
                            " vs " + std::to_string(theirs.size()) + " words)";
        }
    }
    fs::remove_all(tmp);

    char msg[512];
    std::snprintf(msg, sizeof msg, "A · %d shaders: %d compile in-process for OpenGL, %d for Vulkan%s%s", total, glOk, vkOk,
                  firstFail.empty() ? "" : "; first failure: ", firstFail.c_str());
    std::printf("  %s\n", msg);
    CHECK(total > 40 && glOk > 0 && vkOk > 0 && externalOnly == 0, msg);
    if (haveExternal) {
        std::snprintf(msg, sizeof msg, "B · same SPIR-V bytes as glslangValidator: %d of %d (%s)", sameBytes, compared,
                      firstDiff.empty() ? "all" : firstDiff.c_str());
        std::printf("  %s\n", msg);
        CHECK(compared > 40 && sameBytes == compared, msg);
    } else {
        std::printf("  (glslangValidator is not installed: B not run)\n");
    }

    const fs::path cache = Haruka::RHI::shaderCacheDir();
    std::snprintf(msg, sizeof msg, "C · the disk cache is in the OS temporary folder: %s", cache.string().c_str());
    CHECK(!cache.empty() && cache.parent_path() == fs::temp_directory_path() && fs::is_directory(cache), msg);
}

}  // namespace

HARUKA_REGISTER_TESTS({ "shader_compiler_in_process", test_shader_compiler_in_process });
