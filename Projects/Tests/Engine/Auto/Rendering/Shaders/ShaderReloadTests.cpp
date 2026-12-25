/// @file    ShaderReloadTests.cpp
/// @brief   シェーダーの一括差し替え・失敗時保持と定数バッファ容量の契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-15
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include "../../../../Graphics/Fixtures/EmptyOwnerFixture.hpp"
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <TestKit/TestKit.hpp>
#include "../../../Fixtures/RayTracingRenderExtensions.hpp"
#include <TestKit/Engine/MaterialAuthoring.hpp>
#include <TestKit/Engine/OwnedResources.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/RayTracingRenderExtension.hpp>
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Shaders/ShaderDependencyTracker.hpp>
#include <Graphics/Features/Pipeline/RenderPipeline.hpp>
#include <limits>
#include <Engine/Rendering/Extraction/Effects/RenderParticleExtractor.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <functional>
#include <utility>
#include "../../../../../Engine/src/Rendering/Extraction/MaterialSlotSync.hpp"
#include <Graphics/Features/Geometry/DeferredForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/ForwardOpaquePass.hpp>
#include <Graphics/Features/Geometry/GBufferPass.hpp>
#include "../../../../Graphics/Fixtures/PassRunFixture.hpp"
#include <Graphics/Features/Geometry/Lighting/ShadowPass.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/PlayAssetLoadScope.hpp>
#include <Engine/Asset/Material/ShaderCapabilities.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <chrono>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMaterialProxy.hpp>
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Engine/Rendering/RenderSceneSync.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <cstring>
#include <array>
#include <cmath>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Components/UI/UIText.hpp>
#include <Engine/Scene/Components/UI/UILayoutGroup.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include "../../../../../Engine/src/Rendering/Extraction/MaterialDemandTrace.hpp"
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Components/Rendering/DecalComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include "../../../../../Engine/src/Rendering/Extraction/Lighting/RenderShadowPreparation.hpp"
#include <Engine/Scene/Rendering/SceneRenderState.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::tests {
namespace {

/// @note Tests author through the same owned draft/publication path as production; no mutable stored alias is exposed.
template<typename Owner, typename Change>
void EditMaterialAuthoring(Owner& owner, Change&& change)
{
    auto edit = owner.BeginAuthoringEdit();
    change(edit.Draft());
    EXPECT_NE(edit.Commit(owner), asset::detail::MaterialAuthoringCommitResult::CONFLICT);
}

/// @brief 材質資産を同期してから、スロットの材質を準備する。描画前の同期段の後に準備が走る本番の順に合わせる。
/// @note 読み込み中にスロットが差し替えられると 1 回目の同期は公開を見送るので、1 回だけ取り直す。
/// @param[in,out] component 同期するコンポーネント。
/// @param[in] slot スロット番号。
/// @param[in] args SyncMaterialSlotPrepared の残りの引数。
template<typename... Args>
auto SyncThenPrepareMaterialSlot(scene::MaterialComponent& component, size_t slot, Args&&... args)
{
    if (!component.SyncMaterialAsset(slot)) {
        (void)component.SyncMaterialAsset(slot);
    }
    return scene::SyncMaterialSlotPrepared(component, slot, std::forward<Args>(args)...);
}

/// @brief 本番の RenderSystem と同じ順に、描画前の同期段で材質などを同期してから抽出する。
/// @note 抽出は材質を読み込まない。抽出前に解決された状態が必要なテストは、この入口を通す。
/// @param[in,out] context 抽出する描画文脈。context.scene を同期する。
/// @param[in,out] cache 共有する形状キャッシュ。null ならこのビューで作る。
void PrepareViewInputsInRenderOrder(scene::RenderViewInputs& context, scene::RenderFrameGeometryCache* cache = nullptr)
{
    renderer::RenderPassOutputs outputs;
    scene::SyncRenderSceneState(context.scene, context.debugView);
    scene::PrepareViewRenderInputs(context, outputs, cache);
}



namespace r = renderer;

class TestShader final : public r::IShader {
public:
    TestShader(std::string path, uint32_t size, const std::vector<r::ShaderVarDesc>& variables = {})
        : m_path(std::move(path))
    {
        m_descriptor.cbufferSize = size;
        m_descriptor.vars = variables;
    }
    const std::string& GetPath() const override { return m_path; }
    const r::ShaderDescriptor& GetDescriptor() const override { return m_descriptor; }
    void SetVariables(const std::vector<r::ShaderVarDesc>& variables) { m_descriptor.vars = variables; }

private:
    std::string m_path;
    r::ShaderDescriptor m_descriptor;
};

class TestConstantBuffer final : public r::IConstantBuffer {
public:
    TestConstantBuffer(size_t size, uint32_t& updates, std::function<void(size_t)>& callback,
        std::function<void(const void*, size_t)>& dataCallback)
        : m_size((size + 255) & ~size_t(255)), m_updates(updates), m_callback(callback), m_dataCallback(dataCallback) {}
    size_t GetSize() const override { return m_size; }
    void Update(const void* data, size_t size) override {
        EXPECT_LE(size, m_size);
        ++m_updates;
        auto dataCallback = m_dataCallback;
        if (dataCallback) {
            dataCallback(data, size);
        }
        auto callback = m_callback;
        if (callback) {
            callback(size);
        }
    }
private:
    size_t m_size;
    uint32_t& m_updates;
    std::function<void(size_t)>& m_callback;
    std::function<void(const void*, size_t)>& m_dataCallback; ///< 更新された内容を観測するテスト側の受け口。
};

class ExtractionBuffer final : public r::IBuffer {
public:
    ExtractionBuffer(const void* data, size_t size, uint32_t stride) : m_size(size), m_stride(stride) {
        if (data && size != 0) {
            m_data.resize(size);
            std::memcpy(m_data.data(), data, size);
        }
    }
    void Update(const void* data, size_t size) override {
        EXPECT_LE(size, m_size);
        if (data && size != 0 && size <= m_size) {
            m_data.resize(size);
            std::memcpy(m_data.data(), data, size);
        }
    }
    size_t GetSize() const override { return m_size; }
    uint32_t GetStride() const override { return m_stride; }
    bool CopyData(size_t offset, size_t size, void* output) const override {
        if (offset > m_data.size() || size > m_data.size() - offset || size == 0) {
            return false;
        }
        std::memcpy(output, m_data.data() + offset, size);
        return true;
    }
private:
    size_t m_size; ///< 作成時のバッファ容量 [byte]。
    uint32_t m_stride; ///< 頂点間隔 [byte]。インデックスバッファでは 0。
    std::vector<uint8_t> m_data; ///< 作成・更新で受け取った CPU 側のバッファ内容。
};

class TestPipeline final : public r::IPipelineState {
public:
    explicit TestPipeline(const r::PipelineStateDesc& desc) : m_desc(desc) {}
    const r::PipelineStateDesc& GetDesc() const override { return m_desc; }

private:
    r::PipelineStateDesc m_desc;
};

class ExtractionRenderTarget final : public r::IRenderTarget {
public:
    ExtractionRenderTarget(uint32_t width, uint32_t height, uint32_t colors)
        : m_width(width), m_height(height), m_colors(colors) {}
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    uint32_t GetColorCount() const override { return m_colors; }
    void* GetNativeSRV(int = 0) const override { return nullptr; }

private:
    uint32_t m_width, m_height, m_colors;
};

class ExtractionTexture final : public r::ITexture {
public:
    ExtractionTexture(uint32_t width, uint32_t height) : m_width(width), m_height(height) {}
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }

private:
    uint32_t m_width, m_height;
};
class ReloadRenderer final : public r::IRenderer {
public:
    int shaderCreates = 0;
    int failAt = -1;
    int prepareCalls = 0;
    uint32_t shaderSize = 16;
    std::vector<r::ShaderVarDesc> shaderVars;
    bool allowReload = true;
    std::function<void()> beforeReplace;
    std::string failedShaderPath;
    bool failConstantBuffers = false;
    bool allowGeometry = false;
    bool allowRenderTargets = false;
    uint32_t constantBufferUpdates = 0;
    uint32_t drawSubmits = 0;
    std::function<void()> beforeConstantBufferCreate;
    std::function<void(size_t)> afterConstantBufferUpdate;
    std::function<void(const void*, size_t)> onConstantBufferData; ///< 定数バッファの更新ごとに、書き込まれた内容と大きさを受け取る。
    TestShader* lastCreatedShader = nullptr;

    bool PrepareShaderReload() override {
        ++prepareCalls;
        if (beforeReplace) {
            beforeReplace();
        }
        return allowReload;
    }
    std::unique_ptr<r::IShader> CreateNativeShader(const std::string& path) override {
        if (++shaderCreates == failAt || path == failedShaderPath) {
            return {};
        }
        if (r::IsErrorShader(path)) {
            return std::make_unique<TestShader>(path, 0);
        }
        auto shader = std::make_unique<TestShader>(path, shaderSize, shaderVars);
        lastCreatedShader = shader.get();
        return shader;
    }
    std::unique_ptr<r::IConstantBuffer> CreateNativeConstantBuffer(size_t size) override {
        auto callback = std::exchange(beforeConstantBufferCreate, {});
        if (callback) {
            callback();
        }
        if (failConstantBuffers) {
            return {};
        }
        return std::make_unique<TestConstantBuffer>(size, constantBufferUpdates, afterConstantBufferUpdate, onConstantBufferData);
    }
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const r::DrawCall&, r::ResourceManager&) override { ++drawSubmits; }
    void Dispatch(const r::ComputeCall&, r::ResourceManager&) override {}
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 1; }
    uint32_t GetHeight() const override { return 1; }
    void SetRenderTarget(r::ResourceHandle<r::RenderTargetTag>, r::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
    std::unique_ptr<r::IBuffer> CreateNativeVertexBuffer(const void* data, size_t size, uint32_t stride) override {
        return allowGeometry ? std::make_unique<ExtractionBuffer>(data, size, stride) : nullptr;
    }
    std::unique_ptr<r::IBuffer> CreateNativeIndexBuffer(const void* data, uint32_t count) override {
        return allowGeometry ? std::make_unique<ExtractionBuffer>(data, count * sizeof(uint32_t), 0) : nullptr;
    }
    std::unique_ptr<r::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<r::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t width, uint32_t height) override {
        return allowRenderTargets ? std::make_unique<ExtractionTexture>(width, height) : nullptr;
    }
    std::unique_ptr<r::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<r::ITexture> CreateNativeTextureFromRenderTarget(r::IRenderTarget&, uint32_t, r::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<r::IPipelineState> CreateNativePipelineState(const r::PipelineStateDesc& desc) override { return std::make_unique<TestPipeline>(desc); }
    std::unique_ptr<r::IRenderTarget> CreateNativeRenderTarget(uint32_t width, uint32_t height, const r::RenderTargetDesc& desc) override {
        return allowRenderTargets ? std::make_unique<ExtractionRenderTarget>(width, height, desc.colorCount) : nullptr;
    }
    std::unique_ptr<r::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<r::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<r::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
};

constexpr std::string_view kSurfaceShaderDeclaration =
    "version=1\nvertex='standard_surface_v1'\nsurface='metallic_roughness_v1'\n"
    "opacity='alpha_clip_v1'\nvariants='standard_surface_v1'\n";
constexpr std::string_view kSkinnedShaderDeclaration =
    "version=1\nvertex='standard_skinned_v1'\nsurface='metallic_roughness_v1'\n"
    "opacity='alpha_clip_v1'\nvariants='standard_skinned_v1'\n";
constexpr std::string_view kLambertShaderDeclaration =
    "version=1\nvertex='standard_surface_v1'\nsurface='lambert_v1'\n"
    "opacity='opaque_v1'\nvariants='standard_surface_v1'\n";

std::vector<r::ShaderVarDesc> StandardPbrVariables()
{
    return {
        {"albedo", 0, 16, 1, 4, r::ShaderVarClass::Vector, r::ShaderVarType::Float},
        {"metallic", 16, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float},
        {"roughness", 20, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float},
        {"uvTiling", 24, 8, 1, 2, r::ShaderVarClass::Vector, r::ShaderVarType::Float},
        {"uvOffset", 32, 8, 1, 2, r::ShaderVarClass::Vector, r::ShaderVarType::Float},
        {"alphaCutoff", 64, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float}
    };
}

void ExpectStandardShaderCapabilities(const r::ShaderCapabilities& capabilities, bool skinned)
{
    EXPECT_EQ(capabilities.vertex, skinned ? r::ShaderVertexContract::STANDARD_SKINNED
                                          : r::ShaderVertexContract::STANDARD_SURFACE);
    EXPECT_EQ(capabilities.surface, r::ShaderSurfaceContract::STANDARD_PBR);
    EXPECT_EQ(capabilities.opacity, r::ShaderOpacityContract::ALPHA_CLIP);
    EXPECT_EQ(capabilities.variants, skinned ? r::ShaderVariantSet::STANDARD_SKINNED
                                            : r::ShaderVariantSet::STANDARD_SURFACE);
    EXPECT_EQ(capabilities.preview, skinned ? r::ShaderPreviewKind::SKINNED
                                           : r::ShaderPreviewKind::SURFACE);
    EXPECT_TRUE(capabilities.SupportsGBuffer());
    EXPECT_EQ(capabilities.SupportsSkinning(), skinned);
}

void ExpectUnknownShaderCapabilities(const r::ShaderCapabilities& capabilities)
{
    EXPECT_EQ(capabilities.vertex, r::ShaderVertexContract::UNKNOWN);
    EXPECT_EQ(capabilities.surface, r::ShaderSurfaceContract::UNKNOWN);
    EXPECT_EQ(capabilities.opacity, r::ShaderOpacityContract::UNKNOWN);
    EXPECT_EQ(capabilities.variants, r::ShaderVariantSet::NONE);
    EXPECT_EQ(capabilities.preview, r::ShaderPreviewKind::UNKNOWN);
    EXPECT_FALSE(capabilities.SupportsGBuffer());
    EXPECT_FALSE(capabilities.SupportsSkinning());
}

} /// @note namespace

class ShaderReloadTest : public testkit::Fixture {};

class ShaderDependencyMacroTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        Fixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        m_time = std::filesystem::file_time_type::clock::now();
    }
    void Write(const std::string& name, const std::string& source, bool newer = false)
    {
        const auto path = m_temp.File(name);
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        ASSERT_FALSE(error);
        ASSERT_TRUE(util::file_io::WriteText(path, source));
        std::filesystem::last_write_time(path, m_time + std::chrono::seconds(newer ? 2 : -2), error);
        ASSERT_FALSE(error);
    }
    bool Stale()
    {
        const auto source = renderer::shader_dependency::InspectSource(m_temp.File("Root.hlsl"));
        return !source.newest || *source.newest > m_time;
    }
    testkit::TempDir m_temp{"shader-dependency-macros"};
    std::filesystem::file_time_type m_time;
};

/// @brief Project appearance object macro reloads without changing the wrapper.
TEST_F(ShaderDependencyMacroTest, ProjectAppearanceObjectMacroReloadsWithoutChangingTheWrapper)
{
    Write("Root.hlsl", "#define APPEARANCE \"Appearance.hlsli\"\n#include APPEARANCE\n");
    Write("Appearance.hlsli", "float3 Color() { return 1; }\n");
    EXPECT_FALSE(Stale());
    Write("Appearance.hlsli", "float3 Color() { return 0; }\n", true);
    EXPECT_TRUE(Stale());
}

/// @brief Nested includes share object macro definitions and resolve shader root paths.
TEST_F(ShaderDependencyMacroTest, NestedIncludesShareObjectMacroDefinitionsAndResolveShaderRootPaths)
{
    Write("Root.hlsl", "#include \"Config.hlsli\"\n#include \"Fiber/Surface.hlsli\"\n");
    Write("Config.hlsli", "#define APPEARANCE_ALIAS APPEARANCE\n#define APPEARANCE \"Examples/Look.hlsli\"\n");
    Write("Fiber/Surface.hlsli", "#ifdef APPEARANCE\n#include APPEARANCE_ALIAS\n#endif\n");
    Write("Examples/Look.hlsli", "float3 Color() { return 1; }\n");
    EXPECT_FALSE(Stale());
    Write("Examples/Look.hlsli", "float3 Color() { return 0; }\n", true);
    EXPECT_TRUE(Stale());
}

/// @brief Optional undefined appearance preserves builtin shader caching.
TEST_F(ShaderDependencyMacroTest, OptionalUndefinedAppearancePreservesBuiltinShaderCaching)
{
    Write("Root.hlsl", "#include \"Surface.hlsli\"\n");
    Write("Surface.hlsli", "#ifdef APPEARANCE\n#include APPEARANCE\n#else\n#include \"Builtin.hlsli\"\n#endif\n");
    Write("Builtin.hlsli", "float3 Color() { return 1; }\n");
    EXPECT_FALSE(Stale());
    Write("Builtin.hlsli", "float3 Color() { return 0; }\n", true);
    EXPECT_TRUE(Stale());
}

/// @brief Literal includes behind compiler defined guards retain conservative tracking.
TEST_F(ShaderDependencyMacroTest, LiteralIncludesBehindCompilerDefinedGuardsRetainConservativeTracking)
{
    Write("Root.hlsl", "#ifdef COMPILER_PLATFORM\n#include \"Platform.hlsli\"\n#endif\n");
    Write("Platform.hlsli", "float platform;\n");
    EXPECT_FALSE(Stale());
    Write("Platform.hlsli", "float platformChanged;\n", true);
    EXPECT_TRUE(Stale());
}

/// @brief Unknown and cyclic include macros require recompilation.
TEST_F(ShaderDependencyMacroTest, UnknownAndCyclicIncludeMacrosRequireRecompilation)
{
    Write("Root.hlsl", "#include UNKNOWN_APPEARANCE\n");
    EXPECT_TRUE(Stale());
    Write("Root.hlsl", "#define FIRST SECOND\n#define SECOND FIRST\n#include FIRST\n");
    EXPECT_TRUE(Stale());
    Write("Root.hlsl", "#define PICK(x) x\n#include PICK(\"Look.hlsli\")\n");
    EXPECT_TRUE(Stale());
}

/// @brief Unknown conditional branches keep every possible appearance dependency.
TEST_F(ShaderDependencyMacroTest, UnknownConditionalBranchesKeepEveryPossibleAppearanceDependency)
{
    Write("Root.hlsl", "#if USER_SETTING\n#define LOOK \"First.hlsli\"\n#else\n#define LOOK \"Second.hlsli\"\n#endif\n#include LOOK\n");
    Write("First.hlsli", "float first;\n");
    Write("Second.hlsli", "float second;\n");
    EXPECT_FALSE(Stale());
    Write("First.hlsli", "float firstChanged;\n", true);
    EXPECT_TRUE(Stale());
    Write("First.hlsli", "float first;\n");
    Write("Second.hlsli", "float secondChanged;\n", true);
    EXPECT_TRUE(Stale());
}

/// @brief Repeated include rescans after macro changes and literal cycles terminate.
TEST_F(ShaderDependencyMacroTest, RepeatedIncludeRescansAfterMacroChangesAndLiteralCyclesTerminate)
{
    Write("Root.hlsl", "#define LOOK \"First.hlsli\"\n#include \"Surface.hlsli\"\n#undef LOOK\n#define LOOK \"Second.hlsli\"\n#include \"Surface.hlsli\"\n");
    Write("Surface.hlsli", "#include LOOK\n");
    Write("First.hlsli", "float first;\n");
    Write("Second.hlsli", "float second;\n");
    EXPECT_FALSE(Stale());
    Write("Second.hlsli", "float secondChanged;\n", true);
    EXPECT_TRUE(Stale());
    Write("Root.hlsl", "#include \"Cycle.hlsli\"\n");
    Write("Cycle.hlsli", "#include \"Root.hlsl\"\n");
    EXPECT_FALSE(Stale());
    Write("Cycle.hlsli", "#include \"Missing.hlsli\"\n");
    EXPECT_TRUE(Stale());
}

/// @brief 変わっていないファイルは読み直さない。更新時刻か大きさのどちらかが変われば読み直す。
TEST_F(ShaderDependencyMacroTest, FilesAreReadAgainOnlyAfterTheyChange)
{
    using renderer::shader_dependency::ReadShaderDirectives;
    const auto path = m_temp.File("Common.hlsli");
    const auto read = [&path] { return ReadShaderDirectives(path, std::filesystem::last_write_time(path)); };
    Write("Common.hlsli", "float value;\n  #define FIRST 1 \n");
    const auto first = read();
    ASSERT_NE(first, nullptr);
    ASSERT_EQ(first->lines.size(), 1u);
    EXPECT_EQ(first->lines[0].name, "define");
    EXPECT_EQ(first->lines[0].text, "FIRST 1");
    EXPECT_EQ(read(), first);

    // 更新時刻が同じでも、大きさが変われば読み直す。
    Write("Common.hlsli", "#define FIRST 1\n#define SECOND_VALUE 2\n");
    const auto grown = read();
    ASSERT_NE(grown, nullptr);
    ASSERT_EQ(grown->lines.size(), 2u);
    EXPECT_EQ(grown->lines[1].text, "SECOND_VALUE 2");

    // 大きさが同じでも、更新時刻が変われば読み直す。
    Write("Common.hlsli", "#define FIRST 1\n#define SECOND_VALUE 3\n", true);
    const auto touched = read();
    ASSERT_NE(touched, nullptr);
    ASSERT_EQ(touched->lines.size(), 2u);
    EXPECT_EQ(touched->lines[1].text, "SECOND_VALUE 3");

    // 無くなったファイルは、控えがあっても読めないものとして扱う。
    const auto writeTime = std::filesystem::last_write_time(path);
    std::filesystem::remove(path);
    EXPECT_EQ(ReadShaderDirectives(path, writeTime), nullptr);
}



/// @brief Shadow bounds keep scene order and every renderer kind on a dual owner.
TEST_F(ShaderReloadTest, ShadowBoundsKeepSceneOrderAndEveryRendererKindOnADualOwner)
{
    scene::Scene testScene;
    auto& mixed = testScene.CreateGameObject("Mixed renderer owner registered last");
    auto& second = testScene.CreateGameObject("Second static owner");
    for (int i = 0; i < 24; ++i) testScene.CreateGameObject("Bone only");
    r::Mesh firstMesh;
    firstMesh.boundsRadius = 1;
    r::Mesh secondMesh;
    secondMesh.boundsRadius = 2;
    second.AddComponent<scene::MeshRenderer>().mesh = &secondMesh;
    second.transform.position = second.transform.worldPosition = {0, 0, -15};
    mixed.AddComponent<scene::MeshRenderer>().mesh = &firstMesh;
    asset::Model model;
    auto skin = std::make_unique<r::Mesh>();
    skin->boundsRadius = 1;
    skin->boundsCenter = {4, 0, 0};
    model.meshes.push_back(std::move(skin));
    mixed.AddComponent<scene::SkinnedMeshRenderer>().model = &model;
    auto& terrain = mixed.AddComponent<scene::TerrainComponent>();
    terrain.columns = terrain.rows = 2;
    terrain.cellSize = 10;
    terrain.heightData.assign(4, 0);
    auto& inactive = testScene.CreateGameObject("Inactive distant renderer");
    inactive.AddComponent<scene::MeshRenderer>().mesh = &firstMesh;
    inactive.transform.worldPosition = {10000, 0, 0};
    inactive.SetActive(false);
    const auto bounds = scene::shadow_preparation_detail::ComputeSceneBounds(testScene, UINT32_MAX);
    ASSERT_TRUE(bounds.valid);
    const math::Vector3 expectedCenter{2.9578432f, 0, -2.4815008f};
    EXPECT_VEC3_NEAR(bounds.center, expectedCenter, 0.0001f);
    EXPECT_NEAR(bounds.radius, 14.8631901f, 0.0001f);
    mixed.RemoveComponent<scene::SkinnedMeshRenderer>();
    mixed.RemoveComponent<scene::TerrainComponent>();
    second.RemoveComponent<scene::MeshRenderer>();
    mixed.transform.position = mixed.transform.worldPosition = {20, 0, 0};
    const auto current = scene::shadow_preparation_detail::ComputeSceneBounds(testScene, UINT32_MAX);
    EXPECT_VEC3_NEAR(current.center, mixed.transform.worldPosition, testkit::kTolerance);
    EXPECT_FLOAT_EQ(current.radius, 1);
    testScene.Clear();
}

/// @brief Shadow terrain bounds observe direct height and scale changes without a revision bump.
TEST_F(ShaderReloadTest, ShadowTerrainBoundsObserveDirectHeightAndScaleChangesWithoutARevisionBump)
{
    scene::Scene testScene;
    auto& owner = testScene.CreateGameObject("Current terrain heights");
    auto& terrain = owner.AddComponent<scene::TerrainComponent>();
    terrain.columns = 9;
    terrain.rows = 5;
    terrain.cellSize = 2;
    terrain.maxHeight = 10;
    terrain.heightData.assign(45, 0.5f);
    terrain.heightData[14] = -1;
    terrain.heightData[34] = 1;
    owner.transform.position = owner.transform.worldPosition = {3, 4, 5};
    owner.transform.scale = owner.transform.worldScale = {-2, 3, 4};
    const auto first = scene::shadow_preparation_detail::ComputeSceneBounds(testScene, UINT32_MAX);
    const math::Vector3 firstCenter{-13, 4, 21};
    EXPECT_VEC3_NEAR(first.center, firstCenter, testkit::kTolerance);
    EXPECT_NEAR(first.radius, std::sqrt(180.0f) * 4, testkit::kTolerance);
    const auto revision = terrain.surfaceRevision;
    terrain.heightData[14] = terrain.heightData[34] = 0.5f;
    terrain.heightData[44] = 1;
    const auto second = scene::shadow_preparation_detail::ComputeSceneBounds(testScene, UINT32_MAX);
    const math::Vector3 secondCenter{-13, 26.5f, 21};
    EXPECT_EQ(terrain.surfaceRevision, revision);
    EXPECT_VEC3_NEAR(second.center, secondCenter, testkit::kTolerance);
    EXPECT_NEAR(second.radius, std::sqrt(86.25f) * 4, testkit::kTolerance);
}

class ShaderCapabilityReloadTest : public ShaderReloadTest {
protected:
    void SetUp() override
    {
        ShaderReloadTest::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
    }

    std::string ShaderPath(const std::string& name) const { return m_temp.File(name).generic_string(); }

    bool WriteShader(const std::string& name, std::string_view declaration)
    {
        const std::string path = ShaderPath(name);
        const auto metaPath = std::filesystem::path(path + ".meta");
        std::error_code error;
        const bool hadMeta = std::filesystem::exists(metaPath, error);
        if (error) {
            return false;
        }
        const auto previousTime = hadMeta ? std::filesystem::last_write_time(metaPath, error)
                                          : std::filesystem::file_time_type{};
        if (error) {
            return false;
        }
        if (!util::file_io::WriteText(path, "float4 PSMain() : SV_Target { return 1; }\n")) {
            return false;
        }
        uint64_t hash = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
        for (const unsigned char character : name) {
            hash ^= character;
            hash *= ::fbzz::util::FNV1A_64_PRIME;
        }
        const std::string suffix = std::to_string(hash);
        const std::string guid = std::string(32 - suffix.size(), '0') + suffix;
        const std::string meta = "[meta]\nguid='" + guid + "'\n[shader]\n"
                               + std::string(declaration);
        if (!util::file_io::WriteText(path + ".meta", meta)) {
            return false;
        }
        if (hadMeta) {
            // sleep や現在時刻に依存せず、再宣言を metadata cache に反映させる。
            std::filesystem::last_write_time(metaPath, previousTime + std::chrono::seconds(2), error);
        }
        return !error;
    }

    testkit::TempDir m_temp{"shader-capability-reload"};
};

/// @brief Failed reloads freeze capabilities together with every loaded shader.
TEST_F(ShaderCapabilityReloadTest, FailedReloadsFreezeCapabilitiesTogetherWithEveryLoadedShader)
{
    ASSERT_TRUE(WriteShader("First.hlsl", kSurfaceShaderDeclaration));
    ASSERT_TRUE(WriteShader("Second.hlsl", kSurfaceShaderDeclaration));
    ReloadRenderer backend;
    backend.shaderSize = 96;
    backend.shaderVars = StandardPbrVariables();
    r::ResourceManager resources(backend);
    const std::string firstPath = ShaderPath("First.hlsl");
    const std::string secondPath = ShaderPath("Second.hlsl");
    const auto first = resources.Shaders().Load(firstPath);
    const auto second = resources.Shaders().Load(secondPath);
    ASSERT_NE(resources.Get(first), nullptr);
    ASSERT_NE(resources.Get(second), nullptr);
    const auto* firstShader = resources.Get(first);
    const auto* secondShader = resources.Get(second);
    const auto version = resources.Shaders().Version();
    ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(first), false);
    ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(second), false);
    ASSERT_TRUE(WriteShader("First.hlsl", kSkinnedShaderDeclaration));
    ASSERT_TRUE(WriteShader("Second.hlsl", kSkinnedShaderDeclaration));
    ExpectStandardShaderCapabilities(asset::ResolveShaderCapabilities(firstPath), true);
    ExpectStandardShaderCapabilities(asset::ResolveShaderCapabilities(secondPath), true);
    backend.shaderSize = 112;

    const auto expectFrozen = [&] {
        EXPECT_EQ(resources.Get(first), firstShader);
        EXPECT_EQ(resources.Get(second), secondShader);
        EXPECT_EQ(resources.Shaders().Version(), version);
        ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(first), false);
        ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(second), false);
    };
    backend.failAt = backend.shaderCreates + 1;
    EXPECT_EQ(resources.Shaders().Reload(firstPath), first);
    expectFrozen();
    EXPECT_EQ(backend.prepareCalls, 0);

    backend.failAt = backend.shaderCreates + 2;
    EXPECT_FALSE(resources.Shaders().ReloadAll());
    expectFrozen();
    EXPECT_EQ(backend.prepareCalls, 0);

    backend.failAt = -1;
    backend.allowReload = false;
    EXPECT_FALSE(resources.Shaders().ReloadAll());
    expectFrozen();
    EXPECT_EQ(resources.Shaders().Reload(firstPath), first);
    expectFrozen();
    EXPECT_EQ(backend.prepareCalls, 2);
}

/// @brief Successful reloads commit capabilities and released handles cannot keep them.
TEST_F(ShaderCapabilityReloadTest, SuccessfulReloadsCommitCapabilitiesAndReleasedHandlesCannotKeepThem)
{
    ASSERT_TRUE(WriteShader("First.hlsl", kSurfaceShaderDeclaration));
    ASSERT_TRUE(WriteShader("Second.hlsl", kSurfaceShaderDeclaration));
    ReloadRenderer backend;
    backend.shaderSize = 96;
    backend.shaderVars = StandardPbrVariables();
    r::ResourceManager resources(backend);
    const std::string firstPath = ShaderPath("First.hlsl");
    const std::string secondPath = ShaderPath("Second.hlsl");
    const auto first = resources.Shaders().Load(firstPath);
    const auto second = resources.Shaders().Load(secondPath);
    ASSERT_NE(resources.Get(first), nullptr);
    ASSERT_NE(resources.Get(second), nullptr);
    const auto* firstShader = resources.Get(first);
    const auto* secondShader = resources.Get(second);
    const auto version = resources.Shaders().Version();
    ASSERT_TRUE(WriteShader("First.hlsl", kSkinnedShaderDeclaration));
    ASSERT_TRUE(WriteShader("Second.hlsl", kSkinnedShaderDeclaration));
    backend.shaderSize = 112;
    backend.beforeReplace = [&] {
        EXPECT_EQ(resources.Get(first), firstShader);
        EXPECT_EQ(resources.Get(second), secondShader);
        ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(first), false);
        ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(second), false);
    };

    ASSERT_TRUE(resources.Shaders().ReloadAll());
    EXPECT_EQ(resources.Shaders().Version(), version + 1);
    EXPECT_EQ(backend.prepareCalls, 1);
    EXPECT_EQ(resources.Shaders().Load(firstPath), first);
    EXPECT_EQ(resources.Shaders().Load(secondPath), second);
    ASSERT_NE(resources.Get(first), nullptr);
    ASSERT_NE(resources.Get(second), nullptr);
    EXPECT_EQ(resources.Get(first)->GetDescriptor().cbufferSize, 112u);
    EXPECT_EQ(resources.Get(second)->GetDescriptor().cbufferSize, 112u);
    ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(first), true);
    ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(second), true);

    ASSERT_TRUE(WriteShader("First.hlsl", kLambertShaderDeclaration));
    backend.shaderSize = 16;
    backend.shaderVars.clear();
    backend.beforeReplace = [&] {
        ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(first), true);
        ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(second), true);
    };
    ASSERT_EQ(resources.Shaders().Reload(firstPath), first);
    const auto current = resources.Shaders().GetCapabilities(first);
    EXPECT_EQ(current.surface, r::ShaderSurfaceContract::LAMBERT);
    EXPECT_TRUE(current.HasOpaqueOutput());
    EXPECT_FALSE(current.SupportsGBuffer());
    ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(second), true);
    EXPECT_EQ(resources.Shaders().Version(), version + 2);
    EXPECT_EQ(backend.prepareCalls, 2);

    resources.Release(first);
    EXPECT_EQ(resources.Get(first), nullptr);
    ExpectUnknownShaderCapabilities(resources.Shaders().GetCapabilities(first));
    const auto replacement = resources.Shaders().Load(firstPath);
    ASSERT_NE(resources.Get(replacement), nullptr);
    EXPECT_EQ(replacement.id, first.id);
    EXPECT_NE(replacement.gen, first.gen);
    EXPECT_EQ(resources.Shaders().GetCapabilities(replacement).surface, r::ShaderSurfaceContract::LAMBERT);
    ExpectUnknownShaderCapabilities(resources.Shaders().GetCapabilities(first));
    resources.Lifetime().Reset();
    ExpectUnknownShaderCapabilities(resources.Shaders().GetCapabilities(replacement));
    ExpectUnknownShaderCapabilities(resources.Shaders().GetCapabilities(second));
}

/// @brief Standard PBR declaration requires compatible writable loaded constants.
TEST_F(ShaderCapabilityReloadTest, StandardPbrDeclarationRequiresCompatibleWritableLoadedConstants)
{
    ReloadRenderer backend;
    backend.shaderSize = 96;
    backend.shaderVars = StandardPbrVariables();
    r::ResourceManager resources(backend);
    ASSERT_TRUE(WriteShader("Valid.hlsl", kSurfaceShaderDeclaration));
    const auto valid = resources.Shaders().Load(ShaderPath("Valid.hlsl"));
    ASSERT_NE(resources.Get(valid), nullptr);
    ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(valid), false);

    const std::vector<std::pair<const char*, std::function<void()>>> invalidLayouts = {
        {"missing_alpha", [&] { backend.shaderVars.pop_back(); }},
        {"wrong_type", [&] { backend.shaderVars[1].varType = r::ShaderVarType::Int; }},
        {"read_only", [&] { backend.shaderVars[0].unsupportedReason = "unsupported layout"; }},
        {"wrong_vector_width", [&] { backend.shaderVars[3].columns = 1; }},
        {"matrix_shape", [&] { backend.shaderVars[0].rows = 2; }},
        {"matrix_class", [&] { backend.shaderVars[0].varClass = r::ShaderVarClass::Matrix; }},
        {"wrong_size", [&] { backend.shaderVars[0].size = 4; }},
        {"array_shape", [&] { backend.shaderVars[0].elements = 1; }},
        {"offset_out_of_bounds", [&] { backend.shaderVars.back().offset = 97; }},
        {"value_out_of_bounds", [&] { backend.shaderVars.back().offset = 95; }}
    };
    for (const auto& [name, invalidate] : invalidLayouts) {
        SCOPED_TRACE(name);
        backend.shaderVars = StandardPbrVariables();
        invalidate();
        const std::string file = std::string(name) + ".hlsl";
        ASSERT_TRUE(WriteShader(file, kSurfaceShaderDeclaration));
        ExpectStandardShaderCapabilities(asset::ResolveShaderCapabilities(ShaderPath(file)), false);
        const auto shader = resources.Shaders().Load(ShaderPath(file));
        ASSERT_NE(resources.Get(shader), nullptr);
        ExpectUnknownShaderCapabilities(resources.Shaders().GetCapabilities(shader));
        ExpectStandardShaderCapabilities(resources.Shaders().GetCapabilities(valid), false);
    }

    backend.shaderVars = StandardPbrVariables();
    backend.shaderVars.pop_back();
    EXPECT_EQ(resources.Shaders().Reload(ShaderPath("Valid.hlsl")), valid);
    ASSERT_NE(resources.Get(valid), nullptr);
    ExpectUnknownShaderCapabilities(resources.Shaders().GetCapabilities(valid));
}

/// @brief Wireframe preserves material sidedness blend and depth bias.
TEST_F(ShaderReloadTest, WireframePreservesMaterialSidednessBlendAndDepthBias)
{
    ReloadRenderer backend;
    r::ResourceManager resources(backend);
    scene::MaterialSlot slot;
    EditMaterialAuthoring(slot, [&](auto& values) { values.hasDoubleSidedOverride = true; });
    EditMaterialAuthoring(slot, [&](auto& values) { values.doubleSidedOverride = true; });
    for (const auto blend : {r::BlendMode::OPAQUE_BLEND, r::BlendMode::ALPHA_BLEND, r::BlendMode::ADDITIVE}) {
        const auto solid = renderer::GetOrCreateMaterialPSO(resources, blend, true, 3, 1.5f);
        const auto wire = renderer::GetOrCreateMaterialPSO(resources, blend, true, 3, 1.5f, renderer::MaterialFillMode::WIREFRAME);
        ASSERT_NE(resources.Get(solid), nullptr);
        ASSERT_NE(resources.Get(wire), nullptr);
        EXPECT_NE(solid, wire);
        const auto& before = resources.Get(solid)->GetDesc();
        const auto& after = resources.Get(wire)->GetDesc();
        EXPECT_EQ(before.rasterizer, r::RasterizerMode::SOLID_NOCULL);
        EXPECT_EQ(after.rasterizer, r::RasterizerMode::WIREFRAME_NOCULL);
        EXPECT_EQ(after.blend, before.blend);
        EXPECT_EQ(after.depth, before.depth);
        EXPECT_EQ(after.depthBias, before.depthBias);
        EXPECT_FLOAT_EQ(after.depthBiasSlope, before.depthBiasSlope);
        EXPECT_EQ(solid, renderer::GetOrCreateMaterialPSO(resources, blend, true, 3, 1.5f));
    }
    const auto slotWirePso = [&] {
        return renderer::GetOrCreateMaterialPSO(resources, slot.GetBlendMode(), slot.IsDoubleSided(),
            0, 0.0f, renderer::MaterialFillMode::WIREFRAME);
    };
    auto wire = slotWirePso();
    ASSERT_NE(resources.Get(wire), nullptr);
    EXPECT_EQ(resources.Get(wire)->GetDesc().rasterizer, r::RasterizerMode::WIREFRAME_NOCULL);
    EditMaterialAuthoring(slot, [&](auto& values) { values.doubleSidedOverride = false; });
    wire = slotWirePso();
    ASSERT_NE(resources.Get(wire), nullptr);
    EXPECT_EQ(resources.Get(wire)->GetDesc().rasterizer, r::RasterizerMode::WIREFRAME);
    resources.Lifetime().Reset();
    wire = slotWirePso();
    ASSERT_NE(resources.Get(wire), nullptr);
    EXPECT_EQ(resources.Get(wire)->GetDesc().rasterizer, r::RasterizerMode::WIREFRAME);
}

/// @brief Failed batch keeps every old shader and version.
TEST_F(ShaderReloadTest, FailedBatchKeepsEveryOldShaderAndVersion)
{
    ReloadRenderer backend;
    r::ResourceManager resources(backend);
    const auto first = resources.Shaders().Load("first.hlsl");
    const auto second = resources.Shaders().Load("second.hlsl");
    const auto version = resources.Shaders().Version();
    backend.shaderSize = 32;
    backend.failAt = backend.shaderCreates + 2;

    EXPECT_FALSE(resources.Shaders().ReloadAll());

    ASSERT_NE(resources.Get(first), nullptr);
    ASSERT_NE(resources.Get(second), nullptr);
    EXPECT_EQ(resources.Get(first)->GetDescriptor().cbufferSize, 16u);
    EXPECT_EQ(resources.Get(second)->GetDescriptor().cbufferSize, 16u);
    EXPECT_EQ(resources.Shaders().Version(), version);
    EXPECT_EQ(backend.prepareCalls, 0);
}

/// @brief Successful batch synchronizes before replacing and keeps handles.
TEST_F(ShaderReloadTest, SuccessfulBatchSynchronizesBeforeReplacingAndKeepsHandles)
{
    ReloadRenderer backend;
    r::ResourceManager resources(backend);
    const auto first = resources.Shaders().Load("first.hlsl");
    const auto second = resources.Shaders().Load("second.hlsl");
    const auto version = resources.Shaders().Version();
    backend.shaderSize = 32;
    backend.beforeReplace = [&] {
        EXPECT_EQ(resources.Get(first)->GetDescriptor().cbufferSize, 16u);
        EXPECT_EQ(resources.Get(second)->GetDescriptor().cbufferSize, 16u);
    };

    ASSERT_TRUE(resources.Shaders().ReloadAll());

    EXPECT_EQ(backend.prepareCalls, 1);
    EXPECT_EQ(resources.Shaders().Load("first.hlsl"), first);
    EXPECT_EQ(resources.Get(first)->GetDescriptor().cbufferSize, 32u);
    EXPECT_EQ(resources.Get(second)->GetDescriptor().cbufferSize, 32u);
    EXPECT_EQ(resources.Shaders().Version(), version + 1);
}

/// @brief Renderer rejection keeps previous state.
TEST_F(ShaderReloadTest, RendererRejectionKeepsPreviousState)
{
    ReloadRenderer backend;
    r::ResourceManager resources(backend);
    const auto shader = resources.Shaders().Load("first.hlsl");
    const auto version = resources.Shaders().Version();
    backend.shaderSize = 32;
    backend.allowReload = false;

    EXPECT_FALSE(resources.Shaders().ReloadAll());
    EXPECT_EQ(resources.Shaders().Reload("first.hlsl"), shader);

    EXPECT_EQ(resources.Get(shader)->GetDescriptor().cbufferSize, 16u);
    EXPECT_EQ(resources.Shaders().Version(), version);
}

/// @brief Single reload normalizes path separators.
TEST_F(ShaderReloadTest, SingleReloadNormalizesPathSeparators)
{
    ReloadRenderer backend;
    r::ResourceManager resources(backend);
    const auto shader = resources.Shaders().Load("UI/Text.hlsl");
    backend.shaderSize = 32;

    EXPECT_EQ(resources.Shaders().Reload("UI\\Text.hlsl"), shader);

    EXPECT_EQ(backend.prepareCalls, 1);
    EXPECT_EQ(resources.Get(shader)->GetDescriptor().cbufferSize, 32u);
}

/// @brief Released shader is loaded with a new generation and stale release keeps current cache.
TEST_F(ShaderReloadTest, ReleasedShaderIsLoadedWithANewGenerationAndStaleReleaseKeepsCurrentCache)
{
    ReloadRenderer backend;
    r::ResourceManager resources(backend);
    const auto released = resources.Shaders().Load("UI/Text.hlsl");
    const auto other = resources.Shaders().Load("other.hlsl");
    resources.Release(released);
    EXPECT_EQ(resources.Get(released), nullptr);

    const auto reusedSlot = resources.Shaders().Load("reused.hlsl");
    ASSERT_NE(resources.Get(reusedSlot), nullptr);
    EXPECT_EQ(reusedSlot.id, released.id);
    EXPECT_NE(reusedSlot.gen, released.gen);
    const auto current = resources.Shaders().Load("UI\\Text.hlsl");
    ASSERT_NE(resources.Get(current), nullptr);
    EXPECT_NE(current, released);
    EXPECT_NE(current, reusedSlot);
    EXPECT_EQ(resources.Shaders().Load("UI/Text.hlsl"), current);
    EXPECT_EQ(backend.shaderCreates, 4);

    resources.Release(released);
    EXPECT_EQ(resources.Shaders().Load("UI\\Text.hlsl"), current);
    EXPECT_EQ(resources.Shaders().Load("reused.hlsl"), reusedSlot);
    EXPECT_EQ(resources.Shaders().Load("other.hlsl"), other);
    EXPECT_EQ(backend.shaderCreates, 4);
    EXPECT_EQ(backend.prepareCalls, 0);
}

/// @brief Released shader is excluded from batch reload and single reload creates a live handle.
TEST_F(ShaderReloadTest, ReleasedShaderIsExcludedFromBatchReloadAndSingleReloadCreatesALiveHandle)
{
    ReloadRenderer backend;
    r::ResourceManager resources(backend);
    const auto released = resources.Shaders().Load("UI/Text.hlsl");
    const auto other = resources.Shaders().Load("other.hlsl");
    const auto version = resources.Shaders().Version();
    resources.Release(released);
    backend.shaderSize = 32;

    ASSERT_TRUE(resources.Shaders().ReloadAll());
    EXPECT_EQ(backend.shaderCreates, 3);
    EXPECT_EQ(backend.prepareCalls, 1);
    EXPECT_EQ(resources.Get(released), nullptr);
    ASSERT_NE(resources.Get(other), nullptr);
    EXPECT_EQ(resources.Get(other)->GetDescriptor().cbufferSize, 32u);
    EXPECT_EQ(resources.Shaders().Load("other.hlsl"), other);
    EXPECT_EQ(resources.Shaders().Version(), version + 1);

    const auto current = resources.Shaders().Reload("UI\\Text.hlsl");
    ASSERT_NE(resources.Get(current), nullptr);
    EXPECT_NE(current, released);
    EXPECT_EQ(resources.Get(current)->GetDescriptor().cbufferSize, 32u);
    EXPECT_EQ(resources.Shaders().Load("UI/Text.hlsl"), current);
    EXPECT_EQ(backend.shaderCreates, 4);
    EXPECT_EQ(backend.prepareCalls, 1);
    EXPECT_EQ(resources.Shaders().Version(), version + 1);
}

/// @brief Material grows GPU buffer after CPU layout has already changed.
TEST_F(ShaderReloadTest, MaterialGrowsGpuBufferAfterCpuLayoutHasAlreadyChanged)
{
    ReloadRenderer backend;
    r::ResourceManager resources(backend);
    r::Material material;
    r::ShaderDescriptor descriptor;
    descriptor.cbufferSize = 16;
    material.paramData.resize(16);
    material.Upload(resources, descriptor);
    const auto initial = material.paramsBuffer;
    material.Upload(resources, descriptor);
    EXPECT_EQ(material.paramsBuffer, initial);
    material.Init(resources, 32);
    EXPECT_EQ(material.paramsBuffer, initial);
    EXPECT_EQ(material.paramData.size(), 32u);

    descriptor.cbufferSize = 512;
    material.paramData.resize(512);
    material.Upload(resources, descriptor);

    ASSERT_NE(resources.Get(material.paramsBuffer), nullptr);
    EXPECT_GE(resources.Get(material.paramsBuffer)->GetSize(), 512u);
    EXPECT_EQ(resources.Get(initial), nullptr);
}


class MaterialScriptIntegrationTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        Fixture::SetUp();
        m_backend.shaderVars = {
            {"mode", 0, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Int},
            {"mask", 4, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::UInt},
            {"enabled", 8, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Bool},
            {"uv", 16, 8, 1, 2, r::ShaderVarClass::Vector, r::ShaderVarType::Float},
            {"matrix", 32, 64, 4, 4, r::ShaderVarClass::Matrix, r::ShaderVarType::Float}
        };
        m_backend.shaderSize = 96;
        m_resources = std::make_unique<r::ResourceManager>(m_backend);
        m_scene.SetResourceManager(m_resources.get());
        asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
        asset::MaterialAssetAuthoring material;
        material.shaderPath = "typed.hlsl";
        const auto path = m_temp.File("typed.mat").generic_string();
        ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, material));
        auto& object = m_scene.CreateGameObject("Typed material");
        m_material = &object.AddComponent<scene::MaterialComponent>();
        m_material->SetMaterialPath(path);
        m_script.SetContext(&m_scene, &object);
        m_proxy.script = &m_script;
    }
    void TearDown() override
    {
        asset::AssetManager::UnloadAll();
        m_resources.reset();
        Fixture::TearDown();
    }
    testkit::TempDir m_temp{"material-script"};
    ReloadRenderer m_backend;
    std::unique_ptr<r::ResourceManager> m_resources;
    scene::Scene m_scene;
    scene::Script m_script;
    scene::ScriptMaterialProxy m_proxy;
    scene::MaterialComponent* m_material = nullptr;
};

/// @brief Missing and unassigned materials use embedded fallback without changing references.
TEST_F(MaterialScriptIntegrationTest, MissingAndUnassignedMaterialsUseEmbeddedFallbackWithoutChangingReferences)
{
    const auto fallback = m_resources->Shaders().GetErrorMaterial(false);
    ASSERT_NE(fallback, nullptr);
    EXPECT_EQ(fallback->shaderPath, r::ERROR_SURFACE_SHADER);
    EXPECT_TRUE(fallback->textures.empty());
    EXPECT_FALSE(fallback->paramsBuffer.IsValid());
    for (const std::string path : {std::string{}, m_temp.File("missing.mat").generic_string()}) {
        m_material->SetMaterialPath(path);
        EditMaterialAuthoring(*m_material, [&](auto& values) { values.paramOverrides["albedo"] = {0, 0, 0, 0}; });
        EXPECT_EQ(SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr), fallback);
        EXPECT_EQ(m_material->GetMaterialPath(), path);
        EXPECT_FALSE(m_material->GetMaterialAsset().IsValid());
        EXPECT_EQ(m_material->Authoring().paramOverrides.at("albedo").at(3), 0);
    }
    m_material->enabled = false;
    EXPECT_EQ(SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr), nullptr);
    m_material->enabled = true;
    m_material->visible = false;
    EXPECT_EQ(SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr), nullptr);
}

/// @brief Malformed material recovers after reimport and empty shader uses fallback.
TEST_F(MaterialScriptIntegrationTest, MalformedMaterialRecoversAfterReimportAndEmptyShaderUsesFallback)
{
    const auto path = m_temp.File("broken.mat").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(path, "[params\n"));
    m_material->SetMaterialPath(path);
    EXPECT_EQ(SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr), m_resources->Shaders().GetErrorMaterial(false));
    asset::MaterialAssetAuthoring authored;
    authored.shaderPath = "repaired.hlsl";
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, authored));
    asset::AssetManager::FlushFailed();
    const auto* repaired = SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr);
    ASSERT_NE(repaired, nullptr);
    EXPECT_EQ(repaired->shaderPath, "repaired.hlsl");
    authored.shaderPath.clear();
    const auto emptyPath = m_temp.File("empty.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(emptyPath, authored));
    m_material->SetMaterialPath(emptyPath);
    EXPECT_EQ(SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr), m_resources->Shaders().GetErrorMaterial(false));
}

/// @brief Missing component is visible without adding it to the scene.
TEST_F(MaterialScriptIntegrationTest, MissingComponentIsVisibleWithoutAddingItToTheScene)
{
    auto& go = m_scene.CreateGameObject("No material component");
    r::Mesh mesh;
    scene::MeshRenderer meshRenderer;
    meshRenderer.mesh = &mesh;
    go.AddComponent<scene::MeshRenderer>(meshRenderer);
    r::Camera camera;
    r::RenderSettings settings;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    PrepareViewInputsInRenderOrder(context);
    ASSERT_EQ(context.renderInputs->Objects().size(), 1u);
    ASSERT_EQ(context.renderInputs->items.size(), 1u);
    EXPECT_TRUE(context.renderInputs->Objects()[0].colorEligible);
    EXPECT_TRUE(context.renderInputs->items[0].material.valid);
    EXPECT_EQ(m_resources->Get(context.renderInputs->items[0].material.shader)->GetPath(), r::ERROR_SURFACE_SHADER);
    EXPECT_EQ(go.GetComponent<scene::MaterialComponent>(), nullptr);
}

/// @brief Wrong mesh type or render path uses error material.
TEST_F(MaterialScriptIntegrationTest, WrongMeshTypeOrRenderPathUsesErrorMaterial)
{
    ASSERT_TRUE(m_material->SyncMaterialAsset());
    auto* authored = asset::AssetManager::Get<asset::MaterialAsset>(m_material->GetMaterialAsset());
    ASSERT_NE(authored, nullptr);
    EditMaterialAuthoring(*authored, [&](auto& values) { values.meshType = asset::MeshType::Skinned; });
    EXPECT_EQ(SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr), m_resources->Shaders().GetErrorMaterial(false));
    EditMaterialAuthoring(*authored, [&](auto& values) { values.meshType = asset::MeshType::Any; });
    for (const auto path : {asset::RenderPath::UI, asset::RenderPath::Decal, asset::RenderPath::Particle,
                           asset::RenderPath::PostProcess, asset::RenderPath::Trail}) {
        EditMaterialAuthoring(*authored, [&](auto& values) { values.renderPath = path; });
        EXPECT_EQ(SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr), m_resources->Shaders().GetErrorMaterial(false));
    }
}

/// @brief Constant buffer failure uses error shader without requiring a constant buffer.
TEST_F(MaterialScriptIntegrationTest, ConstantBufferFailureUsesErrorShaderWithoutRequiringAConstantBuffer)
{
    m_backend.failConstantBuffers = true;
    const auto* fallback = SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr);
    ASSERT_NE(fallback, nullptr);
    EXPECT_EQ(fallback->shaderPath, r::ERROR_SURFACE_SHADER);
    EXPECT_FALSE(fallback->paramsBuffer.IsValid());
    m_backend.failConstantBuffers = false;
    const auto* repaired = SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr);
    ASSERT_NE(repaired, nullptr);
    EXPECT_EQ(repaired->shaderPath, "typed.hlsl");
}

/// @brief Failed shader recovers with the same material reference.
TEST_F(MaterialScriptIntegrationTest, FailedShaderRecoversWithTheSameMaterialReference)
{
    m_backend.failedShaderPath = "typed.hlsl";
    const auto reference = m_material->GetMaterialPath();
    EXPECT_EQ(SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr), m_resources->Shaders().GetErrorMaterial(false));
    EXPECT_EQ(m_material->GetMaterialPath(), reference);
    m_backend.failedShaderPath.clear();
    const auto* repaired = SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, false, 0.0f, nullptr);
    ASSERT_NE(repaired, nullptr);
    EXPECT_EQ(repaired->shaderPath, "typed.hlsl");
    EXPECT_NE(m_resources->Get(repaired->paramsBuffer), nullptr);
}

/// @brief Broken primary slot does not hide other submeshes or carry invisible overrides.
TEST_F(MaterialScriptIntegrationTest, BrokenPrimarySlotDoesNotHideOtherSubmeshesOrCarryInvisibleOverrides)
{
    asset::Model model;
    for (uint32_t i = 0; i < 2; ++i) {
        auto mesh = std::make_unique<r::Mesh>();
        mesh->vertexBuffer = {10 + i, 1};
        mesh->indexBuffer = {20 + i, 1};
        model.meshes.push_back(std::move(mesh));
    }
    auto& go = m_scene.CreateGameObject("Two slots");
    scene::SkinnedMeshRenderer meshRenderer;
    meshRenderer.model = &model;
    go.AddComponent<scene::SkinnedMeshRenderer>(meshRenderer);
    auto& slots = go.AddComponent<scene::MaterialComponent>();
    slots.SetMaterialPath(m_temp.File("missing-primary.mat").generic_string());
    slots.ResizeSlots(2);
    slots.RawSlotAt(1).SetMaterialPath(m_material->GetMaterialPath());
    EditMaterialAuthoring(slots, [&](auto& values) { values.paramOverrides["albedo"] = {0, 0, 0, 0}; });
    EditMaterialAuthoring(slots, [&](auto& values) { values.hasBlendModeOverride = true; });
    EditMaterialAuthoring(slots, [&](auto& values) { values.blendModeOverride = r::BlendMode::ALPHA_BLEND; });
    EditMaterialAuthoring(slots, [&](auto& values) { values.hasRenderQueueOverride = true; });
    EditMaterialAuthoring(slots, [&](auto& values) { values.renderQueueOverride = 5000; });
    r::Camera camera;
    r::RenderSettings settings;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    PrepareViewInputsInRenderOrder(context);
    ASSERT_EQ(context.renderInputs->Objects().size(), 1u);
    EXPECT_TRUE(context.renderInputs->Objects()[0].colorEligible);
    ASSERT_EQ(context.renderInputs->items.size(), 2u);
    const auto& first = context.renderInputs->items[0].material;
    const auto& second = context.renderInputs->items[1].material;
    EXPECT_TRUE(first.valid && second.valid);
    ASSERT_NE(m_resources->Get(first.shader), nullptr);
    EXPECT_EQ(m_resources->Get(first.shader)->GetPath(), r::ERROR_SKINNED_SHADER);
    EXPECT_EQ(first.capabilities.blend, r::BlendMode::OPAQUE_BLEND);
    EXPECT_EQ(first.renderQueue, r::RenderQueue::GEOMETRY);
    EXPECT_TRUE(first.doubleSided);
    float color[4]{};
    std::memcpy(color, first.gbufferParams.data(), sizeof(color));
    EXPECT_FLOAT_EQ(color[0], 1);
    EXPECT_FLOAT_EQ(color[1], 0);
    EXPECT_FLOAT_EQ(color[2], 1);
    EXPECT_FLOAT_EQ(color[3], 1);
    EXPECT_EQ(m_resources->Get(second.shader)->GetPath(), "typed.hlsl");
    slots.RawSlotAt(1).visible = false;
    PrepareViewInputsInRenderOrder(context);
    EXPECT_FALSE(context.renderInputs->items[1].visible);
    slots.enabled = false;
    PrepareViewInputsInRenderOrder(context);
    EXPECT_FALSE(context.renderInputs->Objects()[0].colorEligible);
}

/// @brief Surface material on skinned mesh uses embedded skinned shader.
TEST_F(MaterialScriptIntegrationTest, SurfaceMaterialOnSkinnedMeshUsesEmbeddedSkinnedShader)
{
    ASSERT_TRUE(m_material->SyncMaterialAsset());
    auto* authored = asset::AssetManager::Get<asset::MaterialAsset>(m_material->GetMaterialAsset());
    ASSERT_NE(authored, nullptr);
    EditMaterialAuthoring(*authored, [&](auto& values) { values.meshType = asset::MeshType::Surface; });
    const auto* material = SyncThenPrepareMaterialSlot(*m_material, 0, *m_resources, true, 0.0f, nullptr);
    ASSERT_NE(material, nullptr);
    EXPECT_EQ(material->shaderPath, r::ERROR_SKINNED_SHADER);
    EXPECT_TRUE(m_resources->Shaders().GetCapabilities(material->shader).SupportsSkinning());
    EXPECT_FALSE(m_resources->Shaders().GetCapabilities(material->shader).SupportsGBuffer());
}

/// @brief Embedded materials are independent per manager and recreated after reset.
TEST_F(MaterialScriptIntegrationTest, EmbeddedMaterialsAreIndependentPerManagerAndRecreatedAfterReset)
{
    auto* first = m_resources->Shaders().GetErrorMaterial(false);
    const auto previous = first->shader;
    EXPECT_EQ(m_resources->Shaders().GetErrorMaterial(false), first);
    EXPECT_NE(m_resources->Shaders().GetErrorMaterial(true), first);
    m_resources->Lifetime().Reset();
    EXPECT_EQ(m_resources->Get(previous), nullptr);
    auto* restored = m_resources->Shaders().GetErrorMaterial(false);
    ASSERT_NE(restored, nullptr);
    EXPECT_NE(m_resources->Get(restored->shader), nullptr);
    ReloadRenderer otherBackend;
    r::ResourceManager other(otherBackend);
    EXPECT_NE(other.Shaders().GetErrorMaterial(false), restored);
}

/// @brief Missing particle material clears previous shader tint and auxiliary textures.
TEST_F(MaterialScriptIntegrationTest, MissingParticleMaterialClearsPreviousShaderTintAndAuxiliaryTextures)
{
    auto& emitter = m_scene.CreateGameObject("Particle").AddComponent<scene::ParticleEmitter>();
    emitter.settings.materialPath = m_temp.File("missing-particle.mat").generic_string();
    emitter.settings.emitRate = 0;
    emitter.settings.culling.cullingEnabled = false;
    emitter.runtime.customShader = m_resources->Shaders().Load("old-particle.hlsl");
    emitter.runtime.loadedShaderPath = "old-particle.hlsl";
    emitter.runtime.materialParamsCB = m_resources->Buffers().CreateConstant(16);
    emitter.runtime.materialTint = {0, 0, 0, 0};
    emitter.runtime.sixWayAlbedoColorTexture = {4, 1};
    emitter.runtime.sixWayEmissionColorTexture = {5, 1};
    emitter.runtime.loadedSixWayAlbedoColorTexturePath = "old-color.png";
    emitter.runtime.loadedSixWayEmissionColorTexturePath = "old-emission.png";
    r::Camera camera;
    r::RenderSettings settings;
    auto& particles = renderer_test::AcquireEmptyOwner<r::ParticleResources>(*m_resources);
    particles.particleShader = m_resources->Shaders().Load("Particle.hlsl");
    particles.particleIB = {1, 1};
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    renderer::RenderPassOutputs outputs;
    r::EffectRenderInputs output;
    // 本番と同じく、描画前の同期段で .mat を取り込んでから抽出する。
    scene::SyncRenderSceneState(context.scene, context.debugView);
    scene::CollectParticleInputs(context, outputs, output);
    EXPECT_FALSE(emitter.runtime.customShader.IsValid());
    EXPECT_TRUE(emitter.runtime.loadedShaderPath.empty());
    EXPECT_FALSE(emitter.runtime.materialParamsCB.IsValid());
    EXPECT_VEC4_NEAR(emitter.runtime.materialTint, (math::Vector4{1, 1, 1, 1}), 0.0f);
    EXPECT_FALSE(emitter.runtime.sixWayAlbedoColorTexture.IsValid());
    EXPECT_FALSE(emitter.runtime.sixWayEmissionColorTexture.IsValid());
    EXPECT_TRUE(emitter.runtime.loadedSixWayAlbedoColorTexturePath.empty());
    EXPECT_TRUE(emitter.runtime.loadedSixWayEmissionColorTexturePath.empty());
}

/// @brief Particle shader retries failed load with an unchanged path.
TEST_F(MaterialScriptIntegrationTest, ParticleShaderRetriesFailedLoadWithAnUnchangedPath)
{
    asset::MaterialAssetAuthoring authored;
    authored.shaderPath = "custom-particle.hlsl";
    authored.renderPath = asset::RenderPath::Particle;
    const auto path = m_temp.File("particle.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, authored));
    auto& emitter = m_scene.CreateGameObject("Particle").AddComponent<scene::ParticleEmitter>();
    emitter.settings.materialPath = path;
    emitter.settings.emitRate = 0;
    emitter.settings.culling.cullingEnabled = false;
    r::Camera camera;
    r::RenderSettings settings;
    auto& particles = renderer_test::AcquireEmptyOwner<r::ParticleResources>(*m_resources);
    particles.particleShader = m_resources->Shaders().Load("Particle.hlsl");
    particles.particleIB = {1, 1};
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    renderer::RenderPassOutputs outputs;
    r::EffectRenderInputs output;
    m_backend.failedShaderPath = authored.shaderPath;
    scene::CollectParticleInputs(context, outputs, output);
    EXPECT_FALSE(emitter.runtime.customShader.IsValid());
    m_backend.failedShaderPath.clear();
    scene::CollectParticleInputs(context, outputs, output);
    EXPECT_NE(m_resources->Get(emitter.runtime.customShader), nullptr);
    EXPECT_EQ(emitter.runtime.loadedShaderPath, authored.shaderPath);
}

/// @brief Typed setters and getters match uploaded values.
TEST_F(MaterialScriptIntegrationTest, TypedSettersAndGettersMatchUploadedValues)
{
    const auto instance = m_proxy.Instance();
    const scene::MaterialPropertyId mode("mode"), mask("mask"), enabled("enabled"), uv("uv"), matrix("matrix");
    ASSERT_TRUE(instance.SetInt(mode, -16777217));
    ASSERT_TRUE(instance.SetUInt(mask, UINT32_MAX));
    ASSERT_TRUE(instance.SetBool(enabled, true));
    ASSERT_TRUE(instance.SetVector2(uv, {2, 3}));
    auto transform = math::Matrix4::Identity();
    transform.m[0][3] = 7;
    ASSERT_TRUE(instance.SetMatrix(matrix, transform));
    int signedValue = 0;
    uint32_t unsignedValue = 0;
    ASSERT_TRUE(instance.TryGetInt(mode, signedValue));
    ASSERT_TRUE(instance.TryGetUInt(mask, unsignedValue));
    EXPECT_EQ(signedValue, -16777217);
    EXPECT_EQ(unsignedValue, UINT32_MAX);
    EXPECT_FALSE(instance.SetInt(mask, -1));
    EXPECT_FALSE(instance.SetFloat(mode, 3));
    EXPECT_FALSE(instance.SetVector4(matrix, {1, 2, 3, 4}));
    renderer::ShaderDescriptor descriptor;
    descriptor.vars = m_backend.shaderVars;
    std::vector<uint8_t> bytes(96);
    asset::ApplyMaterialParamOverrides(m_material->Authoring().paramOverrides, descriptor, bytes);
    asset::ApplyMaterialIntegerOverrides(m_material->Authoring().integerParamOverrides, descriptor, bytes);
    int32_t uploadedMode = 0;
    uint32_t uploadedMask = 0;
    float uploadedTranslation = 0;
    std::memcpy(&uploadedMode, bytes.data(), 4);
    std::memcpy(&uploadedMask, bytes.data() + 4, 4);
    std::memcpy(&uploadedTranslation, bytes.data() + 80, 4);
    EXPECT_EQ(uploadedMode, -16777217);
    EXPECT_EQ(uploadedMask, UINT32_MAX);
    EXPECT_FLOAT_EQ(uploadedTranslation, 7);
    ASSERT_TRUE(instance.ClearOverride(mode));
    EXPECT_FALSE(m_material->Authoring().integerParamOverrides.contains("mode"));
    ASSERT_TRUE(instance.ClearAllOverrides());
    EXPECT_TRUE(m_material->Authoring().integerParamOverrides.empty());
    EXPECT_TRUE(m_material->Authoring().paramOverrides.empty());
}

/// @brief Legacy fiber property names read write and clear the same runtime value.
TEST_F(MaterialScriptIntegrationTest, LegacyFiberPropertyNamesReadWriteAndClearTheSameRuntimeValue)
{
    bool reload = false;
    for (const char* shaderName : {"grassShading", "planarShading"}) {
        SCOPED_TRACE(shaderName);
        m_backend.shaderVars = {{shaderName, 0, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float}};
        m_backend.shaderSize = 4;
        if (reload) {
            ASSERT_TRUE(m_resources->Shaders().Reload("typed.hlsl"));
        }
        const auto instance = m_proxy.Instance();
        const scene::MaterialPropertyId legacy("grassShading"), canonical("planarShading");
        EXPECT_TRUE(instance.HasProperty(legacy));
        EXPECT_TRUE(instance.HasProperty(canonical));
        EditMaterialAuthoring(*m_material, [&](auto& values) { values.paramOverrides["grassShading"] = {0.9f}; });
        float value = 0;
        ASSERT_TRUE(instance.TryGetFloat(canonical, value));
        EXPECT_FLOAT_EQ(value, 0.9f);
        ASSERT_TRUE(instance.SetFloat(legacy, 0.7f));
        ASSERT_TRUE(instance.TryGetFloat(canonical, value));
        EXPECT_FLOAT_EQ(value, 0.7f);
        ASSERT_TRUE(instance.SetFloat(canonical, 0.2f));
        ASSERT_TRUE(instance.TryGetFloat(legacy, value));
        EXPECT_FLOAT_EQ(value, 0.2f);
        r::ShaderDescriptor descriptor;
        descriptor.vars = m_backend.shaderVars;
        std::vector<uint8_t> bytes(4);
        asset::ApplyMaterialParamOverrides(m_material->Authoring().paramOverrides, descriptor, bytes);
        std::memcpy(&value, bytes.data(), 4);
        EXPECT_FLOAT_EQ(value, 0.2f);
        ASSERT_TRUE(instance.ClearOverride(legacy));
        EXPECT_FALSE(instance.TryGetFloat(canonical, value));
        reload = true;
    }
}

/// @brief Shader reload invalidates previously valid property types.
TEST_F(MaterialScriptIntegrationTest, ShaderReloadInvalidatesPreviouslyValidPropertyTypes)
{
    const auto instance = m_proxy.Instance();
    const scene::MaterialPropertyId mode("mode");
    ASSERT_TRUE(instance.SetInt(mode, 1));
    m_backend.shaderVars[0].varType = r::ShaderVarType::Float;
    ASSERT_TRUE(m_resources->Shaders().Reload("typed.hlsl"));
    EXPECT_FALSE(instance.SetInt(mode, 2));
    EXPECT_TRUE(instance.SetFloat(mode, 2));
    EXPECT_FALSE(m_material->Authoring().integerParamOverrides.contains("mode"));
}

/// @brief Explicit capability normalizes different 96 byte constant layouts.
TEST_F(MaterialScriptIntegrationTest, ExplicitCapabilityNormalizesDifferent96ByteConstantLayouts)
{
    const auto shaderPath = m_temp.File("RenamedSurface.hlsl").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(shaderPath, "float4 PSMain() : SV_Target { return 1; }\n"));
    ASSERT_TRUE(util::file_io::WriteText(shaderPath + ".meta", "[shader]\n" + std::string(kSurfaceShaderDeclaration)));
    m_backend.shaderSize = 96;
    m_backend.shaderVars = {
        {"albedo", 32, 16, 1, 4, r::ShaderVarClass::Vector, r::ShaderVarType::Float},
        {"metallic", 0, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float},
        {"roughness", 4, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float},
        {"uvTiling", 8, 8, 1, 2, r::ShaderVarClass::Vector, r::ShaderVarType::Float},
        {"uvOffset", 16, 8, 1, 2, r::ShaderVarClass::Vector, r::ShaderVarType::Float},
        {"alphaCutoff", 24, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float}
    };
    asset::MaterialAssetAuthoring authored;
    authored.shaderPath = shaderPath;
    authored.params["albedo"] = {0.1f, 0.2f, 0.3f, 1.0f};
    authored.params["metallic"] = {0.25f};
    authored.params["roughness"] = {0.6f};
    authored.params["uvTiling"] = {2.0f, 3.0f};
    authored.params["uvOffset"] = {0.4f, 0.5f};
    authored.params["alphaCutoff"] = {0.7f};
    const auto path = m_temp.File("renamed.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, authored));
    auto& object = m_scene.CreateGameObject("Surface");
    r::Mesh mesh;
    scene::MeshRenderer meshRenderer;
    meshRenderer.mesh = &mesh;
    object.AddComponent<scene::MeshRenderer>(meshRenderer);
    object.AddComponent<scene::MaterialComponent>().SetMaterialPath(path);
    r::Camera camera;
    r::RenderSettings settings;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});

    PrepareViewInputsInRenderOrder(context);

    ASSERT_NE(context.renderInputs, nullptr);
    ASSERT_EQ(context.renderInputs->items.size(), 1u);
    const auto& material = context.renderInputs->items.front().material;
    EXPECT_TRUE(material.shaderCapabilities.SupportsGBuffer());
    EXPECT_TRUE(material.capabilities.gbufferEquivalentShader);
    EXPECT_FALSE(material.directGBufferParams);
    const auto value = [&](std::size_t offset) {
        float result = 0;
        std::memcpy(&result, material.gbufferParams.data() + offset, sizeof(result));
        return result;
    };
    EXPECT_FLOAT_EQ(value(0), 0.1f);
    EXPECT_FLOAT_EQ(value(12), 1.0f);
    EXPECT_FLOAT_EQ(value(16), 0.25f);
    EXPECT_FLOAT_EQ(value(20), 0.6f);
    EXPECT_FLOAT_EQ(value(48), 2.0f);
    EXPECT_FLOAT_EQ(value(52), 3.0f);
    EXPECT_FLOAT_EQ(value(56), 0.4f);
    EXPECT_FLOAT_EQ(value(60), 0.5f);
    EXPECT_FLOAT_EQ(value(64), 0.7f);
}

/// @brief Extracts rough solid and smooth thin runtime values while rejecting rough thin and alpha overrides.
TEST_F(MaterialScriptIntegrationTest, ExtractsRoughSolidAndSmoothThinRuntimeValuesWhileRejectingRoughThinAndAlphaOverrides)
{
    m_backend.shaderVars = StandardPbrVariables();
    asset::MaterialAssetAuthoring glass;
    glass.shaderPath = m_temp.File("GlassSurface.hlsl").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(glass.shaderPath, "float4 PSMain() : SV_Target { return 1; }\n"));
    ASSERT_TRUE(util::file_io::WriteText(glass.shaderPath + ".meta", "[shader]\n" + std::string(kSurfaceShaderDeclaration)));
    glass.params["albedo"] = {1, 1, 1, 1};
    glass.params["metallic"] = {0};
    glass.params["roughness"] = {0};
    glass.params["alphaCutoff"] = {0.5f};
    glass.dielectric.transmission = 1;
    glass.dielectric.ior = 1.6f;
    glass.dielectric.attenuationColor = {0.25f, 0.5f, 1};
    glass.dielectric.attenuationDistance = 2;
    const auto path = m_temp.File("glass.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, glass));
    auto& object = m_scene.CreateGameObject("Glass");
    renderer::Mesh mesh;
    scene::MeshRenderer meshRenderer;
    meshRenderer.mesh = &mesh;
    object.AddComponent<scene::MeshRenderer>(meshRenderer);
    auto& slot = object.AddComponent<scene::MaterialComponent>();
    slot.SetMaterialPath(path);
    renderer::Camera camera;
    renderer::RenderSettings settings;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    settings.modeRequest.mode = renderer::RenderMode::PATH_TRACING;
    PrepareViewInputsInRenderOrder(context);
    ASSERT_NE(context.renderInputs, nullptr);
    ASSERT_EQ(context.renderInputs->items.size(), 1u);
    EXPECT_FLOAT_EQ(renderer::RayMaterialOf(context.renderInputs->items[0].material).surface.dielectric.transmission, 0);
    context.experimentalFeaturesEnabled = true;
    PrepareViewInputsInRenderOrder(context);
    ASSERT_NE(context.renderInputs, nullptr);
    ASSERT_EQ(context.renderInputs->items.size(), 1u);
    const auto first = renderer::RayMaterialOf(context.renderInputs->items[0].material).surface;
    EXPECT_EQ(first.dielectric, glass.dielectric);
    EXPECT_TRUE(first.solidDielectricSupported);
    EXPECT_FALSE(first.standardSurfaceSupported);
    ASSERT_NE(slot.material, nullptr);
    EXPECT_EQ(slot.material->dielectric, glass.dielectric);
    auto* shared = asset::AssetManager::Get<asset::MaterialAsset>(slot.GetMaterialAsset());
    ASSERT_NE(shared, nullptr);
    EditMaterialAuthoring(*shared, [&](auto& values) { values.dielectric.ior = 1.7f; });
    PrepareViewInputsInRenderOrder(context);
    const auto edited = renderer::RayMaterialOf(context.renderInputs->items[0].material).surface;
    EXPECT_FLOAT_EQ(edited.dielectric.ior, 1.7f);
    EXPECT_NE(first, edited);
    EditMaterialAuthoring(slot, [&](auto& values) { values.paramOverrides["roughness"] = {0.1f}; });
    PrepareViewInputsInRenderOrder(context);
    EXPECT_TRUE(renderer::RayMaterialOf(context.renderInputs->items[0].material).surface.solidDielectricSupported);
    EXPECT_FLOAT_EQ(renderer::RayMaterialOf(context.renderInputs->items[0].material).surface.roughness, 0.1f);
    EditMaterialAuthoring(*shared, [&](auto& values) { values.dielectric.thinWalled = true; });
    EditMaterialAuthoring(*shared, [&](auto& values) { values.dielectric.attenuationColor = {1, 1, 1}; });
    PrepareViewInputsInRenderOrder(context);
    EXPECT_EQ(renderer::RayMaterialOf(context.renderInputs->items[0].material).surface.issue,
        renderer::SurfaceMaterialIssue::SOLID_DIELECTRIC_UNSUPPORTED);
    EditMaterialAuthoring(slot, [&](auto& values) { values.paramOverrides.erase("roughness"); });
    PrepareViewInputsInRenderOrder(context);
    EXPECT_TRUE(renderer::RayMaterialOf(context.renderInputs->items[0].material).surface.solidDielectricSupported);
    EXPECT_TRUE(renderer::RayMaterialOf(context.renderInputs->items[0].material).surface.dielectric.thinWalled);
    EditMaterialAuthoring(*shared, [&](auto& values) { values.dielectric.thinWalled = false; });
    EditMaterialAuthoring(slot, [&](auto& values) { values.paramOverrides["albedo"] = {1, 1, 1, 0.75f}; });
    PrepareViewInputsInRenderOrder(context);
    EXPECT_FALSE(renderer::RayMaterialOf(context.renderInputs->items[0].material).surface.solidDielectricSupported);
    EXPECT_FLOAT_EQ(renderer::RayMaterialOf(context.renderInputs->items[0].material).surface.dielectric.transmission, 1);
    EditMaterialAuthoring(slot, [&](auto& values) { values.paramOverrides.erase("albedo"); });
    EditMaterialAuthoring(slot, [&](auto& values) { values.hasBlendModeOverride = true; });
    EditMaterialAuthoring(slot, [&](auto& values) { values.blendModeOverride = renderer::BlendMode::ALPHA_BLEND; });
    PrepareViewInputsInRenderOrder(context);
    EXPECT_NE(renderer::RayMaterialOf(context.renderInputs->items[0].material).capabilities.opacity, renderer::RayOpacity::OPAQUE_SURFACE);
}

class MaterialExtractionSharingTest : public ShaderCapabilityReloadTest {
protected:
    void SetUp() override
    {
        ShaderCapabilityReloadTest::SetUp();
        ASSERT_TRUE(WriteShader("Shared.hlsl", kSurfaceShaderDeclaration));
        m_backend.shaderSize = 96;
        m_backend.shaderVars = StandardPbrVariables();
        m_backend.shaderVars.push_back({"flags", 88, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::UInt});
        m_backend.allowGeometry = true;
        m_resources = std::make_unique<r::ResourceManager>(m_backend);
        m_scene.SetResourceManager(m_resources.get());
        asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
        asset::DataAssetRegistry::ClearCache();
        // このレンダラーが定数バッファを確保する前に、直前のフィクスチャが関数内 static に残したインスタンス材質を解放する。
        Extract();
        m_backend.constantBufferUpdates = 0;
        asset::MaterialAssetAuthoring material;
        material.shaderPath = ShaderPath("Shared.hlsl");
        m_materialPath = m_temp.File("Shared.mat").generic_string();
        ASSERT_TRUE(asset::SaveMaterialAssetToFile(m_materialPath, material));
        m_asset = asset::AssetManager::Load<asset::MaterialAsset>(m_materialPath);
        ASSERT_TRUE(m_asset.IsValid());
        m_mesh.indexCount = 3;
        m_mesh.boundsRadius = 1;
    }

    void TearDown() override
    {
        m_scene.Clear();
        m_resources->Lifetime().Reset();
        Extract();
        asset::DataAssetRegistry::ClearCache();
        asset::AssetManager::UnloadAll();
        m_resources.reset();
        ShaderCapabilityReloadTest::TearDown();
    }

    scene::GameObject& AddObject(float z = 0)
    {
        auto& go = m_scene.CreateGameObject("Shared material");
        scene::MeshRenderer mesh;
        mesh.mesh = &m_mesh;
        go.AddComponent<scene::MeshRenderer>(mesh);
        testkit::BindMaterialAsset(go.AddComponent<scene::MaterialComponent>(), m_asset);
        go.transform.position = go.transform.worldPosition = {0, 0, z};
        return go;
    }

    std::shared_ptr<const r::RenderInputs> Extract(bool ray = false)
    {
        r::Camera camera;
        r::RenderSettings settings;
        if (ray) {
            settings.modeRequest.mode = r::RenderMode::PATH_TRACING;
        }
        scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
        context.isDeferred = true;
        context.cullProjScaleY = 1;
        context.height = 600;
        context.experimentalFeaturesEnabled = ray;
        PrepareViewInputsInRenderOrder(context);
        return context.renderInputs;
    }

    static float Roughness(const r::RenderMaterial& material)
    {
        float value = 0;
        std::memcpy(&value, material.gbufferParams.data() + 20, sizeof(value));
        return value;
    }

    /// @brief 配置パーツが 1 つだけ描かれ、今回の材質の粗さが描画入力に届いたことを確認する。
    void CheckInstanceRoughness(float expected)
    {
        const auto output = Extract();
        ASSERT_EQ(output->View().instances.size(), 1u);
        const auto& batch = output->View().instances.front();
        ASSERT_EQ(batch.parts.size(), 1u);
        EXPECT_FLOAT_EQ(Roughness(batch.parts.front().mesh.material), expected);
    }

    /// @brief Play 専用の材質を読み込み、停止時に描画デバイスを残してアセットだけを解放する。
    void CheckInstancePlayCycle(const std::string& file, const std::string& path, float roughness)
    {
        asset::MaterialAssetAuthoring leaves;
        leaves.shaderPath = ShaderPath("Shared.hlsl");
        leaves.params["roughness"] = {roughness};
        ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, leaves));

        asset::AssetHandle<asset::MaterialAsset> loaded;
        {
            asset::PlayAssetLoadScope scope;
            auto& owner = m_scene.CreateGameObject("Play trees");
            owner.AddComponent<scene::InstancedMeshComponent>().m_instanceSetRef.path = file;
            CheckInstanceRoughness(roughness);
            loaded = asset::AssetManager::Load<asset::MaterialAsset>(path);
            EXPECT_NE(asset::AssetManager::Get(loaded), nullptr);
        }

        m_scene.Clear();
        asset::PlayAssetLoadScope::ReleasePlayAssets();
        asset::AssetManager::BumpAssetGeneration();
        EXPECT_EQ(asset::AssetManager::Get(loaded), nullptr);
    }

    std::shared_ptr<const r::RenderInputs> ExtractDemand(const r::RenderSettings& settings,
        const std::function<void(scene::RenderViewInputs&)>& configure = {}, bool scoped = true, bool nested = false)
    {
        r::Camera camera;
        scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
        context.isDeferred = true;
        context.cullProjScaleY = 1;
        context.height = 600;
        context.frameCount = m_frame;
        if (configure) {
            configure(context);
        }
        if (scoped) {
            scene::material_demand_detail::BindingDemandScope demand(context);
            if (nested) {
                scene::material_demand_detail::BindingDemandScope reentry(context);
                PrepareViewInputsInRenderOrder(context);
            } else PrepareViewInputsInRenderOrder(context);
        } else PrepareViewInputsInRenderOrder(context);
        return context.renderInputs;
    }

    ReloadRenderer m_backend;
    std::unique_ptr<r::ResourceManager> m_resources;
    scene::Scene m_scene;
    r::Mesh m_mesh;
    asset::AssetHandle<asset::MaterialAsset> m_asset;
    std::string m_materialPath;
    uint64_t m_frame = 0; ///< 抽出文脈へ渡すフレーム番号。Time のグローバルは書き換えず、テストが決める。
};

class ShadowPreparationRenderTest : public MaterialExtractionSharingTest {
protected:
    void SetUp() override {
        MaterialExtractionSharingTest::SetUp();
        m_backend.allowRenderTargets = true;
    }
    void TearDown() override {
        m_backend.onConstantBufferData = {};
        MaterialExtractionSharingTest::TearDown();
    }
    /// @brief 1 回描画し、そのビューで GPU へ渡った影と光源の定数を m_published に残す。
    void Render(const r::RenderSettings& settings, LayerMask mask = Layer::Everything) {
        m_published = {};
        m_backend.onConstantBufferData = [this](const void* data, size_t size) {
            if (size == sizeof(r::ShadowConstantsCB) && !m_published.hasShadow) {
                std::memcpy(&m_published.shadow, data, size);
                m_published.hasShadow = true;
            }
            if (size == sizeof(r::LightConstantsCB) && !m_published.hasLight) {
                std::memcpy(&m_published.light, data, size);
                m_published.hasLight = true;
            }
        };
        r::Camera camera;
        scene::RenderSystem(m_scene, m_backend, *m_resources, camera, { {}, &settings, mask });
        m_backend.onConstantBufferData = {};
    }
    /// @brief 直前の描画が公開した影の投影が、境界から PrepareShadows で作る投影と一致することを確かめる。
    /// @param[in] settings 描画に使った設定。
    /// @param[in] bounds そのビューの開始時点で Scene が持つ描画候補の境界。
    void ExpectPublishedFit(const r::RenderSettings& settings, const r::ShadowBounds& bounds) {
        ASSERT_TRUE(m_published.hasShadow);
        ASSERT_TRUE(m_published.hasLight);
        r::Camera camera;
        const auto expected = r::PrepareShadows(camera, settings, bounds,
            m_published.light.lightDir.Normalized(), {0.0f, 1.0f});
        EXPECT_MAT4_NEAR(m_published.shadow.lightViewProjection, expected.lightVP, testkit::kTolerance);
        EXPECT_EQ(m_published.shadow.cascadeCount, std::clamp(expected.count, 1, r::kMaxShadowCascades));
    }

    /// @brief 1 回の描画で GPU へ渡った影と光源の定数。
    struct PublishedConstants {
        bool hasShadow = false; ///< 影の定数を受け取ったとき true。
        bool hasLight = false; ///< 光源の定数を受け取ったとき true。
        r::ShadowConstantsCB shadow{}; ///< そのビューで最初に書かれた影の定数。
        r::LightConstantsCB light{}; ///< そのビューで最初に書かれた光源の定数。
    };
    PublishedConstants m_published; ///< 直前の Render が観測した定数。
};

/// @brief 描画レイヤーが空のビューでは境界計算を省き、レイヤーを戻すと再開する。
TEST_F(ShadowPreparationRenderTest, SkipsSceneBoundsWhenNoLayersAreVisible)
{
    auto& object = m_scene.CreateGameObject("Shadow bounds geometry");
    object.AddComponent<scene::MeshRenderer>().mesh = &m_mesh;
    ASSERT_TRUE(m_scene.GetEntities<scene::ScriptComponent>().empty());
    r::RenderSettings settings;
    settings.shadow.enabled = true;
    settings.volumetricLight.enabled = false;
    settings.froxelFog.enabled = false;

    const bool profilerEnabled = profiler::Profiler::IsEnabled();
    const auto captureFilter = profiler::Profiler::GetRequestedCaptureFilter();
    profiler::Profiler::SetEnabled(true);
    EXPECT_TRUE(profiler::Profiler::RequestCaptureFilter({}));
    const auto countBoundsScopes = [&](LayerMask mask) {
        profiler::Profiler::BeginFrame();
        Render(settings, mask);
        profiler::Profiler::EndFrame();
        EXPECT_TRUE(profiler::Profiler::GetSnapshot().complete);
        unsigned count = 0;
        for (const auto& record : profiler::Profiler::GetLastFrameRecords())
            if (std::strcmp(record.name, "RenderSystem::ComputeShadowBounds") == 0) {
                ++count;
            }
        return count;
    };

    EXPECT_EQ(countBoundsScopes(Layer::Nothing), 0u);
    EXPECT_EQ(countBoundsScopes(Layer::Everything), 1u);
    EXPECT_TRUE(profiler::Profiler::RequestCaptureFilter(captureFilter));
    profiler::Profiler::SetEnabled(profilerEnabled);
}

/// @brief 影無効でも、Scene の境界から作った元の投影を影の定数へ公開し、描画ごとに更新する。
TEST_F(ShadowPreparationRenderTest, ShadowsOffStillPublishesTheSceneFitToTheShadowConstants)
{
    auto& object = AddObject(0);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    Render(settings);
    ExpectPublishedFit(settings, {{0, 0, 0}, 1, true});
    object.transform.position = object.transform.worldPosition = {90, 0, 0};
    Render(settings);
    ExpectPublishedFit(settings, {{90, 0, 0}, 1, true});
}

/// @brief 同じフレーム番号の連続ビューでも、公開フィールドを直接編集すると影の投影を更新する。
TEST_F(ShadowPreparationRenderTest, DirectEditsRefreshShadowFitAcrossRepeatedViews)
{
    auto& object = AddObject(0);
    r::RenderSettings settings;
    settings.shadow.enabled = true;
    settings.volumetricLight.enabled = false;
    settings.froxelFog.enabled = false;

    const auto checkFit = [&](const r::ShadowBounds& expectedBounds) {
        Render(settings);
        ExpectPublishedFit(settings, expectedBounds);
    };

    const r::ShadowBounds initial{{0, 0, 0}, 1, true};
    checkFit(initial);
    checkFit(initial);
    object.transform.position = object.transform.worldPosition = {90, 0, 0};
    checkFit({{90, 0, 0}, 1, true});
    m_mesh.boundsCenter = {2, 0, 0};
    m_mesh.boundsRadius = 6;
    checkFit({{92, 0, 0}, 6, true});
    checkFit({{92, 0, 0}, 6, true});
}

/// @brief ビュー開始後に増えた物体は、そのビューの影の投影を変えない。
TEST_F(ShadowPreparationRenderTest, ObjectAddedAfterViewStartDoesNotChangeTheShadowFit)
{
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    settings.volumetricLight.enabled = false;
    settings.froxelFog.enabled = false;
    Render(settings);
    ASSERT_TRUE(m_published.hasShadow);
    const auto expected = m_published.shadow;
    m_scene.Clear();
    int callbacks = 0;
    m_backend.afterConstantBufferUpdate = [&](size_t bytes) {
        if (bytes != sizeof(r::AdvancedGraphicsCB)) {
            return;
        }
        m_backend.afterConstantBufferUpdate = {};
        ++callbacks;
        AddObject(10000);
    };
    Render(settings);
    m_backend.afterConstantBufferUpdate = {};
    ASSERT_EQ(callbacks, 1);
    ASSERT_TRUE(m_published.hasShadow);
    EXPECT_MAT4_NEAR(m_published.shadow.lightViewProjection, expected.lightViewProjection, testkit::kTolerance);
    EXPECT_EQ(m_published.shadow.cascadeCount, expected.cascadeCount);
}

/// @brief ビュー開始後に動いた遮蔽物は、そのビューの影の投影を変えず、次のビューで反映する。
TEST_F(ShadowPreparationRenderTest, CasterMovedAfterViewStartKeepsTheInitialShadowFit)
{
    auto& caster = m_scene.CreateGameObject("Initial shadow caster");
    caster.AddComponent<scene::MeshRenderer>().mesh = &m_mesh;
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    settings.volumetricLight.enabled = false;
    settings.froxelFog.enabled = false;
    int callbacks = 0;
    m_backend.afterConstantBufferUpdate = [&](size_t bytes) {
        if (bytes != sizeof(r::AdvancedGraphicsCB) || callbacks != 0) {
            return;
        }
        ++callbacks;
        caster.transform.position = caster.transform.worldPosition = {90, 0, 0};
    };
    Render(settings);
    m_backend.afterConstantBufferUpdate = {};
    ASSERT_EQ(callbacks, 1);
    ExpectPublishedFit(settings, {{0, 0, 0}, 1, true});
    Render(settings);
    ExpectPublishedFit(settings, {{90, 0, 0}, 1, true});
}

/// @brief スキン付きの平行光影と局所光影では現在姿勢の境界を使う。
TEST_F(ShadowPreparationRenderTest, UsesCurrentPoseBoundsForSkinnedDirectionalAndPunctualShadows)
{
    r::RenderSettings settings;
    settings.shadow.enabled = true;
    settings.volumetricLight.enabled = false;
    settings.geometry.gpuInstancing = false;
    settings.geometry.drawMode = r::GeometryDrawMode::CPU;
    r::Camera camera;
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    common.frameCB = m_resources->Buffers().CreateConstant(sizeof(r::PerFrameCB));
    common.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowShader = m_resources->Shaders().Load(ShaderPath("Shared.hlsl"));
    m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().skinnedShadowShader = m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowShader;
    const auto palette = m_resources->Buffers().CreateConstant(sizeof(math::Matrix4) * 128);
    const auto atlas = m_resources->RenderTargets().Create(16, 16);
    const std::array<r::SkinnedVertex, 3> vertices{};
    const std::array<r::Vertex, 3> deformedVertices{};
    const uint32_t indices[]{0, 1, 2};
    const auto source = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::SkinnedVertex));
    const auto deformed = m_resources->Buffers().CreateVertex(deformedVertices.data(), sizeof(deformedVertices), sizeof(r::Vertex));
    const auto indexBuffer = m_resources->Buffers().CreateIndex(indices, 3);
    ASSERT_TRUE(common.frameCB && common.objectCB && m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowShader && palette && atlas && source && deformed && indexBuffer);
    const auto lightFrustum = math::Frustum::FromViewProjection(math::Matrix4::Identity());

    for (bool punctual : {false, true}) {
        for (bool computed : {false, true}) {
            for (int boundsCase = 0; boundsCase < 3; ++boundsCase) {
                SCOPED_TRACE("punctual=" + std::to_string(punctual) + " computed=" + std::to_string(computed)
                    + " boundsCase=" + std::to_string(boundsCase));
                auto snapshot = std::make_shared<r::RenderInputs>();
                r::RenderObject object;
                object.skinned = true;
                object.colorEligible = true;
                object.itemCount = 1;
                object.skinningPalette = palette;
                object.boundsCenter = {boundsCase == 1 ? 100.0f : 0.0f, 0, 0.5f};
                object.boundsRadius = boundsCase == 2 ? 0.0f : 0.25f;
                snapshot->geometry.EditObjects().push_back(object);
                r::RenderMeshItem item;
                item.EditGeometry().vertexBuffer = item.EditGeometry().skinningVertexBuffer = source;
                item.EditGeometry().deformedVertexBuffer = computed ? deformed : r::ResourceHandle<r::BufferTag>{};
                item.EditGeometry().indexBuffer = indexBuffer;
                item.EditGeometry().indexCount = item.EditGeometry().vertexCount = 3;
                // The bind pose is outside when the animated pose is visible or unknown, and inside for the excluded animated pose.
                item.EditGeometry().boundsCenter = {boundsCase == 1 ? 0.0f : 100.0f, 0, 0.5f};
                item.EditGeometry().boundsRadius = 0.25f;
                snapshot->items.push_back(item);
                scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
                renderer::RenderPassOutputs outputs;
                context.renderInputs = snapshot;
                context.resourceRegistry.BindTarget(renderer::resname::SHADOW_MAP, atlas);
                context.resourceRegistry.BindTarget(renderer::resname::PUNCTUAL_SHADOW_MAP, atlas);
                context.Lighting().shadowStrength = punctual ? 0.0f : 1.0f;
                context.Lighting().shadowCascadeCount = 1;
                context.Lighting().shadowCascades[0].frustum = lightFrustum;
                context.Lighting().shadowCascades[0].texelWorldSize = 0.01f;
                context.Lighting().punctualShadowViewCount = punctual ? 1 : 0;
                context.Lighting().punctualShadowViews[0].frustum = lightFrustum;
                context.Lighting().punctualShadowViews[0].texelAngularSize = 0;
                const auto before = m_backend.drawSubmits;

                r::ShadowPass shadowPass;
                renderer_test::ExecutePassOutsideGraph(shadowPass, context, outputs);

                const uint32_t expected = boundsCase == 1 ? 0u : 1u;
                EXPECT_EQ(m_backend.drawSubmits - before, expected);
                EXPECT_EQ(outputs.stats.shadowDrawCalls, expected);
                EXPECT_EQ(outputs.stats.shadowTriangleCount, expected);
            }
        }
    }
}

/// @brief Filters opaque coverage in forward and g buffer occlusion passes.
TEST_F(MaterialExtractionSharingTest, FiltersOpaqueCoverageInForwardAndGBufferOcclusionPasses)
{
    m_backend.allowRenderTargets = true;
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    r::RenderViewResources viewRes;
    // GBuffer パスは材質用の定数バッファをビューごとの資源 (RenderViewResources) へ作る。ViewPipeline を通らないので、ここで用意して渡す。
    r::RenderViewResources viewResources;
    common.frameCB = m_resources->Buffers().CreateConstant(sizeof(r::PerFrameCB));
    common.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    common.lightCB = m_resources->Buffers().CreateConstant(sizeof(r::LightConstantsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB = m_resources->Buffers().CreateConstant(sizeof(r::ShadowConstantsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB = m_resources->Buffers().CreateConstant(sizeof(r::PunctualShadowConstantsCB));
    viewRes.advancedGraphicsCB = m_resources->Buffers().CreateConstant(sizeof(r::AdvancedGraphicsCB));
    m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader = m_resources->Shaders().Load(ShaderPath("Shared.hlsl"));
    m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferSkinnedShader = m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader;
    const auto palette = m_resources->Buffers().CreateConstant(sizeof(math::Matrix4) * 128);
    const auto target = m_resources->RenderTargets().Create(16, 16);
    const uint8_t albedoPixel[]{255, 255, 255, 255};
    const auto albedoTexture = m_resources->Textures().Create(albedoPixel, 1, 1);
    std::array<r::Vertex, 8> vertices{};
    const std::array<math::Vector3, 8> positions{{
        {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
        {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}
    }};
    for (size_t i = 0; i < vertices.size(); ++i) vertices[i].position = positions[i];
    const uint32_t indices[]{0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7,
        0, 4, 7, 0, 7, 3, 1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2};
    const auto vertexBuffer = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    const auto indexBuffer = m_resources->Buffers().CreateIndex(indices, 36);
    ASSERT_TRUE(common.frameCB && common.objectCB && common.lightCB && m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().shadowCB && m_resources->Lifetime().AcquireOwnedSystem<r::ShadowResources>().punctualShadowCB
        && viewRes.advancedGraphicsCB && m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader && palette && target && albedoTexture && vertexBuffer && indexBuffer);
    r::Camera camera;
    camera.m_position = {};
    camera.LookAt({0, 0, 1});
    camera.m_projection = r::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 7.2f;
    camera.m_aspect = 128.0f / 72.0f;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    const std::array<const char*, 24> cases{{"opaque", "alpha-cutout", "fully-clipped", "lod-fade", "wind",
        "unknown-vertex", "unknown-opacity", "missing-variants", "depth-bias", "slope-bias", "wireframe",
        "missing-interior", "invalid-material", "transparent", "skinned", "nan-cutoff", "nan-alpha", "nan-wind",
        "negative-alpha", "opaque-output", "zero-alpha-without-cutout", "alpha-texture-mask", "alpha-texture-handle",
        "opaque-output-with-texture"}};

    for (bool gbuffer : {false, true}) {
        for (size_t materialCase = 0; materialCase < cases.size(); ++materialCase) {
            SCOPED_TRACE("gbuffer=" + std::to_string(gbuffer) + " case=" + cases[materialCase]);
            r::RenderSettings settings;
            settings.geometry.gpuInstancing = false;
            settings.geometry.drawMode = r::GeometryDrawMode::CPU;
            auto snapshot = std::make_shared<r::RenderInputs>();
            for (uint32_t i = 0; i < 2; ++i) {
                r::RenderObject object;
                object.firstItem = i;
                object.itemCount = 1;
                object.colorEligible = true;
                object.boundsCenter = object.sortPosition = {0, 0, i == 0 ? 10.0f : 20.0f};
                object.boundsRadius = i == 0 ? std::sqrt(3.0f) : 0.01f;
                object.world.m[0][0] = object.world.m[1][1] = object.world.m[2][2] = i == 0 ? 1.0f : 0.005f;
                object.world.m[2][3] = object.boundsCenter.z;
                object.skinningPalette = palette;
                r::RenderMeshItem item;
                item.EditGeometry().objectIndex = i;
                item.EditGeometry().vertexBuffer = item.EditGeometry().skinningVertexBuffer = vertexBuffer;
                item.EditGeometry().indexBuffer = indexBuffer;
                item.EditGeometry().indexCount = 36;
                item.EditGeometry().vertexCount = 8;
                item.EditGeometry().occluderRadius = i == 0 ? 1.0f : 0.0f;
                item.material.valid = true;
                item.material.shader = m_resources->Lifetime().AcquireOwnedSystem<r::DeferredResources>().gbufferShader;
                item.material.paramsBuffer = m_resources->Buffers().CreateConstant(96);
                ASSERT_TRUE(item.material.paramsBuffer);
                item.material.capabilities.gbufferEquivalentShader = true;
                item.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
                item.material.shaderCapabilities.surface = r::ShaderSurfaceContract::STANDARD_PBR;
                item.material.shaderCapabilities.opacity = r::ShaderOpacityContract::ALPHA_CLIP;
                item.material.shaderCapabilities.variants = r::ShaderVariantSet::STANDARD_SURFACE;
                const auto writeFloat = [&](size_t offset, float value) {
                    std::memcpy(item.material.gbufferParams.data() + offset, &value, sizeof(value));
                };
                writeFloat(12, 1.0f);
                if (i == 0) {
                    // Exercise the same resolved material contract in the forward and GBuffer passes.
                    auto& material = item.material;
                    const auto set = [&](size_t offset, float value) {
                        std::memcpy(material.gbufferParams.data() + offset, &value, sizeof(value));
                    };
                    const uint32_t albedoBit = 1;
                    switch (materialCase) {
                    case 1:
                        set(64, 0.5f);
                        break;
                    case 2:
                        set(64, 0.5f);
                        set(12, 0.0f);
                        break;
                    case 3:
                        object.lodDither = 0.5f;
                        break;
                    case 4:
                        set(68, 0.1f);
                        break;
                    case 5:
                        material.shaderCapabilities.vertex = r::ShaderVertexContract::UNKNOWN;
                        break;
                    case 6:
                        material.shaderCapabilities.opacity = r::ShaderOpacityContract::UNKNOWN;
                        break;
                    case 7:
                        material.shaderCapabilities.variants = r::ShaderVariantSet::NONE;
                        break;
                    case 8:
                        material.depthBias = 1;
                        break;
                    case 9:
                        material.depthBiasSlope = 1;
                        break;
                    case 10:
                        settings.plan.viewMode = r::ViewMode::WireframeLit;
                        break;
                    case 11:
                        item.EditGeometry().occluderRadius = 0;
                        break;
                    case 12:
                        material.valid = false;
                        break;
                    case 13:
                        item.material.capabilities.blend = r::BlendMode::ALPHA_BLEND;
                        break;
                    case 14:
                        object.skinned = true;
                        break;
                    case 15:
                        set(64, std::numeric_limits<float>::quiet_NaN());
                        break;
                    case 16:
                        set(12, std::numeric_limits<float>::quiet_NaN());
                        break;
                    case 17:
                        set(68, std::numeric_limits<float>::quiet_NaN());
                        break;
                    case 18:
                        set(12, -1.0f);
                        break;
                    case 19:
                        material.shaderCapabilities.opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT;
                        break;
                    case 20:
                        set(12, 0.0f);
                        break;
                    case 21:
                        std::memcpy(material.gbufferParams.data() + 80, &albedoBit, sizeof(albedoBit));
                        break;
                    case 22:
                        material.textures[0] = albedoTexture;
                        break;
                    case 23:
                        material.shaderCapabilities.opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT;
                        std::memcpy(material.gbufferParams.data() + 80, &albedoBit, sizeof(albedoBit));
                        material.textures[0] = albedoTexture;
                        break;
                    default:
                        break;
                    }
                }
                const auto& submittedMaterial = item.material;
                m_resources->Update(submittedMaterial.paramsBuffer, submittedMaterial.gbufferParams.data(), submittedMaterial.gbufferParams.size());
                snapshot->geometry.EditObjects().push_back(object);
                snapshot->items.push_back(item);
            }
            renderer::OcclusionCuller culler;
            scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, target, UINT32_MAX});
            context.viewResources = &viewRes;
            renderer::RenderPassOutputs outputs;
            context.viewResources = &viewResources;
            context.renderInputs = snapshot;
            context.occlusionCuller = &culler;
            context.occlusionCullingEnabled = true;
            context.frustumCullingEnabled = false;
            context.isDeferred = gbuffer;
            context.resourceRegistry.BindTarget(renderer::resname::HDR, target);
            context.resourceRegistry.BindTarget(renderer::resname::GBUFFER, target);
            context.cullingView = r::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
            context.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
            r::PrepareViewOcclusion(r::ViewVisibility{context}, context);
            const auto before = m_backend.drawSubmits;

            if (gbuffer) {
                r::GBufferPass gbufferPass;
                renderer_test::ExecutePassOutsideGraph(gbufferPass, context, outputs);
            } else {
                r::ForwardOpaquePass forwardPass;
                renderer_test::ExecutePassOutsideGraph(forwardPass, context, outputs);
            }

            const bool provenOpaque = materialCase == 0 || materialCase == 19 || materialCase == 20 || materialCase == 23;
            const bool omittedNear = materialCase == 13 || (!gbuffer && materialCase == 12);
            const uint32_t expected = provenOpaque || omittedNear ? 1u : 2u;
            EXPECT_EQ(m_backend.drawSubmits - before, expected);
            EXPECT_EQ(outputs.stats.drawCalls, expected);
            EXPECT_EQ(outputs.stats.occlusionCulled, provenOpaque ? 1 : 0);
        }
    }
}

/// @brief CPU 描画で開いた不透明メッシュの実際の被覆だけが遮蔽物になる。
TEST_F(MaterialExtractionSharingTest, CpuOcclusionUsesTheDrawnSurfaceOfOpenOpaqueMeshes)
{
    m_backend.allowRenderTargets = true;
    const auto target = m_resources->RenderTargets().Create(256, 144);
    auto& common = renderer_test::AcquireEmptyOwner<r::CommonRenderResources>(*m_resources);
    common.objectCB = m_resources->Buffers().CreateConstant(sizeof(r::PerObjectCB));
    const auto shader = m_resources->Shaders().Load(ShaderPath("Shared.hlsl"));
    const auto params = m_resources->Buffers().CreateConstant(96);
    ASSERT_TRUE(target && common.objectCB && shader && params);

    // 両面 Unlit の丘を模した、内接球を持たない四角形。連続する 2 面の境界上も覆う。
    const r::Vertex vertices[]{ {{-2, 2, 0}}, {{2, 2, 0}}, {{2, -2, 0}}, {{-2, -2, 0}} };
    const uint32_t backFacingIndices[]{0, 2, 1, 0, 3, 2};
    const auto vertexBuffer = m_resources->Buffers().CreateVertex(vertices, sizeof(vertices), sizeof(r::Vertex));
    const auto indexBuffer = m_resources->Buffers().CreateIndex(backFacingIndices, std::size(backFacingIndices));
    ASSERT_TRUE(vertexBuffer && indexBuffer);

    r::Camera camera;
    camera.m_position = {};
    camera.LookAt({0, 0, 1});
    camera.m_projection = r::ProjectionMode::Orthographic;
    constexpr float VIEW_HEIGHT = 8.0f;
    camera.m_orthoHeight = VIEW_HEIGHT;
    r::RenderSettings settings;
    settings.geometry.drawMode = r::GeometryDrawMode::CPU;
    settings.geometry.gpuInstancing = false;

    auto snapshot = std::make_shared<r::RenderInputs>();
    const math::Vector3 centers[]{ {0, 0, 10}, {0, 0, 20}, {3, 0, 20}, {0, 0, 5} };
    constexpr float OCCLUDER_RADIUS = 3.0f;
    constexpr float PROBE_SCALE = 0.07f;
    for (uint32_t index = 0; index < std::size(centers); ++index) {
        r::RenderObject object;
        object.firstItem = index;
        object.itemCount = 1;
        object.colorEligible = true;
        object.boundsCenter = centers[index];
        const float scale = index == 0 ? 1.0f : PROBE_SCALE;
        object.boundsRadius = OCCLUDER_RADIUS * scale;
        object.sortPosition = object.boundsCenter;
        object.world = math::Matrix4::TRS(centers[index], math::Quaternion::Identity(), {scale, scale, scale});
        snapshot->geometry.EditObjects().push_back(object);

        r::RenderMeshItem item;
        item.EditGeometry().objectIndex = index;
        item.EditGeometry().vertexBuffer = vertexBuffer;
        item.EditGeometry().indexBuffer = indexBuffer;
        item.EditGeometry().vertexCount = std::size(vertices);
        item.EditGeometry().indexCount = std::size(backFacingIndices);
        item.EditGeometry().vertexStride = sizeof(r::Vertex);
        item.material.valid = true;
        item.material.shader = shader;
        item.material.paramsBuffer = params;
        item.material.doubleSided = index != 0;
        item.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
        item.material.shaderCapabilities.surface = r::ShaderSurfaceContract::UNLIT;
        item.material.shaderCapabilities.opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT;
        snapshot->items.push_back(item);
    }

    struct TestCase {
        bool doubleSided; ///< 遮蔽物の両面描画を許可するか。
        bool enabled; ///< ビューで遮蔽カリングを有効にするか。
    };
    constexpr TestCase CASES[]{ {false, true}, {true, false}, {true, true} };
    using DrawCounts = std::pair<int, uint32_t>;
    std::vector<DrawCounts> counts;
    for (const auto& testCase : CASES) {
        snapshot->items.front().material.doubleSided = testCase.doubleSided;
        r::OcclusionCuller culler;
        scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, target, UINT32_MAX});
        renderer::RenderPassOutputs outputs;
        context.renderInputs = snapshot;
        context.occlusionCuller = &culler;
        context.occlusionCullingEnabled = testCase.enabled;
        context.isDeferred = true;
        context.resourceRegistry.BindTarget(renderer::resname::HDR, target);
        context.cullingView = r::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
        context.cullingView.frustum.reset(); // このテストは視錐台で落とさない。判定ビューは遮蔽を準備するカメラだけに使う。
        r::PrepareViewOcclusion(r::ViewVisibility{context}, context);
        r::DeferredForwardOpaquePass opaquePass;
        renderer_test::ExecutePassOutsideGraph(opaquePass, context, outputs);
        counts.emplace_back(outputs.stats.occlusionCulled, outputs.stats.drawCalls);
    }
    const uint32_t allDraws = std::size(centers);
    const std::vector<DrawCounts> expected{ {0, allDraws}, {0, allDraws}, {1, allDraws - 1} };
    EXPECT_EQ(counts, expected);
}

/// @brief Invalidates CPU and GPU occlusion witness after view or snapshot changes.
TEST_F(MaterialExtractionSharingTest, InvalidatesCpuAndGpuOcclusionWitnessAfterViewOrSnapshotChanges)
{
    const auto shader = m_resources->Shaders().Load(ShaderPath("Shared.hlsl"));
    std::array<r::Vertex, 8> vertices{};
    const std::array<math::Vector3, 8> positions{{
        {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
        {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}
    }};
    for (size_t index = 0; index < vertices.size(); ++index) vertices[index].position = positions[index];
    const uint32_t indices[]{0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7,
        0, 4, 7, 0, 7, 3, 1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2};
    const auto vb = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    const auto ib = m_resources->Buffers().CreateIndex(indices, 36);
    ASSERT_TRUE(shader && vb && ib);
    const std::array<const char*, 23> cases{{"snapshot", "serial", "camera-position", "camera-rotation", "aspect",
        "near", "projection", "jitter", "layer", "distance", "layer-distance", "small-object", "frustum-values",
        "disabled-pass", "wireframe", "pipeline", "culler", "viewport", "pass-dependencies", "padding",
        "missing-snapshot", "culler-reset", "resource-reset"}};
    for (size_t mutation = 0; mutation < cases.size(); ++mutation) {
        SCOPED_TRACE(cases[mutation]);
        r::Camera camera;
        camera.m_position = {};
        camera.LookAt({0, 0, 1});
        camera.m_projection = r::ProjectionMode::Orthographic;
        camera.m_orthoHeight = 7.2f;
        camera.m_aspect = 128.0f / 72.0f;
        camera.m_near = 0.1f;
        camera.m_far = 100;
        const auto frustum = math::Frustum::FromViewProjection(camera.GetViewProjection());
        r::RenderSettings settings;
        auto snapshot = std::make_shared<r::RenderInputs>();
        snapshot->snapshotSerial = 1;
        snapshot->sceneGeneration = 2;
        snapshot->frameStamp = 3;
        r::RenderObject object;
        object.colorEligible = true;
        object.itemCount = 1;
        object.boundsCenter = {0, 0, 10};
        object.boundsRadius = std::sqrt(3.0f);
        object.world.m[2][3] = 10;
        snapshot->geometry.EditObjects().push_back(object);
        r::RenderMeshItem item;
        item.EditGeometry().vertexBuffer = vb;
        item.EditGeometry().indexBuffer = ib;
        item.EditGeometry().indexCount = 36;
        item.EditGeometry().vertexCount = 8;
        item.EditGeometry().occluderRadius = 1;
        item.material.valid = true;
        item.material.shader = shader;
        item.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
        item.material.shaderCapabilities.surface = r::ShaderSurfaceContract::STANDARD_PBR;
        item.material.shaderCapabilities.opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT;
        item.material.shaderCapabilities.variants = r::ShaderVariantSet::STANDARD_SURFACE;
        const float alpha = 1;
        std::memcpy(item.material.gbufferParams.data() + 12, &alpha, sizeof(alpha));
        snapshot->items.push_back(item);
        r::OcclusionCuller culler, otherCuller;
        scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
        context.renderInputs = snapshot;
        context.occlusionCuller = &culler;
        context.occlusionCullingEnabled = true;
        context.frustumCullingEnabled = false;
        context.cullingView = r::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
        context.cullingView.frustum = frustum;
        r::PrepareViewOcclusion(r::ViewVisibility{context}, context);
        ASSERT_TRUE(r::IsViewOcclusionCurrent(r::ViewVisibility{context}));
        ASSERT_TRUE(r::IsViewOccluded(r::ViewVisibility{context}, {0, 0, 20}, 0.01f));
        auto target = math::Matrix4::Identity();
        target.m[2][3] = 20;
        ASSERT_TRUE(r::IsViewAabbOccluded(r::ViewVisibility{context}, target, {-0.01f, -0.01f, -0.01f}, {0.01f, 0.01f, 0.01f}));
        r::RenderPassOutputs outputs;
        outputs.occlusionGpuRows = {77, 1};
        switch (mutation) {
        case 0: {
            auto replacement = std::make_shared<r::RenderInputs>(*snapshot);
            replacement->items.clear();
            replacement->EditView().terrains.clear();
            context.renderInputs = std::move(replacement);
            break;
        }
        case 1:
            ++snapshot->snapshotSerial;
            break;
        case 2:
            camera.m_position.x = 10;
            break;
        case 3:
            camera.LookAt({1, 0, 1});
            break;
        case 4:
            camera.m_aspect = 2;
            break;
        case 5:
            camera.m_near = 0.2f;
            break;
        case 6:
            camera.m_projection = r::ProjectionMode::Perspective;
            break;
        case 7:
            context.taaJitterNdcX = 0.1f;
            break;
        case 8:
            context.cullingMask = 0;
            break;
        case 9:
            context.cullMaxDistance = 5;
            break;
        case 10:
            context.hasLayerCullDistances = true;
            context.cullLayerDistances[0] = 5;
            break;
        case 11:
            context.smallObjectScreenHeight = 0.5f;
            break;
        case 12:
            // 判定ビューの錐台は値で持つので、ビューの錐台そのものを書き換える。
            context.cullingView.frustum = math::Frustum::FromViewProjection(math::Matrix4::Identity());
            break;
        case 13: {
            r::RenderPassOverride over;
            over.name = "ForwardOpaque";
            over.enabled = false;
            settings.graph.passOverrides.push_back(std::move(over));
            break;
        }
        case 14:
            settings.plan.viewMode = r::ViewMode::WireframeLit;
            break;
        case 15:
            context.isDeferred = true;
            break;
        case 16:
            context.occlusionCuller = &otherCuller;
            break;
        case 17:
            context.width = 256;
            break;
        case 18: {
            r::RenderPassOverride over;
            over.name = "ForwardOpaque";
            over.extraReads.push_back("LateDepth");
            settings.graph.passOverrides.push_back(std::move(over));
            break;
        }
        case 19:
            context.cullingBoundsPadding = 1;
            break;
        case 20:
            context.renderInputs.reset();
            break;
        case 21:
            culler.Reset(camera);
            break;
        case 22:
            m_resources->Lifetime().Reset();
            break;
        default:
            break;
        }
        EXPECT_FALSE(r::IsViewOcclusionCurrent(r::ViewVisibility{context}));
        EXPECT_FALSE(r::IsViewOccluded(r::ViewVisibility{context}, {0, 0, 20}, 0.01f));
        EXPECT_FALSE(r::IsViewAabbOccluded(r::ViewVisibility{context}, target, {-0.01f, -0.01f, -0.01f}, {0.01f, 0.01f, 0.01f}));
        // GPU consumers use the same publication/view proof even if an earlier uploaded row handle remains present.
        EXPECT_TRUE(outputs.occlusionGpuRows.IsValid());
    }
}

/// @brief 遮蔽の観測テストが申告に使う 2 つのバッファ。観測パスは出力を書き、条件によって遮蔽物の出力を読む。
constexpr r::GraphBufferId OCCLUSION_SOURCE{"UnusedSource"};
constexpr r::GraphBufferId OCCLUSION_OBSERVER_OUTPUT{"ObserverOutput"};

/// @brief Occluders follow executed passes across plan cache overrides and graph culling.
/// @note 遮蔽物の役割を宣言する、名前 "ForwardOpaque" のラムダパス。
/// @note 遮蔽カリングは名前ではなく GetOcclusionDepthRole の宣言で遮蔽物を決めるため、役割をここで明示する。
class ForwardOpaqueRoleTestPass final : public r::IRenderPass {
public:
    explicit ForwardOpaqueRoleTestPass(std::function<void()> execute) : m_execute(std::move(execute)) {}
    std::string_view Name() const override { return r::passname::FORWARD_OPAQUE; }
    r::OcclusionDepthRole GetOcclusionDepthRole() const override { return r::OcclusionDepthRole::MESH_FORWARD; }
    void Setup(r::PassBuilder& builder, const r::RenderViewInputs&) const override { builder.Write(OCCLUSION_SOURCE); }
    void Execute(r::PassResources&, const r::RenderViewInputs&, r::RenderPassOutputs&) override { m_execute(); }

private:
    std::function<void()> m_execute; ///< 実行回数の計測などを行うテスト側の処理。
};

TEST_F(MaterialExtractionSharingTest, OccludersFollowExecutedPassesAcrossPlanCacheOverridesAndGraphCulling)
{
    std::array<r::Vertex, 8> vertices{};
    const std::array<math::Vector3, 8> positions{{
        {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
        {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}
    }};
    for (size_t index = 0; index < vertices.size(); ++index) vertices[index].position = positions[index];
    const uint32_t indices[]{0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7,
        0, 4, 7, 0, 7, 3, 1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2};
    const auto vb = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    const auto ib = m_resources->Buffers().CreateIndex(indices, 36);
    const auto shader = m_resources->Shaders().Load(ShaderPath("Shared.hlsl"));
    const auto params = m_resources->Buffers().CreateConstant(96);
    ASSERT_TRUE(vb && ib && shader && params);
    auto snapshot = std::make_shared<r::RenderInputs>();
    for (uint32_t index = 0; index < 2; ++index) {
        r::RenderObject object;
        object.colorEligible = true;
        object.firstItem = index;
        object.itemCount = 1;
        object.boundsCenter = {0, 0, index == 0 ? 10.0f : 20.0f};
        object.boundsRadius = index == 0 ? std::sqrt(3.0f) : 0.01f;
        object.world.m[2][3] = object.boundsCenter.z;
        snapshot->geometry.EditObjects().push_back(object);
        r::RenderMeshItem item;
        item.EditGeometry().objectIndex = index;
        item.EditGeometry().vertexBuffer = vb;
        item.EditGeometry().indexBuffer = ib;
        item.EditGeometry().indexCount = 36;
        item.EditGeometry().vertexCount = 8;
        item.EditGeometry().occluderRadius = index == 0 ? 1.0f : 0.0f;
        item.material.valid = true;
        item.material.shader = shader;
        item.material.paramsBuffer = params;
        item.material.shaderCapabilities.vertex = r::ShaderVertexContract::STANDARD_SURFACE;
        item.material.shaderCapabilities.surface = r::ShaderSurfaceContract::STANDARD_PBR;
        item.material.shaderCapabilities.opacity = r::ShaderOpacityContract::OPAQUE_OUTPUT;
        item.material.shaderCapabilities.variants = r::ShaderVariantSet::STANDARD_SURFACE;
        const float alpha = 1;
        std::memcpy(item.material.gbufferParams.data() + 12, &alpha, sizeof(alpha));
        snapshot->items.push_back(item);
    }
    r::Camera camera;
    camera.m_position = {};
    camera.LookAt({0, 0, 1});
    camera.m_projection = r::ProjectionMode::Orthographic;
    camera.m_orthoHeight = 7.2f;
    camera.m_aspect = 128.0f / 72.0f;
    camera.m_near = 0.1f;
    camera.m_far = 100;
    r::RenderSettings settings;
    r::OcclusionCuller culler;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    renderer::RenderPassOutputs outputs;
    context.renderInputs = snapshot;
    context.occlusionCuller = &culler;
    context.occlusionCullingEnabled = true;
    context.frustumCullingEnabled = false;
    context.cullingView = r::MakeRenderCullingView(context.camera, nullptr, context.taaJitterNdcX, context.taaJitterNdcY);
    r::RenderPipeline pipeline;
    r::ResolvedRenderPlan resolved;
    r::GpuProfilerViewMetadata view;
    uint64_t previousGeneration = 0;
    struct Stage {
        bool readSource;
        bool disabled;
        bool occluded;
    };
    const Stage stages[]{{true, false, true}, {true, false, true}, {true, true, false},
        {true, true, false}, {false, false, false}, {false, false, false}, {true, false, true}};
    for (size_t frame = 0; frame < std::size(stages); ++frame) {
        SCOPED_TRACE(frame);
        const auto stage = stages[frame];
        pipeline.BeginBuild();
        r::RenderGraphResourceDesc desc;
        desc.kind = r::RenderGraphResourceKind::Buffer;
        desc.external = true;
        desc.transient = false;
        desc.byteSize = sizeof(vertices);
        desc.stride = sizeof(r::Vertex);
        pipeline.DeclareBuffer(OCCLUSION_SOURCE, vb, desc);
        pipeline.DeclareBuffer(OCCLUSION_OBSERVER_OUTPUT, vb, desc);
        pipeline.SetOutputs(OCCLUSION_OBSERVER_OUTPUT);
        r::RenderPassOverride over;
        over.name = "ForwardOpaque";
        over.enabled = !stage.disabled;
        settings.graph.passOverrides = {over};
        pipeline.SetPassOverrides(settings.graph.passOverrides);
        int sourceRuns = 0, observerRuns = 0;
        bool occluded = false;
        pipeline.AddPass<ForwardOpaqueRoleTestPass>([&] { ++sourceRuns; });
        const auto observer = [&] {
            ++observerRuns;
            occluded = r::IsViewOccluded(r::ViewVisibility{context}, snapshot->Objects()[1].boundsCenter, snapshot->Objects()[1].boundsRadius);
        };
        if (stage.readSource) {
            pipeline.AddRawPass("OcclusionObserver", [](r::PassBuilder& builder) {
                builder.Read(OCCLUSION_SOURCE).Write(OCCLUSION_OBSERVER_OUTPUT);
            }, observer, false);
        } else {
            pipeline.AddRawPass("OcclusionObserver", [](r::PassBuilder& builder) { builder.Write(OCCLUSION_OBSERVER_OUTPUT); }, observer, false);
        }
        const r::GpuViewRecording gpuRecording{m_backend, view, resolved};
        ASSERT_TRUE(pipeline.Execute(context, outputs, nullptr, &gpuRecording));
        EXPECT_EQ(observerRuns, 1);
        EXPECT_EQ(sourceRuns, stage.occluded ? 1 : 0);
        EXPECT_EQ(occluded, stage.occluded);
        EXPECT_EQ(pipeline.LastReport().culledPasses.size(), !stage.disabled && !stage.readSource ? 1u : 0u);
        const auto generation = pipeline.LastGpuProfilerView().planGeneration;
        if (frame == 1 || frame == 3 || frame == 5) {
            EXPECT_EQ(generation, previousGeneration);
        } else {
            EXPECT_GT(generation, previousGeneration);
        }
        previousGeneration = generation;
    }
}

class ManagedFrameGeometryTest : public MaterialExtractionSharingTest {
protected:
    void SetUp() override
    {
        MaterialExtractionSharingTest::SetUp();
        m_previousFrame = Time::frameCount;
        m_previousPlay = scene::Script::IsInPlayMode();
        scene::Script::SetInPlayMode(false);
        m_frame = 1701;
        Time::frameCount = m_frame; // RenderView は RenderSystem 経由でホスト側の Time を文脈へ写すため、抽出文脈と同じ値に揃える。
        m_backend.allowRenderTargets = true;
        auto& runtime = scene::ManagedScriptRuntime::Instance();
        ASSERT_TRUE(runtime.Initialize(FBZZ_MANAGED_HOST_TEST_DIRECTORY)) << runtime.LastDiagnostic();
        ASSERT_TRUE(runtime.Load(FBZZ_MANAGED_FIXTURE_TEST_ASSEMBLY, true)) << runtime.LastDiagnostic();
    }

    void TearDown() override
    {
        auto& runtime = scene::ManagedScriptRuntime::Instance();
        runtime.Unload(&m_scene);
        EXPECT_TRUE(runtime.Shutdown()) << runtime.LastDiagnostic();
        scene::UISystemReleaseGpuResources(m_ui, *m_resources);
        scene::UISystemFlushCache(m_ui, m_resources.get());
        Time::frameCount = m_previousFrame;
        scene::Script::SetInPlayMode(m_previousPlay);
        MaterialExtractionSharingTest::TearDown();
    }

    scene::ManagedScriptAdapter* AttachManaged(scene::GameObject& go)
    {
        auto& component = go.AddComponent<scene::ScriptComponent>();
        auto& entry = component.scripts.emplace_back();
        entry.script = scene::ScriptFactory::Create("cs-internal:ManagedFixtures.SettingsComponent", entry.savedScriptId);
        if (!entry.script) {
            return nullptr;
        }
        entry.script->SetContext(&m_scene, &go);
        auto* adapter = scene::ManagedScriptRuntime::Instance().FindAdapter(entry.script.get());
        return adapter && adapter->RefreshOwnerBinding() ? adapter : nullptr;
    }

    scene::Script& AttachNative(scene::GameObject& go)
    {
        auto& component = go.AddComponent<scene::ScriptComponent>();
        auto& entry = component.scripts.emplace_back();
        auto script = std::make_unique<scene::Script>();
        auto* result = script.get();
        entry.script = std::move(script);
        return *result;
    }

    void RenderView(scene::RenderFrameGeometryCache& cache, const r::RenderSettings& settings = {},
        float width = 800, float height = 600, scene::UIRenderTargetView target = scene::UIRenderTargetView::SceneViewport)
    {
        scene::RenderSystemUIOptions ui;
        ui.enabled = true;
        ui.viewportWidth = width;
        ui.viewportHeight = height;
        ui.targetView = target;
        ui.context = &m_ui;
        r::Camera camera;
        scene::RenderSystem(m_scene, m_backend, *m_resources, camera, { {}, &settings, UINT32_MAX },
            { .ui = &ui, .frameGeometry = &cache });
    }

    std::shared_ptr<const r::RenderInputs> ExtractView(const r::RenderSettings& settings, scene::RenderFrameGeometryCache* cache)
    {
        r::Camera camera;
        auto& skinning = renderer_test::AcquireEmptyOwner<r::SkinningComputeResources>(*m_resources);
        if (cache) {
            skinning.bindPoseSkinningCB = cache->identityPalette;
        }
        scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
        context.isDeferred = true;
        context.height = 600;
        context.cullProjScaleY = 1;
        context.frameCount = m_frame;
        PrepareViewInputsInRenderOrder(context, cache);
        return context.renderInputs;
    }

    static const r::RenderObject* Object(const r::RenderInputs& view, scene::EntityID id)
    {
        for (const auto& object : view.Objects())
            if (object.sourceIndex == id.index && object.sourceGeneration == id.generation) {
                return &object;
            }
        return nullptr;
    }

    uint64_t m_previousFrame = 0; ///< SetUp 前の Time::frameCount。RenderSystem 経由の描画を m_frame に揃えるため退避する。
    bool m_previousPlay = false;
    scene::UISystemContext m_ui;
    asset::Model m_skinnedModel;
};

/// @brief C# シーンの形状を共有し、ビューごとの材質・選択・変形結果を独立して保つ。
TEST_F(ManagedFrameGeometryTest, SharesManagedGeometryAndKeepsViewBindingsIndependent)
{
    auto& mesh = AddObject(2);
    ASSERT_NE(AttachManaged(mesh), nullptr);
    auto& hud = m_scene.CreateGameObject("OceanHUD");
    hud.AddComponent<scene::UICanvas>();
    auto& label = m_scene.CreateGameObject("OceanHUD_Controls");
    label.SetParent(hud);
    label.AddComponent<scene::UIText>().text = "Controls";
    m_skinnedModel.meshes.push_back(std::make_unique<r::Mesh>(m_mesh));
    auto& skinnedOwner = m_scene.CreateGameObject("Raster hidden skinned mesh");
    auto& skinned = skinnedOwner.AddComponent<scene::SkinnedMeshRenderer>();
    skinned.model = &m_skinnedModel;
    skinned.lodVisible = false;
    skinned.lodDither = 0.25f;
    testkit::BindMaterialAsset(skinnedOwner.AddComponent<scene::MaterialComponent>(), m_asset);
    scene::RenderFrameGeometryCache cache;
    RenderView(cache);
    ASSERT_NE(cache.geometry, nullptr);
    const auto sharedGeometry = cache.geometry;
    const auto first = ExtractView({}, &cache);
    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(m_asset);
    ASSERT_NE(material, nullptr);
    EditMaterialAuthoring(*material, [&](auto& values) { values.params["roughness"] = {0.81f}; });
    r::RenderSettings settings;
    settings.selection.selectedObjects.push_back({mesh.GetID().index, mesh.GetID().generation});
    RenderView(cache, settings, 1200, 700, scene::UIRenderTargetView::GameViewport);
    EXPECT_EQ(cache.geometry, sharedGeometry);
    const auto second = ExtractView(settings, &cache);
    EXPECT_TRUE(first->geometry.IsShared());
    EXPECT_TRUE(second->geometry.IsShared());
    EXPECT_EQ(first->Objects().data(), second->Objects().data());
    ASSERT_EQ(first->items.size(), 2u);
    ASSERT_EQ(second->items.size(), 2u);
    EXPECT_FLOAT_EQ(Roughness(first->items[0].material), 0.65f);
    EXPECT_FLOAT_EQ(Roughness(second->items[0].material), 0.81f);
    EXPECT_FALSE(first->IsObjectSelected(0));
    EXPECT_TRUE(second->IsObjectSelected(0));
    const auto* skinnedObject = Object(*second, skinnedOwner.GetID());
    ASSERT_NE(skinnedObject, nullptr);
    EXPECT_FALSE(skinnedObject->lodVisible);
    EXPECT_FLOAT_EQ(skinnedObject->lodDither, 0.25f);
    const std::array<r::Vertex, 3> vertices{};
    const auto firstBuffer = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    const auto secondBuffer = m_resources->Buffers().CreateVertex(vertices.data(), sizeof(vertices), sizeof(r::Vertex));
    ASSERT_TRUE(firstBuffer.IsValid());
    ASSERT_TRUE(secondBuffer.IsValid());
    skinned.gpuSkinnedThisFrame = true;
    skinned.gpuSkinningFrame = m_frame;
    skinned.skinnedBufferModel = skinned.model;
    skinned.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({firstBuffer});
    const auto firstDeformed = ExtractView(settings, &cache);
    skinned.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({secondBuffer});
    const auto secondDeformed = ExtractView(settings, &cache);
    EXPECT_EQ(firstDeformed->Objects().data(), secondDeformed->Objects().data());
    EXPECT_EQ(firstDeformed->items[skinnedObject->firstItem].Geometry().deformedVertexBuffer, firstBuffer);
    EXPECT_EQ(secondDeformed->items[skinnedObject->firstItem].Geometry().deformedVertexBuffer, secondBuffer);
}

/// @brief 共有できないビューで退役した形状は、共有が再開しても使い回さず、公開済みの形状も書き換えない。
TEST_F(ManagedFrameGeometryTest, DoesNotResurrectRetiredGeometryWhenSharingResumes)
{
    auto& firstOwner = AddObject(2);
    const auto firstId = firstOwner.GetID();
    auto& hidden = AddObject(4);
    const auto hiddenId = hidden.GetID();
    auto& removed = AddObject(6);
    const auto removedId = removed.GetID();
    scene::RenderFrameGeometryCache cache;
    RenderView(cache);
    ASSERT_NE(cache.geometry, nullptr);
    const auto earlier = cache.geometry;

    // 同じフレーム・同じ Scene 世代のまま、共有を妨げる Native スクリプトを加えて Scene を編集する。
    auto& blockerOwner = m_scene.CreateGameObject("Unresolved native script");
    AttachNative(blockerOwner);
    firstOwner.transform.position = firstOwner.transform.worldPosition = {10, 0, 7};
    hidden.SetActive(false);
    removed.RemoveComponent<scene::MeshRenderer>();
    const auto addedId = AddObject(9).GetID();
    RenderView(cache);
    EXPECT_EQ(cache.geometry, nullptr);
    const auto unshared = ExtractView({}, nullptr);
    const auto* current = Object(*unshared, firstId);
    ASSERT_NE(current, nullptr);
    EXPECT_FLOAT_EQ(current->sortPosition.x, 10);
    EXPECT_EQ(Object(*unshared, hiddenId), nullptr);
    EXPECT_EQ(Object(*unshared, removedId), nullptr);
    EXPECT_NE(Object(*unshared, addedId), nullptr);
    EXPECT_EQ(earlier->Objects().size(), 3u);
    ASSERT_NE(Object(*earlier, firstId), nullptr);
    EXPECT_FLOAT_EQ(Object(*earlier, firstId)->sortPosition.x, 0);

    // 最後のスクリプトを外すと共有が再開するが、退役前の姿勢は戻らない。
    blockerOwner.RemoveComponent<scene::ScriptComponent>();
    RenderView(cache);
    ASSERT_NE(cache.geometry, nullptr);
    EXPECT_NE(cache.geometry, earlier);
    ASSERT_NE(Object(*cache.geometry, firstId), nullptr);
    EXPECT_FLOAT_EQ(Object(*cache.geometry, firstId)->sortPosition.x, 10);
    EXPECT_EQ(Object(*cache.geometry, hiddenId), nullptr);
    EXPECT_EQ(Object(*cache.geometry, removedId), nullptr);
    EXPECT_NE(Object(*cache.geometry, addedId), nullptr);
    const auto afterRemoval = cache.geometry;
    RenderView(cache);
    EXPECT_EQ(cache.geometry, afterRemoval);
    EXPECT_FLOAT_EQ(Object(*earlier, firstId)->sortPosition.x, 0);
}

/// @brief Native と未解決のスクリプトを対象外とし、Canvas 配下の形状を保護する。
TEST_F(ManagedFrameGeometryTest, RejectsNativeOrUnknownScriptsAndProtectsCanvasGeometry)
{
    auto& mesh = AddObject(2);
    ASSERT_NE(AttachManaged(mesh), nullptr);
    scene::RenderFrameGeometryCache cache;
    RenderView(cache);
    ASSERT_NE(cache.geometry, nullptr);
    mesh.RemoveComponent<scene::ScriptComponent>();
    RenderView(cache);
    ASSERT_NE(cache.geometry, nullptr);
    auto& nativeOwner = m_scene.CreateGameObject("Disabled native hook");
    auto& native = AttachNative(nativeOwner);
    native.enabled = false;
    RenderView(cache);
    EXPECT_EQ(cache.geometry, nullptr);
    native.enabled = true;
    nativeOwner.SetActive(false);
    RenderView(cache);
    EXPECT_EQ(cache.geometry, nullptr);
    nativeOwner.SetActive(true);
    RenderView(cache);
    EXPECT_EQ(cache.geometry, nullptr);
    native.enabled = false;
    RenderView(cache);
    EXPECT_EQ(cache.geometry, nullptr);
    nativeOwner.RemoveComponent<scene::ScriptComponent>();
    RenderView(cache);
    ASSERT_NE(cache.geometry, nullptr);
    auto& emptyOwner = m_scene.CreateGameObject("Empty ScriptComponent");
    emptyOwner.AddComponent<scene::ScriptComponent>();
    RenderView(cache);
    EXPECT_EQ(cache.geometry, nullptr);
    emptyOwner.RemoveComponent<scene::ScriptComponent>();
    RenderView(cache);
    ASSERT_NE(cache.geometry, nullptr);

    // With all scripts removed, these assertions exercise the Canvas guard rather than script bypass.
    auto& canvasOwner = m_scene.CreateGameObject("Canvas root mesh");
    canvasOwner.AddComponent<scene::UICanvas>();
    canvasOwner.AddComponent<scene::MeshRenderer>().enabled = false;
    RenderView(cache);
    EXPECT_EQ(cache.geometry, nullptr);
    canvasOwner.RemoveComponent<scene::MeshRenderer>();
    auto& intermediate = m_scene.CreateGameObject("Non UI intermediate");
    intermediate.SetParent(canvasOwner);
    intermediate.AddComponent<scene::UICanvas>().enabled = false;
    auto& child = m_scene.CreateGameObject("Inactive skinned descendant");
    child.SetParent(intermediate);
    child.SetActive(false);
    child.AddComponent<scene::SkinnedMeshRenderer>().enabled = false;
    RenderView(cache);
    EXPECT_EQ(cache.geometry, nullptr);
    canvasOwner.GetComponent<scene::UICanvas>()->enabled = false;
    RenderView(cache);
    ASSERT_NE(cache.geometry, nullptr);
    const auto disabledCanvasGeometry = cache.geometry;
    canvasOwner.GetComponent<scene::UICanvas>()->enabled = true;
    canvasOwner.SetActive(false);
    RenderView(cache);
    EXPECT_EQ(cache.geometry, disabledCanvasGeometry);
}

/// @brief Rebuilds UI geometry after layout runs for an overlay outside its target view.
TEST_F(ManagedFrameGeometryTest, RebuildsUiGeometryAfterLayoutRunsForAnOverlayOutsideItsTargetView)
{
    auto& canvasOwner = m_scene.CreateGameObject("Overlay layout");
    auto& canvas = canvasOwner.AddComponent<scene::UICanvas>();
    canvas.scaleMode = scene::UICanvasScaleMode::ScaleWithScreenSize;
    canvas.referenceWidth = 800;
    canvas.referenceHeight = 600;
    canvas.matchWidthOrHeight = 1;
    canvasOwner.AddComponent<scene::UILayoutGroup>().alignMain = scene::UILayoutAlign::End;
    auto& child = AddObject(2);
    child.SetParent(canvasOwner);
    child.transform.scale = {100, 40, 1};
    scene::RenderFrameGeometryCache cache;
    // Seed the former no-Script cache path, then demonstrate its retirement and actual UI writes.
    const auto original = ExtractView({}, &cache);
    ASSERT_NE(cache.geometry, nullptr);
    RenderView(cache, {}, 800, 600, scene::UIRenderTargetView::SceneViewport);
    EXPECT_EQ(cache.geometry, nullptr);
    ASSERT_TRUE(m_ui.whiteTexture.IsValid());
    EXPECT_FLOAT_EQ(child.transform.position.x, 700);
    const auto first = ExtractView({}, nullptr);
    RenderView(cache, {}, 1200, 600, scene::UIRenderTargetView::GameViewport);
    EXPECT_EQ(cache.geometry, nullptr);
    EXPECT_FLOAT_EQ(child.transform.position.x, 1100);
    const auto second = ExtractView({}, nullptr);
    ASSERT_NE(Object(*original, child.GetID()), nullptr);
    ASSERT_NE(Object(*first, child.GetID()), nullptr);
    ASSERT_NE(Object(*second, child.GetID()), nullptr);
    EXPECT_FLOAT_EQ(Object(*original, child.GetID())->sortPosition.x, 0);
    EXPECT_FLOAT_EQ(Object(*first, child.GetID())->sortPosition.x, 700);
    EXPECT_FLOAT_EQ(Object(*second, child.GetID())->sortPosition.x, 1100);
}
/// @brief Rebuilds color eligibility for direct material enabled changes and component lifetime.
TEST_F(ManagedFrameGeometryTest, RebuildsColorEligibilityForDirectMaterialEnabledChangesAndComponentLifetime)
{
    auto& owner = AddObject(2);
    owner.GetComponent<scene::MaterialComponent>()->enabled = false;
    scene::RenderFrameGeometryCache cache;
    RenderView(cache);
    const auto disabled = ExtractView({}, &cache);
    ASSERT_NE(cache.geometry, nullptr);
    const auto disabledGeometry = cache.geometry;
    ASSERT_EQ(disabled->Objects().size(), 1u);
    ASSERT_EQ(disabled->items.size(), 1u);
    EXPECT_FALSE(disabled->Objects()[0].colorEligible);
    EXPECT_FALSE(disabled->items[0].visible);
    EXPECT_FALSE(disabled->items[0].material.valid);

    // Public component and asset writes between views require no scene generation notification.
    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(m_asset);
    ASSERT_NE(material, nullptr);
    EditMaterialAuthoring(*material, [&](auto& values) { values.params["roughness"] = {0.87f}; });
    owner.GetComponent<scene::MaterialComponent>()->enabled = true;
    RenderView(cache, {}, 1200, 700, scene::UIRenderTargetView::GameViewport);
    EXPECT_NE(cache.geometry, disabledGeometry);
    const auto enabled = ExtractView({}, &cache);
    const auto enabledGeometry = cache.geometry;
    ASSERT_EQ(enabled->Objects().size(), 1u);
    ASSERT_EQ(enabled->items.size(), 1u);
    EXPECT_NE(&enabled->geometry.Read(), &disabled->geometry.Read());
    EXPECT_TRUE(enabled->Objects()[0].colorEligible);
    EXPECT_TRUE(enabled->items[0].visible);
    ASSERT_TRUE(enabled->items[0].material.valid);
    EXPECT_FLOAT_EQ(Roughness(enabled->items[0].material), 0.87f);
    EXPECT_EQ(enabled->frameStamp, disabled->frameStamp);
    EXPECT_FLOAT_EQ(enabled->Objects()[0].world.m[2][3], disabled->Objects()[0].world.m[2][3]);
    EXPECT_FALSE(disabled->Objects()[0].colorEligible);
    EXPECT_FALSE(disabled->items[0].visible);
    EXPECT_FALSE(disabled->items[0].material.valid);
    RenderView(cache);
    EXPECT_EQ(cache.geometry, enabledGeometry);

    owner.GetComponent<scene::MaterialComponent>()->enabled = false;
    RenderView(cache);
    const auto disabledAgain = ExtractView({}, &cache);
    EXPECT_NE(cache.geometry, enabledGeometry);
    ASSERT_EQ(disabledAgain->Objects().size(), 1u);
    ASSERT_EQ(disabledAgain->items.size(), 1u);
    EXPECT_FALSE(disabledAgain->Objects()[0].colorEligible);
    EXPECT_FALSE(disabledAgain->items[0].visible);
    EXPECT_FALSE(disabledAgain->items[0].material.valid);
    EXPECT_TRUE(enabled->Objects()[0].colorEligible);
    EXPECT_TRUE(enabled->items[0].visible);
    EXPECT_FLOAT_EQ(Roughness(enabled->items[0].material), 0.87f);

    // Exercise the public extractor directly as well: material lifetime changes affect eligibility,
    // while the caller keeps geometry stable. Missing material remains an eligible unassigned surface.
    const auto disabledAgainGeometry = cache.geometry;
    owner.RemoveComponent<scene::MaterialComponent>();
    const auto missing = ExtractView({}, &cache);
    EXPECT_NE(cache.geometry, disabledAgainGeometry);
    ASSERT_EQ(missing->Objects().size(), 1u);
    ASSERT_EQ(missing->items.size(), 1u);
    EXPECT_TRUE(missing->Objects()[0].colorEligible);
    EXPECT_TRUE(missing->items[0].visible);
    EXPECT_EQ(owner.GetComponent<scene::MaterialComponent>(), nullptr);
    EXPECT_FALSE(disabledAgain->Objects()[0].colorEligible);
    const auto missingGeometry = cache.geometry;
    auto& added = owner.AddComponent<scene::MaterialComponent>();
    testkit::BindMaterialAsset(added, m_asset);
    added.enabled = false;
    const auto addedDisabled = ExtractView({}, &cache);
    EXPECT_NE(cache.geometry, missingGeometry);
    ASSERT_EQ(addedDisabled->Objects().size(), 1u);
    ASSERT_EQ(addedDisabled->items.size(), 1u);
    EXPECT_FALSE(addedDisabled->Objects()[0].colorEligible);
    EXPECT_FALSE(addedDisabled->items[0].visible);
    EXPECT_TRUE(missing->Objects()[0].colorEligible);
    const auto addedDisabledGeometry = cache.geometry;
    owner.GetComponent<scene::MaterialComponent>()->enabled = true;
    const auto directEnabled = ExtractView({}, &cache);
    EXPECT_NE(cache.geometry, addedDisabledGeometry);
    ASSERT_EQ(directEnabled->Objects().size(), 1u);
    ASSERT_EQ(directEnabled->items.size(), 1u);
    EXPECT_TRUE(directEnabled->Objects()[0].colorEligible);
    EXPECT_TRUE(directEnabled->items[0].visible);
    ASSERT_TRUE(directEnabled->items[0].material.valid);
    EXPECT_FLOAT_EQ(Roughness(directEnabled->items[0].material), 0.87f);
    EXPECT_FALSE(addedDisabled->Objects()[0].colorEligible);
}
/// @brief Shares defaults once and reevaluates material edits in the next view.
TEST_F(MaterialExtractionSharingTest, SharesDefaultsOnceAndReevaluatesMaterialEditsInTheNextView)
{
    for (int i = 0; i < 8; ++i) AddObject(static_cast<float>(i + 2));

    const auto first = Extract();

    ASSERT_EQ(first->items.size(), 8u);
    EXPECT_EQ(m_backend.constantBufferUpdates, 1u);
    for (const auto& item : first->items) {
        EXPECT_TRUE(item.material.valid);
        EXPECT_EQ(item.material.paramsBuffer, first->items[0].material.paramsBuffer);
        EXPECT_FLOAT_EQ(Roughness(item.material), 0.65f);
    }
    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(m_asset);
    ASSERT_NE(material, nullptr);
    EditMaterialAuthoring(*material, [&](auto& values) { values.params["roughness"] = {0.73f}; });

    const auto second = Extract();

    EXPECT_EQ(m_backend.constantBufferUpdates, 2u);
    for (const auto& item : second->items) EXPECT_FLOAT_EQ(Roughness(item.material), 0.73f);
    EXPECT_FLOAT_EQ(Roughness(first->items[0].material), 0.65f);
}

/// @brief Overrides and presentation remain independent of shared defaults.
TEST_F(MaterialExtractionSharingTest, OverridesAndPresentationRemainIndependentOfSharedDefaults)
{
    AddObject();
    AddObject();
    auto& tint = *AddObject().GetComponent<scene::MaterialComponent>();
    EditMaterialAuthoring(tint, [&](auto& values) { values.paramOverrides["roughness"] = {0.1f}; });
    auto& integer = *AddObject().GetComponent<scene::MaterialComponent>();
    EditMaterialAuthoring(integer, [&](auto& values) { values.integerParamOverrides["flags"] = {4294967295ll}; });
    EditMaterialAuthoring(*AddObject().GetComponent<scene::MaterialComponent>(), [&](auto& values) { values.textureOverrides["albedo"] = ""; });
    auto& blend = *AddObject().GetComponent<scene::MaterialComponent>();
    EditMaterialAuthoring(blend, [&](auto& values) { values.hasBlendModeOverride = true; });
    EditMaterialAuthoring(blend, [&](auto& values) { values.blendModeOverride = r::BlendMode::ALPHA_BLEND; });
    auto& sided = *AddObject().GetComponent<scene::MaterialComponent>();
    EditMaterialAuthoring(sided, [&](auto& values) { values.hasDoubleSidedOverride = true; });
    EditMaterialAuthoring(sided, [&](auto& values) { values.doubleSidedOverride = true; });
    auto& queue = *AddObject().GetComponent<scene::MaterialComponent>();
    EditMaterialAuthoring(queue, [&](auto& values) { values.hasRenderQueueOverride = true; });
    EditMaterialAuthoring(queue, [&](auto& values) { values.renderQueueOverride = 2021; });
    auto& presentation = *AddObject().GetComponent<scene::MaterialComponent>();
    EditMaterialAuthoring(presentation, [&](auto& values) { values.hasPresentationDefaults = true; });
    EditMaterialAuthoring(presentation, [&](auto& values) { values.presentationParamDefaults["roughness"] = {0.2f}; });

    const auto output = Extract();

    ASSERT_EQ(output->items.size(), 9u);
    EXPECT_EQ(m_backend.constantBufferUpdates, 8u);
    EXPECT_EQ(output->items[0].material.paramsBuffer, output->items[1].material.paramsBuffer);
    for (size_t i = 2; i < output->items.size(); ++i)
        EXPECT_NE(output->items[i].material.paramsBuffer, output->items[0].material.paramsBuffer);
    EXPECT_FLOAT_EQ(Roughness(output->items[2].material), 0.1f);
    EXPECT_EQ(output->items[5].material.capabilities.blend, r::BlendMode::ALPHA_BLEND);
    EXPECT_TRUE(output->items[6].material.doubleSided);
    EXPECT_EQ(output->items[7].material.renderQueue, 2021);
    EXPECT_FLOAT_EQ(Roughness(output->items[8].material), 0.2f);
    ASSERT_NE(integer.material, nullptr);
    uint32_t flags = 0;
    std::memcpy(&flags, integer.material->paramData.data() + 88, sizeof(flags));
    EXPECT_EQ(flags, UINT32_MAX);
}

/// @brief Packing plan keeps distinct overrides beyond the variant limit across reload and reset.
TEST_F(MaterialExtractionSharingTest, PackingPlanKeepsDistinctOverridesBeyondTheVariantLimitAcrossReloadAndReset)
{
    std::vector<scene::EntityID> owners;
    for (uint32_t index = 0; index < 40; ++index) {
        auto& object = AddObject();
        owners.push_back(object.GetID());
        EditMaterialAuthoring(*object.GetComponent<scene::MaterialComponent>(), [&](auto& values) {
            values.paramOverrides["roughness"] = {static_cast<float>(index) / 64.0f};
            values.paramOverrides["albedo"] = {static_cast<float>(index) / 64.0f, 0.25f, 0.5f, 1};
            values.paramOverrides["uvTiling"] = {2, 3};
            values.paramOverrides["alphaCutoff"] = {0.125f};
        });
    }
    const auto verify = [&](const std::shared_ptr<const r::RenderInputs>& output, bool edited) {
        ASSERT_EQ(output->items.size(), owners.size());
        for (size_t index = 0; index < owners.size(); ++index) {
            const auto& material = output->items[index].material;
            ASSERT_TRUE(material.valid);
            EXPECT_FLOAT_EQ(Roughness(material), edited && index == 0 ? 0.875f : static_cast<float>(index) / 64.0f);
            const auto value = [&](size_t offset) {
                float result = 0;
                std::memcpy(&result, material.gbufferParams.data() + offset, sizeof(result));
                return result;
            };
            EXPECT_FLOAT_EQ(value(0), static_cast<float>(index) / 64.0f);
            EXPECT_FLOAT_EQ(value(48), 2);
            EXPECT_FLOAT_EQ(value(52), 3);
            EXPECT_FLOAT_EQ(value(64), 0.125f);
        }
    };
    const auto first = Extract();
    ASSERT_NO_FATAL_FAILURE(verify(first, false));
    const auto shader = first->items[0].material.shader;
    m_backend.shaderSize = 160;
    for (auto& variable : m_backend.shaderVars) {
        if (variable.name == "albedo") {
            variable.offset = 112;
        }
        if (variable.name == "metallic") {
            variable.offset = 96;
        }
        if (variable.name == "roughness") {
            variable.offset = 100;
        }
    }
    ASSERT_TRUE(m_resources->Shaders().Reload(ShaderPath("Shared.hlsl")));
    auto* firstMaterial = m_scene.GetComponent<scene::MaterialComponent>(owners[0]);
    ASSERT_NE(firstMaterial, nullptr);
    EditMaterialAuthoring(*firstMaterial, [&](auto& values) { values.paramOverrides["roughness"] = {0.875f}; });
    const auto reloaded = Extract();
    ASSERT_NO_FATAL_FAILURE(verify(reloaded, true));
    EXPECT_EQ(reloaded->items[0].material.shader, shader);
    EXPECT_FALSE(reloaded->items[0].material.directGBufferParams);
    EXPECT_FLOAT_EQ(Roughness(first->items[0].material), 0);
    m_resources->Lifetime().Reset();
    ASSERT_NO_FATAL_FAILURE(verify(Extract(), true));
}

/// @brief Packing plan rechecks in place native type changes and successful reload.
TEST_F(MaterialExtractionSharingTest, PackingPlanRechecksInPlaceNativeTypeChangesAndSuccessfulReload)
{
    m_backend.shaderVars.push_back({"normalStrength", 68, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::UInt});
    auto& object = AddObject();
    EditMaterialAuthoring(*object.GetComponent<scene::MaterialComponent>(), [&](auto& values) {
        values.paramOverrides["normalStrength"] = {0.75f};
        values.paramOverrides["roughness"] = {0.25f};
    });
    const auto authoring = asset::ReadMaterialAuthoring(m_asset);
    ASSERT_TRUE(authoring);
    // Material import can change reference spelling; mutate the exact shader resource key used by extraction.
    const std::string shaderReference = authoring->Data().shaderPath;
    const auto shader = m_resources->Shaders().Load(shaderReference);
    ASSERT_TRUE(shader.IsValid());
    ASSERT_NE(m_backend.lastCreatedShader, nullptr);
    auto* native = m_backend.lastCreatedShader;
    const auto* descriptor = &native->GetDescriptor();
    const auto shaderVersion = m_resources->Shaders().Version();
    bool changed = false;
    m_backend.beforeConstantBufferCreate = [&] {
        auto variables = m_backend.shaderVars;
        variables.back().varType = r::ShaderVarType::Float;
        native->SetVariables(variables);
        changed = true;
    };
    const auto output = Extract();
    ASSERT_TRUE(changed);
    EXPECT_EQ(&native->GetDescriptor(), descriptor);
    EXPECT_EQ(m_resources->Shaders().Version(), shaderVersion);
    ASSERT_EQ(output->items.size(), 1u);
    ASSERT_TRUE(output->items[0].material.valid);
    // The bounded synchronization retry derives current bytes; packing must reject its earlier UInt copy plan.
    EXPECT_EQ(output->items[0].material.shader, shader);
    EXPECT_FLOAT_EQ(Roughness(output->items[0].material), 0.25f);
    float strength = 0;
    std::memcpy(&strength, output->items[0].material.gbufferParams.data() + 24, sizeof(strength));
    EXPECT_FLOAT_EQ(strength, 0.75f);

    m_backend.shaderVars.back().varType = r::ShaderVarType::Float;
    ASSERT_TRUE(m_resources->Shaders().Reload(shaderReference));
    EXPECT_GT(m_resources->Shaders().Version(), shaderVersion);
    const auto recovered = Extract();
    ASSERT_EQ(recovered->items.size(), 1u);
    ASSERT_TRUE(recovered->items[0].material.valid);
    EXPECT_EQ(recovered->items[0].material.shader, shader);
    EXPECT_FLOAT_EQ(Roughness(recovered->items[0].material), 0.25f);
    std::memcpy(&strength, recovered->items[0].material.gbufferParams.data() + 24, sizeof(strength));
    EXPECT_FLOAT_EQ(strength, 0.75f);
    EXPECT_EQ(output->items[0].material.shader, shader);
}

/// @brief Material state resolves lazy assets and keeps missing component ordinals independent.
TEST_F(MaterialExtractionSharingTest, MaterialStateResolvesLazyAssetsAndKeepsMissingComponentOrdinalsIndependent)
{
    AddObject().RemoveComponent<scene::MaterialComponent>();
    asset::MaterialAssetAuthoring values;
    values.shaderPath = ShaderPath("Shared.hlsl");
    values.blendMode = r::BlendMode::ALPHA_BLEND;
    values.renderQueue = 2073;
    values.doubleSided = true;
    values.depthBias = -7;
    values.depthBiasSlope = 1.25f;
    values.params["clearcoat"] = {0.4f};
    const auto path = m_temp.File("LazyState.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, values));
    auto& lazy = *AddObject().GetComponent<scene::MaterialComponent>();
    lazy.SetMaterialPath(path);
    EXPECT_FALSE(lazy.GetMaterialAsset().IsValid());
    auto& presentation = *AddObject().GetComponent<scene::MaterialComponent>();
    presentation.visible = false;
    EditMaterialAuthoring(presentation, [&](auto& state) {
        state.hasPresentationDefaults = true;
        state.presentationRenderQueue = 3051;
        state.presentationDoubleSided = true;
        state.hasRenderQueueOverride = true;
        state.renderQueueOverride = 2019;
        state.hasDoubleSidedOverride = true;
        state.doubleSidedOverride = false;
    });
    auto& missing = *AddObject().GetComponent<scene::MaterialComponent>();
    testkit::BindMaterialReference(missing, "", asset::AssetHandle<asset::MaterialAsset>{});
    missing.visible = false;
    EditMaterialAuthoring(missing, [&](auto& state) {
        state.hasBlendModeOverride = true;
        state.blendModeOverride = r::BlendMode::ALPHA_BLEND;
        state.hasPresentationDefaults = true;
        state.presentationRenderQueue = 3037;
    });

    const auto output = Extract();

    ASSERT_EQ(output->items.size(), 4u);
    EXPECT_TRUE(output->items[0].material.valid);
    EXPECT_TRUE(output->items[0].material.doubleSided);
    const auto& loaded = output->items[1].material;
    EXPECT_TRUE(lazy.GetMaterialAsset().IsValid());
    EXPECT_TRUE(loaded.valid);
    EXPECT_EQ(loaded.capabilities.blend, r::BlendMode::ALPHA_BLEND);
    EXPECT_TRUE(loaded.capabilities.advancedLobe);
    EXPECT_EQ(loaded.renderQueue, 2073);
    EXPECT_TRUE(loaded.doubleSided);
    EXPECT_EQ(loaded.depthBias, -7);
    EXPECT_FLOAT_EQ(loaded.depthBiasSlope, 1.25f);
    EXPECT_EQ(output->items[2].material.renderQueue, 2019);
    EXPECT_FALSE(output->items[2].material.doubleSided);
    EXPECT_EQ(output->items[3].material.capabilities.blend, r::BlendMode::ALPHA_BLEND);
    EXPECT_FALSE(output->items[3].material.capabilities.gbufferEquivalentShader);
    EXPECT_EQ(output->items[3].material.renderQueue, 3037);
    EXPECT_TRUE(output->items[3].material.doubleSided);
    EXPECT_EQ(output->items[3].material.depthBias, 0);
    EXPECT_FLOAT_EQ(output->items[3].material.depthBiasSlope, 0.0f);
}

/// @brief Material state rejects moved slot edits and same handle replacement during earlier slot synchronization.
TEST_F(MaterialExtractionSharingTest, MaterialStateRejectsMovedSlotEditsAndSameHandleReplacementDuringEarlierSlotSynchronization)
{
    AddObject();
    asset::Model model;
    for (int i = 0; i < 2; ++i) {
        model.meshes.push_back(std::make_unique<r::Mesh>());
        model.meshes.back()->indexCount = 3;
    }
    auto& owner = m_scene.CreateGameObject("Moving material slots");
    scene::SkinnedMeshRenderer skinned;
    skinned.model = &model;
    owner.AddComponent<scene::SkinnedMeshRenderer>(skinned);
    auto& component = owner.AddComponent<scene::MaterialComponent>();
    testkit::BindMaterialAsset(component, m_asset);
    component.ResizeSlots(2);
    component.RawSlotAt(0).visible = false;
    testkit::BindMaterialReference(component.RawSlotAt(1), "Selected.mat", m_asset);
    component.RawSlotAt(1).visible = false;
    const auto oldSlot = component.RawSlotAt(1).ReadAuthoring();
    const auto oldAsset = asset::ReadMaterialAuthoring(m_asset);
    bool changed = false;
    m_backend.beforeConstantBufferCreate = [&] {
        EditMaterialAuthoring(component.RawSlotAt(1), [&](auto& values) {
            values.paramOverrides["clearcoat"] = {0};
            values.hasBlendModeOverride = true;
            values.blendModeOverride = r::BlendMode::OPAQUE_BLEND;
            values.hasRenderQueueOverride = true;
            values.renderQueueOverride = 2081;
            values.hasDoubleSidedOverride = true;
            values.doubleSidedOverride = false;
        });
        component.extraSlots.reserve(component.extraSlots.capacity() + 8);
        auto replacement = oldAsset->Data();
        replacement.params["clearcoat"] = {0.6f};
        replacement.blendMode = r::BlendMode::ALPHA_BLEND;
        replacement.renderQueue = 2093;
        replacement.doubleSided = true;
        replacement.depthBias = 9;
        replacement.depthBiasSlope = -0.75f;
        ASSERT_TRUE(asset::SaveMaterialAssetToFile(m_materialPath, replacement));
        ASSERT_EQ(asset::AssetManager::ReloadPath(m_materialPath), 1);
        changed = true;
    };

    const auto output = Extract();

    ASSERT_TRUE(changed);
    ASSERT_EQ(output->items.size(), 3u);
    EXPECT_NE(component.RawSlotAt(1).ReadAuthoring(), oldSlot);
    EXPECT_EQ(asset::AssetManager::Load<asset::MaterialAsset>(m_materialPath), m_asset);
    EXPECT_NE(asset::ReadMaterialAuthoring(m_asset), oldAsset);
    const auto& assetState = output->items[1].material;
    EXPECT_TRUE(assetState.capabilities.advancedLobe);
    EXPECT_EQ(assetState.capabilities.blend, r::BlendMode::ALPHA_BLEND);
    EXPECT_EQ(assetState.renderQueue, 2093);
    EXPECT_TRUE(assetState.doubleSided);
    const auto& slotState = output->items[2].material;
    EXPECT_FALSE(slotState.capabilities.advancedLobe);
    EXPECT_EQ(slotState.capabilities.blend, r::BlendMode::OPAQUE_BLEND);
    EXPECT_EQ(slotState.renderQueue, 2081);
    EXPECT_FALSE(slotState.doubleSided);
    EXPECT_EQ(slotState.depthBias, 9);
    EXPECT_FLOAT_EQ(slotState.depthBiasSlope, -0.75f);
    EXPECT_EQ(assetState.depthBias, 9);
    EXPECT_FLOAT_EQ(assetState.depthBiasSlope, -0.75f);
}

/// @brief Material state rechecks shader capabilities after native reload within the extraction.
TEST_F(MaterialExtractionSharingTest, MaterialStateRechecksShaderCapabilitiesAfterNativeReloadWithinTheExtraction)
{
    AddObject();
    auto& hidden = *AddObject().GetComponent<scene::MaterialComponent>();
    hidden.visible = false;
    bool reloaded = false;
    m_backend.beforeConstantBufferCreate = [&] {
        ASSERT_TRUE(WriteShader("Shared.hlsl", kLambertShaderDeclaration));
        ASSERT_TRUE(m_resources->Shaders().ReloadAll());
        reloaded = true;
    };

    const auto output = Extract();

    ASSERT_TRUE(reloaded);
    ASSERT_EQ(output->items.size(), 2u);
    EXPECT_FALSE(output->items[1].visible);
    EXPECT_FALSE(output->items[1].material.capabilities.gbufferEquivalentShader);
    EXPECT_FALSE(output->items[1].material.valid);
}

/// @brief Keeps projected texture requests and skin contracts distinct.
TEST_F(MaterialExtractionSharingTest, KeepsProjectedTextureRequestsAndSkinContractsDistinct)
{
    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(m_asset);
    ASSERT_NE(material, nullptr);
    EditMaterialAuthoring(*material, [&](auto& values) { values.textures["albedo"] = m_temp.File("Pending.png").generic_string(); });
    auto& first = AddObject(2);
    AddObject(20);
    AddObject(2);
    asset::Model model;
    model.meshes.push_back(std::make_unique<r::Mesh>());
    model.meshes[0]->indexCount = 3;
    scene::SkinnedMeshRenderer skinned;
    skinned.model = &model;
    first.AddComponent<scene::SkinnedMeshRenderer>(skinned);

    const auto output = Extract();

    ASSERT_EQ(output->items.size(), 4u);
    // テクスチャ付きの既定材質は、投影サイズを 2 の冪の区間へ切り上げた要求ごとに同期結果を共有する。
    // items[0] と items[3] はスキンなしで同じ区間 (64 px) なので共有し、items[2] は別の区間 (32 px) なので共有しない。
    // スキンありの items[1] は鍵 (スキンの有無) が違うので、どれとも共有しない。同期 (定数バッファの更新) は 2 回。
    EXPECT_EQ(m_backend.constantBufferUpdates, 2u);
    EXPECT_NE(output->items[0].material.paramsBuffer, output->items[2].material.paramsBuffer);
    EXPECT_EQ(output->items[0].material.paramsBuffer, output->items[3].material.paramsBuffer);
    EXPECT_NE(output->items[0].material.paramsBuffer, output->items[1].material.paramsBuffer);
    ASSERT_NE(m_resources->Get(output->items[1].material.shader), nullptr);
    EXPECT_EQ(m_resources->Get(output->items[1].material.shader)->GetPath(), r::ERROR_SKINNED_SHADER);
}

/// @brief Ray inputs keep per object synchronization and canonical surface values.
TEST_F(MaterialExtractionSharingTest, RayInputsKeepPerObjectSynchronizationAndCanonicalSurfaceValues)
{
    AddObject();
    AddObject();

    const auto output = Extract(true);

    ASSERT_EQ(output->items.size(), 2u);
    EXPECT_EQ(m_backend.constantBufferUpdates, 2u);
    EXPECT_NE(output->items[0].material.paramsBuffer, output->items[1].material.paramsBuffer);
    EXPECT_EQ(renderer::RayMaterialOf(output->items[0].material).surface, renderer::RayMaterialOf(output->items[1].material).surface);
    EXPECT_FLOAT_EQ(renderer::RayMaterialOf(output->items[0].material).surface.roughness, 0.65f);
}

/// @brief Shader reload and resource reset cannot reuse previous extraction bindings.
TEST_F(MaterialExtractionSharingTest, ShaderReloadAndResourceResetCannotReusePreviousExtractionBindings)
{
    AddObject();
    AddObject();
    const auto first = Extract();
    m_backend.shaderSize = 112;
    m_backend.shaderVars[2].offset = 100;
    ASSERT_TRUE(m_resources->Shaders().ReloadAll());

    const auto reloaded = Extract();

    EXPECT_EQ(m_backend.constantBufferUpdates, 2u);
    EXPECT_FLOAT_EQ(Roughness(reloaded->items[0].material), 0.65f);
    m_resources->Lifetime().Reset();
    // Reset は生きている持ち主 (粒子・デカール・スキニング) の資源も作り直し、その初期転送も数に入る。抽出が足す分だけを数えるため、Reset 直後を基準にする。
    const auto updatesAfterReset = m_backend.constantBufferUpdates;

    const auto reset = Extract();

    EXPECT_EQ(m_backend.constantBufferUpdates, updatesAfterReset + 1u);
    ASSERT_NE(m_resources->Get(reset->items[0].material.paramsBuffer), nullptr);
    EXPECT_FLOAT_EQ(Roughness(first->items[0].material), 0.65f);
    EXPECT_FLOAT_EQ(Roughness(reset->items[0].material), 0.65f);
}

/// @brief Shader capabilities reconsider non GUID project priority after raw fallback was prepared.
TEST_F(MaterialExtractionSharingTest, ShaderCapabilitiesReconsiderNonGuidProjectPriorityAfterRawFallbackWasPrepared)
{
    const auto rawRoot = m_temp.File("RawFallback");
    ASSERT_TRUE(util::dir_util::EnsureDirectory(rawRoot));
    std::error_code error;
    const auto previousDirectory = std::filesystem::current_path(error);
    ASSERT_FALSE(error);
    struct RestoreDirectory {
        std::filesystem::path path;
        ~RestoreDirectory() {
            std::error_code restoreError;
            std::filesystem::current_path(path, restoreError);
            EXPECT_FALSE(restoreError);
        }
    } restore{previousDirectory};
    std::filesystem::current_path(rawRoot, error);
    ASSERT_FALSE(error);
    const std::string reference = "PreparedReferenceFallbackFixture.hlsl";
    const auto rawPath = rawRoot / reference;
    const auto projectPath = m_temp.File(reference);
    const auto writeShader = [](const std::filesystem::path& path, std::string_view declaration) {
        const std::string source = util::path_util::ToUtf8(path);
        return util::file_io::WriteText(source, "float4 PSMain() : SV_Target { return 1; }\n")
            && util::file_io::WriteText(source + ".meta", "[shader]\n" + std::string(declaration));
    };
    ASSERT_TRUE(writeShader(rawPath, kSurfaceShaderDeclaration));
    ASSERT_EQ(asset::AssetManager::ResolveAssetPath(reference), reference);
    EXPECT_TRUE(asset::ResolveShaderCapabilities(reference).SupportsGBuffer());
    EXPECT_TRUE(asset::ResolveShaderCapabilities(reference).SupportsGBuffer());

    ASSERT_TRUE(writeShader(projectPath, kLambertShaderDeclaration));
    EXPECT_EQ(asset::AssetManager::ResolveAssetPath(reference), projectPath.generic_string());
    const auto project = asset::ResolveShaderCapabilities(reference);
    EXPECT_EQ(project.surface, r::ShaderSurfaceContract::LAMBERT);
    EXPECT_FALSE(project.SupportsGBuffer());
    ASSERT_TRUE(std::filesystem::remove(projectPath, error));
    ASSERT_FALSE(error);
    EXPECT_TRUE(asset::ResolveShaderCapabilities(reference).SupportsGBuffer());
    ASSERT_TRUE(writeShader(projectPath, kLambertShaderDeclaration));
    EXPECT_EQ(asset::ResolveShaderCapabilities(reference).surface, r::ShaderSurfaceContract::LAMBERT);
}

/// @brief Instance parts share material bindings and preserve placement and LOD identity.
TEST_F(MaterialExtractionSharingTest, InstancePartsShareMaterialBindingsAndPreservePlacementAndLodIdentity)
{
    auto* materialAsset = asset::AssetManager::Get<asset::MaterialAsset>(m_asset);
    ASSERT_NE(materialAsset, nullptr);
    EditMaterialAuthoring(*materialAsset, [&](auto& values) { values.textures["albedo"] = m_temp.File("Pending.png").generic_string(); });
    const auto file = m_temp.File("Instances.fzdata").generic_string();
    ASSERT_TRUE(asset::DataAssetRegistry::Create(file, asset::InstanceSetAsset::TYPE_NAME));
    auto* base = asset::DataAssetRegistry::Resolve(file);
    ASSERT_NE(base, nullptr);
    ASSERT_EQ(std::string_view(base->GetTypeName()), asset::InstanceSetAsset::TYPE_NAME);
    auto* definition = static_cast<asset::InstanceSetAsset*>(base);
    const std::array<asset::InstanceMeshPart, 2> parts{{{"primitive:cube", m_materialPath, 0}, {"primitive:cube", m_materialPath, 1}}};
    const std::array<float, 2> heights{0.2f, 0.0f};
    const std::array<r::InstancePlacement, 1> placements{{{7, {1, 2, 3}, {}, {1, 1, 1}, true}}};
    ASSERT_TRUE(definition->Replace(parts, heights, placements));
    for (int i = 0; i < 4; ++i) {
        auto& go = m_scene.CreateGameObject("Instance batch");
        auto& component = go.AddComponent<scene::InstancedMeshComponent>();
        component.m_instanceSetRef.path = file;
        component.m_maxDistance = 90 + static_cast<float>(i);
    }

    const auto output = Extract();

    ASSERT_EQ(output->View().instances.size(), 4u);
    EXPECT_EQ(m_backend.constantBufferUpdates, 1u);
    const auto buffer = output->View().instances[0].parts[0].mesh.material.paramsBuffer;
    for (size_t i = 0; i < output->View().instances.size(); ++i) {
        const auto& batch = output->View().instances[i];
        EXPECT_EQ(batch.data, definition->Snapshot());
        EXPECT_FLOAT_EQ(batch.maxDistance, 90 + static_cast<float>(i));
        ASSERT_EQ(batch.parts.size(), 2u);
        EXPECT_EQ(batch.parts[0].lod, 0u);
        EXPECT_EQ(batch.parts[1].lod, 1u);
        EXPECT_EQ(batch.parts[0].mesh.material.paramsBuffer, buffer);
        EXPECT_EQ(batch.parts[1].mesh.material.paramsBuffer, buffer);
    }
    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(m_asset);
    ASSERT_NE(material, nullptr);
    EditMaterialAuthoring(*material, [&](auto& values) { values.params["roughness"] = {0.8f}; });

    const auto changed = Extract();

    EXPECT_EQ(m_backend.constantBufferUpdates, 2u);
    EXPECT_FLOAT_EQ(Roughness(changed->View().instances[3].parts[1].mesh.material), 0.8f);
    EXPECT_FLOAT_EQ(Roughness(output->View().instances[0].parts[0].mesh.material), 0.65f);
}

/// @brief LOD を混ぜる幅と影の LOD の下限はコンポーネントから、色の倍率は配置アセットの部品から、描画の入力へ届く。
TEST_F(MaterialExtractionSharingTest, InstanceBlendSettingsAndPartTintsReachTheRenderInput)
{
    const auto file = m_temp.File("Blend.fzdata").generic_string();
    ASSERT_TRUE(asset::DataAssetRegistry::Create(file, asset::InstanceSetAsset::TYPE_NAME));
    auto* definition = static_cast<asset::InstanceSetAsset*>(asset::DataAssetRegistry::Resolve(file));
    ASSERT_NE(definition, nullptr);
    const math::Vector3 tint{0.8f, 1.1f, 0.9f};
    const std::array<asset::InstanceMeshPart, 2> parts{{{"primitive:cube", m_materialPath, 0}, {"primitive:cube", m_materialPath, 1, tint}}};
    const std::array<float, 2> heights{0.2f, 0.0f};
    const std::array<r::InstancePlacement, 1> placements{{{7, {1, 2, 3}, {}, {1, 1, 1}, true}}};
    ASSERT_TRUE(definition->Replace(parts, heights, placements));
    m_scene.CreateGameObject("Default").AddComponent<scene::InstancedMeshComponent>().m_instanceSetRef.path = file;
    auto& blending = m_scene.CreateGameObject("Blending").AddComponent<scene::InstancedMeshComponent>();
    blending.m_instanceSetRef.path = file;
    blending.m_lodBlend = 1.7f;
    blending.m_shadowLod = 1;

    const auto output = Extract();

    ASSERT_EQ(output->View().instances.size(), 2u);
    const auto& untouched = output->View().instances[0];
    EXPECT_FLOAT_EQ(untouched.lodBlend, 1.0f);
    EXPECT_EQ(untouched.shadowLod, 0u);
    const auto& input = output->View().instances[1];
    EXPECT_FLOAT_EQ(input.lodBlend, 1.7f);
    EXPECT_EQ(input.shadowLod, 1u);
    ASSERT_EQ(input.parts.size(), 2u);
    EXPECT_VEC3_NEAR(input.parts[0].tint, math::Vector3::ONE, 0.0f);
    EXPECT_VEC3_NEAR(input.parts[1].tint, tint, 0.0f);
}

/// @brief 同じ描画デバイスで Play を再開すると、配置パーツは停止時に解放した材質を同じパスから読み直す。
TEST_F(MaterialExtractionSharingTest, InstancePartsReloadReleasedMaterialOnNextPlay)
{
    const auto file = m_temp.File("PlayInstances.fzdata").generic_string();
    const auto path = m_temp.File("PlayLeaves.mat").generic_string();
    ASSERT_TRUE(asset::DataAssetRegistry::Create(file, asset::InstanceSetAsset::TYPE_NAME));
    auto* definition = static_cast<asset::InstanceSetAsset*>(asset::DataAssetRegistry::Resolve(file));
    ASSERT_NE(definition, nullptr);
    const std::array<asset::InstanceMeshPart, 1> parts{{{"primitive:cube", path, 0}}};
    const std::array<float, 1> heights{0.0f};
    const std::array<r::InstancePlacement, 1> placements{{{7, {1, 2, 3}, {}, {1, 1, 1}, true}}};
    ASSERT_TRUE(definition->Replace(parts, heights, placements));

    // 同じパスで粗さを変え、前回の描画結果が残っているだけの場合も検出する。
    constexpr float FIRST_ROUGHNESS = 0.42f;
    constexpr float NEXT_ROUGHNESS = 0.78f;
    CheckInstancePlayCycle(file, path, FIRST_ROUGHNESS);
    CheckInstancePlayCycle(file, path, NEXT_ROUGHNESS);
}

/// @brief 配置定義のパーツを入れ替えると、次の抽出から新しい材質と LOD で描く。ほかの定義のパーツは変わらない。
TEST_F(MaterialExtractionSharingTest, InstancePartsFollowTheirOwnReplacedDefinition)
{
    constexpr float SMOOTH = 0.3f;
    constexpr float ROUGH = 0.9f;
    const auto makeMaterial = [&](const char* name, float roughness) {
        asset::MaterialAssetAuthoring material;
        material.shaderPath = ShaderPath("Shared.hlsl");
        material.params["roughness"] = {roughness};
        const auto path = m_temp.File(name).generic_string();
        EXPECT_TRUE(asset::SaveMaterialAssetToFile(path, material));
        return path;
    };
    const auto smooth = makeMaterial("Smooth.mat", SMOOTH);
    const auto rough = makeMaterial("Rough.mat", ROUGH);
    const std::array<r::InstancePlacement, 1> placements{{{7, {1, 2, 3}, {}, {1, 1, 1}, true}}};
    const std::array<asset::InstanceMeshPart, 1> smoothPart{{{"primitive:cube", smooth, 0}}};
    const std::array<asset::InstanceMeshPart, 1> roughPart{{{"primitive:cube", rough, 0}}};
    const std::array<asset::InstanceMeshPart, 2> bothParts{{{"primitive:cube", smooth, 0}, {"primitive:cube", rough, 1}}};
    const std::array<float, 1> oneLod{0.0f};
    const std::array<float, 2> twoLods{0.2f, 0.0f};
    const auto makeDefinition = [&](const char* name) {
        const auto file = m_temp.File(name).generic_string();
        EXPECT_TRUE(asset::DataAssetRegistry::Create(file, asset::InstanceSetAsset::TYPE_NAME));
        auto* definition = static_cast<asset::InstanceSetAsset*>(asset::DataAssetRegistry::Resolve(file));
        EXPECT_TRUE(definition && definition->Replace(smoothPart, oneLod, placements));
        m_scene.CreateGameObject(name).AddComponent<scene::InstancedMeshComponent>().m_instanceSetRef.path = file;
        return definition;
    };
    auto* changing = makeDefinition("Changing.fzdata");
    ASSERT_NE(changing, nullptr);
    ASSERT_NE(makeDefinition("Steady.fzdata"), nullptr);
    const auto checkParts = [&](const std::vector<float>& expected) {
        const auto output = Extract();
        const auto& instances = output->View().instances;
        ASSERT_EQ(instances.size(), 2u);
        ASSERT_EQ(instances[0].parts.size(), expected.size());
        for (size_t i = 0; i < expected.size(); ++i) {
            EXPECT_EQ(instances[0].parts[i].lod, i);
            EXPECT_FLOAT_EQ(Roughness(instances[0].parts[i].mesh.material), expected[i]);
        }
        ASSERT_EQ(instances[1].parts.size(), 1u);
        EXPECT_FLOAT_EQ(Roughness(instances[1].parts[0].mesh.material), SMOOTH);
    };

    checkParts({SMOOTH});
    checkParts({SMOOTH});
    // パーツの数が同じまま、材質だけが替わる。
    ASSERT_TRUE(changing->Replace(roughPart, oneLod, placements));
    checkParts({ROUGH});
    checkParts({ROUGH});
    // パーツと LOD が増え、また減る。
    ASSERT_TRUE(changing->Replace(bothParts, twoLods, placements));
    checkParts({SMOOTH, ROUGH});
    ASSERT_TRUE(changing->Replace(roughPart, oneLod, placements));
    checkParts({ROUGH});
}

/// @brief 配置パーツのメッシュを読み直すと、次の抽出から新しいメッシュで描く。解決済みの参照を持ち越しても、古いメッシュは残らない。
TEST_F(MaterialExtractionSharingTest, InstancePartsFollowTheReloadedMeshFile)
{
    struct MeshFile {
        asset::FzMeshHeader header{{'F', 'Z', 'M', 'H'}, 1u, 0u, 3u, 3u, {}, 1.0f}; ///< 頂点と索引の件数を指定するヘッダー。
        std::array<asset::FzVertexV1, 3> vertices{}; ///< 三角形 1 枚の頂点。
        std::array<uint32_t, 6> indices{0, 1, 2, 2, 1, 0}; ///< 読み直した後の件数を変えるため、三角形 2 枚ぶんを持つ。
    } mesh;
    mesh.vertices[1].position[0] = 1.0f;
    mesh.vertices[2].position[1] = 1.0f;
    const auto writeMesh = [&](uint32_t indexCount) {
        mesh.header.indexCount = indexCount;
        return util::file_io::WriteBinary(m_temp.File("placed.mesh"), &mesh, sizeof(mesh));
    };
    ASSERT_TRUE(writeMesh(3u));
    const std::string reference = "Assets/placed.mesh";
    const auto file = m_temp.File("PlacedMesh.fzdata").generic_string();
    ASSERT_TRUE(asset::DataAssetRegistry::Create(file, asset::InstanceSetAsset::TYPE_NAME));
    auto* definition = static_cast<asset::InstanceSetAsset*>(asset::DataAssetRegistry::Resolve(file));
    ASSERT_NE(definition, nullptr);
    const std::array<asset::InstanceMeshPart, 1> parts{{{reference, m_materialPath, 0}}};
    const std::array<float, 1> heights{0.0f};
    const std::array<r::InstancePlacement, 1> placements{{{7, {1, 2, 3}, {}, {1, 1, 1}, true}}};
    ASSERT_TRUE(definition->Replace(parts, heights, placements));
    m_scene.CreateGameObject("Placed mesh").AddComponent<scene::InstancedMeshComponent>().m_instanceSetRef.path = file;
    const auto drawnIndexCount = [&]() -> uint32_t {
        const auto output = Extract();
        const auto& instances = output->View().instances;
        return instances.size() == 1u && instances[0].parts.size() == 1u ? instances[0].parts[0].mesh.Geometry().indexCount : 0u;
    };

    EXPECT_EQ(drawnIndexCount(), 3u);
    EXPECT_EQ(drawnIndexCount(), 3u);

    // アンロードはアセットの世代を進めない。持ち越したハンドルが無効になったことだけが手がかりになる。
    ASSERT_TRUE(writeMesh(6u));
    asset::AssetManager::Unload<asset::Model>(reference);
    EXPECT_EQ(drawnIndexCount(), 6u);
    EXPECT_EQ(drawnIndexCount(), 6u);
}

/// @brief 初めて描く配置セットのメッシュは、まとめて 1 度だけ先読みに頼む。読めないメッシュが残っても、毎フレームは頼み直さない。
TEST_F(MaterialExtractionSharingTest, NewInstancePartsArePreloadedOnlyOnce)
{
    struct Workers {
        Workers() { TaskSystem::Init(2); }
        ~Workers() { TaskSystem::Shutdown(); }
    } const workers;
    const auto submitted = [] {
        const auto stats = TaskSystem::GetStats();
        return stats.completedCount + static_cast<uint64_t>(stats.queuedCount) + static_cast<uint64_t>(stats.activeCount);
    };
    struct MeshFile {
        asset::FzMeshHeader header{{'F', 'Z', 'M', 'H'}, 1u, 0u, 3u, 3u, {}, 1.0f}; ///< 三角形 1 枚のヘッダー。
        std::array<asset::FzVertexV1, 3> vertices{}; ///< 三角形 1 枚の頂点。
        std::array<uint32_t, 3> indices{0, 1, 2}; ///< 三角形 1 枚の添字。
    } mesh;
    mesh.vertices[1].position[0] = 1.0f;
    mesh.vertices[2].position[1] = 1.0f;
    const std::array<const char*, 4> names{"First.mesh", "Second.mesh", "Third.mesh", "Missing.mesh"};
    for (size_t index = 0; index < names.size(); ++index) {
        if (index != 3) {
            ASSERT_TRUE(util::file_io::WriteBinary(m_temp.File(names[index]), &mesh, sizeof(mesh)));
        }
        const auto file = m_temp.File(std::string(names[index]) + ".fzdata").generic_string();
        ASSERT_TRUE(asset::DataAssetRegistry::Create(file, asset::InstanceSetAsset::TYPE_NAME));
        auto* definition = static_cast<asset::InstanceSetAsset*>(asset::DataAssetRegistry::Resolve(file));
        ASSERT_NE(definition, nullptr);
        const std::array<asset::InstanceMeshPart, 1> parts{{{std::string("Assets/") + names[index], m_materialPath, 0}}};
        const std::array<float, 1> heights{0.0f};
        const std::array<r::InstancePlacement, 1> placements{{{7, {1, 2, 3}, {}, {1, 1, 1}, true}}};
        ASSERT_TRUE(definition->Replace(parts, heights, placements));
        m_scene.CreateGameObject(names[index]).AddComponent<scene::InstancedMeshComponent>().m_instanceSetRef.path = file;
    }
    const uint64_t before = submitted();

    EXPECT_EQ(Extract()->View().instances.size(), 3u);

    const uint64_t afterFirst = submitted();
    EXPECT_GT(afterFirst, before);
    EXPECT_EQ(Extract()->View().instances.size(), 3u);
    EXPECT_EQ(submitted(), afterFirst);
}

/// @brief Paint preview is view local and leaves scene and shared geometry unchanged.
TEST_F(MaterialExtractionSharingTest, PaintPreviewIsViewLocalAndLeavesSceneAndSharedGeometryUnchanged)
{
    const auto file = m_temp.File("Preview.fzdata").generic_string();
    ASSERT_TRUE(asset::DataAssetRegistry::Create(file, asset::InstanceSetAsset::TYPE_NAME));
    auto* definition = static_cast<asset::InstanceSetAsset*>(asset::DataAssetRegistry::Resolve(file));
    ASSERT_NE(definition, nullptr);
    const std::array<asset::InstanceMeshPart, 1> parts{{{"primitive:cube", m_materialPath, 0}}};
    const std::array<float, 1> heights{0.0f};
    ASSERT_TRUE(definition->Replace(parts, heights, {}));
    auto data = std::make_shared<r::InstanceSetData>();
    data->placements.push_back({9, {1, 2, 3}, {0, 0.3f, 0}, {2, 2, 2}, true});
    const std::array<scene::RenderInstancePreview, 1> previews{{{file, data, math::Matrix4::Identity(), 71, true}}};
    scene::RenderSystemUIOptions ui;
    ui.instancePreviews = previews;
    r::Camera camera;
    r::RenderSettings settings;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    scene::RenderFrameGeometryCache cache;
    context.uiOptions = &ui;
    PrepareViewInputsInRenderOrder(context, &cache);
    ASSERT_EQ(context.renderInputs->View().instances.size(), 1u);
    EXPECT_EQ(context.renderInputs->View().instances[0].data, data);
    EXPECT_TRUE(context.renderInputs->View().instances[0].selectionOnly);
    EXPECT_TRUE(context.renderInputs->View().instances[0].selected);
    EXPECT_FALSE(context.renderInputs->View().instances[0].castShadows);
    ASSERT_EQ(context.renderInputs->View().instances[0].parts.size(), 1u);
    bool empty = true;
    for (const auto& object : m_scene.GameObjects()) {
        (void)object;
        empty = false;
    }
    EXPECT_TRUE(empty);
    context.uiOptions = nullptr;
    PrepareViewInputsInRenderOrder(context, &cache);
    EXPECT_TRUE(context.renderInputs->View().instances.empty());
}

/// @brief Leaf wind parameters pack into the standard prefix and default to rigid.
TEST_F(MaterialExtractionSharingTest, LeafWindParametersPackIntoTheStandardPrefixAndDefaultToRigid)
{
    m_backend.shaderVars.push_back({"leafWindStrength", 68, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float});
    m_backend.shaderVars.push_back({"leafWindFrequency", 72, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float});
    m_backend.shaderVars.push_back({"leafWindRootHeight", 76, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float});
    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(m_asset);
    ASSERT_NE(material, nullptr);
    EditMaterialAuthoring(*material, [](auto& values) {
        values.params["leafWindStrength"] = {0.15f};
        values.params["leafWindFrequency"] = {1.8f};
        values.params["leafWindRootHeight"] = {1.6f};
    });
    AddObject();
    const auto output = Extract();
    ASSERT_EQ(output->items.size(), 1u);
    const auto scalar = [](const auto& value, size_t offset) { float result = 0; std::memcpy(&result, value.gbufferParams.data() + offset, 4); return result; };
    EXPECT_FLOAT_EQ(scalar(output->items[0].material, 68), 0.15f);
    EXPECT_FLOAT_EQ(scalar(output->items[0].material, 72), 1.8f);
    EXPECT_FLOAT_EQ(scalar(output->items[0].material, 76), 1.6f);
    EditMaterialAuthoring(*material, [](auto& values) { values.params["leafWindStrength"] = {0.0f}; });
    EXPECT_FLOAT_EQ(scalar(Extract()->items[0].material, 68), 0.0f);
}

/// @brief 裏面の法線の扱いは、材質の設定から G-buffer の定数 (offset 88) へ届く。書いていない材質は 0 (反転) のまま。
TEST_F(MaterialExtractionSharingTest, BackfaceNormalReachesTheGBufferConstantsAndDefaultsToFlip)
{
    constexpr uint32_t BACKFACE_NORMAL_OFFSET = 88;
    m_backend.shaderVars.push_back({"backfaceNormal", BACKFACE_NORMAL_OFFSET, 4, 1, 1, r::ShaderVarClass::Scalar, r::ShaderVarType::Float});
    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(m_asset);
    ASSERT_NE(material, nullptr);
    AddObject();
    const auto setting = [&] {
        float value = -1.0f;
        std::memcpy(&value, Extract()->items[0].material.gbufferParams.data() + BACKFACE_NORMAL_OFFSET, sizeof(value));
        return value;
    };

    EXPECT_FLOAT_EQ(setting(), 0.0f);
    EditMaterialAuthoring(*material, [](auto& values) { values.params["backfaceNormal"] = {2.0f}; });
    EXPECT_FLOAT_EQ(setting(), 2.0f);
}

/// @brief Retained CPU templates restore runtime bytes and reject same handle asset replacement.
TEST_F(MaterialExtractionSharingTest, RetainedCpuTemplatesRestoreRuntimeBytesAndRejectSameHandleAssetReplacement)
{
    auto& component = *AddObject().GetComponent<scene::MaterialComponent>();
    const auto first = Extract();
    ASSERT_EQ(first->items.size(), 1u);
    ASSERT_NE(component.material, nullptr);
    std::fill(component.material->paramData.begin(), component.material->paramData.end(), uint8_t{0xCD});
    component.material->textures.clear();
    const auto* restored = SyncThenPrepareMaterialSlot(component, 0, *m_resources, false, 0.0f, nullptr);
    ASSERT_NE(restored, nullptr);
    float roughness = 0;
    std::memcpy(&roughness, restored->paramData.data() + 20, sizeof(roughness));
    EXPECT_FLOAT_EQ(roughness, 0.65f);
    EXPECT_EQ(restored->textures.size(), 8u);
    const auto oldAuthoring = asset::ReadMaterialAuthoring(m_asset);
    auto replacement = oldAuthoring->Data();
    replacement.params["roughness"] = {0.83f};
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(m_materialPath, replacement));
    ASSERT_EQ(asset::AssetManager::ReloadPath(m_materialPath), 1);
    EXPECT_EQ(asset::AssetManager::Load<asset::MaterialAsset>(m_materialPath), m_asset);
    EXPECT_NE(asset::ReadMaterialAuthoring(m_asset)->OwnerToken(), oldAuthoring->OwnerToken());
    const auto changed = Extract();
    EXPECT_FLOAT_EQ(Roughness(changed->items[0].material), 0.83f);
    EXPECT_FLOAT_EQ(Roughness(first->items[0].material), 0.65f);
    EXPECT_TRUE(changed->items[0].material.valid);
    EXPECT_NE(m_resources->Get(changed->items[0].material.paramsBuffer), nullptr);
}

/// @brief 独自の頂点契約を持つシェーダーの材質も、前の同期の結果を使い回しながら、値・材質アセット・シェーダーの変更に追従する。
TEST_F(MaterialExtractionSharingTest, CustomVertexContractsFollowEditsReplacementsAndShaderReloads)
{
    constexpr std::string_view CUSTOM_DECLARATION =
        "version=1\nvertex='custom'\nsurface='metallic_roughness_v1'\nopacity='alpha_clip_v1'\nvariants='none'\n";
    ASSERT_TRUE(WriteShader("Custom.hlsl", CUSTOM_DECLARATION));
    asset::MaterialAssetAuthoring authored;
    authored.shaderPath = ShaderPath("Custom.hlsl");
    authored.params["roughness"] = {0.4f};
    const auto path = m_temp.File("Custom.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, authored));
    const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(path);
    ASSERT_TRUE(handle.IsValid());
    scene::MaterialComponent component;
    testkit::BindMaterialAsset(component, handle);
    const auto roughnessAt = [&](size_t offset) {
        const auto* material = SyncThenPrepareMaterialSlot(component, 0, *m_resources, false, 0.0f, nullptr);
        float value = -1.0f;
        if (material && material->paramData.size() >= offset + sizeof(value)) {
            std::memcpy(&value, material->paramData.data() + offset, sizeof(value));
        }
        return value;
    };
    constexpr size_t OFFSET = 20;

    EXPECT_FLOAT_EQ(roughnessAt(OFFSET), 0.4f);
    // 実行中に書き換わった値は、使い回した結果から元へ戻る。
    ASSERT_NE(component.material, nullptr);
    std::fill(component.material->paramData.begin(), component.material->paramData.end(), uint8_t{0xCD});
    component.material->textures.clear();
    EXPECT_FLOAT_EQ(roughnessAt(OFFSET), 0.4f);
    EXPECT_EQ(component.material->textures.size(), 8u);

    EditMaterialAuthoring(component, [](auto& values) { values.paramOverrides["roughness"] = {0.55f}; });
    EXPECT_FLOAT_EQ(roughnessAt(OFFSET), 0.55f);
    EditMaterialAuthoring(component, [](auto& values) { values.paramOverrides.clear(); });
    EXPECT_FLOAT_EQ(roughnessAt(OFFSET), 0.4f);

    authored.params["roughness"] = {0.7f};
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, authored));
    ASSERT_EQ(asset::AssetManager::ReloadPath(path), 1);
    EXPECT_FLOAT_EQ(roughnessAt(OFFSET), 0.7f);

    // シェーダーを読み直して定数の並びが変わったら、新しい位置へ書く。
    constexpr size_t MOVED_OFFSET = 40;
    for (auto& variable : m_backend.shaderVars) {
        if (variable.name == "roughness") {
            variable.offset = MOVED_OFFSET;
        }
    }
    ASSERT_TRUE(m_resources->Shaders().ReloadAll());
    EXPECT_FLOAT_EQ(roughnessAt(MOVED_OFFSET), 0.7f);
}

/// @brief Live fallback and slot relocation use the current selected template owner.
TEST_F(MaterialExtractionSharingTest, LiveFallbackAndSlotRelocationUseTheCurrentSelectedTemplateOwner)
{
    auto& component = *AddObject().GetComponent<scene::MaterialComponent>();
    component.extraSlots.resize(1);
    testkit::BindMaterialReference(component.extraSlots[0], "extra.mat", m_asset);
    EditMaterialAuthoring(component.extraSlots[0], [&](auto& values) { values.paramOverrides["roughness"] = {0.22f}; });
    const auto readRoughness = [](const r::Material& material) {
        float value = 0;
        std::memcpy(&value, material.paramData.data() + 20, sizeof(value));
        return value;
    };
    const auto* first = SyncThenPrepareMaterialSlot(component, 1, *m_resources, false, 0.0f, nullptr);
    ASSERT_NE(first, nullptr);
    EXPECT_FLOAT_EQ(readRoughness(*first), 0.22f);
    component.extraSlots[0].visible = false;
    EXPECT_EQ(SyncThenPrepareMaterialSlot(component, 1, *m_resources, false, 0.0f, nullptr), nullptr);
    component.extraSlots[0].visible = true;
    component.extraSlots[0].SetMaterialPath("");
    const auto* fallback = SyncThenPrepareMaterialSlot(component, 1, *m_resources, false, 0.0f, nullptr);
    ASSERT_NE(fallback, nullptr);
    EXPECT_FLOAT_EQ(readRoughness(*fallback), 0.65f);
    scene::MaterialSlot replacement;
    testkit::BindMaterialReference(replacement, "replacement.mat", m_asset);
    EditMaterialAuthoring(replacement, [&](auto& values) { values.paramOverrides["roughness"] = {0.91f}; });
    component.extraSlots[0] = replacement;
    component.extraSlots.reserve(component.extraSlots.capacity() + 8);
    const auto* replaced = SyncThenPrepareMaterialSlot(component, 1, *m_resources, false, 0.0f, nullptr);
    ASSERT_NE(replaced, nullptr);
    EXPECT_FLOAT_EQ(readRoughness(*replaced), 0.91f);
    component.enabled = false;
    EXPECT_EQ(SyncThenPrepareMaterialSlot(component, 1, *m_resources, false, 0.0f, nullptr), nullptr);
}


/// @brief Material demand skips masked bindings and restores them for the next view.
TEST_F(MaterialExtractionSharingTest, MaterialDemandSkipsMaskedBindingsAndRestoresThemForTheNextView)
{
    // Scene publication and resource retirement use independent frame clocks.
    const auto resourceFrame = m_resources->Lifetime().FrameStamp();
    m_frame = resourceFrame + 17;
    ASSERT_NE(m_frame, resourceFrame);
    // フィクスチャの準備の抽出で、持ち主 (粒子・デカール・スキニング) のシェーダーが作られている。材質のシェーダーだけを数えるため、ここを基準にする。
    const auto shaderCreatesBefore = m_backend.shaderCreates;
    auto& object = AddObject(10);
    auto* component = object.GetComponent<scene::MaterialComponent>();
    const auto authoring = component->SlotAt(0).ReadAuthoring();
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    const auto skipped = ExtractDemand(settings, [](auto& context) { context.cullingMask = 0; });
    ASSERT_EQ(skipped->Objects().size(), 1u);
    ASSERT_EQ(skipped->items.size(), 1u);
    EXPECT_EQ(skipped->frameStamp, m_frame);
    EXPECT_EQ(m_resources->Lifetime().FrameStamp(), resourceFrame);
    EXPECT_TRUE(skipped->items[0].visible);
    EXPECT_FALSE(skipped->items[0].material.valid);
    EXPECT_EQ(m_backend.shaderCreates, shaderCreatesBefore);
    EXPECT_EQ(m_backend.constantBufferUpdates, 0u);
    EXPECT_EQ(component->SlotAt(0).ReadAuthoring(), authoring);
    const auto visible = ExtractDemand(settings);
    ASSERT_EQ(visible->items.size(), 1u);
    EXPECT_TRUE(visible->items[0].material.valid);
    EXPECT_GT(m_backend.constantBufferUpdates, 0u);
    EXPECT_FALSE(skipped->items[0].material.valid);
}

/// @brief Material demand restores omissions when the resource frame advances during extraction.
TEST_F(MaterialExtractionSharingTest, MaterialDemandRestoresOmissionsWhenTheResourceFrameAdvancesDuringExtraction)
{
    auto& masked = AddObject(10);
    masked.layer = 1;
    AddObject(10);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    const auto resourceFrame = m_resources->Lifetime().FrameStamp();
    const auto sceneFrame = m_frame;
    bool advanced = false;
    const auto output = ExtractDemand(settings, [&](auto& context) {
        context.cullingMask = 1;
        m_backend.beforeConstantBufferCreate = [&] {
            m_resources->Lifetime().AdvanceFrame();
            advanced = true;
        };
    });
    ASSERT_TRUE(advanced);
    ASSERT_EQ(output->items.size(), 2u);
    EXPECT_EQ(m_resources->Lifetime().FrameStamp(), resourceFrame + 1);
    EXPECT_EQ(m_frame, sceneFrame);
    EXPECT_EQ(output->frameStamp, sceneFrame);
    EXPECT_TRUE(output->items[0].material.valid);
    EXPECT_TRUE(output->items[1].material.valid);
}

/// @brief Material demand preserves off camera shadow bindings.
TEST_F(MaterialExtractionSharingTest, MaterialDemandPreservesOffCameraShadowBindings)
{
    auto& object = AddObject(10);
    object.transform.position = object.transform.worldPosition = {0, -10, 10};
    object.GetComponent<scene::MeshRenderer>()->castShadows = true;
    m_mesh.vertexBuffer = {10, 1};
    m_mesh.indexBuffer = {20, 1};
    math::Frustum frustum;
    const auto configure = [&](auto& context) {
        context.cullingView.frustum = frustum;
        context.frustumCullingEnabled = true;
    };
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    const auto skipped = ExtractDemand(settings, configure);
    ASSERT_EQ(skipped->items.size(), 1u);
    EXPECT_FALSE(skipped->items[0].material.valid);
    EXPECT_EQ(m_backend.constantBufferUpdates, 0u);
    settings.shadow.enabled = true;
    const auto shadow = ExtractDemand(settings, configure);
    ASSERT_EQ(shadow->items.size(), 1u);
    EXPECT_TRUE(shadow->items[0].material.valid);
    EXPECT_GT(m_backend.constantBufferUpdates, 0u);
}

/// @brief Material demand preserves static reflection and light probe bindings.
TEST_F(MaterialExtractionSharingTest, MaterialDemandPreservesStaticReflectionAndLightProbeBindings)
{
    auto& object = AddObject(10);
    object.transform.position = object.transform.worldPosition = {0, -10, 10};
    object.GetComponent<scene::MeshRenderer>()->castShadows = false;
    m_mesh.vertexBuffer = {10, 1};
    m_mesh.indexBuffer = {20, 1};
    math::Frustum frustum;
    const auto configure = [&](auto& context) {
        context.cullingView.frustum = frustum;
        context.frustumCullingEnabled = true;
    };
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    auto& probeOwner = m_scene.CreateGameObject("Capture");
    auto& probe = probeOwner.AddComponent<scene::ReflectionProbeComponent>();
    probe.captureMode = scene::ReflectionProbeCaptureMode::DynamicScene;
    const auto reflection = ExtractDemand(settings, configure);
    ASSERT_EQ(reflection->items.size(), 1u);
    EXPECT_TRUE(reflection->items[0].material.valid);
    probe.enabled = false;
    probeOwner.AddComponent<scene::LightProbeVolumeComponent>();
    const auto light = ExtractDemand(settings, configure);
    ASSERT_EQ(light->items.size(), 1u);
    EXPECT_TRUE(light->items[0].material.valid);
}

/// @brief Material demand keeps unscoped and nested extraction bindings.
TEST_F(MaterialExtractionSharingTest, MaterialDemandKeepsUnscopedAndNestedExtractionBindings)
{
    AddObject(10);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    const auto mask = [](auto& context) { context.cullingMask = 0; };
    const auto unscoped = ExtractDemand(settings, mask, false);
    ASSERT_EQ(unscoped->items.size(), 1u);
    EXPECT_TRUE(unscoped->items[0].material.valid);
    const auto nested = ExtractDemand(settings, mask, true, true);
    ASSERT_EQ(nested->items.size(), 1u);
    EXPECT_TRUE(nested->items[0].material.valid);
}

/// @brief Material demand keeps native scripts and object mask fallback.
TEST_F(MaterialExtractionSharingTest, MaterialDemandKeepsNativeScriptsAndObjectMaskFallback)
{
    auto& object = AddObject(10);
    auto& scripts = object.AddComponent<scene::ScriptComponent>();
    scripts.scripts.emplace_back().script = std::make_unique<scene::Script>();
    scripts.scripts.front().script->enabled = false;
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    const auto native = ExtractDemand(settings, [](auto& context) { context.cullingMask = 0; });
    ASSERT_EQ(native->items.size(), 1u);
    EXPECT_TRUE(native->items[0].material.valid);
    scripts.scripts.clear();
    const auto mask = ExtractDemand(settings, [](auto& context) {
        context.cullingMask = 0;
        context.objectMaskEnabled = true;
    });
    ASSERT_EQ(mask->items.size(), 1u);
    EXPECT_TRUE(mask->items[0].material.valid);
}

/// @brief Material demand keeps ray inputs outside the raster mask.
TEST_F(MaterialExtractionSharingTest, MaterialDemandKeepsRayInputsOutsideTheRasterMask)
{
    AddObject(10);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    settings.modeRequest.mode = r::RenderMode::PATH_TRACING;
    const auto ray = ExtractDemand(settings, [](auto& context) {
        context.cullingMask = 0;
        context.experimentalFeaturesEnabled = true;
    });
    ASSERT_EQ(ray->items.size(), 1u);
    EXPECT_TRUE(ray->items[0].material.valid);
}

/// @brief Material demand restores earlier masked binding after later slot changes the view.
TEST_F(MaterialExtractionSharingTest, MaterialDemandRestoresEarlierMaskedBindingAfterLaterSlotChangesTheView)
{
    auto& masked = AddObject(10);
    masked.layer = 1;
    AddObject(10);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    bool changed=false;
    const auto output=ExtractDemand(settings,[&](auto& context){
        context.cullingMask=1;
        m_backend.beforeConstantBufferCreate = [&context, &changed] {context.cullingMask=3;changed=true; };
    });
    ASSERT_TRUE(changed);
    ASSERT_EQ(output->items.size(), 2u);
    EXPECT_TRUE(output->items[0].material.valid);
    EXPECT_TRUE(output->items[1].material.valid);
}

/// @brief Material demand restores earlier off camera binding after later slot adds a probe.
TEST_F(MaterialExtractionSharingTest, MaterialDemandRestoresEarlierOffCameraBindingAfterLaterSlotAddsAProbe)
{
    auto& outside = AddObject(10);
    outside.transform.position = outside.transform.worldPosition = {0, -10, 10};
    AddObject(10);
    m_mesh.vertexBuffer = {10, 1};
    m_mesh.indexBuffer = {20, 1};
    math::Frustum frustum;
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    bool changed = false;
    const auto output = ExtractDemand(settings, [&](auto& context) {
        context.cullingView.frustum = frustum;
        context.frustumCullingEnabled = true;
        m_backend.beforeConstantBufferCreate=[&]{
            m_scene.CreateGameObject("Late probe").AddComponent<scene::ReflectionProbeComponent>().captureMode=scene::ReflectionProbeCaptureMode::DynamicScene;
            changed=true;
        };
    });
    ASSERT_TRUE(changed);
    ASSERT_EQ(output->items.size(), 2u);
    EXPECT_TRUE(output->items[0].material.valid);
    EXPECT_TRUE(output->items[1].material.valid);
}

/// @brief Material demand restores earlier binding after later slot adds a native script.
TEST_F(MaterialExtractionSharingTest, MaterialDemandRestoresEarlierBindingAfterLaterSlotAddsANativeScript)
{
    auto& masked = AddObject(10);
    masked.layer = 1;
    auto& visible = AddObject(10);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    bool changed = false;
    const auto output=ExtractDemand(settings,[&](auto& context){
        context.cullingMask=1;
        m_backend.beforeConstantBufferCreate=[&]{
            visible.AddComponent<scene::ScriptComponent>().scripts.emplace_back().script=std::make_unique<scene::Script>();
            changed=true;
        };
    });
    ASSERT_TRUE(changed);
    ASSERT_EQ(output->items.size(), 2u);
    EXPECT_TRUE(output->items[0].material.valid);
    EXPECT_TRUE(output->items[1].material.valid);
}

/// @brief Material demand restores binding after a different extractor changes the view.
TEST_F(MaterialExtractionSharingTest, MaterialDemandRestoresBindingAfterADifferentExtractorChangesTheView)
{
    auto& masked = AddObject(10);
    masked.layer = 1;
    asset::MaterialAssetAuthoring decalMaterial;
    decalMaterial.shaderPath = ShaderPath("Shared.hlsl");
    decalMaterial.renderPath = asset::RenderPath::Decal;
    const auto path = m_temp.File("LateDecal.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, decalMaterial));
    m_scene.CreateGameObject("Late decal").AddComponent<scene::DecalComponent>().materialPath=path;
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    bool changed = false;
    const auto output=ExtractDemand(settings,[&](auto& context){
        context.cullingMask=1;
        m_backend.beforeConstantBufferCreate = [&context, &changed] {context.cullingMask=3;changed=true; };
    });
    ASSERT_TRUE(changed);
    ASSERT_EQ(output->items.size(), 1u);
    EXPECT_FALSE(output->View().decals.empty());
    EXPECT_TRUE(output->items[0].material.valid);
}

/// @brief Material demand late completion copies the published snapshot and restores all omissions once.
TEST_F(MaterialExtractionSharingTest, MaterialDemandLateCompletionCopiesThePublishedSnapshotAndRestoresAllOmissionsOnce)
{
    AddObject(10);
    AddObject(20);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    r::Camera camera;
    scene::RenderViewInputs context(m_scene, {m_backend,*m_resources,camera,settings,{},UINT32_MAX});
    renderer::RenderPassOutputs outputs;
    context.isDeferred = true;
    context.height = 600;
    context.cullProjScaleY = 1;
    context.cullingMask = 0;
    scene::material_demand_detail::BindingDemandScope demand(context);
    scene::RenderFrameGeometryCache geometry;
    PrepareViewInputsInRenderOrder(context,&geometry);
    const auto original = context.renderInputs;
    ASSERT_EQ(original->items.size(), 2u);
    ASSERT_FALSE(original->items[0].material.valid);
    ASSERT_FALSE(original->items[1].material.valid);
    scene::material_demand_detail::CompleteBindings(context);
    EXPECT_EQ(context.renderInputs, original);
    context.cullingMask=UINT32_MAX;
    std::shared_ptr<const r::RenderInputs> nested;
    int callbacks=0;
    m_backend.beforeConstantBufferCreate = [&] {
        ++callbacks;
        context.cullingMask = 0;
        scene::material_demand_detail::CompleteBindings(context);
        scene::PrepareViewRenderInputs(context, outputs);
        nested = context.renderInputs;
    };
    scene::material_demand_detail::CompleteBindings(context);
    ASSERT_NE(context.renderInputs, original);
    ASSERT_NE(nested, nullptr);
    EXPECT_EQ(callbacks, 1);
    EXPECT_EQ(&context.renderInputs->geometry.Read(), &original->geometry.Read());
    EXPECT_NE(context.renderInputs->snapshotSerial,original->snapshotSerial);
    EXPECT_EQ(context.renderInputs->Objects().size(),original->Objects().size());
    for(size_t index=0;index<original->items.size();++index){
        EXPECT_FALSE(original->items[index].material.valid);
        EXPECT_TRUE(context.renderInputs->items[index].material.valid);
        EXPECT_TRUE(nested->items[index].material.valid);
        EXPECT_EQ(context.renderInputs->items[index].Geometry().objectIndex,original->items[index].Geometry().objectIndex);
    }
    const auto completed = context.renderInputs;
    const auto updates = m_backend.constantBufferUpdates;
    context.cullingMask = UINT32_MAX;
    scene::material_demand_detail::CompleteBindings(context);
    EXPECT_EQ(context.renderInputs, completed);
    EXPECT_EQ(m_backend.constantBufferUpdates, updates);
}

/// @brief 遅延材質の補完は、既に公開したデカールと姿勢を次の描画入力でも共有する。
TEST_F(MaterialExtractionSharingTest, MaterialDemandCompletionSharesPublishedViewData)
{
    AddObject(10);
    asset::MaterialAssetAuthoring decalMaterial;
    decalMaterial.shaderPath = ShaderPath("Shared.hlsl");
    decalMaterial.renderPath = asset::RenderPath::Decal;
    const auto path = m_temp.File("CompletionDecal.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, decalMaterial));
    m_scene.CreateGameObject("Completion decal").AddComponent<scene::DecalComponent>().materialPath = path;

    r::RenderSettings settings;
    settings.shadow.enabled = false;
    r::Camera camera;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, 0});
    scene::material_demand_detail::BindingDemandScope demand(context);
    PrepareViewInputsInRenderOrder(context);
    auto original = context.renderInputs;
    ASSERT_EQ(original->items.size(), 1u);
    ASSERT_FALSE(original->items[0].material.valid);
    ASSERT_EQ(original->View().decals.size(), 1u);

    // 別パスが可視範囲を広げたとき、材質だけを新しい版に解決する。
    context.cullingMask = UINT32_MAX;
    scene::material_demand_detail::CompleteBindings(context);
    const auto completed = context.renderInputs;
    ASSERT_NE(completed, original);
    ASSERT_EQ(completed->items.size(), 1u);
    EXPECT_TRUE(completed->items[0].material.valid);
    EXPECT_FALSE(original->items[0].material.valid);
    EXPECT_EQ(completed->View().decals.data(), original->View().decals.data());
    EXPECT_EQ(completed->Objects().data(), original->Objects().data());
    EXPECT_EQ(&completed->View(), &original->View());
    EXPECT_TRUE(completed->PublishedMeshSelection().has_value());
    EXPECT_NE(completed->snapshotSerial, original->snapshotSerial);
}

/// @brief Material demand late native script completes a previously published snapshot.
TEST_F(MaterialExtractionSharingTest, MaterialDemandLateNativeScriptCompletesAPreviouslyPublishedSnapshot)
{
    auto& object=AddObject(10);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    r::Camera camera;
    scene::RenderViewInputs context(m_scene, {m_backend,*m_resources,camera,settings,{},UINT32_MAX});
    context.cullingMask = 0;
    scene::material_demand_detail::BindingDemandScope demand(context);
    PrepareViewInputsInRenderOrder(context);
    const auto original = context.renderInputs;
    ASSERT_FALSE(original->items[0].material.valid);
    scene::material_demand_detail::CompleteBindings(context);
    scene::material_demand_detail::CompleteBindings(context);
    object.AddComponent<scene::ScriptComponent>().scripts.emplace_back().script=std::make_unique<scene::Script>();
    scene::material_demand_detail::CompleteBindings(context);
    ASSERT_NE(context.renderInputs, original);
    EXPECT_TRUE(context.renderInputs->items[0].material.valid);
    EXPECT_FALSE(original->items[0].material.valid);
}

/// @brief Material demand rechecks in place frustum edits after repeated no demand boundaries.
TEST_F(MaterialExtractionSharingTest, MaterialDemandRechecksInPlaceFrustumEditsAfterRepeatedNoDemandBoundaries)
{
    AddObject(20);
    m_mesh.vertexBuffer = {10, 1};
    m_mesh.indexBuffer = {20, 1};
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    r::Camera camera;
    const auto frustum = math::Frustum::FromViewProjection(math::Matrix4::Identity());
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    context.frustumCullingEnabled = true;
    context.cullingView.frustum = frustum;
    context.cullProjScaleY = 1;
    context.height = 600;
    scene::material_demand_detail::BindingDemandScope demand(context);
    PrepareViewInputsInRenderOrder(context);
    const auto original = context.renderInputs;
    ASSERT_EQ(original->items.size(), 1u);
    ASSERT_FALSE(original->items[0].material.valid);

    scene::material_demand_detail::CompleteBindings(context);
    scene::material_demand_detail::CompleteBindings(context);
    EXPECT_EQ(context.renderInputs, original);
    auto wider = math::Matrix4::Identity();
    wider.m[2][2] = 0.01f;
    // 判定ビューの錐台は値で持つので、ビューの錐台そのものをその場で書き換える。
    context.cullingView.frustum = math::Frustum::FromViewProjection(wider);
    scene::material_demand_detail::CompleteBindings(context);

    ASSERT_NE(context.renderInputs, original);
    EXPECT_TRUE(context.renderInputs->items[0].material.valid);
    EXPECT_FALSE(original->items[0].material.valid);
}

/// @brief Checks material demand rechecks layer distance after no demand boundaries.
TEST_F(MaterialExtractionSharingTest, MaterialDemandRechecksLayerDistanceAfterNoDemandBoundaries)
{
    AddObject(20);
    m_mesh.vertexBuffer = {10, 1};
    m_mesh.indexBuffer = {20, 1};
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    r::Camera camera;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    context.frustumCullingEnabled = false;
    context.hasLayerCullDistances = true;
    context.cullLayerDistances[0] = 5;
    context.cullProjScaleY = 1;
    context.height = 600;
    scene::material_demand_detail::BindingDemandScope demand(context);
    PrepareViewInputsInRenderOrder(context);
    const auto original = context.renderInputs;
    ASSERT_EQ(original->items.size(), 1u);
    ASSERT_FALSE(original->items[0].material.valid);

    scene::material_demand_detail::CompleteBindings(context);
    scene::material_demand_detail::CompleteBindings(context);
    context.cullLayerDistances[0] = 30;
    scene::material_demand_detail::CompleteBindings(context);
    ASSERT_NE(context.renderInputs, original);
    EXPECT_TRUE(context.renderInputs->items[0].material.valid);
    EXPECT_FALSE(original->items[0].material.valid);
}

/// @brief Checks material demand rechecks resource frame after no demand boundaries.
TEST_F(MaterialExtractionSharingTest, MaterialDemandRechecksResourceFrameAfterNoDemandBoundaries)
{
    AddObject(20);
    r::RenderSettings settings;
    settings.shadow.enabled = false;
    r::Camera camera;
    scene::RenderViewInputs context(m_scene, {m_backend, *m_resources, camera, settings, {}, UINT32_MAX});
    context.cullingMask = 0;
    scene::material_demand_detail::BindingDemandScope demand(context);
    PrepareViewInputsInRenderOrder(context);
    const auto original = context.renderInputs;
    ASSERT_EQ(original->items.size(), 1u);
    ASSERT_FALSE(original->items[0].material.valid);

    scene::material_demand_detail::CompleteBindings(context);
    scene::material_demand_detail::CompleteBindings(context);
    m_resources->Lifetime().AdvanceFrame();
    scene::material_demand_detail::CompleteBindings(context);

    ASSERT_NE(context.renderInputs, original);
    EXPECT_TRUE(context.renderInputs->items[0].material.valid);
    EXPECT_FALSE(original->items[0].material.valid);
}

} /// @note namespace fbzz::tests
