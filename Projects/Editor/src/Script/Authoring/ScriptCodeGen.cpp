/// @file    ScriptCodeGen.cpp
/// @brief   エディター内からのソースコード生成ユーティリティ。
/// @author  Hasegawa Jin
/// @date    2026-06-03
#include <Editor/Script/Authoring/ScriptCodeGen.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <algorithm>
#include <ctime>
#include <sstream>
#include <string>
#include <string_view>

namespace fbzz::editor {

namespace {

std::string CurrentLocalDate();

/// @brief C# の ASCII 識別子と予約語を検証する。
/// @param[in] name 検証する型名。
/// @return 識別子として使える場合は true。
bool IsCSharpIdentifier(std::string_view name)
{
    if (name.empty() || name.size() > 128) {
        return false;
    }
    const auto isStart = [](unsigned char value) {
        return (value >= 'A' && value <= 'Z') ||
               (value >= 'a' && value <= 'z') || value == '_';
    };
    const auto isPart = [&isStart](unsigned char value) {
        return isStart(value) || (value >= '0' && value <= '9');
    };
    if (!isStart(static_cast<unsigned char>(name.front()))) {
        return false;
    }
    for (const char value : name) {
        if (!isPart(static_cast<unsigned char>(value))) {
            return false;
        }
    }

    static constexpr std::string_view keywords[] = {
        "abstract", "as", "base", "bool", "break", "byte", "case", "catch", "char",
        "checked", "class", "const", "continue", "decimal", "default", "delegate", "do",
        "double", "else", "enum", "event", "explicit", "extern", "false", "finally",
        "fixed", "float", "for", "foreach", "goto", "if", "implicit", "in", "int",
        "interface", "internal", "is", "lock", "long", "namespace", "new", "null",
        "object", "operator", "out", "override", "params", "private", "protected",
        "public", "readonly", "ref", "return", "sbyte", "sealed", "short", "sizeof",
        "stackalloc", "static", "string", "struct", "switch", "this", "throw", "true",
        "try", "typeof", "uint", "ulong", "unchecked", "unsafe", "ushort", "using",
        "virtual", "void", "volatile", "while",
    };
    return std::find(std::begin(keywords), std::end(keywords), name) == std::end(keywords);
}

/// @brief 現在のローカル日付を ISO 8601 の日付形式で返す。
/// @return `YYYY-MM-DD` 形式の日付。
std::string CurrentLocalDate()
{
    const std::time_t now = std::time(nullptr);
    std::tm date{};
    if (localtime_s(&date, &now) != 0) {
        return {};
    }
    char text[11]{};
    if (std::strftime(text, sizeof(text), "%Y-%m-%d", &date) == 0) {
        return {};
    }
    return text;
}

/// @brief GameObject に追加する C# Script の初期ソースを作る。
/// @param[in] className 生成する型名。
/// @return C# ソース。
std::string BuildCSharpScriptTemplate(const std::string& className)
{
    std::ostringstream ss;
    ss << "/// @file    " << className << ".cs\n";
    ss << "/// @brief   C# Script to add to a GameObject.\n";
    ss << "/// @author  Hasegawa Jin\n";
    ss << "/// @date    " << CurrentLocalDate() << "\n";
    ss << "using Fbzz;\n\n";
    ss << "class " << className << " : global::Fbzz.Script\n";
    ss << "{\n";
    ss << "    protected override void Update()\n";
    ss << "    {\n";
    ss << "    }\n";
    ss << "}\n";
    return ss.str();
}

/// @brief アタッチしない C# helper の初期ソースを作る。
/// @param[in] className 生成する型名。
/// @return C# ソース。
std::string BuildCSharpHelperTemplate(const std::string& className)
{
    std::ostringstream ss;
    ss << "/// @file    " << className << ".cs\n";
    ss << "/// @brief   Helper type used from C# Scripts.\n";
    ss << "/// @author  Hasegawa Jin\n";
    ss << "/// @date    " << CurrentLocalDate() << "\n";
    ss << "class " << className << "\n";
    ss << "{\n";
    ss << "}\n";
    return ss.str();
}

/// @brief C# DataAsset 型の初期ソースを作る。
/// @param[in] className 生成する型名。
/// @return C# ソース。
std::string BuildCSharpDataAssetTemplate(const std::string& className)
{
    std::ostringstream ss;
    ss << "/// @file    " << className << ".cs\n";
    ss << "/// @brief   Shared data type of a C# DataAsset.\n";
    ss << "/// @author  Hasegawa Jin\n";
    ss << "/// @date    " << CurrentLocalDate() << "\n";
    ss << "using Fbzz;\n\n";
    ss << "class " << className << " : global::Fbzz.DataAsset\n";
    ss << "{\n";
    ss << "    public float value;\n";
    ss << "}\n";
    return ss.str();
}

/// @brief Surface VS+PS シェーダーテンプレートを生成する。
std::string BuildSurfaceHlslTemplate(const std::string& name)
{
    std::ostringstream ss;
    ss << "/// @file    Material/Custom/" << name << ".hlsl\n";
    ss << "/// @brief   " << name << " custom material shader.\n";
    ss << "/// @author  Hasegawa Jin\n";
    ss << "/// @date    " << CurrentLocalDate() << "\n";
    ss << "#ifndef " << name << "_HLSL\n";
    ss << "#define " << name << "_HLSL\n";
    ss << "\n";
    ss << "/// @note MaterialConstants is declared below, so the default definition in Constants.hlsli is disabled.\n";
    ss << "#define FBZZ_MATERIAL_CONSTANTS\n";
    ss << "#include \"Common/Constants.hlsli\"\n";
    ss << "#include \"Common/Structs.hlsli\"\n";
    ss << "#include \"Platform/Backend.hlsli\"\n";
    ss << "#include \"Rendering/Lighting.hlsli\"\n";
    ss << "#include \"Common/BindlessIndices.hlsli\"\n";
    ss << "#include \"Common/MaterialTextures.hlsli\"\n";
    ss << "\n";
    ss << "cbuffer MaterialConstants : register(CB_MATERIAL)\n";
    ss << "{\n";
    ss << "    /// @note RGBA base color.\n";
    ss << "    float4 albedo;\n";
    ss << "    /// @note Texture flags.\n";
    ss << "    uint   textureMask;\n";
    ss << "    /// @note Only the declared texture slots appear in the Inspector, so keep this inside the cbuffer.\n";
    ss << "    FBZZ_MATERIAL_TEX_ALBEDO\n";
    ss << "};\n";
    ss << "\n";
    ss << "FBZZ_MATERIAL_TEX(texAlbedo, texAlbedoIndex);\n";
    ss << "SamplerState sampDefault : register(SAMPLER_DEFAULT);\n";
    ss << "\n";
    ss << "PSInput VSMain(VSInput v)\n";
    ss << "{\n";
    ss << "    PSInput o;\n";
    ss << "    float4 worldPos4 = mul(float4(v.position, 1.0f), world);\n";
    ss << "    o.worldPos   = worldPos4.xyz;\n";
    ss << "    o.svPosition = mul(worldPos4, viewProjection);\n";
    ss << "    o.normal     = normalize(mul(v.normal,  (float3x3)worldInvTranspose));\n";
    ss << "    o.tangent    = normalize(mul(v.tangent, (float3x3)world));\n";
    ss << "    o.uv         = v.uv;\n";
    ss << "    return o;\n";
    ss << "}\n";
    ss << "\n";
    ss << "float4 PSMain(PSInput p) : SV_Target0\n";
    ss << "{\n";
    ss << "    float3 color = (textureMask & 1u)\n";
    ss << "        ? texAlbedo.Sample(sampDefault, p.uv).rgb\n";
    ss << "        : albedo.rgb;\n";
    ss << "    /// @note TODO: add the lighting calculation here\n";
    ss << "    return float4(color, 1.0f);\n";
    ss << "}\n";
    ss << "\n";
    ss << "#endif /// @note " << name << "_HLSL\n";
    return ss.str();
}

/// @brief ParticleEmitter 用の PS テンプレートを生成する。
/// @note VS は書かせない。ビルボード展開と 29 個の定数は定型で写経ミスが分かりにくいため、 ParticleMaterial.hlsli が VSMain まで供給し、雛形は PSMain だけにする。
std::string BuildParticleHlslTemplate(const std::string& name)
{
    std::ostringstream ss;
    ss << "/// @file    Material/Custom/" << name << ".hlsl\n";
    ss << "/// @brief   " << name << " custom particle shader.\n";
    ss << "/// @author  Hasegawa Jin\n";
    ss << "/// @date    " << CurrentLocalDate() << "\n";
    ss << "/// @note Usage:\n";
    ss << "/// @note   1. Create a .mat and write render_path = \"particle\" and shader = this file\n";
    ss << "/// @note      (the engine does not use this shader unless render_path is particle)\n";
    ss << "/// @note   2. Assign that .mat to the Material of the ParticleEmitter\n";
    ss << "/// @note   3. Variables added to MaterialConstants below are bound to the [params] of the .mat\n";
    ss << "/// @note      by **name** (declaration order does not matter)\n";
    ss << "\n";
    ss << "/// @note When assigning to an emitter with GPU simulation (simulationMode = Gpu),\n";
    ss << "/// @note add #define FBZZ_PARTICLE_GPU before the include.\n";
    ss << "/// @note If you write your own VSMain, add #define FBZZ_PARTICLE_CUSTOM_VS.\n";
    ss << "\n";
    ss << "/// @note Usable textures are t0 (albedo of [textures] in the .mat) and t2/t3/t4.\n";
    ss << "/// @note t1 and t5 to t9 are occupied by the particle pass.\n";
    ss << "\n";
    ss << "#include \"Material/Effects/ParticleMaterial.hlsli\"\n";
    ss << "\n";
    ss << "cbuffer MaterialConstants : register(CB_MATERIAL)\n";
    ss << "{\n";
    ss << "    /// @note .mat: params.tintColor = [1.0, 1.0, 1.0, 1.0]\n";
    ss << "    float4 tintColor;\n";
    ss << "    /// @note .mat: params.softness = 2.0\n";
    ss << "    float  softness;\n";
    ss << "};\n";
    ss << "\n";
    ss << "/// @note VSMain is supplied by ParticleMaterial.hlsli.\n";
    ss << "float4 PSMain(ParticlePSIn p) : SV_Target0\n";
    ss << "{\n";
    ss << "    /// @note localUv is [0,1] within the quad. Build the shape from the radius measured from the center.\n";
    ss << "    float r = length(p.localUv - 0.5f) * 2.0f;\n";
    ss << "    if (r >= 1.0f) discard;\n";
    ss << "\n";
    ss << "    float shape = pow(saturate(1.0f - r), max(softness, 0.01f));\n";
    ss << "\n";
    ss << "    /// @note p.color is the particle color (gradient already applied). alpha is the lifetime fade.\n";
    ss << "    /// @note The output is non-premultiplied; do not multiply RGB by alpha yourself (the blend does it).\n";
    ss << "    /// @note TODO: add the effect here\n";
    ss << "    float3 rgb   = p.color.rgb * tintColor.rgb * max(gEmissiveScale, 0.0f);\n";
    ss << "    float  alpha = shape * p.color.a * tintColor.a;\n";
    ss << "    clip(alpha - 0.003f);\n";
    ss << "    return float4(rgb, alpha);\n";
    ss << "}\n";
    return ss.str();
}

/// @brief PostProcess フルスクリーン VS+PS テンプレートを生成する。
/// @note 契約は Assets/Shaders/PostProcess/Custom/CustomPostProcessTemplate.hlsl が正本。 フルスクリーン三角形は Common/Fullscreen.hlsli、サンプラーは clamp (s0 は DX12 で WRAP)、 入力 UV は FBZZ_CustomInputUV を通す (downscale 時は結果が RT の左上にしか無い)。
std::string BuildPostProcessHlslTemplate(const std::string& name)
{
    std::ostringstream ss;
    ss << "/// @file    PostProcess/Custom/" << name << ".hlsl\n";
    ss << "/// @brief   " << name << " custom post-process shader.\n";
    ss << "/// @author  Hasegawa Jin\n";
    ss << "/// @date    " << CurrentLocalDate() << "\n";
    ss << "/// @note See PostProcess/Custom/CustomPostProcessTemplate.hlsl for the available constants, inputs and stages.\n";
    ss << "#ifndef " << name << "_HLSL\n";
    ss << "#define " << name << "_HLSL\n";
    ss << "\n";
    ss << "#include \"Common/Constants.hlsli\"\n";
    ss << "#include \"Common/Fullscreen.hlsli\"\n";
    ss << "#include \"Platform/Backend.hlsli\"\n";
    ss << "#include \"Rendering/PostProcess.hlsli\"\n";
    ss << "#include \"Common/BindlessIndices.hlsli\"\n";
    ss << "\n";
    ss << "/// @note t5 = screen color (output of the previous pass).\n";
    ss << "FBZZ_TEX2D(texInput, TEX_GBUFFER0_SLOT);\n";
    ss << "/// @note This is a full-screen fetch, so clamp (s0 is WRAP on DX12, which makes the screen edge read the opposite side).\n";
    ss << "SamplerState sampLinear : register(SAMPLER_LINEAR_CLAMP);\n";
    ss << "\n";
    ss << "FBZZFullscreenVertex VSMain(uint id : SV_VertexID)\n";
    ss << "{\n";
    ss << "    return FBZZMakeFullscreenVertex(id);\n";
    ss << "}\n";
    ss << "\n";
    ss << "float4 PSMain(FBZZFullscreenVertex p) : SV_Target0\n";
    ss << "{\n";
    ss << "    /// @note Pass the input UV through FBZZ_CustomInputUV (applies the downscale factor and clamps at the edge of the valid range).\n";
    ss << "    const float2 inputUV  = FBZZ_CustomInputUV(p.uv);\n";
    ss << "    const float3 original = texInput.SampleLevel(sampLinear, inputUV, 0).rgb;\n";
    ss << "\n";
    ss << "    /// @note TODO: add the effect here (customParameters.xyzw / customParameters2.xyzw are param0..7)\n";
    ss << "    float3 result = original;\n";
    ss << "\n";
    ss << "    /// @note Mix with the original image using customIntensity and customBlend (controlled from the Inspector / Script).\n";
    ss << "    result = lerp(original, result, saturate(customIntensity * customBlend));\n";
    ss << "    return float4(result, 1.0f);\n";
    ss << "}\n";
    ss << "\n";
    ss << "#endif /// @note " << name << "_HLSL\n";
    return ss.str();
}

/// @brief Compute Shader テンプレートを生成する。
std::string BuildComputeHlslTemplate(const std::string& name)
{
    std::ostringstream ss;
    ss << "/// @file    PostProcess/Custom/" << name << ".cs.hlsl\n";
    ss << "/// @brief   " << name << " custom compute shader.\n";
    ss << "/// @author  Hasegawa Jin\n";
    ss << "/// @date    " << CurrentLocalDate() << "\n";
    ss << "#ifndef " << name << "_CS_HLSL\n";
    ss << "#define " << name << "_CS_HLSL\n";
    ss << "\n";
    ss << "#include \"Common/Constants.hlsli\"\n";
    ss << "#include \"Platform/Backend.hlsli\"\n";
    ss << "#include \"Common/BindlessIndices.hlsli\"\n";
    ss << "\n";
    ss << "/// @note Look up the slots of ComputeCall::uavOutputs[0] / srvInputs[0] by index.\n";
    ss << "FBZZ_RWTEX2D(outputTex, UAV_OUTPUT_SLOT);\n";
    ss << "FBZZ_TEX2D(inputTex, 0);\n";
    ss << "SamplerState        sampPoint : register(SAMPLER_DEFAULT);\n";
    ss << "\n";
    ss << "[numthreads(8, 8, 1)]\n";
    ss << "void CSMain(uint3 id : SV_DispatchThreadID)\n";
    ss << "{\n";
    ss << "    uint2 dim;\n";
    ss << "    outputTex.GetDimensions(dim.x, dim.y);\n";
    ss << "    if (id.x >= dim.x || id.y >= dim.y) return;\n";
    ss << "\n";
    ss << "    float2 uv    = (float2(id.xy) + 0.5f) / float2(dim);\n";
    ss << "    float4 color = inputTex.SampleLevel(sampPoint, uv, 0);\n";
    ss << "    /// @note TODO: add the processing here\n";
    ss << "    outputTex[id.xy] = color;\n";
    ss << "}\n";
    ss << "\n";
    ss << "#endif /// @note " << name << "_CS_HLSL\n";
    return ss.str();
}

} // namespace

/// @name 公開 API

bool ScriptCodeGen::IsValidCSharpName(const std::string& name)
{
    return IsCSharpIdentifier(name);
}

std::string ScriptCodeGen::CreateCSharpClass(const std::string& name,
                                             const std::string& scriptsDir,
                                             CSharpKind kind)
{
    if (scriptsDir.empty() || !IsCSharpIdentifier(name)) {
        return {};
    }

    std::string className = name;
    if (kind == CSharpKind::Script && !className.ends_with("Component")) {
        className += "Component";
    }
    if (!IsCSharpIdentifier(className)) {
        return {};
    }

    const std::string filePath = scriptsDir + "/" + className + ".cs";
    if (util::file_io::Exists(filePath)) {
        FBZZ_LOG_WARN("ScriptCodeGen: %s already exists", filePath.c_str());
        return {};
    }
    if (!util::dir_util::EnsureDirectory(scriptsDir)) {
        FBZZ_LOG_ERROR("ScriptCodeGen: failed to create Scripts directory: %s", scriptsDir.c_str());
        return {};
    }

    const std::string source = [&] {
        switch (kind) {
        case CSharpKind::Script:
            return BuildCSharpScriptTemplate(className);
        case CSharpKind::Helper:
            return BuildCSharpHelperTemplate(className);
        case CSharpKind::DataAsset:
            return BuildCSharpDataAssetTemplate(className);
        }
        return std::string{};
    }();
    if (source.empty() || !util::file_io::WriteText(filePath, source)) {
        FBZZ_LOG_ERROR("ScriptCodeGen: failed to write file: %s", filePath.c_str());
        return {};
    }
    return filePath;
}

std::string ScriptCodeGen::CreateHlsl(const std::string& name,
                                      const std::string& hlslDir,
                                      HlslKind kind)
{
    if (name.empty() || hlslDir.empty()) {
        return {};
    }

    std::string subDir;
    std::string fileName;
    std::string content;

    switch (kind) {
    case HlslKind::SurfaceVSPS:
        subDir   = hlslDir + "/Material/Custom";
        fileName = name + ".hlsl";
        content  = BuildSurfaceHlslTemplate(name);
        break;
    case HlslKind::ParticlePS:
        subDir   = hlslDir + "/Material/Custom";
        fileName = name + ".hlsl";
        content  = BuildParticleHlslTemplate(name);
        break;
    case HlslKind::PostProcessVSPS:
        subDir   = hlslDir + "/PostProcess/Custom";
        fileName = name + ".hlsl";
        content  = BuildPostProcessHlslTemplate(name);
        break;
    case HlslKind::ComputeCS:
        subDir   = hlslDir + "/PostProcess/Custom";
        fileName = name + ".cs.hlsl";
        content  = BuildComputeHlslTemplate(name);
        break;
    }

    if (!util::dir_util::EnsureDirectory(subDir)) {
        FBZZ_LOG_ERROR("ScriptCodeGen: failed to create HLSL directory: %s", subDir.c_str());
        return {};
    }
    const std::string outPath = subDir + "/" + fileName;

    if (util::file_io::Exists(outPath)) {
        FBZZ_LOG_WARN("ScriptCodeGen: %s already exists", outPath.c_str());
        return {};
    }

    if (!util::file_io::WriteText(outPath, content)) {
        FBZZ_LOG_ERROR("ScriptCodeGen: failed to write file: %s", outPath.c_str());
        return {};
    }

    FBZZ_LOG_INFO("ScriptCodeGen: HLSL generated -> %s", outPath.c_str());
    return outPath;
}

} // namespace fbzz::editor
