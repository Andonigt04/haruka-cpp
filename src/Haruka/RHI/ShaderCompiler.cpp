#include "Haruka/RHI/ShaderCompiler.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>   // the source tree's layout (FetchContent), not the installed one

#include <cstring>
#include <memory>
#include <mutex>
#include <system_error>

namespace Haruka::RHI
{
    static bool stageOf(const char* s, EShLanguage& out)
    {
        static const struct { const char* name; EShLanguage lang; } k[] = {
            {"vert", EShLangVertex}, {"frag", EShLangFragment}, {"geom", EShLangGeometry},
            {"tesc", EShLangTessControl}, {"tese", EShLangTessEvaluation}, {"comp", EShLangCompute},
        };
        for (const auto& e : k)
            if (s && std::strcmp(s, e.name) == 0) { out = e.lang; return true; }
        return false;
    }

    bool compileGlslToSpirv(const std::string& source, const char* stage, SpvTarget target,
                            const SpvShifts& shifts, std::vector<uint32_t>& spirv, std::string& log)
    {
        spirv.clear();
        log.clear();
        EShLanguage lang;
        if (!stageOf(stage, lang)) { log = std::string("unknown stage '") + (stage ? stage : "") + "'"; return false; }

        // Process-wide setup once, and one compile at a time: shaders are compiled rarely (then cached), and
        // glslang's own global state is not something to race on from the job threads.
        static std::once_flag once;
        std::call_once(once, [] { glslang::InitializeProcess(); });
        static std::mutex m;
        std::lock_guard<std::mutex> g(m);

        const bool vk = target == SpvTarget::Vulkan;
        const glslang::EShClient client = vk ? glslang::EShClientVulkan : glslang::EShClientOpenGL;
        const glslang::EShTargetClientVersion clientVersion = vk ? glslang::EShTargetVulkan_1_0 : glslang::EShTargetOpenGL_450;
        // What glslangValidator adds for -V / -G (SetMessageOptions): SPIR-V rules, Vulkan rules only for -V,
        // and HLSL legalization because it is built without the optimizer (ENABLE_OPT OFF), as ours is.
        EShMessages messages = (EShMessages)(EShMsgSpvRules | EShMsgHlslLegalization | (vk ? EShMsgVulkanRules : 0));

        glslang::TShader shader(lang);
        const char* text = source.c_str();
        shader.setStrings(&text, 1);
        shader.setEnvInput(glslang::EShSourceGlsl, lang, client, 100);
        shader.setEnvClient(client, clientVersion);
        shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
        if (shifts.ssbo)            shader.setShiftBinding(glslang::EResSsbo, shifts.ssbo);
        if (shifts.combinedSampler) shader.setShiftBinding(glslang::EResCombinedSampler, shifts.combinedSampler);
        if (shifts.texture)         shader.setShiftBinding(glslang::EResTexture, shifts.texture);
        shader.setAutoMapLocations(true);

        if (!shader.parse(GetDefaultResources(), /*defaultVersion*/ 100, /*forwardCompatible*/ false, messages))
        {
            log = std::string(shader.getInfoLog()) + shader.getInfoDebugLog();
            return false;
        }
        glslang::TProgram program;
        program.addShader(&shader);
        if (!program.link(messages) || !program.mapIO())
        {
            log = std::string(shader.getInfoLog()) + program.getInfoLog() + program.getInfoDebugLog();
            return false;
        }
        glslang::TIntermediate* im = program.getIntermediate(lang);
        if (!im) { log = "no intermediate after link"; return false; }

        spv::SpvBuildLogger logger;
        glslang::SpvOptions opts;
        opts.compilerSignature = "glslang";
        glslang::GlslangToSpv(*im, spirv, &logger, &opts);
        log = std::string(shader.getInfoLog()) + logger.getAllMessages();
        return !spirv.empty();
    }

    const std::filesystem::path& shaderCacheDir()
    {
        static const std::filesystem::path dir = [] {
            std::error_code ec;
            std::filesystem::path d = std::filesystem::temp_directory_path(ec);
            if (ec) return std::filesystem::path();
            d /= "haruka-spv";
            std::filesystem::create_directories(d, ec);
            return ec ? std::filesystem::path() : d;
        }();
        return dir;
    }
}
