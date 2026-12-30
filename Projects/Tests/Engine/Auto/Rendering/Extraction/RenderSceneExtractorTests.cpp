/// @file    RenderSceneExtractorTests.cpp
/// @brief   Scene から独立したメッシュ資源・姿勢・submesh 対応の抽出を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include "../../../../Graphics/Fixtures/EmptyOwnerFixture.hpp"
#include "../../../../Graphics/Fixtures/PassRunFixture.hpp"
#include <TestKit/TestKit.hpp>
#include "../../../Fixtures/RayTracingRenderExtensions.hpp"
#include <TestKit/Engine/MaterialAuthoring.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <TestKit/Engine/OwnedResources.hpp>
#include "../../../Fixtures/SceneMeshInputs.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/Rendering/ManagedRenderComponentServices.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServiceCall.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServicesBridge.hpp"
#include "../../../../../Engine/src/Rendering/Extraction/MaterialDemandTrace.hpp"
#include "../../../../../Engine/src/Rendering/Extraction/StandaloneShaders.hpp"
#include <Engine/Project/RuntimeWarmup.hpp>
#include "../../../../../Engine/src/Scene/Managed/Objects/ManagedObjectLifecycle.hpp"
#include <limits>
#include <thread>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Engine/Rendering/RenderSceneSync.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Engine/Scene/Systems/Scripting/ScriptSystem.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Components/Camera/CameraComponent.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Components/VFX/TrailComponent.hpp>
#include <Engine/Scene/Components/Environment/SunMoonRenderer.hpp>
#include <Engine/Scene/Components/Environment/SkyRenderer.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include <Engine/Scene/Components/Geometry/LODGroupComponent.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Core/Util/FileIO.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Physics/World/World.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include "../../../../../Engine/src/Rendering/Passes/Debug/SelectionPasses.hpp"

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


class RenderSceneExtractorTest : public testkit::EngineFixture {
protected:
    scene::Scene m_scene;
    renderer::Mesh m_mesh;
    asset::Model m_model;

    scene::GameObject& StaticObject()
    {
        auto& go = m_scene.CreateGameObject("Mesh");
        scene::MeshRenderer component;
        component.mesh = &m_mesh;
        go.AddComponent<scene::MeshRenderer>(component);
        return go;
    }

    scene::GameObject& SkinnedObject()
    {
        for (uint32_t i = 0; i < 3; ++i) {
            auto mesh = std::make_unique<renderer::Mesh>();
            mesh->vertexBuffer = { 10 + i, 2 };
            mesh->indexBuffer = { 20 + i, 3 };
            mesh->indexCount = 30 + i;
            mesh->vertexCount = 40 + i;
            mesh->boundsRadius = 1.0f + static_cast<float>(i);
            m_model.meshes.push_back(std::move(mesh));
        }
        auto& go = m_scene.CreateGameObject("Skinned");
        scene::SkinnedMeshRenderer component;
        component.model = &m_model;
        component.submeshIndices = { 2, 0 };
        go.AddComponent<scene::SkinnedMeshRenderer>(component);
        return go;
    }
};

/// @note Trigger a one-shot extraction callback through the existing AssetManager importer boundary.
class ExtractionCallbackMaterialImporter final : public asset::IAssetImporter<asset::MaterialAsset> {
public:
    std::function<void()> beforeImport;
    std::unique_ptr<asset::MaterialAsset> Import(const std::string&, renderer::ResourceManager*) override
    {
        auto callback = std::move(beforeImport);
        if (callback) {
            callback();
        }
        return std::make_unique<asset::MaterialAsset>();
    }
};

class RenderStaticGeometryCacheTest : public RenderSceneExtractorTest {
protected:
    renderer::RenderInputs Warm(uint64_t frame = 10)
    {
        (void)CollectSceneMeshInputs(m_scene, frame);
        (void)CollectSceneMeshInputs(m_scene, frame);
        return CollectSceneMeshInputs(m_scene, frame);
    }
};

class ExtractionDestroyObserver final : public scene::Script {
public:
    ExtractionDestroyObserver(scene::Scene& sourceScene, renderer::RenderInputs& snapshot)
        : m_sourceScene(sourceScene), m_snapshot(snapshot) {}
    bool ExecuteInEditMode() const override { return true; }
    void OnDestroy() override { m_snapshot = CollectSceneMeshInputs(m_sourceScene, 10); }

private:
    scene::Scene& m_sourceScene;
    renderer::RenderInputs& m_snapshot;
};

/// @note 材質の CPU ロードだけを提供し、抽出が GPU 資源の生成に依存しない境界を保つ。
class ExtractionCpuRenderer final : public renderer::IRenderer {
public:
    /// @note シェーダー生成の要求ごとに呼ばれる。抽出中に走る読み込みを、再入テストの起点にするために使う。
    std::function<void(const std::string&)> onCreateShader;
    void Shutdown() override {}
    void BeginFrame() override {}
    void EndFrame() override {}
    void Clear(const math::Vector4&) override {}
    void Submit(const renderer::DrawCall&, renderer::ResourceManager&) override {}
    void Dispatch(const renderer::ComputeCall&, renderer::ResourceManager&) override {}
    void Resize(uint32_t, uint32_t) override {}
    uint32_t GetWidth() const override { return 1; }
    uint32_t GetHeight() const override { return 1; }
    void SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>, renderer::ResourceManager&) override {}
    void ClearDepth() override {}
    void SetViewport(uint32_t, uint32_t, uint32_t, uint32_t) override {}
private:
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t) override { return {}; }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string& source) override
    {
        if (onCreateShader) {
            onCreateShader(source);
        }
        return {};
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
};

class RenderSceneExtractorMaterialTest : public RenderSceneExtractorTest {
protected:
    void SetUp() override
    {
        RenderSceneExtractorTest::SetUp();
        m_frame = Time::frameCount;
        m_wasProfilerEnabled = profiler::Profiler::IsEnabled();
        profiler::Profiler::SetEnabled(false);
        profiler::Profiler::SetEnabled(true);
        ASSERT_TRUE(m_temp.IsValid());
        m_resources = std::make_unique<renderer::ResourceManager>(m_renderer);
        asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
        m_assetsInitialized = true;
    }

    void TearDown() override
    {
        m_scene.Clear();
        if (m_assetsInitialized) {
            asset::AssetManager::UnloadAll();
        }
        m_resources.reset();
        profiler::Profiler::SetEnabled(false);
        profiler::Profiler::SetEnabled(m_wasProfilerEnabled);
        RenderSceneExtractorTest::TearDown();
    }

    std::string ShaderPath(const std::string& name) const { return m_temp.File(name).generic_string(); }

    /// @note 再入の起点にする材質のシェーダー参照。他の材質 (代替材質を含む) のシェーダー読み込みでは起動しない。
    static constexpr const char* REENTRANT_TRIGGER_SHADER = "reentrant-trigger.hlsl";

    /// @brief 再入の起点になる材質資産を読み込む。この材質を持つ可視スロットは、抽出中に REENTRANT_TRIGGER_SHADER を読み込む。
    asset::AssetHandle<asset::MaterialAsset> LoadReentrantTriggerMaterial(const std::string& name)
    {
        asset::MaterialAssetAuthoring authoring;
        authoring.shaderPath = REENTRANT_TRIGGER_SHADER;
        return LoadMaterial(name, authoring);
    }

    /// @brief 抽出中に起点のシェーダーが初めて読み込まれたとき 1 回だけ callback を呼ぶ。入れ子の抽出からは再び呼ばれない。
    void OnReentrantTriggerShader(std::function<void()> callback)
    {
        m_renderer.onCreateShader = [fired = false, callback = std::move(callback)](const std::string& source) mutable {
            if (fired || source != REENTRANT_TRIGGER_SHADER) {
                return;
            }
            fired = true;
            callback();
        };
    }

    bool WriteShader(const std::string& name, bool supportsGBuffer)
    {
        const std::string path = ShaderPath(name);
        const std::string declaration = supportsGBuffer
            ? "[shader]\nversion=1\nvertex='standard_surface_v1'\nsurface='metallic_roughness_v1'\nopacity='alpha_clip_v1'\nvariants='standard_surface_v1'\n"
            : "[shader]\nversion=1\nvertex='custom'\nsurface='custom'\nopacity='custom'\nvariants='none'\n";
        return util::file_io::WriteText(path, "float4 PSMain() : SV_Target { return 1; }\n")
            && util::file_io::WriteText(path + ".meta", declaration);
    }

    asset::AssetHandle<asset::MaterialAsset> LoadMaterial(const std::string& name, const asset::MaterialAssetAuthoring& material)
    {
        const std::string path = m_temp.File(name).generic_string();
        if (!asset::SaveMaterialAssetToFile(path, material)) {
            return {};
        }
        return asset::AssetManager::Load<asset::MaterialAsset>(path);
    }

    scene::MaterialComponent& AddMaterialObject(asset::AssetHandle<asset::MaterialAsset> handle)
    {
        auto& component = StaticObject().AddComponent<scene::MaterialComponent>();
        testkit::BindMaterialAsset(component, handle);
        return component;
    }

    /// @brief 新しいキャッシュでビューを 1 回抽出し、計測をそのフレームだけに限る。
    /// @note 隠したスロットは材質を同期しないので、宣言から読んだ能力と上書きした描画状態をそのまま確かめられる。
    std::shared_ptr<const renderer::RenderInputs> ExtractViewWithProfile()
    {
        scene::RenderFrameGeometryCache cache;
        profiler::Profiler::BeginFrame();
        auto view = ExtractView({}, cache);
        profiler::Profiler::EndFrame();
        return view;
    }

    renderer::ResourceManager& ViewResources() { return *m_resources; }

    size_t ShaderCapabilitySampleCount() const { return ProfileSampleCount("RenderSceneExtractor::ShaderCapabilities"); }

    /// @brief 直前に計測したフレームで、その名前の区間を通った回数。
    size_t ProfileSampleCount(std::string_view name) const
    {
        const auto& records = profiler::Profiler::GetLastFrameRecords();
        return static_cast<size_t>(std::count_if(records.begin(), records.end(), [name](const auto& record) {
            return std::string_view(record.name) == name;
        }));
    }

    /// @brief 描画の前の同期段を 1 回行う。
    /// @return シーンの材質を全部見て回った回数。
    size_t SyncMaterialAssets()
    {
        profiler::Profiler::BeginFrame();
        scene::SyncRenderSceneState(m_scene, scene::DebugViewSettings{});
        profiler::Profiler::EndFrame();
        return ProfileSampleCount("RenderSystem::SyncSceneMaterials");
    }

    /// @brief 既定の値の材質をファイルへ保存する。アセットとしてはまだ読み込まない。
    std::string SaveMaterialFile(const std::string& name) const
    {
        const std::string path = m_temp.File(name).generic_string();
        EXPECT_TRUE(asset::SaveMaterialAssetToFile(path, asset::MaterialAssetAuthoring{}));
        return path;
    }

    std::shared_ptr<const renderer::RenderInputs> ExtractView(const renderer::RenderSettings& settings,
        scene::RenderFrameGeometryCache& cache, uint32_t layerMask = UINT32_MAX, bool experimentalRayTracing = false,
        float boundsPadding = 0.0f)
    {
        renderer::Camera camera;
        scene::RenderViewInputs context(m_scene, {m_renderer, *m_resources, camera, settings, {}, layerMask});
        renderer::RenderPassOutputs outputs;
        context.experimentalFeaturesEnabled = experimentalRayTracing;
        context.cullingBoundsPadding = boundsPadding;
        context.frameCount = m_frame;
        scene::PrepareViewRenderInputs(context, outputs, &cache);
        return context.renderInputs;
    }

    testkit::TempDir m_temp{"render-scene-materials"};
    uint64_t m_frame = 0; ///< 抽出文脈へ渡すフレーム番号。Time のグローバルは書き換えず、テストが進める。
private:
    ExtractionCpuRenderer m_renderer;
    std::unique_ptr<renderer::ResourceManager> m_resources;
    bool m_assetsInitialized = false;
    bool m_wasProfilerEnabled = true;
};

/// @brief Retained snapshots stay immutable after worker retirement and scene clear.
TEST_F(RenderSceneExtractorMaterialTest, RetainedSnapshotsStayImmutableAfterWorkerRetirementAndSceneClear)
{
    m_mesh.vertexBuffer = {11, 2};
    m_mesh.indexBuffer = {12, 3};
    m_mesh.vertexCount = 3;
    m_mesh.indexCount = 3;
    m_mesh.boundsRadius = 1;
    auto& object = StaticObject();
    auto& material = object.AddComponent<scene::MaterialComponent>();
    material.enabled = false;
    object.transform.position = object.transform.worldPosition = {1, 0, 0};
    renderer::RenderSettings settings;
    scene::RenderFrameGeometryCache firstCache;
    m_frame = 1;
    const auto retained = ExtractView(settings, firstCache);
    ASSERT_EQ(retained->Objects().size(), 1u);
    ASSERT_EQ(retained->items.size(), 1u);
    firstCache = {};

    object.transform.position = object.transform.worldPosition = {2, 0, 0};
    scene::RenderFrameGeometryCache secondCache;
    m_frame = 2;
    auto retiring = ExtractView(settings, secondCache);
    ASSERT_EQ(retiring->items.size(), 1u);
    secondCache = {};
    std::thread worker([snapshot = std::move(retiring)]() mutable { snapshot.reset(); });
    worker.join();

    object.transform.position = object.transform.worldPosition = {3, 0, 0};
    m_mesh.vertexCount = 6;
    m_mesh.indexCount = 12;
    material.SetVisible(false);
    scene::RenderFrameGeometryCache thirdCache;
    m_frame = 3;
    auto current = ExtractView(settings, thirdCache);
    ASSERT_EQ(current->Objects().size(), 1u);
    ASSERT_EQ(current->items.size(), 1u);
    EXPECT_FLOAT_EQ(current->Objects()[0].world.m[0][3], 3);
    EXPECT_FLOAT_EQ(current->Objects()[0].previousWorld.m[0][3], 2);
    EXPECT_EQ(current->items[0].Geometry().vertexCount, 6u);
    EXPECT_EQ(current->items[0].Geometry().indexCount, 12u);
    EXPECT_FALSE(current->items[0].slotVisible);
    EXPECT_FLOAT_EQ(retained->Objects()[0].world.m[0][3], 1);
    EXPECT_EQ(retained->items[0].Geometry().vertexCount, 3u);
    EXPECT_TRUE(retained->items[0].slotVisible);

    current.reset();
    thirdCache = {};
    m_scene.Clear();
    scene::RenderFrameGeometryCache emptyCache;
    m_frame = 4;
    const auto empty = ExtractView(settings, emptyCache);
    EXPECT_TRUE(empty->Objects().empty());
    EXPECT_TRUE(empty->items.empty());
    EXPECT_FLOAT_EQ(retained->Objects()[0].world.m[0][3], 1);
    EXPECT_EQ(retained->items[0].Geometry().vertexCount, 3u);
}

/// @brief Sparse camera queries preserve scene priority and observe same frame edits.
TEST_F(RenderSceneExtractorTest, SparseCameraQueriesPreserveScenePriorityAndObserveSameFrameEdits)
{
    auto& first = m_scene.CreateGameObject("FirstCameraOwner");
    for (int i = 0; i < 512; ++i) m_scene.CreateGameObject("UnrelatedBone");
    auto& second = m_scene.CreateGameObject("SecondCameraOwner");
    auto& secondCamera = second.AddComponent<scene::CameraComponent>();
    auto& firstCamera = first.AddComponent<scene::CameraComponent>();
    first.transform.worldPosition = {1, 2, 3};
    second.transform.worldPosition = {9, 8, 7};
    firstCamera.fovY = 41;
    secondCamera.fovY = 73;
    firstCamera.cullingMask = 3;
    secondCamera.cullingMask = 5;
    firstCamera.backgroundColor = {0.1f, 0.2f, 0.3f, 1};
    secondCamera.backgroundColor = {0.7f, 0.6f, 0.5f, 1};
    firstCamera.maxDrawDistance = -4;
    firstCamera.layerCullDistances[3] = -2;
    renderer::Camera editorFallback;
    editorFallback.m_position = {100, 200, 300};
    auto result = scene::ResolveGameCamera(m_scene, 1.75f);
    EXPECT_VEC3_NEAR(result.m_position, first.transform.worldPosition, 0.0f);
    EXPECT_FLOAT_EQ(result.m_fovY, 41);
    EXPECT_FLOAT_EQ(firstCamera.aspectRatio, 1.75f);
    EXPECT_EQ(scene::ResolveGameCullingMask(m_scene), 3u);
    EXPECT_FLOAT_EQ(scene::ResolveGameBackgroundColor(m_scene).x, 0.1f);
    EXPECT_FLOAT_EQ(scene::ResolveEditorGameCamera(m_scene, editorFallback, 2.0f).m_fovY, 41);
    EXPECT_FLOAT_EQ(scene::ResolveGameCullingSettings(m_scene).maxDrawDistance, 0);
    EXPECT_FLOAT_EQ(scene::ResolveGameCullingSettings(m_scene).layerCullDistances[3], 0);
    ASSERT_TRUE(m_scene.MoveGameObjectToIndex(second.GetID(), 0));
    EXPECT_FLOAT_EQ(scene::ResolveGameCamera(m_scene, 1.5f).m_fovY, 73);
    secondCamera.enabled = false;
    firstCamera.fovY = 59;
    EXPECT_FLOAT_EQ(scene::ResolveGameCamera(m_scene, 1.5f).m_fovY, 59);
    first.SetActive(false);
    EXPECT_EQ(scene::ResolveGameCullingMask(m_scene), fbzz::Layer::Everything);
    EXPECT_FLOAT_EQ(scene::ResolveGameCamera(m_scene, 1.25f).m_aspect, 1.25f);
    EXPECT_VEC3_NEAR(scene::ResolveEditorGameCamera(m_scene, editorFallback, 1.25f).m_position,
        editorFallback.m_position, 0.0f);
    first.SetActive(true);
    secondCamera.enabled = true;
    second.RemoveComponent<scene::CameraComponent>();
    EXPECT_FLOAT_EQ(scene::ResolveGameCamera(m_scene, 1.5f).m_fovY, 59);
}

/// @brief Keeps off-screen and other layer candidates but rejects inactive hierarchy.
TEST_F(RenderSceneExtractorTest, KeepsOffscreenAndOtherLayerCandidatesButRejectsInactiveHierarchy)
{
    auto& go = StaticObject();
    go.layer = 7;
    go.transform.position = { 10000.0f, 0.0f, 0.0f };
    go.transform.worldPosition = go.transform.position;
    go.GetComponent<scene::MeshRenderer>()->lodVisible = false;
    auto snapshot = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(snapshot.Objects().size(), 1u);
    EXPECT_EQ(snapshot.Objects()[0].layer, 7u);
    EXPECT_FALSE(snapshot.Objects()[0].lodVisible);
    auto& parent = m_scene.CreateGameObject("Parent");
    go.SetParent(parent);
    parent.SetActive(false);
    EXPECT_TRUE(CollectSceneMeshInputs(m_scene, 10).Objects().empty());
}

/// @brief Preserves scene order for late renderer registration and mixed renderers among bones.
TEST_F(RenderSceneExtractorTest, PreservesSceneOrderForLateRendererRegistrationAndMixedRenderersAmongBones)
{
    auto& first = m_scene.CreateGameObject("First");
    auto* parent = &first;
    for (int index = 0; index < 64; ++index) {
        auto& bone = m_scene.CreateGameObject("Bone");
        ASSERT_TRUE(bone.SetParent(parent));
        parent = &bone;
    }
    auto& mixed = SkinnedObject();
    ASSERT_TRUE(mixed.SetParent(parent));
    auto& last = StaticObject();
    scene::MeshRenderer mesh;
    mesh.mesh = &m_mesh;
    first.AddComponent<scene::MeshRenderer>(mesh);
    mixed.AddComponent<scene::MeshRenderer>(mesh);
    const auto firstId = first.GetID();
    const auto mixedId = mixed.GetID();
    const auto lastId = last.GetID();

    const auto snapshot = CollectSceneMeshInputs(m_scene, 10);

    ASSERT_EQ(snapshot.Objects().size(), 4u);
    ASSERT_EQ(snapshot.items.size(), 5u);
    EXPECT_EQ(snapshot.Objects()[0].sourceIndex, firstId.index);
    EXPECT_EQ(snapshot.Objects()[1].sourceIndex, mixedId.index);
    EXPECT_EQ(snapshot.Objects()[2].sourceIndex, mixedId.index);
    EXPECT_EQ(snapshot.Objects()[3].sourceIndex, lastId.index);
    EXPECT_FALSE(snapshot.Objects()[0].skinned);
    EXPECT_FALSE(snapshot.Objects()[1].skinned);
    EXPECT_TRUE(snapshot.Objects()[2].skinned);
    EXPECT_FALSE(snapshot.Objects()[3].skinned);
    EXPECT_EQ(snapshot.Objects()[2].firstItem, 2u);
    EXPECT_EQ(snapshot.Objects()[2].itemCount, 2u);
    EXPECT_EQ(snapshot.items[2].Geometry().objectIndex, 2u);
    EXPECT_EQ(snapshot.items[3].Geometry().objectIndex, 2u);
    EXPECT_EQ(snapshot.items[4].Geometry().objectIndex, 3u);

    ASSERT_TRUE(m_scene.MoveGameObjectToIndex(lastId, 0));
    const auto reordered = CollectSceneMeshInputs(m_scene, 10);

    ASSERT_EQ(reordered.Objects().size(), 4u);
    EXPECT_EQ(reordered.Objects()[0].sourceIndex, lastId.index);
    EXPECT_EQ(reordered.Objects()[1].sourceIndex, firstId.index);
    EXPECT_EQ(reordered.Objects()[2].sourceIndex, mixedId.index);
    EXPECT_FALSE(reordered.Objects()[2].skinned);
    EXPECT_EQ(reordered.Objects()[3].sourceIndex, mixedId.index);
    EXPECT_TRUE(reordered.Objects()[3].skinned);
    EXPECT_EQ(snapshot.Objects()[0].sourceIndex, firstId.index);
}

/// @brief Refreshes renderer membership and hierarchy activity within the same frame.
TEST_F(RenderSceneExtractorTest, RefreshesRendererMembershipAndHierarchyActivityWithinTheSameFrame)
{
    auto& first = StaticObject();
    auto& second = StaticObject();
    auto& parent = m_scene.CreateGameObject("Parent");
    const auto firstId = first.GetID();
    const auto secondId = second.GetID();
    const auto initial = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(initial.Objects().size(), 2u);

    first.RemoveComponent<scene::MeshRenderer>();
    const auto removed = CollectSceneMeshInputs(m_scene, 10);

    ASSERT_EQ(removed.Objects().size(), 1u);
    EXPECT_EQ(removed.Objects()[0].sourceIndex, secondId.index);

    scene::MeshRenderer mesh;
    mesh.mesh = &m_mesh;
    first.AddComponent<scene::MeshRenderer>(mesh);
    ASSERT_TRUE(second.SetParent(&parent));
    parent.SetActive(false);
    const auto inactive = CollectSceneMeshInputs(m_scene, 10);

    ASSERT_EQ(inactive.Objects().size(), 1u);
    EXPECT_EQ(inactive.Objects()[0].sourceIndex, firstId.index);

    ASSERT_TRUE(second.ClearParent());
    const auto restored = CollectSceneMeshInputs(m_scene, 10);

    ASSERT_EQ(restored.Objects().size(), 2u);
    EXPECT_EQ(restored.Objects()[0].sourceIndex, firstId.index);
    EXPECT_EQ(restored.Objects()[1].sourceIndex, secondId.index);
    EXPECT_EQ(initial.Objects()[0].sourceIndex, firstId.index);
    EXPECT_EQ(initial.Objects()[1].sourceIndex, secondId.index);
}

/// @brief Preserves order across destroy callbacks compaction and entity reuse.
TEST_F(RenderSceneExtractorTest, PreservesOrderAcrossDestroyCallbacksCompactionAndEntityReuse)
{
    auto& first = StaticObject();
    auto& second = StaticObject();
    auto& survivor = SkinnedObject();
    const auto firstId = first.GetID();
    const auto secondId = second.GetID();
    const auto survivorId = survivor.GetID();
    renderer::RenderInputs duringDestroy;
    auto& scripts = second.AddComponent<scene::ScriptComponent>();
    scripts.scripts.emplace_back().script = std::make_unique<ExtractionDestroyObserver>(m_scene, duringDestroy);
    physics::World world;
    const bool playing = scene::Script::IsInPlayMode();
    SystemContext context{m_scene, world, nullptr, nullptr, 0.0f, 0.02f, playing, playing};
    scene::ScriptSystem{}.Update(context);
    const scene::EntityID destroyed[]{firstId, secondId};

    m_scene.DestroyGameObjects(destroyed);
    auto& replacement = StaticObject();
    const auto replacementId = replacement.GetID();
    const auto afterDestroy = CollectSceneMeshInputs(m_scene, 10);

    ASSERT_EQ(duringDestroy.Objects().size(), 2u);
    EXPECT_EQ(duringDestroy.Objects()[0].sourceIndex, secondId.index);
    EXPECT_EQ(duringDestroy.Objects()[0].sourceGeneration, secondId.generation);
    EXPECT_EQ(duringDestroy.Objects()[1].sourceIndex, survivorId.index);
    EXPECT_EQ(replacementId.index, secondId.index);
    EXPECT_NE(replacementId.generation, secondId.generation);
    EXPECT_EQ(m_scene.GetGameObject(firstId), nullptr);
    EXPECT_EQ(m_scene.GetGameObject(secondId), nullptr);
    ASSERT_EQ(afterDestroy.Objects().size(), 2u);
    EXPECT_EQ(afterDestroy.Objects()[0].sourceIndex, survivorId.index);
    EXPECT_EQ(afterDestroy.Objects()[1].sourceIndex, replacementId.index);
    EXPECT_EQ(afterDestroy.Objects()[1].sourceGeneration, replacementId.generation);
}

/// @brief Selects canonical LOD zero without filtering raster hidden renderers.
TEST_F(RenderSceneExtractorTest, SelectsCanonicalLodZeroWithoutFilteringRasterHiddenRenderers)
{
    auto& selected = StaticObject();
    const auto selectedId = selected.GetID();
    selected.GetComponent<scene::MeshRenderer>()->lodVisible = true;
    selected.GetComponent<scene::MeshRenderer>()->lodDither = 0.0f;
    auto& hidden = SkinnedObject();
    const auto hiddenId = hidden.GetID();
    hidden.GetComponent<scene::SkinnedMeshRenderer>()->lodVisible = false;
    hidden.GetComponent<scene::SkinnedMeshRenderer>()->lodDither = 0.0f;
    const auto unrelatedId = StaticObject().GetID();
    scene::LODGroupComponent group;
    group.activeLevel = 0;
    group.levels = {
        { 0.75f, { { {}, selectedId } } },
        { 0.25f, { { {}, hiddenId } } }
    };
    m_scene.CreateGameObject("LOD Group").AddComponent<scene::LODGroupComponent>(group);

    const auto snapshot = CollectSceneMeshInputs(m_scene, 10, {}, true);
    ASSERT_EQ(snapshot.Objects().size(), 3u);
    for (const auto& object : snapshot.Objects()) {
        const scene::EntityID source{ object.sourceIndex, object.sourceGeneration };
        EXPECT_FALSE(object.lodSelectionCameraIndependent);
        EXPECT_EQ(object.lodZeroVisible, source != hiddenId);
        if (source == selectedId) {
            EXPECT_TRUE(object.lodVisible);
        }
        if (source == hiddenId) {
            EXPECT_FALSE(object.lodVisible);
        }
        if (source == unrelatedId) {
            EXPECT_FALSE(object.lodSelectionCameraIndependent);
        }
        EXPECT_FLOAT_EQ(object.lodDither, 0.0f);
    }
}

/// @brief Resolves LOD GUID for membership without changing references.
TEST_F(RenderSceneExtractorTest, ResolvesLodGuidForMembershipWithoutChangingReferences)
{
    auto& member = StaticObject();
    const auto memberId = member.GetID();
    const auto instanceId = member.instanceId;
    ASSERT_FALSE(instanceId.empty());
    StaticObject();
    scene::LODGroupComponent group;
    group.levels = { { 0.5f, { { instanceId, scene::EntityID::INVALID } } } };
    auto& owner = m_scene.CreateGameObject("LOD Group");
    owner.AddComponent<scene::LODGroupComponent>(group);

    const auto snapshot = CollectSceneMeshInputs(m_scene, 10, {}, true);
    ASSERT_EQ(snapshot.Objects().size(), 2u);
    for (const auto& object : snapshot.Objects()) {
        const scene::EntityID source{ object.sourceIndex, object.sourceGeneration };
        EXPECT_FALSE(object.lodSelectionCameraIndependent);
        EXPECT_TRUE(object.lodZeroVisible);
    }
    const auto* unchanged = owner.GetComponent<scene::LODGroupComponent>();
    ASSERT_NE(unchanged, nullptr);
    ASSERT_EQ(unchanged->levels.size(), 1u);
    ASSERT_EQ(unchanged->levels[0].renderers.size(), 1u);
    EXPECT_EQ(unchanged->levels[0].renderers[0].entity, scene::EntityID::INVALID);
    EXPECT_EQ(unchanged->levels[0].renderers[0].instanceId, instanceId);
}

/// @brief Skinned texture quality uses animated bounds instead of bind pose.
TEST_F(RenderSceneExtractorTest, SkinnedTextureQualityUsesAnimatedBoundsInsteadOfBindPose)
{
    auto& go = SkinnedObject();
    scene::AnimatorComponent animator;
    animator.skinnedBoundsCenter = {0.0f, 0.0f, 100.0f};
    animator.skinnedBoundsRadius = 7.0f;
    go.AddComponent<scene::AnimatorComponent>(animator);
    const auto snapshot = CollectSceneMeshInputs(m_scene, 1);
    ASSERT_EQ(snapshot.Objects().size(), 1u);
    const auto& object = snapshot.Objects()[0];
    const auto& item = snapshot.items[0];
    EXPECT_FLOAT_EQ(object.boundsRadius, 10.0f);
    EXPECT_FLOAT_EQ(scene::EstimateRenderTexturePixels(object, item, {}, 1.0f, 1000, false), 100.0f);
    EXPECT_FLOAT_EQ(scene::EstimateRenderTexturePixels(object, item, {0,0,90}, 1.0f, 1000, false), 1000.0f);
    EXPECT_FLOAT_EQ(scene::EstimateRenderTexturePixels(object, item, {}, 0.1f, 1000, true), 1000.0f);
    EXPECT_FLOAT_EQ(scene::EstimateRenderTexturePixels(object, item, {}, 0.0f, 1000, false), 0.0f);
}

/// @brief 元のメッシュや姿勢を書き換えても、抽出済みの境界・ハンドル・変換が保持されることを検証する。
TEST_F(RenderSceneExtractorTest, CopiesWorldBoundsAndHandlesWithoutOwningTheSourceMesh)
{
    auto& go = StaticObject();
    go.transform.worldPosition = { 10.0f, 2.0f, 3.0f };
    // 中心をローカル原点からずらし、抽出時にメッシュの中心にもワールド変換が掛かることを確認する。
    m_mesh.boundsCenter = { 1.0f, 0.0f, 0.0f };
    m_mesh.boundsRadius = 2.0f;
    // ハンドルは抽出結果の比較用。GPU バッファの実体は作らない。
    m_mesh.vertexBuffer = { 11, 4 };
    m_mesh.indexBuffer = { 12, 5 };
    m_mesh.indexCount = 36;
    const auto snapshot = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(snapshot.items.size(), 1u);
    EXPECT_VEC3_NEAR(snapshot.Objects()[0].boundsCenter, (math::Vector3{ 11.0f, 2.0f, 3.0f }), testkit::kTolerance);
    EXPECT_FLOAT_EQ(snapshot.Objects()[0].boundsRadius, 2.0f);
    // スナップショットの生成後に元データを変更し、抽出結果の独立性を検証する。
    m_mesh.vertexBuffer = {};
    m_mesh.indexCount = 0;
    go.transform.worldPosition = {};
    EXPECT_EQ(snapshot.items[0].Geometry().vertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{ 11, 4 }));
    EXPECT_EQ(snapshot.items[0].Geometry().indexCount, 36u);
    // ワールド行列の第4列に抽出時の平行移動が残る。
    EXPECT_FLOAT_EQ(snapshot.Objects()[0].world.m[0][3], 10.0f);
}

/// @brief Warm renderer index keeps current values and old geometry snapshots independent.
TEST_F(RenderSceneExtractorTest, WarmRendererIndexKeepsCurrentValuesAndOldGeometrySnapshotsIndependent)
{
    auto& object = StaticObject();
    auto& skinned = SkinnedObject();
    object.transform.worldPosition = {1, 2, 3};
    m_mesh.vertexCount = 5;
    const auto first = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(first.Objects().size(), 2u);
    ASSERT_EQ(first.items.size(), 3u);

    object.transform.worldPosition = {9, 2, 3};
    m_mesh.vertexCount = 17;
    skinned.GetComponent<scene::SkinnedMeshRenderer>()->enabled = false;
    const auto second = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(second.Objects().size(), 1u);
    ASSERT_EQ(second.items.size(), 1u);
    EXPECT_FLOAT_EQ(second.Objects()[0].world.m[0][3], 9);
    EXPECT_EQ(second.items[0].Geometry().vertexCount, 17u);
    object.GetComponent<scene::MeshRenderer>()->enabled = false;
    EXPECT_TRUE(CollectSceneMeshInputs(m_scene, 10).Objects().empty());
    object.GetComponent<scene::MeshRenderer>()->enabled = true;
    object.SetActive(false);
    EXPECT_TRUE(CollectSceneMeshInputs(m_scene, 10).Objects().empty());
    object.SetActive(true);
    object.GetComponent<scene::MeshRenderer>()->mesh = nullptr;
    EXPECT_TRUE(CollectSceneMeshInputs(m_scene, 10).Objects().empty());

    EXPECT_FLOAT_EQ(first.Objects()[0].world.m[0][3], 1);
    EXPECT_EQ(first.items[0].Geometry().vertexCount, 5u);
    EXPECT_EQ(first.Objects().size(), 2u);
}

/// @brief Static bounds use current rotated negative nonuniform scale across views.
TEST_F(RenderSceneExtractorTest, StaticBoundsUseCurrentRotatedNegativeNonuniformScaleAcrossViews)
{
    auto& go = StaticObject();
    go.transform.worldPosition = {10, 2, 3};
    go.transform.worldScale = {-2, 3, 4};
    go.transform.worldRotation = {0, 0, 0.70710678f, 0.70710678f};
    m_mesh.boundsCenter = {1, 2, 0};
    m_mesh.boundsRadius = 2;
    const auto first = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(first.items.size(), 1u);
    EXPECT_VEC3_NEAR(first.items[0].Geometry().boundsCenter, (math::Vector3{4, 0, 3}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(first.items[0].Geometry().boundsRadius, 8);
    EXPECT_VEC3_NEAR(first.Objects()[0].boundsCenter, first.items[0].Geometry().boundsCenter, testkit::kTolerance);

    go.transform.worldPosition = {-3, 4, 5};
    go.transform.worldScale = {-5, 1, 0.5f};
    go.transform.worldRotation = {};
    const auto second = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(second.items.size(), 1u);
    EXPECT_VEC3_NEAR(second.items[0].Geometry().boundsCenter, (math::Vector3{-8, 6, 5}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(second.items[0].Geometry().boundsRadius, 10);
    EXPECT_VEC3_NEAR(second.Objects()[0].boundsCenter, second.items[0].Geometry().boundsCenter, testkit::kTolerance);
    EXPECT_VEC3_NEAR(first.items[0].Geometry().boundsCenter, (math::Vector3{4, 0, 3}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(first.items[0].Geometry().boundsRadius, 8);
}

/// @brief Skinned submesh bounds keep renderer scale and animator owner sphere independent.
TEST_F(RenderSceneExtractorTest, SkinnedSubmeshBoundsKeepRendererScaleAndAnimatorOwnerSphereIndependent)
{
    auto& go = SkinnedObject();
    go.transform.worldPosition = {10, 2, 3};
    go.transform.worldScale = {-2, 3, 4};
    m_model.meshes[2]->boundsCenter = {1, 0, 0};
    m_model.meshes[0]->boundsCenter = {-2, 0, 0};
    m_model.meshes[1]->boundsRadius = 200;
    const auto first = CollectSceneMeshInputs(m_scene, 20);
    ASSERT_EQ(first.items.size(), 2u);
    EXPECT_VEC3_NEAR(first.items[0].Geometry().boundsCenter, (math::Vector3{8, 2, 3}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(first.items[1].Geometry().boundsCenter, (math::Vector3{14, 2, 3}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(first.items[0].Geometry().boundsRadius, 12);
    EXPECT_FLOAT_EQ(first.items[1].Geometry().boundsRadius, 4);
    EXPECT_VEC3_NEAR(first.Objects()[0].boundsCenter, (math::Vector3{9.5f, 2, 3}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(first.Objects()[0].boundsRadius, 13.5f);

    go.GetComponent<scene::SkinnedMeshRenderer>()->submeshIndices = {0, 2};
    go.transform.worldScale = {-1, 2, 3};
    const auto reordered = CollectSceneMeshInputs(m_scene, 20);
    ASSERT_EQ(reordered.items.size(), 2u);
    EXPECT_VEC3_NEAR(reordered.items[0].Geometry().boundsCenter, (math::Vector3{12, 2, 3}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(reordered.items[1].Geometry().boundsCenter, (math::Vector3{9, 2, 3}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(reordered.items[0].Geometry().boundsRadius, 3);
    EXPECT_FLOAT_EQ(reordered.items[1].Geometry().boundsRadius, 9);
    EXPECT_VEC3_NEAR(reordered.Objects()[0].boundsCenter, (math::Vector3{9.75f, 2, 3}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(reordered.Objects()[0].boundsRadius, 9.75f);

    auto& parent = m_scene.CreateGameObject("BoundsAnimatorOwner");
    go.SetParent(parent);
    ASSERT_EQ(go.GetParent(), &parent);
    parent.transform.worldPosition = {100, 10, 0};
    parent.transform.worldScale = {-2, 3, 4};
    go.transform.worldPosition = {10, 2, 3};
    go.transform.worldScale = {-1, 2, 3};
    auto& animator = parent.AddComponent<scene::AnimatorComponent>();
    animator.skinnedBoundsCenter = {1, 0, 0};
    animator.skinnedBoundsRadius = 5;
    const auto animated = CollectSceneMeshInputs(m_scene, 20);
    ASSERT_EQ(animated.items.size(), 2u);
    EXPECT_VEC3_NEAR(animated.Objects()[0].boundsCenter, (math::Vector3{98, 10, 0}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(animated.Objects()[0].boundsRadius, 32);
    EXPECT_VEC3_NEAR(animated.items[0].Geometry().boundsCenter, (math::Vector3{12, 2, 3}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(animated.items[1].Geometry().boundsCenter, (math::Vector3{9, 2, 3}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(animated.items[0].Geometry().boundsRadius, 3);
    EXPECT_FLOAT_EQ(animated.items[1].Geometry().boundsRadius, 9);
    EXPECT_FLOAT_EQ(first.Objects()[0].boundsRadius, 13.5f);
}

/// @brief Leaf wind bounds follow asset overrides and the world scale.
TEST_F(RenderSceneExtractorMaterialTest, LeafWindBoundsFollowAssetOverridesAndScale)
{
    auto& go = StaticObject();
    go.transform.worldScale = {-2, 3, 4};
    m_mesh.boundsRadius = 2;
    m_mesh.occlusionRadius = 0.25f;
    asset::MaterialAssetAuthoring values;
    values.params["leafWindStrength"] = {0.25f};
    const auto handle = LoadMaterial("wind.mat", values);
    ASSERT_TRUE(handle.IsValid());
    auto& material = go.AddComponent<scene::MaterialComponent>();
    testkit::BindMaterialAsset(material, handle);
    const auto first = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(first.Objects().size(), 1u);
    ASSERT_EQ(first.items.size(), 1u);
    EXPECT_FLOAT_EQ(first.Objects()[0].boundsRadius, 10);
    EXPECT_FLOAT_EQ(first.items[0].Geometry().boundsRadius, 10);
    EXPECT_FLOAT_EQ(first.items[0].Geometry().occluderRadius, 0);
    (void)CollectSceneMeshInputs(m_scene, 10);

    EditMaterialAuthoring(material, [](auto& authored) { authored.paramOverrides["leafWindStrength"] = {0.5f}; });
    const auto overridden = CollectSceneMeshInputs(m_scene, 10);
    EXPECT_FLOAT_EQ(overridden.Objects()[0].boundsRadius, 12);

    EditMaterialAuthoring(material, [](auto& authored) { authored.integerParamOverrides["leafWindStrength"] = {1}; });
    EXPECT_FLOAT_EQ(CollectSceneMeshInputs(m_scene, 10).Objects()[0].boundsRadius, 16);
    EditMaterialAuthoring(material, [](auto& authored) {
        authored.paramOverrides.clear();
        authored.integerParamOverrides.clear();
    });
    auto* sourceAsset = asset::AssetManager::Get<asset::MaterialAsset>(handle);
    ASSERT_NE(sourceAsset, nullptr);
    EditMaterialAuthoring(*sourceAsset, [](auto& authored) { authored.params["leafWindStrength"] = {0}; });
    const auto rigid = CollectSceneMeshInputs(m_scene, 10);
    EXPECT_FLOAT_EQ(rigid.Objects()[0].boundsRadius, 8);
    EXPECT_FLOAT_EQ(rigid.items[0].Geometry().occluderRadius, 0.5f);
    EXPECT_FLOAT_EQ(first.Objects()[0].boundsRadius, 10);
}

/// @brief Unresolved leaf material bounds fail open without loading.
TEST_F(RenderSceneExtractorTest, UnresolvedLeafMaterialBoundsFailOpenWithoutLoading)
{
    auto& go = StaticObject();
    m_mesh.boundsRadius = 1;
    auto& material = go.AddComponent<scene::MaterialComponent>();
    material.SetMaterialPath("UnresolvedLeafMaterial.mat");
    const auto unresolved = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(unresolved.Objects().size(), 1u);
    EXPECT_FLOAT_EQ(unresolved.Objects()[0].boundsRadius, 0);
    EXPECT_FALSE(material.GetMaterialAsset().IsValid());
    EditMaterialAuthoring(material, [](auto& authored) { authored.paramOverrides["leafWindStrength"] = {0.5f}; });
    EXPECT_FLOAT_EQ(CollectSceneMeshInputs(m_scene, 10).Objects()[0].boundsRadius, 2);
}

/// @brief 中身をほかへ移したスロットには、設定が何も残らない。葉の風で揺れない物として境界を求める。
TEST_F(RenderSceneExtractorTest, EmptiedMaterialSlotsHaveNoLeafWind)
{
    m_mesh.boundsRadius = 1;
    auto& material = StaticObject().AddComponent<scene::MaterialComponent>();
    const scene::MaterialSlot taken = std::move(material.RawSlotAt(0));
    const auto emptied = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(emptied.Objects().size(), 1u);
    EXPECT_FLOAT_EQ(emptied.Objects()[0].boundsRadius, 1);
}

/// @brief Skinned leaf wind uses renderer scale and all material slots.
TEST_F(RenderSceneExtractorTest, SkinnedLeafWindUsesRendererScaleAndAllMaterialSlots)
{
    auto& go = SkinnedObject();
    go.transform.worldScale = {-2, 3, 4};
    auto& animator = go.AddComponent<scene::AnimatorComponent>();
    animator.skinnedBoundsRadius = 5;
    auto& material = go.AddComponent<scene::MaterialComponent>();
    EditMaterialAuthoring(material, [](auto& authored) { authored.paramOverrides["leafWindStrength"] = {0.25f}; });
    material.ResizeSlots(2);
    material.extraSlots[0].SetMaterialPath("SecondLeafMaterial.mat");
    EditMaterialAuthoring(material.extraSlots[0], [](auto& authored) { authored.paramOverrides["leafWindStrength"] = {0.5f}; });
    const auto animated = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(animated.Objects().size(), 1u);
    EXPECT_FLOAT_EQ(animated.Objects()[0].boundsRadius, 36);
    animator.skinnedBoundsRadius = 0;
    const auto bindPose = CollectSceneMeshInputs(m_scene, 10);
    EXPECT_FLOAT_EQ(bindPose.Objects()[0].boundsRadius, 16);
}

/// @brief Leaf wind material edits rebuild shared geometry between views.
TEST_F(RenderSceneExtractorMaterialTest, LeafWindMaterialEditsRebuildSharedGeometryBetweenViews)
{
    auto& go = StaticObject();
    m_mesh.boundsRadius = 1;
    m_mesh.occlusionRadius = 0.25f;
    go.transform.worldScale = {-2, 3, 4};
    auto& material = go.AddComponent<scene::MaterialComponent>();
    renderer::RenderSettings settings;
    scene::RenderFrameGeometryCache cache;
    m_frame = 10;
    const auto first = ExtractView(settings, cache, UINT32_MAX, false, 7.0f);
    ASSERT_EQ(first->Objects().size(), 1u);
    EXPECT_FLOAT_EQ(first->Objects()[0].boundsRadius, 4);
    EXPECT_FLOAT_EQ(first->items[0].Geometry().occluderRadius, 0.5f);
    const auto warm = ExtractView(settings, cache, UINT32_MAX, false, 7.0f);
    EXPECT_EQ(&warm->geometry.Read(), &first->geometry.Read());
    EXPECT_FLOAT_EQ(warm->items[0].Geometry().occluderRadius, 0.5f);
    EditMaterialAuthoring(material, [](auto& authored) { authored.paramOverrides["leafWindStrength"] = {0.5f}; });
    const auto windy = ExtractView(settings, cache);
    EXPECT_FLOAT_EQ(windy->Objects()[0].boundsRadius, 8);
    EXPECT_FLOAT_EQ(windy->items[0].Geometry().occluderRadius, 0);
    EXPECT_FLOAT_EQ(first->Objects()[0].boundsRadius, 4);
    const auto retainedGeometry = cache.geometry;
    const auto unchanged = ExtractView(settings, cache);
    EXPECT_EQ(cache.geometry, retainedGeometry);
    EXPECT_EQ(&unchanged->geometry.Read(), &windy->geometry.Read());
}

/// @brief Leaf wind shader-load callbacks fail open without mutating retained geometry.
TEST_F(RenderSceneExtractorMaterialTest, LeafWindShaderLoadCallbacksFailOpenWithoutMutatingRetainedGeometry)
{
    m_scene.Clear();
    m_mesh.boundsRadius = 1;
    m_mesh.occlusionRadius = 0.25f;
    auto& leaves = StaticObject();
    leaves.AddComponent<scene::MaterialComponent>();
    auto& trigger = StaticObject();
    trigger.AddComponent<scene::MaterialComponent>();
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    ASSERT_EQ(first->Objects().size(), 2u);
    EXPECT_FLOAT_EQ(first->Objects()[0].boundsRadius, 1);
    auto* triggerMaterial = trigger.GetComponent<scene::MaterialComponent>();
    const auto triggerHandle = LoadReentrantTriggerMaterial("wind-callback.mat");
    ASSERT_TRUE(triggerHandle.IsValid());
    testkit::BindMaterialAsset(*triggerMaterial, triggerHandle);
    std::shared_ptr<const renderer::RenderInputs> nested;
    OnReentrantTriggerShader([&] {
        EditMaterialAuthoring(*leaves.GetComponent<scene::MaterialComponent>(), [](auto& authored) {
            authored.paramOverrides["leafWindStrength"] = {1};
        });
        nested = ExtractView({}, cache);
    });
    const auto outer = ExtractView({}, cache);
    ASSERT_NE(nested, nullptr);
    EXPECT_FLOAT_EQ(outer->Objects()[0].boundsRadius, 0);
    EXPECT_FLOAT_EQ(outer->items[0].Geometry().occluderRadius, 0);
    EXPECT_FLOAT_EQ(nested->Objects()[0].boundsRadius, 3);
    EXPECT_FLOAT_EQ(first->Objects()[0].boundsRadius, 1);
    const auto current = ExtractView({}, cache);
    EXPECT_FLOAT_EQ(current->Objects()[0].boundsRadius, 3);
    EXPECT_FLOAT_EQ(outer->Objects()[0].boundsRadius, 0);
}

/// @brief Static raster reentrant hits during shader load keep owned geometry and observe direct material edits.
TEST_F(RenderSceneExtractorMaterialTest, StaticRasterReentrantShaderLoadKeepsOwnedGeometryAndObservesDirectMaterialEdits)
{
    m_scene.Clear();
    auto& owner = StaticObject();
    const auto id = owner.GetID();
    auto& material = owner.AddComponent<scene::MaterialComponent>();
    const auto triggerHandle = LoadReentrantTriggerMaterial("static-reentrant.mat");
    ASSERT_TRUE(triggerHandle.IsValid());
    testkit::BindMaterialAsset(material, triggerHandle);
    scene::RenderFrameGeometryCache cache;
    std::shared_ptr<const renderer::RenderInputs> nested, disabled;
    OnReentrantTriggerShader([&] {
        nested = ExtractView({}, cache);
        material.enabled = false;
        disabled = ExtractView({}, cache);
    });
    renderer::RenderSettings selected;
    selected.selection.selectedObjects.push_back({id.index, id.generation});
    const auto outer = ExtractView(selected, cache);
    ASSERT_NE(nested, nullptr);
    ASSERT_NE(disabled, nullptr);
    ASSERT_EQ(outer->Objects().size(), 1u);
    ASSERT_EQ(nested->items.size(), 1u);
    EXPECT_EQ(outer->Objects().data(), nested->Objects().data());
    EXPECT_NE(outer->Objects().data(), disabled->Objects().data());
    EXPECT_TRUE(outer->Objects()[0].colorEligible);
    EXPECT_TRUE(nested->Objects()[0].colorEligible);
    EXPECT_FALSE(disabled->Objects()[0].colorEligible);
    EXPECT_TRUE(outer->IsObjectSelected(0));
    EXPECT_FALSE(nested->IsObjectSelected(0));
    const auto current = ExtractView({}, cache);
    EXPECT_EQ(current->Objects().data(), disabled->Objects().data());
    EXPECT_FALSE(current->Objects()[0].colorEligible);
    cache = {};
    m_scene.Clear();
    EXPECT_TRUE(outer->Objects()[0].colorEligible);
    EXPECT_TRUE(nested->Objects()[0].colorEligible);
    EXPECT_FALSE(disabled->Objects()[0].colorEligible);
}

/// @brief A shader load that re-enters extraction keeps geometry and skinned inputs independent.
TEST_F(RenderSceneExtractorMaterialTest, ReentrantShaderLoadKeepsGeometryAndSkinnedInputsIndependent)
{
    m_scene.Clear();
    auto& material = StaticObject().AddComponent<scene::MaterialComponent>();
    const auto triggerHandle = LoadReentrantTriggerMaterial("reentrant.mat");
    ASSERT_TRUE(triggerHandle.IsValid());
    testkit::BindMaterialAsset(material, triggerHandle);
    auto& owner = SkinnedObject();
    auto& skinned = *owner.GetComponent<scene::SkinnedMeshRenderer>();
    skinned.gpuSkinnedThisFrame = true;
    skinned.gpuSkinningFrame = m_frame;
    skinned.skinnedBufferModel = &m_model;
    skinned.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({{71, 4}, {72, 4}, {73, 4}});
    ASSERT_EQ(skinned.ResolveSlotSkinnedVertexBuffer(0), (renderer::ResourceHandle<renderer::BufferTag>{73, 4}));
    scene::RenderFrameGeometryCache cache;
    std::shared_ptr<const renderer::RenderInputs> nested;
    OnReentrantTriggerShader([&] {
        material.enabled = false;
        skinned.skinnedVertexBuffers[2] = renderer::ResourceHandle<renderer::BufferTag>{91, 6};
        nested = ExtractView({}, cache);
    });
    const auto outer = ExtractView({}, cache);
    ASSERT_NE(nested, nullptr);
    ASSERT_EQ(outer->Objects().size(), 2u);
    ASSERT_EQ(nested->Objects().size(), 2u);
    ASSERT_EQ(outer->items.size(), 3u);
    EXPECT_NE(outer->Objects().data(), nested->Objects().data());
    EXPECT_TRUE(outer->Objects()[0].colorEligible);
    EXPECT_FALSE(nested->Objects()[0].colorEligible);
    EXPECT_EQ(outer->items[1].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{73, 4}));
    EXPECT_EQ(nested->items[1].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{91, 6}));
    const auto current = ExtractView({}, cache);
    EXPECT_FALSE(current->Objects()[0].colorEligible);
    EXPECT_TRUE(outer->Objects()[0].colorEligible);
    EXPECT_EQ(outer->items[1].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{73, 4}));
}

/// @brief 抽出は材質資産を読み込まず、同期段 (SyncRenderSceneState) だけが読み込む。
TEST_F(RenderSceneExtractorMaterialTest, ExtractionDoesNotSyncMaterialAssetsButSyncStageDoes)
{
    struct RestoreImporter {
        std::unique_ptr<asset::IAssetImporter<asset::MaterialAsset>> previous;
        ~RestoreImporter() { asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::move(previous)); }
    } restore{std::move(asset::AssetStore<asset::MaterialAsset>::Get().importer)};
    auto& material = StaticObject().AddComponent<scene::MaterialComponent>();
    material.SetMaterialPath(m_temp.File("sync-stage.mat").generic_string());
    auto importer = std::make_unique<ExtractionCallbackMaterialImporter>();
    int importCount = 0;
    importer->beforeImport = [&] { ++importCount; };
    asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::move(importer));
    scene::RenderFrameGeometryCache cache;
    (void)ExtractView({}, cache);
    EXPECT_EQ(importCount, 0);
    EXPECT_FALSE(material.GetMaterialAsset().IsValid());
    scene::SyncRenderSceneState(m_scene, scene::DebugViewSettings{});
    EXPECT_EQ(importCount, 1);
    EXPECT_TRUE(material.GetMaterialAsset().IsValid());
}

/// @brief 同期段は、追加スロット・後から有効になった個体・付け替えたパスの材質も読み込む。
TEST_F(RenderSceneExtractorMaterialTest, SyncStageLoadsExtraSlotsLateActivationsAndChangedPaths)
{
    const auto save = [&](const std::string& name) {
        const std::string path = m_temp.File(name).generic_string();
        EXPECT_TRUE(asset::SaveMaterialAssetToFile(path, asset::MaterialAssetAuthoring{}));
        return path;
    };
    const auto base = LoadMaterial("base.mat", {});
    ASSERT_TRUE(base.IsValid());
    auto& component = AddMaterialObject(base);
    component.ResizeSlots(3);
    component.extraSlots[1].SetMaterialPath(save("extra.mat"));
    auto& sleeping = StaticObject();
    auto& sleepingMaterial = sleeping.AddComponent<scene::MaterialComponent>();
    sleepingMaterial.SetMaterialPath(save("sleeping.mat"));
    sleeping.SetActive(false);
    EXPECT_FALSE(component.NeedsMaterialAssetSync());
    EXPECT_TRUE(component.AnySlotNeedsMaterialAssetSync());

    scene::SyncRenderSceneState(m_scene, scene::DebugViewSettings{});
    EXPECT_TRUE(component.extraSlots[1].GetMaterialAsset().IsValid());
    EXPECT_FALSE(component.AnySlotNeedsMaterialAssetSync()) << "パスの無いスロットは、待つ物が無い";
    EXPECT_FALSE(sleepingMaterial.GetMaterialAsset().IsValid()) << "無効な個体の材質は、有効になるまで読まない";

    sleeping.SetActive(true);
    scene::SyncRenderSceneState(m_scene, scene::DebugViewSettings{});
    const auto first = sleepingMaterial.GetMaterialAsset();
    EXPECT_TRUE(first.IsValid());

    sleepingMaterial.SetMaterialPath(save("changed.mat"));
    EXPECT_TRUE(sleepingMaterial.NeedsMaterialAssetSync());
    scene::SyncRenderSceneState(m_scene, scene::DebugViewSettings{});
    EXPECT_TRUE(sleepingMaterial.GetMaterialAsset().IsValid());
    EXPECT_NE(sleepingMaterial.GetMaterialAsset(), first);
}

/// @brief 読み込みを待つ材質が無い間は、同期段がシーンの材質を見て回らない。
TEST_F(RenderSceneExtractorMaterialTest, UnchangedScenesSkipTheMaterialAssetWalk)
{
    const auto base = LoadMaterial("base.mat", {});
    ASSERT_TRUE(base.IsValid());
    auto& component = AddMaterialObject(base);
    auto& parent = StaticObject();
    auto& plain = StaticObject();
    EXPECT_EQ(SyncMaterialAssets(), 1u);
    EXPECT_EQ(SyncMaterialAssets(), 0u);

    // 待つスロットを生まない変更は、毎フレームあっても見て回る理由にならない。
    plain.SetActive(false);
    EXPECT_EQ(SyncMaterialAssets(), 0u) << "隠した";
    plain.SetActive(true);
    EXPECT_EQ(SyncMaterialAssets(), 0u) << "表示した";
    plain.SetParent(parent);
    EXPECT_EQ(SyncMaterialAssets(), 0u) << "親を変えた";
    EditMaterialAuthoring(component, [](auto& values) { values.paramOverrides["roughness"] = {0.25f}; });
    EXPECT_EQ(SyncMaterialAssets(), 0u) << "値だけを変えた";
}

/// @brief 見て回るのを省いた後でも、読み込みを待ち始めたスロットは、どの経路で生まれても次の同期段で読まれる。
TEST_F(RenderSceneExtractorMaterialTest, SkippedMaterialWalksStillLoadEverySlotThatStartsWaiting)
{
    const auto base = LoadMaterial("base.mat", {});
    ASSERT_TRUE(base.IsValid());
    auto& component = AddMaterialObject(base);
    component.ResizeSlots(2);
    const auto waitingOn = [&](const std::string& name) {
        scene::MaterialComponent waiting;
        waiting.SetMaterialPath(SaveMaterialFile(name));
        EXPECT_TRUE(waiting.NeedsMaterialAssetSync());
        return waiting;
    };
    const auto settle = [&] {
        (void)SyncMaterialAssets();
        EXPECT_EQ(SyncMaterialAssets(), 0u) << "変更の前に、見て回るのを省く状態になっていない";
    };
    const auto expectLoaded = [&](const scene::MaterialSlot& slot) {
        EXPECT_TRUE(slot.NeedsMaterialAssetSync()) << "変更の後で、読み込みを待つ状態になっていない";
        (void)SyncMaterialAssets();
        EXPECT_TRUE(slot.GetMaterialAsset().IsValid());
    };

    settle();
    auto& added = StaticObject().AddComponent<scene::MaterialComponent>(waitingOn("added.mat"));
    {
        SCOPED_TRACE("コンポーネントを足す");
        expectLoaded(added);
    }

    settle();
    const scene::MaterialComponent source = waitingOn("copied.mat");
    settle();
    added = source;
    {
        SCOPED_TRACE("コピー代入");
        expectLoaded(added);
    }

    scene::MaterialComponent moved = waitingOn("moved.mat");
    settle();
    added = std::move(moved);
    {
        SCOPED_TRACE("ムーブ代入");
        expectLoaded(added);
    }

    scene::MaterialSlot extra;
    extra.SetMaterialPath(SaveMaterialFile("extra.mat"));
    settle();
    component.extraSlots.push_back(std::move(extra));
    {
        SCOPED_TRACE("追加スロットへ移す");
        expectLoaded(component.extraSlots.back());
    }

    settle();
    component.extraSlots.back().InvalidateResolvedMaterialReference();
    {
        SCOPED_TRACE("解決した参照を捨てる");
        expectLoaded(component.extraSlots.back());
    }

    settle();
    added.SetMaterialPath(SaveMaterialFile("changed.mat"));
    {
        SCOPED_TRACE("パスを変える");
        expectLoaded(added);
    }
}

/// @brief 隠した個体に残した材質は、自分・親の再表示でも、親から外したときでも、見えるようになった次の同期段で読まれる。
TEST_F(RenderSceneExtractorMaterialTest, SleepingMaterialsLoadWhenTheirObjectAppears)
{
    const auto sleepUnder = [&](scene::GameObject* parent, const std::string& name) -> scene::GameObject& {
        auto& object = StaticObject();
        object.AddComponent<scene::MaterialComponent>().SetMaterialPath(SaveMaterialFile(name));
        if (parent) {
            object.SetParent(*parent);
        } else {
            object.SetActive(false);
        }
        return object;
    };
    auto& hiddenParent = StaticObject();
    hiddenParent.SetActive(false);
    auto& alone = sleepUnder(nullptr, "alone.mat");
    auto& child = sleepUnder(&hiddenParent, "child.mat");
    auto& leaving = sleepUnder(&hiddenParent, "leaving.mat");
    const auto isLoaded = [](scene::GameObject& object) {
        return object.GetComponent<scene::MaterialComponent>()->GetMaterialAsset().IsValid();
    };
    (void)SyncMaterialAssets();
    EXPECT_EQ(SyncMaterialAssets(), 0u);
    ASSERT_FALSE(isLoaded(alone) || isLoaded(child) || isLoaded(leaving));

    alone.SetActive(true);
    (void)SyncMaterialAssets();
    EXPECT_TRUE(isLoaded(alone));
    EXPECT_FALSE(isLoaded(child) || isLoaded(leaving));

    leaving.ClearParent();
    (void)SyncMaterialAssets();
    EXPECT_TRUE(isLoaded(leaving));
    EXPECT_FALSE(isLoaded(child));

    hiddenParent.SetActive(true);
    (void)SyncMaterialAssets();
    EXPECT_TRUE(isLoaded(child));
    EXPECT_EQ(SyncMaterialAssets(), 0u);
}

/// @brief 読み込みに失敗した材質は、ファイルが用意されて読み込めるようになるまで、同期段のたびに試す。
TEST_F(RenderSceneExtractorMaterialTest, FailedMaterialLoadsAreRetriedUntilTheySucceed)
{
    const std::string path = m_temp.File("late.mat").generic_string();
    auto& material = StaticObject().AddComponent<scene::MaterialComponent>();
    material.SetMaterialPath(path);
    for (int round = 0; round < 3; ++round) {
        EXPECT_EQ(SyncMaterialAssets(), 1u) << round;
        EXPECT_FALSE(material.GetMaterialAsset().IsValid()) << round;
    }

    // 失敗も結果として覚えられているので、アセットの再読み込みと同じく、覚えた結果を捨てる。
    ASSERT_EQ(SaveMaterialFile("late.mat"), path);
    asset::AssetManager::Unload<asset::MaterialAsset>(path);
    (void)SyncMaterialAssets();
    EXPECT_TRUE(material.GetMaterialAsset().IsValid());
    EXPECT_EQ(SyncMaterialAssets(), 0u);
}

/// @brief 診断用コライダーの姿勢は、表示が要るときだけ同期段で Transform に合わせられる。
/// @note プリミティブのコライダー実体は構築時に作られるので、有無ではなく姿勢の反映で同期を確かめる。
TEST_F(RenderSceneExtractorTest, SyncStageBuildsDebugCollidersOnlyWhenShown)
{
    auto& go = StaticObject();
    auto& box = go.AddComponent<scene::BoxColliderComponent>();
    go.transform.position = go.transform.worldPosition = {5, 0, 0};
    ASSERT_NE(box.collider, nullptr);
    scene::DebugViewSettings hidden;
    scene::SyncRenderSceneState(m_scene, hidden);
    EXPECT_NEAR(box.collider->GetAABB().Center().x, 0.0f, 1.0e-4f);
    scene::DebugViewSettings shown;
    shown.showColliders = true;
    scene::SyncRenderSceneState(m_scene, shown);
    EXPECT_NEAR(box.collider->GetAABB().Center().x, 5.0f, 1.0e-4f);
}

/// @brief Local slots resolve reordered submeshes and morph inputs.
TEST_F(RenderSceneExtractorTest, LocalSlotsResolveReorderedSubmeshesAndMorphInputs)
{
    auto& go = SkinnedObject();
    auto* smr = go.GetComponent<scene::SkinnedMeshRenderer>();
    smr->morphVertexBuffers.resize(3);
    smr->morphVertexBuffers[2] = renderer::ResourceHandle<renderer::BufferTag>{ 90, 7 };
    const auto snapshot = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(snapshot.items.size(), 2u);
    EXPECT_EQ(snapshot.items[0].Geometry().sourceSubmesh, 2u);
    EXPECT_EQ(snapshot.items[0].Geometry().materialSlot, 0u);
    EXPECT_EQ(snapshot.items[0].Geometry().vertexBuffer.id, 12u);
    EXPECT_EQ(snapshot.items[0].Geometry().skinningVertexBuffer.id, 90u);
    EXPECT_EQ(snapshot.items[1].Geometry().sourceSubmesh, 0u);
    EXPECT_EQ(snapshot.items[1].Geometry().materialSlot, 1u);
    EXPECT_EQ(snapshot.items[1].Geometry().skinningVertexBuffer.id, 10u);
}

/// @brief Deformed output requires current frame and matching model including morph.
TEST_F(RenderSceneExtractorTest, DeformedOutputRequiresCurrentFrameAndMatchingModelIncludingMorph)
{
    auto& go = SkinnedObject();
    auto* smr = go.GetComponent<scene::SkinnedMeshRenderer>();
    smr->gpuSkinnedThisFrame = true;
    smr->gpuSkinningFrame = 10;
    smr->skinnedBufferModel = &m_model;
    smr->skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({ { 60, 1 }, { 61, 1 }, { 62, 1 } });
    auto snapshot = CollectSceneMeshInputs(m_scene, 10);
    EXPECT_EQ(snapshot.items[0].Geometry().deformedVertexBuffer.id, 62u);
    EXPECT_EQ(snapshot.items[1].Geometry().deformedVertexBuffer.id, 60u);
    EXPECT_FALSE(CollectSceneMeshInputs(m_scene, 11).items[0].Geometry().deformedVertexBuffer.IsValid());
    smr->skinnedBufferModel = nullptr;
    EXPECT_FALSE(CollectSceneMeshInputs(m_scene, 10).items[0].Geometry().deformedVertexBuffer.IsValid());
    smr->skinnedBufferModel = &m_model;
    smr->morphVertexBuffers.resize(3);
    smr->morphVertexBuffers[2] = renderer::ResourceHandle<renderer::BufferTag>{ 80, 1 };
    EXPECT_EQ(CollectSceneMeshInputs(m_scene, 10).items[0].Geometry().deformedVertexBuffer.id, 62u);
}

/// @brief Rejects renderer membership in multiple LOD groups.
TEST_F(RenderSceneExtractorTest, RejectsRendererMembershipInMultipleLodGroups)
{
    const auto memberId = StaticObject().GetID();
    scene::LODGroupComponent group;
    group.levels = {{0.5f, {{{}, memberId}}}};
    m_scene.CreateGameObject("First LOD").AddComponent<scene::LODGroupComponent>(group);
    m_scene.CreateGameObject("Second LOD").AddComponent<scene::LODGroupComponent>(group);
    const auto snapshot = CollectSceneMeshInputs(m_scene, 10, {}, true);
    ASSERT_EQ(snapshot.Objects().size(), 1u);
    EXPECT_TRUE(snapshot.Objects()[0].lodSelectionCameraIndependent);
}

/// @brief Diagnoses unresolved canonical LOD instead of publishing an empty shape.
TEST_F(RenderSceneExtractorTest, DiagnosesUnresolvedCanonicalLodInsteadOfPublishingAnEmptyShape)
{
    auto& lower = StaticObject();
    lower.layer = 31;
    const auto lowId = lower.GetID();
    scene::LODGroupComponent group;
    group.levels = {{0.75f, {{"unresolved-renderer-guid", scene::EntityID::INVALID}}},
        {0.25f, {{{}, lowId}}}};
    const auto ownerId = m_scene.CreateGameObject("Unresolved LOD").GetID();
    m_scene.GetGameObject(ownerId)->AddComponent<scene::LODGroupComponent>(group);
    const auto snapshot = CollectSceneMeshInputs(m_scene, 10, {}, true);
    ASSERT_EQ(snapshot.Objects().size(), 1u);
    EXPECT_FALSE(snapshot.Objects()[0].lodZeroVisible);
    ASSERT_EQ(renderer::RayLodDiagnosticsOf(snapshot.View()).size(), 1u);
    EXPECT_EQ(renderer::RayLodDiagnosticsOf(snapshot.View())[0].sourceIndex, ownerId.index);
    EXPECT_EQ(renderer::RayLodDiagnosticsOf(snapshot.View())[0].sourceGeneration, ownerId.generation);
    EXPECT_EQ(renderer::RayLodDiagnosticsOf(snapshot.View())[0].layerMask, UINT32_MAX);
}

/// @brief Normal extraction skips unresolved ray LOD diagnostics and keeps raster geometry.
TEST_F(RenderSceneExtractorTest, NormalExtractionSkipsUnresolvedRayLodDiagnosticsAndKeepsRasterGeometry)
{
    auto& lower = StaticObject();
    lower.GetComponent<scene::MeshRenderer>()->lodVisible = true;
    const auto lowerId = lower.GetID();
    scene::LODGroupComponent group;
    group.levels = {{0.75f, {{"unresolved-renderer-guid", scene::EntityID::INVALID}}},
        {0.25f, {{{}, lowerId}}}};
    m_scene.CreateGameObject("Unresolved LOD").AddComponent<scene::LODGroupComponent>(group);
    const auto normal = CollectSceneMeshInputs(m_scene, 10);
    ASSERT_EQ(normal.Objects().size(), 1u);
    EXPECT_TRUE(normal.Objects()[0].lodVisible);
    EXPECT_FALSE(normal.Objects()[0].lodSelectionCameraIndependent);
    EXPECT_TRUE(renderer::RayLodDiagnosticsOf(normal.View()).empty());
    const auto experimental = CollectSceneMeshInputs(m_scene, 10, {}, true);
    ASSERT_EQ(experimental.Objects().size(), 1u);
    EXPECT_TRUE(experimental.Objects()[0].lodVisible);
    EXPECT_FALSE(experimental.Objects()[0].lodZeroVisible);
    EXPECT_EQ(renderer::RayLodDiagnosticsOf(experimental.View()).size(), 1u);
}

/// @brief Parent animator wins over reference pose and preserves previous palette.
TEST_F(RenderSceneExtractorTest, ParentAnimatorWinsOverReferencePoseAndPreservesPreviousPalette)
{
    auto& child = SkinnedObject();
    auto& parent = m_scene.CreateGameObject("AnimatorRoot");
    child.SetParent(parent);
    scene::AnimatorComponent animator;
    animator.skinningBuffer = renderer::ResourceHandle<renderer::ConstantBufferTag>{ 71, 1 };
    animator.prevSkinningBuffer = renderer::ResourceHandle<renderer::ConstantBufferTag>{ 72, 2 };
    animator.prevBoneMatricesValid = true;
    parent.AddComponent<scene::AnimatorComponent>(std::move(animator));
    m_model.referencePoseCB = { 81, 1 };
    const auto snapshot = CollectSceneMeshInputs(m_scene, 10, { 91, 1 });
    ASSERT_EQ(snapshot.Objects().size(), 1u);
    EXPECT_EQ(snapshot.Objects()[0].skinningPalette.id, 71u);
    EXPECT_EQ(snapshot.Objects()[0].previousSkinningPalette.id, 72u);
    EXPECT_TRUE(snapshot.Objects()[0].previousSkinningValid);
}

/// @brief Checks reference pose precedes identity fallback without animator.
TEST_F(RenderSceneExtractorTest, ReferencePosePrecedesIdentityFallbackWithoutAnimator)
{
    SkinnedObject();
    m_model.referencePoseCB = { 81, 1 };
    EXPECT_EQ(CollectSceneMeshInputs(m_scene, 10, { 91, 1 }).Objects()[0].skinningPalette.id, 81u);
    m_model.referencePoseCB = {};
    const auto snapshot = CollectSceneMeshInputs(m_scene, 10, { 91, 1 });
    EXPECT_EQ(snapshot.Objects()[0].skinningPalette.id, 91u);
    EXPECT_FALSE(snapshot.Objects()[0].previousSkinningValid);
}

/// @brief Previous world advances once across views and resets after gap.
TEST_F(RenderSceneExtractorTest, PreviousWorldAdvancesOnceAcrossViewsAndResetsAfterGap)
{
    auto& go = StaticObject();
    go.transform.SetWorldPosition({1.0f, go.transform.worldPosition.y, go.transform.worldPosition.z});
    EXPECT_FLOAT_EQ(CollectSceneMeshInputs(m_scene, 10).Objects()[0].previousWorld.m[0][3], 1.0f);
    go.transform.SetWorldPosition({2.0f, go.transform.worldPosition.y, go.transform.worldPosition.z});
    const auto firstView = CollectSceneMeshInputs(m_scene, 11);
    const auto secondView = CollectSceneMeshInputs(m_scene, 11);
    EXPECT_FLOAT_EQ(firstView.Objects()[0].previousWorld.m[0][3], 1.0f);
    EXPECT_FLOAT_EQ(secondView.Objects()[0].previousWorld.m[0][3], 1.0f);
    go.transform.SetWorldPosition({5.0f, go.transform.worldPosition.y, go.transform.worldPosition.z});
    EXPECT_FLOAT_EQ(CollectSceneMeshInputs(m_scene, 15).Objects()[0].previousWorld.m[0][3], 5.0f);
    EXPECT_NE(firstView.snapshotSerial, secondView.snapshotSerial);
}

/// @brief Initial frame does not treat uninitialized history as previous frame.
TEST_F(RenderSceneExtractorTest, InitialFrameDoesNotTreatUninitializedHistoryAsPreviousFrame)
{
    auto& go = StaticObject();
    go.transform.SetWorldPosition({3.0f, go.transform.worldPosition.y, go.transform.worldPosition.z});
    const auto snapshot = CollectSceneMeshInputs(m_scene, 0);
    ASSERT_EQ(snapshot.Objects().size(), 1u);
    EXPECT_FLOAT_EQ(snapshot.Objects()[0].previousWorld.m[0][3], 3.0f);
    go.transform.SetWorldPosition({4.0f, go.transform.worldPosition.y, go.transform.worldPosition.z});
    EXPECT_FLOAT_EQ(CollectSceneMeshInputs(m_scene, 1).Objects()[0].previousWorld.m[0][3], 3.0f);
}

/// @brief Material slots stay independent and hidden slots remain addressable.
TEST_F(RenderSceneExtractorMaterialTest, MaterialSlotsStayIndependentAndHiddenSlotsRemainAddressable)
{
    auto& go = SkinnedObject();
    scene::MaterialComponent material;
    material.extraSlots.resize(1);
    EditMaterialAuthoring(material.SlotAt(0), [&](auto& values) { values.hasBlendModeOverride = true; });
    EditMaterialAuthoring(material.SlotAt(0), [&](auto& values) { values.blendModeOverride = renderer::BlendMode::ALPHA_BLEND; });
    material.RawSlotAt(1).visible = false;
    auto& component = go.AddComponent<scene::MaterialComponent>(material);
    scene::RenderFrameGeometryCache cache;
    const auto shown = ExtractView({}, cache);
    ASSERT_EQ(shown->items.size(), 2u);
    EXPECT_TRUE(shown->items[0].visible);
    EXPECT_FALSE(shown->items[1].visible);

    component.RawSlotAt(0).visible = false;
    const auto hidden = ExtractView({}, cache);
    ASSERT_EQ(hidden->items.size(), 2u);
    EXPECT_FALSE(hidden->items[0].visible);
    EXPECT_EQ(hidden->items[0].material.capabilities.blend, renderer::BlendMode::ALPHA_BLEND);
    EXPECT_EQ(hidden->items[1].material.capabilities.blend, renderer::BlendMode::OPAQUE_BLEND);
}

/// @brief Scene generation is stable across views and changes before entity reuse.
TEST_F(RenderSceneExtractorTest, SceneGenerationIsStableAcrossViewsAndChangesBeforeEntityReuse)
{
    const auto originalId = StaticObject().GetID();
    const auto first = CollectSceneMeshInputs(m_scene, 10);
    const auto second = CollectSceneMeshInputs(m_scene, 11);
    EXPECT_NE(first.sceneGeneration, 0u);
    EXPECT_EQ(first.sceneGeneration, second.sceneGeneration);
    m_scene.Clear();
    const auto reusedId = StaticObject().GetID();
    const auto replaced = CollectSceneMeshInputs(m_scene, 12);
    EXPECT_EQ(originalId, reusedId);
    EXPECT_NE(first.sceneGeneration, replaced.sceneGeneration);
}

/// @brief Scene move does not reuse another scenes render identity.
TEST_F(RenderSceneExtractorTest, SceneMoveDoesNotReuseAnotherScenesRenderIdentity)
{
    StaticObject();
    const auto sourceGeneration = m_scene.GetRenderSceneGeneration();
    scene::Scene destination;
    const auto destinationGeneration = destination.GetRenderSceneGeneration();
    destination = std::move(m_scene);
    const auto snapshot = CollectSceneMeshInputs(destination, 10);
    ASSERT_EQ(snapshot.Objects().size(), 1u);
    EXPECT_NE(snapshot.sceneGeneration, sourceGeneration);
    EXPECT_NE(snapshot.sceneGeneration, destinationGeneration);
    EXPECT_NE(snapshot.sceneGeneration, m_scene.GetRenderSceneGeneration());
}

/// @brief Resolves each shader once while preserving independent material overrides.
TEST_F(RenderSceneExtractorMaterialTest, ResolvesEachShaderOnceWhilePreservingIndependentMaterialOverrides)
{
    ASSERT_TRUE(WriteShader("Shared.hlsl", true));
    ASSERT_TRUE(WriteShader("Custom.hlsl", false));
    asset::MaterialAssetAuthoring shared;
    shared.shaderPath = ShaderPath("Shared.hlsl");
    shared.params["clearcoat"] = {0.5f};
    const auto sharedHandle = LoadMaterial("Shared.mat", shared);
    asset::MaterialAssetAuthoring additive;
    additive.shaderPath = shared.shaderPath;
    additive.blendMode = renderer::BlendMode::ADDITIVE;
    const auto additiveHandle = LoadMaterial("Additive.mat", additive);
    asset::MaterialAssetAuthoring custom;
    custom.shaderPath = ShaderPath("Custom.hlsl");
    const auto customHandle = LoadMaterial("Custom.mat", custom);
    ASSERT_TRUE(sharedHandle.IsValid());
    ASSERT_TRUE(additiveHandle.IsValid());
    ASSERT_TRUE(customHandle.IsValid());
    auto& clear = AddMaterialObject(sharedHandle);
    EditMaterialAuthoring(clear, [&](auto& values) { values.paramOverrides["clearcoat"] = {0.0f}; });
    clear.SetVisible(false);
    auto& transparent = AddMaterialObject(sharedHandle);
    EditMaterialAuthoring(transparent, [&](auto& values) { values.hasBlendModeOverride = true; });
    EditMaterialAuthoring(transparent, [&](auto& values) { values.blendModeOverride = renderer::BlendMode::ALPHA_BLEND; });
    transparent.SetVisible(false);
    AddMaterialObject(additiveHandle).SetVisible(false);
    AddMaterialObject(customHandle).SetVisible(false);

    const auto snapshot = ExtractViewWithProfile();

    ASSERT_EQ(snapshot->items.size(), 4u);
    EXPECT_EQ(ShaderCapabilitySampleCount(), 2u);
    EXPECT_TRUE(snapshot->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_FALSE(snapshot->items[0].material.capabilities.advancedLobe);
    EXPECT_EQ(snapshot->items[0].material.capabilities.blend, renderer::BlendMode::OPAQUE_BLEND);
    EXPECT_TRUE(snapshot->items[1].material.capabilities.gbufferEquivalentShader);
    EXPECT_TRUE(snapshot->items[1].material.capabilities.advancedLobe);
    EXPECT_EQ(snapshot->items[1].material.capabilities.blend, renderer::BlendMode::ALPHA_BLEND);
    EXPECT_TRUE(snapshot->items[2].material.capabilities.gbufferEquivalentShader);
    EXPECT_FALSE(snapshot->items[2].material.capabilities.advancedLobe);
    EXPECT_EQ(snapshot->items[2].material.capabilities.blend, renderer::BlendMode::ADDITIVE);
    EXPECT_FALSE(snapshot->items[3].material.capabilities.gbufferEquivalentShader);
    EXPECT_FALSE(snapshot->items[3].material.capabilities.advancedLobe);
    EXPECT_EQ(snapshot->items[3].material.capabilities.blend, renderer::BlendMode::OPAQUE_BLEND);
}

/// @brief フレーム間で材質の既定値を再利用し、原本を編集したときにだけ作り直す。
TEST_F(RenderSceneExtractorMaterialTest, ReusesImmutableMaterialDefaultsUntilAssetEdited)
{
    ASSERT_TRUE(WriteShader("StableDefaults.hlsl", true));
    asset::MaterialAssetAuthoring authoring;
    authoring.shaderPath = ShaderPath("StableDefaults.hlsl");
    const auto handle = LoadMaterial("StableDefaults.mat", authoring);
    ASSERT_TRUE(handle.IsValid());
    AddMaterialObject(handle);

    testkit::ResourceTrackingRenderer device;
    device.m_shaderDescriptor.cbufferSize = sizeof(float);
    renderer::ResourceManager resources(device);
    renderer::RenderSettings settings;
    renderer::Camera camera;
    scene::RenderFrameGeometryCache cache;
    const auto profileDefaults = [&](uint64_t frame) {
        m_frame = frame;
        scene::RenderViewInputs context(m_scene, {device, resources, camera, settings, {}, UINT32_MAX});
        renderer::RenderPassOutputs outputs;
        context.frameCount = m_frame;
        profiler::Profiler::BeginFrame();
        scene::PrepareViewRenderInputs(context, outputs, &cache);
        profiler::Profiler::EndFrame();
        EXPECT_EQ(context.renderInputs->items.size(), 1u);
        const auto& records = profiler::Profiler::GetLastFrameRecords();
        return std::count_if(records.begin(), records.end(), [](const auto& record) {
            return std::string_view(record.name) == "RenderSceneExtractor::MaterialDefaultsBuild";
        });
    };
    EXPECT_EQ(profileDefaults(1), 1);
    EXPECT_EQ(profileDefaults(2), 0);

    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(handle);
    ASSERT_NE(material, nullptr);
    EditMaterialAuthoring(*material, [](auto& values) { values.params["roughness"] = {0.27f}; });
    EXPECT_EQ(profileDefaults(3), 1);
}

/// @brief 材質の種類が多いシーンでも、作った既定値を次のフレームで使い回す。
TEST_F(RenderSceneExtractorMaterialTest, KeepsMaterialDefaultsOfEveryMaterialInALargeScene)
{
    // 以前の保管場所は 257 個で、置き場所が重なった材質どうしが毎フレーム追い出し合っていた。
    constexpr size_t MATERIAL_COUNT = 300;
    ASSERT_TRUE(WriteShader("ManyDefaults.hlsl", true));
    asset::MaterialAssetAuthoring authoring;
    authoring.shaderPath = ShaderPath("ManyDefaults.hlsl");
    for (size_t index = 0; index < MATERIAL_COUNT; ++index) {
        const auto handle = LoadMaterial("ManyDefaults" + std::to_string(index) + ".mat", authoring);
        ASSERT_TRUE(handle.IsValid());
        AddMaterialObject(handle);
    }

    testkit::ResourceTrackingRenderer device;
    device.m_shaderDescriptor.cbufferSize = sizeof(float);
    renderer::ResourceManager resources(device);
    renderer::RenderSettings settings;
    renderer::Camera camera;
    scene::RenderFrameGeometryCache cache;
    const auto countBuilds = [&](uint64_t frame) {
        m_frame = frame;
        scene::RenderViewInputs context(m_scene, {device, resources, camera, settings, {}, UINT32_MAX});
        renderer::RenderPassOutputs outputs;
        context.frameCount = m_frame;
        profiler::Profiler::BeginFrame();
        scene::PrepareViewRenderInputs(context, outputs, &cache);
        profiler::Profiler::EndFrame();
        EXPECT_EQ(context.renderInputs->items.size(), MATERIAL_COUNT);
        const auto& records = profiler::Profiler::GetLastFrameRecords();
        return static_cast<size_t>(std::count_if(records.begin(), records.end(), [](const auto& record) {
            return std::string_view(record.name) == "RenderSceneExtractor::MaterialDefaultsBuild";
        }));
    };
    EXPECT_EQ(countBuilds(1), MATERIAL_COUNT);
    EXPECT_EQ(countBuilds(2), 0u);
}

/// @brief 抽出はシェーダーが公開する記述子を共有し、リロード後は新しい定数オフセットに従う。
TEST_F(RenderSceneExtractorMaterialTest, SharesPublishedShaderDescriptorAndUsesReloadedLayout)
{
    ASSERT_TRUE(WriteShader("PublishedLayout.hlsl", true));
    const auto shaderPath = ShaderPath("PublishedLayout.hlsl");
    asset::MaterialAssetAuthoring authoring;
    authoring.shaderPath = shaderPath;
    const auto handle = LoadMaterial("PublishedLayout.mat", authoring);
    ASSERT_TRUE(handle.IsValid());
    constexpr float FIRST_ROUGHNESS = 0.25f;
    constexpr float SECOND_ROUGHNESS = 0.75f;
    EditMaterialAuthoring(AddMaterialObject(handle), [](auto& values) { values.paramOverrides["roughness"] = {FIRST_ROUGHNESS}; });
    EditMaterialAuthoring(AddMaterialObject(handle), [](auto& values) { values.paramOverrides["roughness"] = {SECOND_ROUGHNESS}; });

    testkit::ResourceTrackingRenderer device;
    auto& descriptor = device.m_shaderDescriptor;
    struct ShaderLayout {
        float m_roughness; ///< 最初のシェーダーが読む粗さ。
        float m_reloadedRoughness; ///< リロード後のシェーダーが読む粗さ。
        float m_metallic; ///< 金属度。
        float m_alphaCutoff; ///< アルファクリップのしきい値。
        float m_albedo[4]; ///< 基本色の RGBA。
        float m_uvTiling[2]; ///< UV の繰り返し倍率。
        float m_uvOffset[2]; ///< UV の位置補正。
    };
    constexpr uint32_t SCALAR_BYTES = sizeof(float);
    constexpr uint32_t UV_BYTES = 2 * SCALAR_BYTES;
    constexpr uint32_t COLOR_BYTES = 4 * SCALAR_BYTES;
    using renderer::ShaderVarClass;
    using renderer::ShaderVarType;
    descriptor.cbufferSize = sizeof(ShaderLayout);
    descriptor.vars = {
        {"roughness", offsetof(ShaderLayout, m_roughness), SCALAR_BYTES, 1, 1, ShaderVarClass::Scalar, ShaderVarType::Float},
        {"albedo", offsetof(ShaderLayout, m_albedo), COLOR_BYTES, 1, 4, ShaderVarClass::Vector, ShaderVarType::Float},
        {"metallic", offsetof(ShaderLayout, m_metallic), SCALAR_BYTES, 1, 1, ShaderVarClass::Scalar, ShaderVarType::Float},
        {"uvTiling", offsetof(ShaderLayout, m_uvTiling), UV_BYTES, 1, 2, ShaderVarClass::Vector, ShaderVarType::Float},
        {"uvOffset", offsetof(ShaderLayout, m_uvOffset), UV_BYTES, 1, 2, ShaderVarClass::Vector, ShaderVarType::Float},
        {"alphaCutoff", offsetof(ShaderLayout, m_alphaCutoff), SCALAR_BYTES, 1, 1, ShaderVarClass::Scalar, ShaderVarType::Float},
    };
    renderer::ResourceManager resources(device);
    ASSERT_TRUE(resources.Shaders().Load(shaderPath).IsValid());
    renderer::RenderSettings settings;
    renderer::Camera camera;
    scene::RenderFrameGeometryCache cache;
    const auto extract = [&] {
        scene::RenderViewInputs context(m_scene, {device, resources, camera, settings, {}, UINT32_MAX});
        renderer::RenderPassOutputs outputs;
        context.frameCount = m_frame;
        profiler::Profiler::BeginFrame();
        scene::PrepareViewRenderInputs(context, outputs, &cache);
        profiler::Profiler::EndFrame();
        return context.renderInputs;
    };
    const auto checkRoughness = [&](const renderer::RenderInputs& snapshot, size_t shaderOffset) {
        ASSERT_EQ(snapshot.items.size(), 2u);
        for (size_t itemIndex = 0; itemIndex < snapshot.items.size(); ++itemIndex) {
            const auto& material = snapshot.items[itemIndex].material;
            EXPECT_TRUE(material.shaderCapabilities.IsStandardPbr());
            const auto* buffer = resources.Get(material.paramsBuffer);
            ASSERT_NE(buffer, nullptr);
            const auto& uploaded = device.m_constantBytes.at(buffer);
            ASSERT_GE(uploaded.size(), shaderOffset + sizeof(float));
            float uploadedRoughness = 0;
            float canonicalRoughness = 0;
            std::memcpy(&uploadedRoughness, uploaded.data() + shaderOffset, sizeof(float));
            constexpr size_t GBUFFER_ROUGHNESS_OFFSET = 20;
            std::memcpy(&canonicalRoughness, material.gbufferParams.data() + GBUFFER_ROUGHNESS_OFFSET, sizeof(float));
            const float expectedRoughness = itemIndex == 0 ? FIRST_ROUGHNESS : SECOND_ROUGHNESS;
            EXPECT_FLOAT_EQ(uploadedRoughness, expectedRoughness);
            EXPECT_FLOAT_EQ(canonicalRoughness, expectedRoughness);
        }
    };

    const auto firstView = extract();
    checkRoughness(*firstView, offsetof(ShaderLayout, m_roughness));
    EXPECT_EQ(device.m_shaderDescriptorsShared, 1u);
    checkRoughness(*extract(), offsetof(ShaderLayout, m_roughness));
    EXPECT_EQ(device.m_shaderDescriptorsShared, 1u);
    EXPECT_EQ(ShaderCapabilitySampleCount(), 0u);

    descriptor.vars.front().offset = offsetof(ShaderLayout, m_reloadedRoughness);
    ASSERT_TRUE(resources.Shaders().Reload(shaderPath).IsValid());
    checkRoughness(*extract(), offsetof(ShaderLayout, m_reloadedRoughness));
    EXPECT_EQ(device.m_shaderDescriptorsShared, 2u);

    const std::filesystem::path metadataPath(asset::MetaSidecarPath(shaderPath));
    std::error_code error;
    const auto originalTime = std::filesystem::last_write_time(metadataPath, error);
    ASSERT_FALSE(error);
    ASSERT_TRUE(WriteShader("PublishedLayout.hlsl", false));
    std::filesystem::last_write_time(metadataPath, originalTime + std::chrono::seconds(2), error);
    ASSERT_FALSE(error);

    const auto beforeReload = extract();
    ASSERT_EQ(beforeReload->items.size(), 2u);
    EXPECT_TRUE(beforeReload->items.front().material.capabilities.gbufferEquivalentShader);
    EXPECT_EQ(ShaderCapabilitySampleCount(), 0u);

    ASSERT_TRUE(resources.Shaders().Reload(shaderPath).IsValid());
    const auto afterReload = extract();
    ASSERT_EQ(afterReload->items.size(), 2u);
    EXPECT_FALSE(afterReload->items.front().material.capabilities.gbufferEquivalentShader);
    EXPECT_TRUE(beforeReload->items.front().material.capabilities.gbufferEquivalentShader);
    EXPECT_EQ(ShaderCapabilitySampleCount(), 0u);
}

/// @brief 材質アセットを共有するだけのスロットも、読み込み済みのシェーダーと同じ能力を使い、宣言のファイルを毎回は確かめない。
TEST_F(RenderSceneExtractorMaterialTest, SharedMaterialsUseTheCapabilitiesOfTheLoadedShader)
{
    ASSERT_TRUE(WriteShader("SharedLoaded.hlsl", true));
    asset::MaterialAssetAuthoring authoring;
    authoring.shaderPath = ShaderPath("SharedLoaded.hlsl");
    const auto handle = LoadMaterial("SharedLoaded.mat", authoring);
    ASSERT_TRUE(handle.IsValid());
    AddMaterialObject(handle);
    AddMaterialObject(handle);

    // 標準 PBR と認められるには、宣言だけでなく 6 つの定数も要る。
    testkit::ResourceTrackingRenderer device;
    struct Constant {
        const char* name; ///< 定数の名前。
        uint8_t columns; ///< float の数。
    };
    uint32_t offset = 0;
    for (const auto& constant : {Constant{"roughness", 1}, Constant{"metallic", 1}, Constant{"alphaCutoff", 1},
             Constant{"albedo", 4}, Constant{"uvTiling", 2}, Constant{"uvOffset", 2}}) {
        const auto bytes = static_cast<uint32_t>(constant.columns * sizeof(float));
        const auto shape = constant.columns == 1 ? renderer::ShaderVarClass::Scalar : renderer::ShaderVarClass::Vector;
        device.m_shaderDescriptor.vars.push_back({constant.name, offset, bytes, 1, constant.columns, shape, renderer::ShaderVarType::Float});
        offset += bytes;
    }
    device.m_shaderDescriptor.cbufferSize = offset;

    renderer::ResourceManager resources(device);
    ASSERT_TRUE(resources.Shaders().Load(authoring.shaderPath).IsValid());
    renderer::RenderSettings settings;
    renderer::Camera camera;
    scene::RenderFrameGeometryCache cache;
    // 2 つとも同じ能力になることと、ファイルを確かめた回数を調べる。
    const auto expectCapabilities = [&](bool gbuffer, size_t metadataReads) {
        ++m_frame;
        scene::RenderViewInputs context(m_scene, {device, resources, camera, settings, {}, UINT32_MAX});
        renderer::RenderPassOutputs outputs;
        context.frameCount = m_frame;
        profiler::Profiler::BeginFrame();
        scene::PrepareViewRenderInputs(context, outputs, &cache);
        profiler::Profiler::EndFrame();
        ASSERT_EQ(context.renderInputs->items.size(), 2u);
        for (const auto& item : context.renderInputs->items) {
            EXPECT_EQ(item.material.capabilities.gbufferEquivalentShader, gbuffer);
        }
        EXPECT_EQ(ShaderCapabilitySampleCount(), metadataReads);
    };
    expectCapabilities(true, 0);
    expectCapabilities(true, 0);

    // 宣言だけが変わっても、描くのは前に読み込んだシェーダー。読み直して初めて、新しい宣言に従う。
    const std::filesystem::path metadataPath(asset::MetaSidecarPath(authoring.shaderPath));
    std::error_code error;
    const auto originalTime = std::filesystem::last_write_time(metadataPath, error);
    ASSERT_FALSE(error);
    ASSERT_TRUE(WriteShader("SharedLoaded.hlsl", false));
    std::filesystem::last_write_time(metadataPath, originalTime + std::chrono::seconds(2), error);
    ASSERT_FALSE(error);
    expectCapabilities(true, 0);
    ASSERT_TRUE(resources.Shaders().Reload(authoring.shaderPath).IsValid());
    expectCapabilities(false, 0);
}

/// @brief Rechecks changed and removed shader metadata without advancing the render frame.
TEST_F(RenderSceneExtractorMaterialTest, RechecksChangedAndRemovedShaderMetadataWithoutAdvancingTheRenderFrame)
{
    ASSERT_TRUE(WriteShader("Changing.hlsl", true));
    asset::MaterialAssetAuthoring material;
    material.shaderPath = ShaderPath("Changing.hlsl");
    const auto handle = LoadMaterial("Changing.mat", material);
    ASSERT_TRUE(handle.IsValid());
    AddMaterialObject(handle).SetVisible(false);
    AddMaterialObject(handle).SetVisible(false);
    const std::filesystem::path metaPath(asset::MetaSidecarPath(material.shaderPath));
    std::error_code error;
    const auto originalTime = std::filesystem::last_write_time(metaPath, error);
    ASSERT_FALSE(error);

    const auto initial = ExtractViewWithProfile();

    ASSERT_EQ(initial->items.size(), 2u);
    EXPECT_TRUE(initial->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_TRUE(initial->items[1].material.capabilities.gbufferEquivalentShader);
    EXPECT_EQ(ShaderCapabilitySampleCount(), 1u);

    ASSERT_TRUE(WriteShader("Changing.hlsl", false));
    // sleep を使わず、能力キャッシュが照合するファイル時刻だけを確実に進める。
    std::filesystem::last_write_time(metaPath, originalTime + std::chrono::seconds(2), error);
    ASSERT_FALSE(error);
    const auto changed = ExtractViewWithProfile();

    ASSERT_EQ(changed->items.size(), 2u);
    EXPECT_FALSE(changed->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_FALSE(changed->items[1].material.capabilities.gbufferEquivalentShader);
    EXPECT_EQ(ShaderCapabilitySampleCount(), 1u);

    ASSERT_TRUE(WriteShader("Changing.hlsl", true));
    std::filesystem::last_write_time(metaPath, originalTime + std::chrono::seconds(4), error);
    ASSERT_FALSE(error);
    const auto restored = ExtractViewWithProfile();

    ASSERT_EQ(restored->items.size(), 2u);
    EXPECT_TRUE(restored->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_TRUE(restored->items[1].material.capabilities.gbufferEquivalentShader);
    EXPECT_EQ(ShaderCapabilitySampleCount(), 1u);

    ASSERT_TRUE(std::filesystem::remove(metaPath, error));
    ASSERT_FALSE(error);
    const auto removed = ExtractViewWithProfile();

    ASSERT_EQ(removed->items.size(), 2u);
    EXPECT_FALSE(removed->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_FALSE(removed->items[1].material.capabilities.gbufferEquivalentShader);
    EXPECT_EQ(ShaderCapabilitySampleCount(), 1u);
    EXPECT_TRUE(initial->items[0].material.capabilities.gbufferEquivalentShader);
}

/// @brief View extraction reads item capabilities while it prepares materials.
TEST_F(RenderSceneExtractorMaterialTest, ItemCapabilitiesAreReadWhileMaterialsArePrepared)
{
    ASSERT_TRUE(WriteShader("FullState.hlsl", true));
    asset::MaterialAssetAuthoring material;
    material.shaderPath = ShaderPath("FullState.hlsl");
    material.params["clearcoat"] = {0.5f};
    const auto handle = LoadMaterial("FullState.mat", material);
    ASSERT_TRUE(handle.IsValid());
    auto& component = AddMaterialObject(handle);
    component.RawSlotAt(0).visible = false;
    EditMaterialAuthoring(component, [](auto& values) {
        values.hasBlendModeOverride = true;
        values.blendModeOverride = renderer::BlendMode::ALPHA_BLEND;
    });
    struct RestoreFilter {
        profiler::PerformanceCaptureFilter previous;
        ~RestoreFilter() { profiler::Profiler::RequestCaptureFilter(std::move(previous)); }
    } restore{profiler::Profiler::GetRequestedCaptureFilter()};
    ASSERT_TRUE(profiler::Profiler::RequestCaptureFilter({}));
    const auto shaderCapabilityParents = [] {
        const auto& snapshot = profiler::Profiler::GetSnapshot();
        const auto nameOf = [&](uint64_t key) -> std::string_view {
            for (const auto& descriptor : snapshot.descriptors)
                if (descriptor.sampleKey == key) {
                    return descriptor.name;
                }
            return {};
        };
        std::vector<std::string> parents;
        for (const auto& sample : snapshot.samples) {
            if (nameOf(sample.sampleKey) != "RenderSceneExtractor::ShaderCapabilities") {
                continue;
            }
            const auto parent = std::find_if(snapshot.samples.begin(), snapshot.samples.end(), [&](const auto& candidate) {
                return candidate.sampleId == sample.parentSampleId;
            });
            parents.emplace_back(parent == snapshot.samples.end() ? std::string_view{} : nameOf(parent->sampleKey));
        }
        return parents;
    };
    scene::RenderFrameGeometryCache cache;
    profiler::Profiler::BeginFrame();
    const auto full = ExtractView({}, cache);
    profiler::Profiler::EndFrame();
    ASSERT_EQ(full->items.size(), 1u);
    // Scope-name filtering is not hierarchical, so unfiltered parent identities locate the actual derivation boundary.
    EXPECT_EQ(ShaderCapabilitySampleCount(), 1u);
    EXPECT_EQ(shaderCapabilityParents(), (std::vector<std::string>{"RenderSceneExtractor::Materials"}));
    EXPECT_TRUE(full->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_TRUE(full->items[0].material.capabilities.advancedLobe);
    EXPECT_EQ(full->items[0].material.capabilities.blend, renderer::BlendMode::ALPHA_BLEND);
    EXPECT_FALSE(full->items[0].visible);
}

/// @brief Checks full views recheck metadata and slot edits without changing retained snapshots.
TEST_F(RenderSceneExtractorMaterialTest, FullViewsRecheckMetadataAndSlotEditsWithoutChangingRetainedSnapshots)
{
    ASSERT_TRUE(WriteShader("FullChanging.hlsl", true));
    asset::MaterialAssetAuthoring material;
    material.shaderPath = ShaderPath("FullChanging.hlsl");
    material.params["clearcoat"] = {0.5f};
    const auto handle = LoadMaterial("FullChanging.mat", material);
    ASSERT_TRUE(handle.IsValid());
    auto& component = AddMaterialObject(handle);
    component.RawSlotAt(0).visible = false;
    const auto meta = std::filesystem::path(asset::MetaSidecarPath(material.shaderPath));
    std::error_code error;
    const auto originalTime = std::filesystem::last_write_time(meta, error);
    ASSERT_FALSE(error);
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    ASSERT_EQ(first->items.size(), 1u);
    EXPECT_TRUE(first->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_TRUE(first->items[0].material.capabilities.advancedLobe);

    ASSERT_TRUE(WriteShader("FullChanging.hlsl", false));
    std::filesystem::last_write_time(meta, originalTime + std::chrono::seconds(2), error);
    ASSERT_FALSE(error);
    EditMaterialAuthoring(component, [](auto& values) {
        values.paramOverrides["clearcoat"] = {0.0f};
        values.hasBlendModeOverride = true;
        values.blendModeOverride = renderer::BlendMode::ADDITIVE;
    });
    component.enabled = false;
    const auto second = ExtractView({}, cache);
    ASSERT_EQ(second->items.size(), 1u);
    EXPECT_FALSE(second->Objects()[0].colorEligible);
    EXPECT_FALSE(second->items[0].visible);
    EXPECT_FALSE(second->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_FALSE(second->items[0].material.capabilities.advancedLobe);
    EXPECT_EQ(second->items[0].material.capabilities.blend, renderer::BlendMode::ADDITIVE);
    EXPECT_TRUE(first->Objects()[0].colorEligible);
    EXPECT_TRUE(first->items[0].material.capabilities.gbufferEquivalentShader);
    EXPECT_TRUE(first->items[0].material.capabilities.advancedLobe);
    EXPECT_EQ(first->items[0].material.capabilities.blend, renderer::BlendMode::OPAQUE_BLEND);
}

/// @brief 単体実行の固定メタデータはビューを跨いで再利用し、実行終了時に破棄する。
TEST_F(RenderSceneExtractorMaterialTest, StandaloneReusesOnlyStableShaderMetadata)
{
    ASSERT_TRUE(WriteShader("Fixed.hlsl", true));
    asset::MaterialAssetAuthoring material;
    material.shaderPath = ShaderPath("Fixed.hlsl");
    const auto handle = LoadMaterial("Fixed.mat", material);
    ASSERT_TRUE(handle.IsValid());
    AddMaterialObject(handle).RawSlotAt(0).visible = false;
    const auto manifest = m_temp.File("RuntimeWarmup.toml");
    ASSERT_TRUE(util::file_io::WriteText(manifest.generic_string(), "static_shader_metadata = true\n"));
    scene::PrepareStandaloneShaders(ViewResources(), manifest);
    struct Release {
        renderer::ResourceManager& resources;
        ~Release() { scene::ReleaseStandaloneShaders(resources); }
    } release{ViewResources()};

    const auto extract = [&] {
        scene::RenderFrameGeometryCache cache;
        profiler::Profiler::BeginFrame();
        const auto view = ExtractView({}, cache);
        profiler::Profiler::EndFrame();
        EXPECT_EQ(view->items.size(), 1u);
        return !view->items.empty() && view->items.front().material.capabilities.gbufferEquivalentShader;
    };
    EXPECT_TRUE(extract());
    EXPECT_EQ(ShaderCapabilitySampleCount(), 1u);
    EXPECT_TRUE(extract());
    EXPECT_EQ(ShaderCapabilitySampleCount(), 0u);
    asset::AssetManager::BumpAssetGeneration();
    EXPECT_TRUE(extract());
    EXPECT_EQ(ShaderCapabilitySampleCount(), 1u);
    EXPECT_TRUE(extract());
    EXPECT_EQ(ShaderCapabilitySampleCount(), 0u);
    scene::ReleaseStandaloneShaders(ViewResources());
    EXPECT_TRUE(extract());
    EXPECT_EQ(ShaderCapabilitySampleCount(), 1u);
}

/// @brief 起動設定がないプロジェクトでは事前読み込みを行わない。
TEST_F(RenderSceneExtractorMaterialTest, StandaloneIgnoresMissingWarmupSettings)
{
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager resources(device);
    scene::PrepareStandaloneShaders(resources, m_temp.File("RuntimeWarmup.toml"));
    EXPECT_EQ(device.m_shadersCreated, 0u);
}

/// @brief Editor 内の再生では、挙げたシェーダーを始めに読み、再生の終わりに解放する。判定の固定は設定にあっても行わない。
TEST_F(RenderSceneExtractorMaterialTest, RuntimeWarmupLoadsListedShadersForThePlaySessionOnly)
{
    const auto manifest = m_temp.File("RuntimeWarmup.toml");
    ASSERT_TRUE(util::file_io::WriteText(manifest.generic_string(),
        "static_shader_metadata = true\nshaders = ['Assets/Shaders/Test.hlsl']\n"));

    // 再生の間だけ読み込まれている。
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager resources(device);
    resources.Shaders().BeginTransientScene();
    scene::WarmRuntimeAssets(resources, manifest);
    EXPECT_EQ(device.m_shadersCreated, 1u);
    EXPECT_TRUE(resources.Shaders().Find("Assets/Shaders/Test.hlsl").IsValid());
    resources.Shaders().EndTransientScene();
    EXPECT_FALSE(resources.Shaders().Find("Assets/Shaders/Test.hlsl").IsValid());

    // シェーダーの宣言は、ビューごとに確かめ直し続ける。
    ASSERT_TRUE(WriteShader("Edited.hlsl", true));
    asset::MaterialAssetAuthoring material;
    material.shaderPath = ShaderPath("Edited.hlsl");
    const auto handle = LoadMaterial("Edited.mat", material);
    ASSERT_TRUE(handle.IsValid());
    AddMaterialObject(handle).RawSlotAt(0).visible = false;
    scene::WarmRuntimeAssets(ViewResources(), manifest);
    for (int view = 0; view < 2; ++view) {
        scene::RenderFrameGeometryCache cache;
        profiler::Profiler::BeginFrame();
        const auto extracted = ExtractView({}, cache);
        profiler::Profiler::EndFrame();
        EXPECT_EQ(extracted->items.size(), 1u);
        EXPECT_EQ(ShaderCapabilitySampleCount(), 1u) << view;
    }
}

/// @brief 起動設定に登録したシェーダーだけを準備し、重複と通常描画からは同じ実体を参照する。
TEST_F(RenderSceneExtractorMaterialTest, StandalonePreparesOnlyProjectShadersOnce)
{
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager resources(device);
    const auto manifest = m_temp.File("RuntimeWarmup.toml");
    ASSERT_TRUE(util::file_io::WriteText(manifest.generic_string(),
        "shaders = ['Assets/Shaders/Test.hlsl', 'Assets/Shaders/Test.hlsl', 'Assets/../Other.hlsl', 'Assets/Test.mat', 3]\n"));
    scene::PrepareStandaloneShaders(resources, manifest);
    EXPECT_EQ(device.m_shadersCreated, 1u);
    const auto reused = resources.Shaders().Load("Assets/Shaders/Test.hlsl");
    EXPECT_TRUE(reused.IsValid() && device.m_shadersCreated == 1u);
}

/// @brief Shares poses across views while keeping selection and materials independent.
TEST_F(RenderSceneExtractorMaterialTest, SharesPosesAcrossViewsWhileKeepingSelectionAndMaterialsIndependent)
{
    const auto firstId = StaticObject().GetID();
    const auto secondId = StaticObject().GetID();
    scene::RenderFrameGeometryCache cache;
    renderer::RenderSettings firstSettings;
    firstSettings.selection.selectedObjects.push_back({firstId.index, firstId.generation});
    const auto first = ExtractView(firstSettings, cache);
    renderer::RenderSettings secondSettings;
    secondSettings.selection.selectedObjects.push_back({secondId.index, secondId.generation});
    const auto second = ExtractView(secondSettings, cache);
    ASSERT_EQ(first->Objects().size(), 2u);
    ASSERT_EQ(second->Objects().size(), 2u);
    EXPECT_EQ(first->Objects().data(), second->Objects().data());
    EXPECT_EQ(first->Objects().data(), cache.geometry->Objects().data());
    EXPECT_NE(first->items.data(), second->items.data());
    EXPECT_NE(first->snapshotSerial, second->snapshotSerial);
    EXPECT_TRUE(first->IsObjectSelected(0));
    EXPECT_FALSE(first->IsObjectSelected(1));
    EXPECT_FALSE(second->IsObjectSelected(0));
    EXPECT_TRUE(second->IsObjectSelected(1));
    EXPECT_TRUE(first->Objects()[0].colorEligible);
    EXPECT_EQ(m_scene.GetGameObject(firstId)->GetComponent<scene::MaterialComponent>(), nullptr);
}

/// @brief 選択メッシュの添字は入力 ID の順序と重複に依存せず、ビューごとに確定する。
TEST_F(RenderSceneExtractorMaterialTest, SelectedMeshOrdinalsFollowSnapshotOrder)
{
    const auto first = StaticObject().GetID();
    const auto middle = StaticObject().GetID();
    const auto last = StaticObject().GetID();
    scene::RenderFrameGeometryCache cache;
    renderer::RenderSettings settings;
    settings.selection.selectedObjects = {
        {last.index, last.generation},
        {middle.index, middle.generation + 1},
        {first.index, first.generation},
        {last.index, last.generation},
    };
    const auto selected = ExtractView(settings, cache);
    const auto unselected = ExtractView({}, cache);
    ASSERT_EQ(selected->Objects().size(), 3u);
    ASSERT_EQ(selected->Objects().data(), unselected->Objects().data());
    const auto ordinals = selected->PublishedMeshSelection();
    ASSERT_TRUE(ordinals.has_value());
    EXPECT_EQ((std::vector<uint32_t>{ordinals->begin(), ordinals->end()}), (std::vector<uint32_t>{0, 2}));
    EXPECT_TRUE(selected->IsObjectSelected(0));
    EXPECT_FALSE(selected->IsObjectSelected(1));
    EXPECT_TRUE(selected->IsObjectSelected(2));
    const auto emptyOrdinals = unselected->PublishedMeshSelection();
    ASSERT_TRUE(emptyOrdinals.has_value());
    EXPECT_TRUE(emptyOrdinals->empty());
    EXPECT_FALSE(unselected->IsObjectSelected(0));
    for (const auto& original : {selected, unselected}) {
        auto editable = *original;
        editable.EditView().selection.EditFlags() = {0, 1, 0};
        EXPECT_FALSE(editable.PublishedMeshSelection().has_value());
        EXPECT_FALSE(editable.IsObjectSelected(0));
        EXPECT_TRUE(editable.IsObjectSelected(1));
    }
}

/// @brief 旧形式のメッシュ選択と新しい選択添字の提出順を揃え、選択 ID は重複や旧世代を描かない。
TEST_F(RenderSceneExtractorTest, SelectionMaskKeepsMeshAndParticleDrawOrder)
{
    testkit::ResourceTrackingRenderer device;
    renderer::ResourceManager resources(device);
    scene::Scene sourceScene;
    renderer::Camera camera;
    renderer::RenderSettings settings;
    auto& common = renderer_test::AcquireEmptyOwner<renderer::CommonRenderResources>(resources);
    auto& outlineMask = renderer_test::AcquireEmptyOwner<renderer::OutlineMaskResources>(resources);
    auto& particles = renderer_test::AcquireEmptyOwner<renderer::ParticleResources>(resources);
    outlineMask.selectionMaskShader = resources.Shaders().Load("MeshMask.hlsl");
    outlineMask.selectionMaskSkinnedShader = resources.Shaders().Load("SkinnedMask.hlsl");
    outlineMask.selectionMaskParticleShader = resources.Shaders().Load("ParticleMask.hlsl");
    outlineMask.selectionMaskPso = resources.Pipelines().Create({});
    common.objectCB = resources.Buffers().CreateConstant(sizeof(renderer::PerObjectCB));
    const uint32_t indices[]{0, 1, 2, 2, 1, 3};
    particles.particleIB = resources.Buffers().CreateIndex(indices, 6);
    const uint8_t white[]{255, 255, 255, 255};
    const auto texture = resources.Textures().Create(white, 1, 1);
    const auto createParticle = [&](const char* name) -> scene::GameObject& {
        auto& object = sourceScene.CreateGameObject(name);
        auto& emitter = object.AddComponent<scene::ParticleEmitter>();
        emitter.runtime.particles.emplace_back();
        emitter.runtime.texture = texture;
        emitter.runtime.renderCB = resources.Buffers().CreateConstant(sizeof(renderer::ParticleRenderCB));
        return object;
    };
    auto& first = createParticle("First");
    auto& inactive = createParticle("Inactive");
    inactive.SetActive(false);
    auto& masked = createParticle("Masked");
    masked.layer = 1;
    const auto& stale = createParticle("Stale");
    auto& last = createParticle("Last");
    settings.selection.selectedObjects = {
        {last.GetID().index, last.GetID().generation},
        {inactive.GetID().index, inactive.GetID().generation},
        {stale.GetID().index, stale.GetID().generation + 1},
        {masked.GetID().index, masked.GetID().generation},
        {first.GetID().index, first.GetID().generation},
        {last.GetID().index, last.GetID().generation},
    };
    std::vector<renderer::RenderSelectionID> filler;
    for (int index = 0; index < 24; ++index) {
        const auto id = sourceScene.CreateGameObject("Filler").GetID();
        filler.push_back({id.index, id.generation});
    }
    const uint32_t vertexData[]{0, 1, 2, 3};
    const auto meshVertices = resources.Buffers().CreateVertex(vertexData, sizeof(vertexData), sizeof(uint32_t));
    auto snapshot = std::make_shared<renderer::RenderInputs>();
    snapshot->geometry.EditObjects().resize(2);
    snapshot->items.resize(2);
    for (uint32_t index = 0; index < 2; ++index) {
        snapshot->geometry.EditObjects()[index].selected = true;
        snapshot->geometry.EditObjects()[index].firstItem = index;
        snapshot->geometry.EditObjects()[index].itemCount = 1;
        snapshot->items[index].EditGeometry().vertexBuffer = meshVertices;
        snapshot->items[index].EditGeometry().skinningVertexBuffer = meshVertices;
        snapshot->items[index].EditGeometry().indexBuffer = particles.particleIB;
    }
    snapshot->geometry.EditObjects()[1].skinned = true;
    scene::RenderViewInputs context(sourceScene, {device, resources, camera, settings, {}, 1u});
    renderer::RenderPassOutputs outputs;
    context.selectionOutlineEnabled = true;
    context.renderInputs = snapshot;
    for (int route = 0; route < 3; ++route) {
        SCOPED_TRACE(route);
        if (route == 1) {
            snapshot->EditView().selection.Publish({0, 1});
        }
        if (route == 2) {
            settings.selection.selectedObjects.insert(settings.selection.selectedObjects.end(), filler.begin(), filler.end());
            auto editable = std::make_shared<renderer::RenderInputs>(*snapshot);
            editable->EditView().selection.EditFlags() = {0, 1};
            context.renderInputs = std::move(editable);
        }
        std::vector<renderer::DrawCall> draws;
        device.m_drawCalls = &draws;
        scene::SelectionMaskPass maskPass;
        renderer_test::ExecutePassOutsideGraph(maskPass, context, outputs);
        device.m_drawCalls = nullptr;
        const size_t meshCount = route == 2 ? 1u : 2u;
        ASSERT_EQ(draws.size(), meshCount + 2);
        if (meshCount == 2) {
            EXPECT_EQ(draws[0].shader, outlineMask.selectionMaskShader);
        }
        EXPECT_EQ(draws[meshCount - 1].shader, outlineMask.selectionMaskSkinnedShader);
        EXPECT_EQ(draws[meshCount].constantBuffers[renderer::kParticleConstantSlot],
            first.GetComponent<scene::ParticleEmitter>()->runtime.renderCB.Get());
        EXPECT_EQ(draws[meshCount + 1].constantBuffers[renderer::kParticleConstantSlot],
            last.GetComponent<scene::ParticleEmitter>()->runtime.renderCB.Get());
    }
}

/// @brief 形状の抽出で色の有効状態も読み、後続のビューは同じ形状の行を共有する。
TEST_F(RenderSceneExtractorMaterialTest, RasterExtractionReadsColorEligibilityAndSharesGeometryRows)
{
    m_mesh.vertexCount = 24;
    m_mesh.indexCount = 36;
    StaticObject().AddComponent<scene::MaterialComponent>().enabled = false;
    scene::RenderFrameGeometryCache cache;

    const auto first = ExtractView({}, cache);
    ASSERT_EQ(first->Objects().size(), 1u);
    EXPECT_FALSE(first->Objects()[0].colorEligible);
    ASSERT_EQ(cache.itemGeometry.size(), 1u);
    EXPECT_EQ(cache.itemGeometry[0].get(), &first->items[0].Geometry());

    const auto second = ExtractView({}, cache);
    EXPECT_EQ(first->Objects().data(), second->Objects().data());
    ASSERT_EQ(second->items.size(), 1u);
    EXPECT_EQ(second->items[0].Geometry().indexCount, 36u);
}

/// @brief The frame cache keeps geometry after its first view has retired.
TEST_F(RenderSceneExtractorMaterialTest, StaticRasterCacheRetainsGeometryAcrossViewRetirement)
{
    m_mesh.vertexCount = 24;
    m_mesh.indexCount = 36;
    auto& owner = StaticObject();
    auto& material = owner.AddComponent<scene::MaterialComponent>();
    material.SetVisible(false);
    scene::RenderFrameGeometryCache cache;
    auto first = ExtractView({}, cache);
    ASSERT_EQ(first->items.size(), 1u);
    const auto* firstGeometry = &first->items[0].Geometry();
    std::weak_ptr<const renderer::RenderInputs> retired = first;
    first.reset();
    EXPECT_TRUE(retired.expired());

    const auto second = ExtractView({}, cache);
    ASSERT_EQ(second->items.size(), 1u);
    EXPECT_EQ(&second->items[0].Geometry(), firstGeometry);
    EXPECT_FALSE(second->items[0].visible);

    const auto third = ExtractView({}, cache);
    EXPECT_EQ(second->Objects().data(), third->Objects().data());
    EXPECT_NE(second->items.data(), third->items.data());
    EXPECT_EQ(&third->items[0].Geometry(), firstGeometry);
    cache = {};
    m_scene.Clear();
    EXPECT_EQ(second->items[0].Geometry().vertexCount, 24u);
    EXPECT_EQ(third->items[0].Geometry().indexCount, 36u);
}

/// @brief Shared geometry allows independent material and selection state across four views.
TEST_F(RenderSceneExtractorMaterialTest, SharedGeometryKeepsFourViewsIndependentAfterSeedRetirement)
{
    for (bool retainFirst : {false, true}) {
        m_scene.Clear();
        m_mesh.vertexCount = 24;
        m_mesh.indexCount = 36;
        auto& owner = StaticObject();
        const auto id = owner.GetID();
        auto& material = owner.AddComponent<scene::MaterialComponent>();
        material.SetVisible(false);
        renderer::Mesh alternateMesh;
        alternateMesh.vertexBuffer = {33, 9};
        alternateMesh.indexBuffer = {44, 8};
        alternateMesh.vertexCount = 5;
        alternateMesh.indexCount = 9;
        alternateMesh.boundsCenter = {2, 3, 4};
        alternateMesh.boundsRadius = 2;
        auto& alternate = m_scene.CreateGameObject("Alternate");
        alternate.AddComponent<scene::MeshRenderer>().mesh = &alternateMesh;
        alternate.AddComponent<scene::MaterialComponent>().enabled = false;
        scene::RenderFrameGeometryCache cache;
        auto first = ExtractView({}, cache);
        std::weak_ptr<const renderer::RenderInputs> seed = first;
        if (!retainFirst) {
            first.reset();
        }
        EditMaterialAuthoring(material, [](auto& draft) { draft.hasRenderQueueOverride = true; draft.renderQueueOverride = 2450; });
        renderer::RenderSettings selected;
        selected.selection.selectedObjects.push_back({id.index, id.generation});
        const auto second = ExtractView(selected, cache);
        EXPECT_EQ(seed.expired(), !retainFirst);
        EditMaterialAuthoring(material, [](auto& draft) { draft.renderQueueOverride = 2100; });
        const auto third = ExtractView({}, cache);
        const auto fourth = ExtractView(selected, cache);
        cache = {};
        m_scene.Clear();
        for (const auto& view : {second, third, fourth}) {
            ASSERT_EQ(view->items.size(), 2u);
            EXPECT_EQ(view->items[0].Geometry().vertexBuffer, m_mesh.vertexBuffer);
            EXPECT_EQ(view->items[0].Geometry().indexBuffer, m_mesh.indexBuffer);
            EXPECT_EQ(view->items[0].Geometry().vertexCount, 24u);
            EXPECT_EQ(view->items[0].Geometry().indexCount, 36u);
            EXPECT_FALSE(view->items[0].visible);
            EXPECT_EQ(view->items[0].Geometry().objectIndex, 0u);
            EXPECT_EQ(view->items[1].Geometry().objectIndex, 1u);
            EXPECT_EQ(view->items[1].Geometry().vertexBuffer, alternateMesh.vertexBuffer);
            EXPECT_EQ(view->items[1].Geometry().indexBuffer, alternateMesh.indexBuffer);
            EXPECT_EQ(view->items[1].Geometry().vertexCount, 5u);
            EXPECT_EQ(view->items[1].Geometry().indexCount, 9u);
            EXPECT_FALSE(view->items[1].visible);
            EXPECT_EQ(view->items[1].material.renderQueue, renderer::RenderQueue::GEOMETRY);
        }
        EXPECT_TRUE(second->IsObjectSelected(0));
        EXPECT_FALSE(third->IsObjectSelected(0));
        EXPECT_TRUE(fourth->IsObjectSelected(0));
        EXPECT_EQ(second->Objects().data(), fourth->Objects().data());
        EXPECT_NE(second->items.data(), third->items.data());
        EXPECT_EQ(second->items[0].material.renderQueue, 2450);
        EXPECT_EQ(third->items[0].material.renderQueue, 2100);
    }
}

/// @brief Static raster geometry rebuilds after invalidation or missing rows.
TEST_F(RenderSceneExtractorMaterialTest, StaticRasterCacheRebuildsAfterInvalidationOrMissingRows)
{
    m_mesh.vertexCount = 3;
    auto& material = StaticObject().AddComponent<scene::MaterialComponent>();
    material.SetVisible(false);
    scene::RenderFrameGeometryCache cache;
    const auto retained = ExtractView({}, cache);
    ASSERT_EQ(retained->items.size(), 1u);
    cache = {};
    m_mesh.vertexCount = 6;
    const auto replaced = ExtractView({}, cache);
    ASSERT_EQ(replaced->items.size(), 1u);
    EXPECT_EQ(replaced->items[0].Geometry().vertexCount, 6u);
    EXPECT_EQ(retained->items[0].Geometry().vertexCount, 3u);

    cache.itemGeometry.clear();
    m_mesh.vertexCount = 9;
    const auto missing = ExtractView({}, cache);
    ASSERT_EQ(missing->items.size(), 1u);
    EXPECT_EQ(missing->items[0].Geometry().vertexCount, 9u);
    EXPECT_EQ(replaced->items[0].Geometry().vertexCount, 6u);
}

/// @brief Mixed and ray caches keep eager seeds and current view inputs.
TEST_F(RenderSceneExtractorMaterialTest, MixedAndRayCachesKeepEagerSeedsAndCurrentViewInputs)
{
    auto& material = StaticObject().AddComponent<scene::MaterialComponent>();
    material.SetVisible(false);
    renderer::RenderSettings raySettings;
    raySettings.modeRequest.mode = renderer::RenderMode::HYBRID;
    scene::RenderFrameGeometryCache rayCache;
    auto ray = ExtractView(raySettings, rayCache, UINT32_MAX, true);
    ASSERT_EQ(ray->items.size(), 1u);
    std::weak_ptr<const renderer::RenderInputs> retiredRay = ray;
    ray.reset();
    EXPECT_TRUE(retiredRay.expired());
    EXPECT_EQ(ExtractView(raySettings, rayCache, UINT32_MAX, true)->items.size(), 1u);

    auto& skinnedOwner = SkinnedObject();
    skinnedOwner.AddComponent<scene::MaterialComponent>().SetVisible(false);
    auto& skinned = *skinnedOwner.GetComponent<scene::SkinnedMeshRenderer>();
    skinned.gpuSkinnedThisFrame = true;
    skinned.gpuSkinningFrame = m_frame;
    skinned.skinnedBufferModel = &m_model;
    skinned.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({{71, 4}, {72, 4}, {73, 4}});
    scene::RenderFrameGeometryCache mixedCache;
    auto mixed = ExtractView({}, mixedCache);
    ASSERT_EQ(mixed->items.size(), 3u);
    EXPECT_EQ(mixed->items[1].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{73, 4}));
    std::weak_ptr<const renderer::RenderInputs> retiredMixed = mixed;
    mixed.reset();
    EXPECT_TRUE(retiredMixed.expired());
    skinned.skinnedVertexBuffers[2] = renderer::ResourceHandle<renderer::BufferTag>{91, 6};
    const auto current = ExtractView({}, mixedCache);
    ASSERT_EQ(current->items.size(), 3u);
    EXPECT_EQ(current->items[1].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{91, 6}));
}

/// @brief Compact frame geometry preserves static and skinned inputs across views.
TEST_F(RenderSceneExtractorMaterialTest, CompactFrameGeometryPreservesStaticAndSkinnedInputsAcrossViews)
{
    m_mesh.vertexBuffer = {11, 2};
    m_mesh.indexBuffer = {12, 3};
    m_mesh.vertexCount = 24;
    m_mesh.indexCount = 36;
    m_mesh.boundsCenter = {0.25f, 0, 0.5f};
    m_mesh.boundsRadius = 0.75f;
    auto& rigid = StaticObject();
    rigid.transform.position = rigid.transform.worldPosition = {2, 3, 4};
    rigid.transform.scale = rigid.transform.worldScale = {2, 3, 4};
    auto& skinnedOwner = SkinnedObject();
    auto& skinned = *skinnedOwner.GetComponent<scene::SkinnedMeshRenderer>();
    skinned.gpuSkinningFrame = m_frame;
    skinned.skinnedBufferModel = &m_model;
    skinned.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({{71, 4}, {72, 4}, {73, 4}});
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    const auto second = ExtractView({}, cache);
    ASSERT_EQ(first->items.size(), 3u);
    ASSERT_EQ(second->items.size(), first->items.size());
    EXPECT_EQ(first->Objects().data(), second->Objects().data());
    EXPECT_NE(first->items.data(), second->items.data());
    for (size_t index = 0; index < first->items.size(); ++index) {
        const auto& before = first->items[index];
        const auto& after = second->items[index];
        EXPECT_EQ(after.Geometry().objectIndex, before.Geometry().objectIndex);
        EXPECT_EQ(after.Geometry().materialSlot, before.Geometry().materialSlot);
        EXPECT_EQ(after.Geometry().sourceSubmesh, before.Geometry().sourceSubmesh);
        EXPECT_EQ(after.Geometry().vertexBuffer, before.Geometry().vertexBuffer);
        EXPECT_EQ(after.Geometry().indexBuffer, before.Geometry().indexBuffer);
        EXPECT_EQ(after.Geometry().skinningVertexBuffer, before.Geometry().skinningVertexBuffer);
        EXPECT_EQ(after.Geometry().deformedVertexBuffer, before.Geometry().deformedVertexBuffer);
        EXPECT_EQ(after.Geometry().indexCount, before.Geometry().indexCount);
        EXPECT_EQ(after.Geometry().vertexCount, before.Geometry().vertexCount);
        EXPECT_EQ(after.Geometry().vertexStride, before.Geometry().vertexStride);
        EXPECT_EQ(after.Geometry().vertexPositionOffset, before.Geometry().vertexPositionOffset);
        EXPECT_EQ(after.Geometry().vertexContentVersion, before.Geometry().vertexContentVersion);
        EXPECT_EQ(after.Geometry().indexContentVersion, before.Geometry().indexContentVersion);
        EXPECT_EQ(after.Geometry().deformedContentVersion, before.Geometry().deformedContentVersion);
        EXPECT_EQ(after.Geometry().reliableOccluder, before.Geometry().reliableOccluder);
        EXPECT_VEC3_NEAR(after.Geometry().boundsCenter, before.Geometry().boundsCenter, testkit::kTolerance);
        EXPECT_FLOAT_EQ(after.Geometry().boundsRadius, before.Geometry().boundsRadius);
    }
    EXPECT_EQ(second->items[0].Geometry().vertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{11, 2}));
    EXPECT_EQ(second->items[1].Geometry().sourceSubmesh, 2u);
    EXPECT_EQ(second->items[2].Geometry().sourceSubmesh, 0u);

    // 候補の Entity ID 列は変えずに Renderer を足し、同じフレームの次のビューで登録を更新する。
    skinnedOwner.AddComponent<scene::MeshRenderer>().mesh = &m_mesh;
    const auto added = ExtractView({}, cache);
    ASSERT_EQ(added->items.size(), 4u);
    EXPECT_NE(added->Objects().data(), second->Objects().data());
    EXPECT_EQ(added->items[1].Geometry().vertexBuffer, m_mesh.vertexBuffer);
    EXPECT_EQ(second->items.size(), 3u);

    skinnedOwner.RemoveComponent<scene::MeshRenderer>();
    const auto removed = ExtractView({}, cache);
    EXPECT_EQ(removed->items.size(), 3u);
    EXPECT_EQ(added->items.size(), 4u);
}

/// @brief Cached views keep interleaved skinned inputs fresh.
TEST_F(RenderSceneExtractorMaterialTest, CachedViewsKeepInterleavedSkinnedInputsFresh)
{
    (void)StaticObject();
    auto& mixedOwner = SkinnedObject();
    scene::MeshRenderer staticRenderer;
    staticRenderer.mesh = &m_mesh;
    mixedOwner.AddComponent<scene::MeshRenderer>(staticRenderer);
    auto& mixed = *mixedOwner.GetComponent<scene::SkinnedMeshRenderer>();
    mixed.gpuSkinnedThisFrame = true;
    mixed.gpuSkinningFrame = m_frame;
    mixed.skinnedBufferModel = &m_model;
    mixed.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({{71, 4}, {72, 4}, {73, 4}});
    ASSERT_EQ(mixed.ResolveSlotSkinnedVertexBuffer(0), (renderer::ResourceHandle<renderer::BufferTag>{73, 4}));
    (void)StaticObject();
    auto& secondOwner = m_scene.CreateGameObject("SecondSkinned");
    scene::SkinnedMeshRenderer secondRenderer;
    secondRenderer.model = &m_model;
    secondRenderer.submeshIndices = {1};
    auto& second = secondOwner.AddComponent<scene::SkinnedMeshRenderer>(secondRenderer);
    second.gpuSkinnedThisFrame = true;
    second.gpuSkinningFrame = m_frame;
    second.skinnedBufferModel = &m_model;
    second.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({{81, 5}, {82, 5}, {83, 5}});
    ASSERT_EQ(second.ResolveSlotSkinnedVertexBuffer(0), (renderer::ResourceHandle<renderer::BufferTag>{82, 5}));
    (void)StaticObject();

    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    ASSERT_EQ(first->Objects().size(), 6u);
    ASSERT_EQ(first->items.size(), 7u);
    EXPECT_FALSE(first->Objects()[1].skinned);
    EXPECT_TRUE(first->Objects()[2].skinned);
    EXPECT_FALSE(first->Objects()[3].skinned);
    EXPECT_TRUE(first->Objects()[4].skinned);
    EXPECT_FALSE(first->Objects()[5].skinned);
    mixed.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({{91, 6}, {92, 6}, {93, 6}});
    second.skinnedVertexBuffers = testkit::MakeOwnedResources<renderer::BufferTag>({{101, 7}, {102, 7}, {103, 7}});
    const auto current = ExtractView({}, cache);
    EXPECT_EQ(current->Objects().data(), first->Objects().data());
    EXPECT_EQ(current->items[2].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{93, 6}));
    EXPECT_EQ(current->items[3].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{91, 6}));
    EXPECT_EQ(current->items[5].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{102, 7}));
    EXPECT_EQ(first->items[2].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{73, 4}));
    EXPECT_EQ(first->items[3].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{71, 4}));
    EXPECT_EQ(first->items[5].Geometry().deformedVertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{82, 5}));
}

/// @brief Color eligibility keeps missing disabled and hidden materials independent.
TEST_F(RenderSceneExtractorMaterialTest, ColorEligibilityKeepsMissingDisabledAndHiddenMaterialsIndependent)
{
    const auto missingId = StaticObject().GetID();
    auto& mixedOwner = SkinnedObject();
    scene::MeshRenderer staticRenderer;
    staticRenderer.mesh = &m_mesh;
    mixedOwner.AddComponent<scene::MeshRenderer>(staticRenderer);
    auto& disabled = mixedOwner.AddComponent<scene::MaterialComponent>();
    disabled.enabled = false;
    disabled.SetVisible(false);
    auto& hidden = StaticObject().AddComponent<scene::MaterialComponent>();
    hidden.SetVisible(false);
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    ASSERT_EQ(first->Objects().size(), 4u);
    ASSERT_EQ(first->items.size(), 5u);
    EXPECT_TRUE(first->Objects()[0].colorEligible);
    EXPECT_FALSE(first->Objects()[1].colorEligible);
    EXPECT_FALSE(first->Objects()[2].colorEligible);
    EXPECT_TRUE(first->Objects()[3].colorEligible);
    for (size_t index = 1; index < first->items.size(); ++index) EXPECT_FALSE(first->items[index].visible);

    disabled.enabled = true;
    hidden.enabled = false;
    const auto current = ExtractView({}, cache);
    EXPECT_NE(current->Objects().data(), first->Objects().data());
    EXPECT_TRUE(current->Objects()[1].colorEligible);
    EXPECT_TRUE(current->Objects()[2].colorEligible);
    EXPECT_FALSE(current->Objects()[3].colorEligible);
    EXPECT_FALSE(first->Objects()[1].colorEligible);
    EXPECT_TRUE(first->Objects()[3].colorEligible);
    const auto standalone = CollectSceneMeshInputs(m_scene, m_frame);
    ASSERT_EQ(standalone.Objects().size(), current->Objects().size());
    for (size_t index = 0; index < standalone.Objects().size(); ++index)
        EXPECT_EQ(standalone.Objects()[index].colorEligible, current->Objects()[index].colorEligible);
    EXPECT_EQ(m_scene.GetGameObject(missingId)->GetComponent<scene::MaterialComponent>(), nullptr);
}

/// @brief Managed mesh writes invalidate shared views without rebuilding unchanged math.
TEST_F(RenderSceneExtractorMaterialTest, ManagedMeshWritesInvalidateSharedViewsWithoutRebuildingUnchangedMath)
{
    auto& owner = StaticObject();
    scene::RenderFrameGeometryCache cache;
    (void)ExtractView({}, cache);
    ++m_frame;
    const auto retained = ExtractView({}, cache);
    const bool previousPlay = scene::Script::IsInPlayMode();
    scene::Script::SetInPlayMode(true);
    scene::Script view;
    view.SetContext(&m_scene, &owner);
    scene::ManagedBridgeRequest request;
    request.op = scene::ManagedBridgeOp::SERVICE_MESH;
    request.index = 3;
    scene::managed_detail::ManagedServiceResult result;
    const scene::managed_detail::ManagedServiceCall serviceCall{m_scene, view, view, owner, nullptr, request, 0, {}, {}, false};
    const auto status = scene::managed_detail::RunRenderComponentServices(serviceCall, result);
    view.SetContext(nullptr, nullptr);
    scene::Script::SetInPlayMode(previousPlay);
    ASSERT_EQ(status, scene::ManagedBridgeStatus::OK);
    profiler::Profiler::BeginFrame();
    const auto changed = ExtractView({}, cache);
    profiler::Profiler::EndFrame();
    ASSERT_EQ(changed->Objects().size(), 1u);
    EXPECT_FALSE(changed->Objects()[0].castShadows);
    EXPECT_TRUE(retained->Objects()[0].castShadows);
    EXPECT_NE(changed->Objects().data(), retained->Objects().data());
    const auto& records = profiler::Profiler::GetLastFrameRecords();
    EXPECT_TRUE(std::none_of(records.begin(), records.end(), [](const auto& record) {
        return std::string_view(record.name) == "RenderSceneExtractor::StaticGeometryRebuild";
    }));
}

/// @brief Mesh notifications invalidate same frame geometry without mutating published views.
TEST_F(RenderSceneExtractorMaterialTest, MeshNotificationsInvalidateSameFrameGeometryWithoutMutatingPublishedViews)
{
    auto& owner = StaticObject();
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    const auto shared = ExtractView({}, cache);
    ASSERT_EQ(first->Objects().size(), 1u);
    EXPECT_EQ(first->Objects().data(), shared->Objects().data());

    owner.transform.position = owner.transform.worldPosition = {13, 2, 3};
    scene::InvalidateCachedMeshInputs(m_scene, owner.GetID());
    const auto moved = ExtractView({}, cache);
    ASSERT_EQ(moved->Objects().size(), 1u);
    EXPECT_NE(moved->Objects().data(), first->Objects().data());
    EXPECT_FLOAT_EQ(moved->Objects()[0].world.m[0][3], 13);
    EXPECT_FLOAT_EQ(first->Objects()[0].world.m[0][3], 0);

    owner.GetComponent<scene::MeshRenderer>()->enabled = false;
    scene::InvalidateCachedMeshInputs(m_scene, owner.GetID());
    EXPECT_TRUE(ExtractView({}, cache)->Objects().empty());
    owner.GetComponent<scene::MeshRenderer>()->enabled = true;
    scene::InvalidateCachedMeshInputs(m_scene, owner.GetID());
    EXPECT_EQ(ExtractView({}, cache)->Objects().size(), 1u);
}

/// @brief 別スレッドから InvalidateCachedMeshInputs を呼んでも、抽出スレッドのキャッシュが次の読み取りで作り直される。
/// 静的形状キャッシュは thread_local なので、呼んだスレッドのキャッシュだけを進める実装では、ここで古い形状が返ってしまう (修正前の不具合)。
TEST_F(RenderSceneExtractorMaterialTest, InvalidationFromAnotherThreadRebuildsExtractionThreadCache)
{
    auto& owner = StaticObject();
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    const auto shared = ExtractView({}, cache);
    ASSERT_EQ(first->Objects().size(), 1u);
    EXPECT_EQ(first->Objects().data(), shared->Objects().data());

    owner.transform.position = owner.transform.worldPosition = {21, 2, 3};
    const auto ownerId = owner.GetID();
    std::thread invalidator([&] { scene::InvalidateCachedMeshInputs(m_scene, ownerId); });
    invalidator.join();

    const auto moved = ExtractView({}, cache);
    ASSERT_EQ(moved->Objects().size(), 1u);
    EXPECT_NE(moved->Objects().data(), first->Objects().data());
    EXPECT_FLOAT_EQ(moved->Objects()[0].world.m[0][3], 21);
}

/// @brief Compact frame geometry rebuilds moved bounds and renderer membership every frame.
TEST_F(RenderSceneExtractorMaterialTest, CompactFrameGeometryRebuildsMovedBoundsAndRendererMembershipEveryFrame)
{
    m_mesh.vertexBuffer = {11, 2};
    m_mesh.boundsRadius = 1;
    auto& owner = StaticObject();
    const auto ownerId = owner.GetID();
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    ASSERT_EQ(first->Objects().size(), 1u);
    owner.transform.position = owner.transform.worldPosition = {75, 2, 3};
    owner.layer = 7;
    owner.GetComponent<scene::MeshRenderer>()->castShadows = false;
    m_mesh.boundsRadius = 7;
    m_mesh.vertexBuffer = {99, 3};
    ++m_frame;
    const auto moved = ExtractView({}, cache);
    ASSERT_EQ(moved->Objects().size(), 1u);
    EXPECT_NE(moved->Objects().data(), first->Objects().data());
    EXPECT_VEC3_NEAR(moved->items[0].Geometry().boundsCenter, (math::Vector3{75, 2, 3}), testkit::kTolerance);
    EXPECT_FLOAT_EQ(moved->items[0].Geometry().boundsRadius, 7);
    EXPECT_EQ(moved->items[0].Geometry().vertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{99, 3}));
    EXPECT_EQ(moved->Objects()[0].layer, 7u);
    EXPECT_FALSE(moved->Objects()[0].castShadows);
    EXPECT_FLOAT_EQ(first->items[0].Geometry().boundsRadius, 1);
    EXPECT_EQ(first->items[0].Geometry().vertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{11, 2}));

    owner.GetComponent<scene::MeshRenderer>()->enabled = false;
    ++m_frame;
    EXPECT_TRUE(ExtractView({}, cache)->Objects().empty());
    owner.GetComponent<scene::MeshRenderer>()->enabled = true;
    owner.SetActive(false);
    ++m_frame;
    EXPECT_TRUE(ExtractView({}, cache)->Objects().empty());
    owner.SetActive(true);
    renderer::Mesh replacement = m_mesh;
    replacement.vertexBuffer = {98, 4};
    owner.GetComponent<scene::MeshRenderer>()->mesh = &replacement;
    ++m_frame;
    const auto replaced = ExtractView({}, cache);
    ASSERT_EQ(replaced->items.size(), 1u);
    EXPECT_EQ(replaced->items[0].Geometry().vertexBuffer, replacement.vertexBuffer);
    ASSERT_TRUE(m_scene.DestroyGameObject(ownerId));
    auto& reused = StaticObject();
    reused.transform.position = reused.transform.worldPosition = {-4, 0, 1};
    ++m_frame;
    const auto recreated = ExtractView({}, cache);
    ASSERT_EQ(recreated->Objects().size(), 1u);
    EXPECT_EQ(recreated->Objects()[0].sourceIndex, reused.GetID().index);
    EXPECT_EQ(recreated->Objects()[0].sourceGeneration, reused.GetID().generation);
    EXPECT_VEC3_NEAR(recreated->items[0].Geometry().boundsCenter, (math::Vector3{-4, 0, 1}), testkit::kTolerance);
    EXPECT_VEC3_NEAR(replaced->items[0].Geometry().boundsCenter, (math::Vector3{75, 2, 3}), testkit::kTolerance);
}

/// @brief Compact cached items retain off camera shadow probe and ray demand.
TEST_F(RenderSceneExtractorMaterialTest, CompactCachedItemsRetainOffCameraShadowProbeAndRayDemand)
{
    m_mesh.vertexBuffer = {11, 2};
    m_mesh.indexBuffer = {12, 3};
    m_mesh.boundsRadius = 1;
    auto& owner = StaticObject();
    owner.layer = 2;
    owner.transform.position = owner.transform.worldPosition = {0, -10, 10};
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView({}, cache);
    const auto cached = ExtractView({}, cache);
    ASSERT_EQ(cached->items.size(), 1u);
    const auto& object = cached->Objects()[0];
    const auto& item = cached->items[0];
    scene::material_demand_detail::View view;
    view.consumerScopeCertified = true;
    view.materialCoverageKnown = true;
    math::Frustum frustum;
    view.culling.frustum = &frustum;
    auto result = scene::material_demand_detail::Evaluate(view, object, item);
    EXPECT_EQ(result.cameraResult, renderer::VisibilityResult::FRUSTUM_CULLED);
    view.directionalShadowPotential = true;
    EXPECT_NE(scene::material_demand_detail::Evaluate(view, object, item).reasons
        & scene::material_demand_detail::DIRECTIONAL_SHADOW_POTENTIAL, 0u);
    view.directionalShadowPotential = false;
    view.punctualShadowPotential = true;
    EXPECT_NE(scene::material_demand_detail::Evaluate(view, object, item).reasons
        & scene::material_demand_detail::PUNCTUAL_SHADOW_POTENTIAL, 0u);
    view.punctualShadowPotential = false;
    view.reflectionProbePotential = true;
    view.lightProbePotential = true;
    result = scene::material_demand_detail::Evaluate(view, object, item);
    EXPECT_NE(result.reasons & scene::material_demand_detail::REFLECTION_PROBE_POTENTIAL, 0u);
    EXPECT_NE(result.reasons & scene::material_demand_detail::LIGHT_PROBE_POTENTIAL, 0u);
    view.reflectionProbePotential = view.lightProbePotential = false;
    view.rayPotential = true;
    view.mask = 0;
    EXPECT_NE(scene::material_demand_detail::Evaluate(view, object, item).reasons
        & scene::material_demand_detail::RAY_POTENTIAL, 0u);
    EXPECT_EQ(first->Objects().data(), cached->Objects().data());
    EXPECT_VEC3_NEAR(first->items[0].Geometry().boundsCenter, (math::Vector3{0, -10, 10}), testkit::kTolerance);
}

/// @brief Indexed masks retain both renderer kinds and respect each views layer and children.
TEST_F(RenderSceneExtractorMaterialTest, IndexedMasksRetainBothRendererKindsAndRespectEachViewsLayerAndChildren)
{
    auto& root = StaticObject();
    auto& child = SkinnedObject();
    child.SetParent(root);
    child.layer = 7;
    scene::SkinnedMeshRenderer skinned;
    skinned.model = &m_model;
    skinned.submeshIndices = {0};
    root.AddComponent<scene::SkinnedMeshRenderer>(skinned);
    scene::RenderFrameGeometryCache cache;
    renderer::RenderSettings settings;
    const auto initial = ExtractView(settings, cache);
    renderer::RenderObjectMaskRequest request;
    request.id = {root.GetID().index, root.GetID().generation};
    request.frame = initial->frameStamp;
    settings.selection.objectMaskRequests.push_back(request);
    const auto all = ExtractView(settings, cache);
    ASSERT_EQ(all->Objects().size(), 3u);
    ASSERT_EQ(all->View().maskGroups.size(), 1u);
    EXPECT_EQ(all->View().maskGroups[0].objectIndices, (std::vector<uint32_t>{0, 1, 2}));
    const auto onlyLayerZero = ExtractView(settings, cache, 1u);
    ASSERT_EQ(onlyLayerZero->View().maskGroups.size(), 1u);
    EXPECT_EQ(onlyLayerZero->View().maskGroups[0].objectIndices, (std::vector<uint32_t>{0, 1}));
    settings.selection.objectMaskRequests[0].includeChildren = false;
    const auto onlyRoot = ExtractView(settings, cache);
    ASSERT_EQ(onlyRoot->View().maskGroups.size(), 1u);
    EXPECT_EQ(onlyRoot->View().maskGroups[0].objectIndices, (std::vector<uint32_t>{0, 1}));
    EXPECT_EQ(all->View().maskGroups[0].objectIndices, (std::vector<uint32_t>{0, 1, 2}));
    settings.selection.objectMaskRequests[0].id.generation += 1;
    EXPECT_TRUE(ExtractView(settings, cache)->View().maskGroups.empty());
}

/// @brief Keeps shared poses alive after cache retirement and scene generation changes.
TEST_F(RenderSceneExtractorMaterialTest, KeepsSharedPosesAliveAfterCacheRetirementAndSceneGenerationChanges)
{
    auto& original = StaticObject();
    original.transform.worldPosition = {2, 3, 4};
    const auto originalId = original.GetID();
    scene::RenderFrameGeometryCache cache;
    renderer::RenderSettings settings;
    const auto first = ExtractView(settings, cache);
    m_scene.Clear();
    auto& replacement = StaticObject();
    replacement.transform.worldPosition = {8, 9, 10};
    const auto second = ExtractView(settings, cache);
    EXPECT_NE(first->sceneGeneration, second->sceneGeneration);
    EXPECT_NE(first->Objects().data(), second->Objects().data());
    cache = {};
    ASSERT_EQ(first->Objects().size(), 1u);
    EXPECT_EQ(first->Objects()[0].sourceIndex, originalId.index);
    EXPECT_FLOAT_EQ(first->Objects()[0].world.m[0][3], 2);
    EXPECT_FLOAT_EQ(second->Objects()[0].world.m[0][3], 8);
}

} /// @note namespace
/// @brief Checks empty effect extraction observes components added and removed within the same frame.
TEST_F(RenderSceneExtractorMaterialTest, EmptyEffectExtractionObservesComponentsAddedAndRemovedWithinTheSameFrame)
{
    renderer::RenderSettings settings;
    scene::RenderFrameGeometryCache cache;
    const auto empty = ExtractView(settings, cache);
    ASSERT_NE(empty, nullptr);
    EXPECT_TRUE(empty->View().trails.empty());
    EXPECT_TRUE(empty->View().decals.empty());
    EXPECT_TRUE(empty->View().fibers.empty());
    EXPECT_FALSE(empty->View().environment.sky.has_value());
    EXPECT_FALSE(empty->View().environment.sunMoon.has_value());

    auto& owner = m_scene.CreateGameObject("Effects");
    owner.AddComponent<scene::SkyRenderer>();
    auto& trail = owner.AddComponent<scene::TrailComponent>();
    trail.beamMode = true;
    trail.beamWorldSpace = true;
    trail.beamStart = {1.0f, 2.0f, 3.0f};
    trail.beamEnd = {4.0f, 5.0f, 6.0f};
    const auto added = ExtractView(settings, cache);
    ASSERT_NE(added, nullptr);
    ASSERT_EQ(added->View().trails.size(), 1u);
    ASSERT_EQ(added->View().trails[0].points.size(), 2u);
    EXPECT_VEC3_NEAR(added->View().trails[0].points[0].position, trail.beamStart, testkit::kTolerance);
    EXPECT_TRUE(added->View().environment.sky.has_value());
    EXPECT_TRUE(empty->View().trails.empty());
    EXPECT_FALSE(empty->View().environment.sky.has_value());

    owner.RemoveComponent<scene::SkyRenderer>();
    owner.RemoveComponent<scene::TrailComponent>();
    owner.AddComponent<scene::SunMoonRenderer>();
    const auto replaced = ExtractView(settings, cache);
    ASSERT_NE(replaced, nullptr);
    EXPECT_TRUE(replaced->View().trails.empty());
    EXPECT_FALSE(replaced->View().environment.sky.has_value());
    EXPECT_TRUE(replaced->View().environment.sunMoon.has_value());
    EXPECT_EQ(added->View().trails.size(), 1u);
    EXPECT_TRUE(added->View().environment.sky.has_value());
}

/// @brief Typed environment candidates keep scene precedence and refresh within one frame.
TEST_F(RenderSceneExtractorMaterialTest, TypedEnvironmentCandidatesKeepScenePrecedenceAndRefreshWithinOneFrame)
{
    auto& first = m_scene.CreateGameObject("First environment");
    const auto firstId = first.GetID();
    auto& second = m_scene.CreateGameObject("Second environment");
    const auto secondId = second.GetID();
    second.AddComponent<scene::SkyRenderer>().skyScatterIntensity = 22.0f;
    second.AddComponent<scene::SunMoonRenderer>().sunDiskIntensity = 44.0f;
    first.AddComponent<scene::SkyRenderer>().skyScatterIntensity = 11.0f;
    first.AddComponent<scene::SunMoonRenderer>().sunDiskIntensity = 33.0f;
    for (int i = 0; i < 64; ++i) m_scene.CreateGameObject("Bone");
    renderer::RenderSettings settings;
    scene::RenderFrameGeometryCache cache;
    const auto initial = ExtractView(settings, cache);
    ASSERT_TRUE(initial->View().environment.sky);
    ASSERT_TRUE(initial->View().environment.sunMoon);
    EXPECT_FLOAT_EQ(initial->View().environment.sky->skyScatterIntensity, 11.0f);
    EXPECT_FLOAT_EQ(initial->View().environment.sunMoon->sunDiskIntensity, 33.0f);

    first.layer = 2;
    const auto masked = ExtractView(settings, cache, ~(1u << 2));
    ASSERT_TRUE(masked->View().environment.sky);
    EXPECT_FLOAT_EQ(masked->View().environment.sky->skyScatterIntensity, 22.0f);
    first.layer = 0;
    first.SetActive(false);
    const auto inactive = ExtractView(settings, cache);
    ASSERT_TRUE(inactive->View().environment.sunMoon);
    EXPECT_FLOAT_EQ(inactive->View().environment.sunMoon->sunDiskIntensity, 44.0f);

    first.SetActive(true);
    first.RemoveComponent<scene::SkyRenderer>();
    first.RemoveComponent<scene::SunMoonRenderer>();
    first.AddComponent<scene::SkyRenderer>().skyScatterIntensity = 55.0f;
    first.AddComponent<scene::SunMoonRenderer>().sunDiskIntensity = 66.0f;
    const auto replaced = ExtractView(settings, cache);
    ASSERT_TRUE(replaced->View().environment.sky);
    EXPECT_FLOAT_EQ(replaced->View().environment.sky->skyScatterIntensity, 55.0f);
    EXPECT_FLOAT_EQ(initial->View().environment.sky->skyScatterIntensity, 11.0f);
    m_scene.DestroyGameObject(firstId);
    const auto destroyed = ExtractView(settings, cache);
    ASSERT_TRUE(destroyed->View().environment.sunMoon);
    EXPECT_FLOAT_EQ(destroyed->View().environment.sunMoon->sunDiskIntensity, 44.0f);
    EXPECT_NE(m_scene.GetGameObject(secondId), nullptr);
}

namespace {

namespace demand = scene::material_demand_detail;

void ExpectSameMaterialDemand(const demand::Result& actual, const demand::Result& expected)
{
    EXPECT_EQ(actual.reasons, expected.reasons);
    EXPECT_EQ(actual.cameraResult, expected.cameraResult);
    EXPECT_EQ(actual.matchesView, expected.matchesView);
    EXPECT_EQ(actual.cameraEvaluated, expected.cameraEvaluated);
    EXPECT_EQ(actual.numericUnproven, expected.numericUnproven);
}

class MaterialDemandContractTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        m_object.colorEligible = true;
        m_object.lodVisible = true;
        m_object.castShadows = true;
        m_object.layer = 2;
        m_object.boundsCenter = {0, -10, 10};
        m_object.boundsRadius = 1;
        m_item.visible = true;
        m_item.slotVisible = true;
        m_item.EditGeometry().vertexBuffer = {1, 1};
        m_item.EditGeometry().indexBuffer = {2, 1};
        m_item.material.capabilities.blend = renderer::BlendMode::OPAQUE_BLEND;
        // 既知の利用側の判定を固定値で検証する。実際の収集処理はユーザーパスが存在しないことまでは保証しない。
        m_view.consumerScopeCertified = true;
        m_view.materialCoverageKnown = true;
        m_view.culling.frustum = &m_frustum;
    }
    math::Frustum m_frustum;
    scene::material_demand_detail::View m_view;
    renderer::RenderObject m_object;
    renderer::RenderMeshItem m_item;
};

/// @brief Fresh view masks frusta and padding do not mutate geometry.
TEST_F(MaterialDemandContractTest, FreshViewMasksFrustaAndPaddingDoNotMutateGeometry)
{
    const auto outside = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_EQ(outside.cameraResult, renderer::VisibilityResult::FRUSTUM_CULLED);
    EXPECT_FALSE(outside.KnownConsumerPotential());
    m_view.boundsPadding = 10;
    EXPECT_TRUE(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).KnownConsumerPotential());
    m_view.mask = uint32_t{1} << 1;
    EXPECT_FALSE(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).matchesView);
    m_view.mask = uint32_t{1} << 2;
    m_view.boundsPadding = 0;
    m_view.culling.frustum = nullptr;
    EXPECT_TRUE(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).KnownConsumerPotential());
    m_object.lodVisible = false;
    EXPECT_FALSE(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).KnownConsumerPotential());
    EXPECT_VEC3_NEAR(m_object.boundsCenter, (math::Vector3{0, -10, 10}), testkit::kTolerance);
    EXPECT_EQ(m_item.Geometry().vertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{1, 1}));
    EXPECT_TRUE(m_item.visible);
    EXPECT_TRUE(m_item.slotVisible);
}

/// @brief Layer distance and orthographic small object policy use current values.
TEST_F(MaterialDemandContractTest, LayerDistanceAndOrthographicSmallObjectPolicyUseCurrentValues)
{
    m_view.culling.frustum = nullptr;
    m_object.boundsCenter = {0, 0, 10};
    m_view.maxDistance = 5;
    EXPECT_EQ(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).cameraResult,
        renderer::VisibilityResult::DISTANCE_CULLED);
    m_view.maxDistance = 20;
    m_view.hasLayerDistances = true;
    m_view.layerDistances[2] = 4;
    EXPECT_EQ(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).cameraResult,
        renderer::VisibilityResult::DISTANCE_CULLED);
    m_view.hasLayerDistances = false;
    m_view.culling.projectionScaleY = 1;
    m_view.culling.smallObjectScreenHeight = 0.2f;
    EXPECT_EQ(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).cameraResult,
        renderer::VisibilityResult::SMALL_OBJECT_CULLED);
    m_view.culling.orthographic = true;
    EXPECT_EQ(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).cameraResult,
        renderer::VisibilityResult::VISIBLE);
}

/// @brief Off camera directional and punctual shadow potential remain required.
TEST_F(MaterialDemandContractTest, OffCameraDirectionalAndPunctualShadowPotentialRemainRequired)
{
    m_view.directionalShadowPotential = true;
    auto result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_EQ(result.cameraResult, renderer::VisibilityResult::FRUSTUM_CULLED);
    EXPECT_NE(result.reasons & scene::material_demand_detail::DIRECTIONAL_SHADOW_POTENTIAL, 0u);
    m_view.directionalShadowPotential = false;
    m_view.punctualShadowPotential = true;
    result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_NE(result.reasons & scene::material_demand_detail::PUNCTUAL_SHADOW_POTENTIAL, 0u);
    m_object.castShadows = false;
    EXPECT_FALSE(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).KnownConsumerPotential());
    m_object.castShadows = true;
    m_view.maxDistance = 2;
    EXPECT_FALSE(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).KnownConsumerPotential());
}

/// @brief Static probe potential ignores main camera frustum and skinned inputs.
TEST_F(MaterialDemandContractTest, StaticProbePotentialIgnoresMainCameraFrustumAndSkinnedInputs)
{
    m_view.reflectionProbePotential = true;
    m_view.lightProbePotential = true;
    auto result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_NE(result.reasons & scene::material_demand_detail::REFLECTION_PROBE_POTENTIAL, 0u);
    EXPECT_NE(result.reasons & scene::material_demand_detail::LIGHT_PROBE_POTENTIAL, 0u);
    m_item.material.capabilities.blend = renderer::BlendMode::ALPHA_BLEND;
    result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_NE(result.reasons & scene::material_demand_detail::REFLECTION_PROBE_POTENTIAL, 0u);
    EXPECT_EQ(result.reasons & scene::material_demand_detail::LIGHT_PROBE_POTENTIAL, 0u);
    m_object.skinned = true;
    EXPECT_FALSE(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).KnownConsumerPotential());
}

/// @brief Ray and uncertified consumer scope never authorize camera only omission.
TEST_F(MaterialDemandContractTest, RayAndUncertifiedConsumerScopeNeverAuthorizeCameraOnlyOmission)
{
    m_view.rayPotential = true;
    m_view.mask = 0;
    m_object.lodZeroVisible = true;
    auto result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_NE(result.reasons & scene::material_demand_detail::RAY_POTENTIAL, 0u);
    m_object.lodZeroVisible = false;
    m_object.lodSelectionCameraIndependent = true;
    EXPECT_NE(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).reasons
        & scene::material_demand_detail::RAY_POTENTIAL, 0u);
    m_view.rayPotential = false;
    m_view.consumerScopeCertified = false;
    result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_NE(result.reasons & scene::material_demand_detail::UNKNOWN_CONSUMER, 0u);
    EXPECT_FALSE(result.KnownConsumerPotential());
    m_item.visible = false;
    EXPECT_EQ(scene::material_demand_detail::Evaluate(m_view, m_object, m_item).reasons, 0u);
}

/// @brief Nonfinite or extreme values are conservative before math visibility.
TEST_F(MaterialDemandContractTest, NonfiniteOrExtremeValuesAreConservativeBeforeMathVisibility)
{
    m_object.boundsCenter.x = std::numeric_limits<float>::quiet_NaN();
    auto result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_TRUE(result.numericUnproven);
    EXPECT_FALSE(result.cameraEvaluated);
    EXPECT_NE(result.reasons & scene::material_demand_detail::NUMERIC_FALLBACK, 0u);
    m_object.boundsCenter = {1.0e30f, 0, 1};
    result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_TRUE(result.numericUnproven);
    EXPECT_FALSE(result.cameraEvaluated);
    m_object.boundsCenter = {0, -10, 10};
    m_object.boundsRadius = 0;
    result = scene::material_demand_detail::Evaluate(m_view, m_object, m_item);
    EXPECT_EQ(result.cameraResult, renderer::VisibilityResult::VISIBLE);
    EXPECT_TRUE(result.KnownConsumerPotential());
}

/// @brief Shared object visibility matches legacy for mixed slots and skinning.
TEST_F(MaterialDemandContractTest, SharedObjectVisibilityMatchesLegacyForMixedSlotsAndSkinning)
{
    m_view.staticGpuFrustumPossible = true;
    m_view.directionalShadowPotential = true;
    m_view.punctualShadowPotential = true;
    m_view.reflectionProbePotential = true;
    m_view.lightProbePotential = true;
    m_view.rayPotential = true;
    m_object.lodZeroVisible = false;
    m_object.lodSelectionCameraIndependent = true;
    std::array<renderer::RenderMeshItem, 9> slots;
    slots.fill(m_item);
    slots[0].visible = false;
    slots[1].slotVisible = false;
    slots[2].EditGeometry().vertexBuffer = {};
    slots[4].material.capabilities.blend = renderer::BlendMode::ALPHA_BLEND;
    slots[5].EditGeometry().indexBuffer = {};
    slots[6].EditGeometry().vertexBuffer = {};
    slots[6].EditGeometry().skinningVertexBuffer = {3, 1};
    slots[7].EditGeometry().vertexBuffer = {};
    slots[7].EditGeometry().deformedVertexBuffer = {4, 1};
    slots[8].EditGeometry().vertexBuffer = {};

    for (bool skinned : {false, true}) {
        m_object.skinned = skinned;
        for (bool previousSkinning : {false, true}) {
            m_object.previousSkinningValid = previousSkinning;
            for (bool coverageKnown : {false, true}) {
                m_view.materialCoverageKnown = coverageKnown;
                for (bool cameraVisible : {false, true}) {
                    m_object.boundsCenter.y = cameraVisible ? 0.0f : -10.0f;
                    const demand::PreparedView prepared(m_view);
                    demand::ObjectEvaluator evaluator(prepared, m_object);
                    for (const auto& slot : slots)
                        ExpectSameMaterialDemand(evaluator.Evaluate(slot), demand::Evaluate(m_view, m_object, slot));
                }
            }
        }
    }
}

/// @brief Prepared view keeps numeric fallback local to the selected layer.
TEST_F(MaterialDemandContractTest, PreparedViewKeepsNumericFallbackLocalToTheSelectedLayer)
{
    const std::array invalidValues{std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), 1.0e30f, -1.0e30f};
    for (float* field : {&m_view.boundsPadding, &m_view.culling.position.x, &m_view.culling.position.y,
            &m_view.culling.position.z, &m_view.culling.forward.x, &m_view.culling.forward.y,
            &m_view.culling.forward.z, &m_view.culling.projectionScaleY,
            &m_view.culling.smallObjectScreenHeight, &m_view.maxDistance, &m_view.layerDistances[2]}) {
        const float original = *field;
        for (float invalid : invalidValues) {
            *field = invalid;
            const demand::PreparedView prepared(m_view);
            demand::ObjectEvaluator evaluator(prepared, m_object);
            EXPECT_EQ(demand::SafeObjectCulling(prepared, m_object), demand::SafeCulling(m_view, m_object));
            for (int reuse = 0; reuse < 2; ++reuse) {
                const auto actual = evaluator.Evaluate(m_item);
                ExpectSameMaterialDemand(actual, demand::Evaluate(m_view, m_object, m_item));
                EXPECT_TRUE(actual.numericUnproven);
                EXPECT_FALSE(actual.cameraEvaluated);
            }
            auto missingGeometry = m_item;
            missingGeometry.EditGeometry().vertexBuffer = {};
            const auto missing = evaluator.Evaluate(missingGeometry);
            ExpectSameMaterialDemand(missing, demand::Evaluate(m_view, m_object, missingGeometry));
            EXPECT_FALSE(missing.numericUnproven);
            EXPECT_FALSE(missing.cameraEvaluated);
        }
        *field = original;
    }

    m_view.layerDistances[1] = std::numeric_limits<float>::quiet_NaN();
    const demand::PreparedView prepared(m_view);
    demand::ObjectEvaluator evaluator(prepared, m_object);
    const auto actual = evaluator.Evaluate(m_item);
    ExpectSameMaterialDemand(actual, demand::Evaluate(m_view, m_object, m_item));
    EXPECT_FALSE(actual.numericUnproven);
    EXPECT_TRUE(actual.cameraEvaluated);
}

/// @brief Checks prepared view checks every frustum plane before sharing visibility.
TEST_F(MaterialDemandContractTest, PreparedViewChecksEveryFrustumPlaneBeforeSharingVisibility)
{
    for (int axis = 0; axis < 3; ++axis) {
        auto projection = math::Matrix4::Identity();
        projection.m[axis][3] = std::numeric_limits<float>::quiet_NaN();
        m_frustum = math::Frustum::FromViewProjection(projection);
        const demand::PreparedView prepared(m_view);
        demand::ObjectEvaluator evaluator(prepared, m_object);

        EXPECT_EQ(demand::SafeObjectCulling(prepared, m_object), demand::SafeCulling(m_view, m_object));
        const auto actual = evaluator.Evaluate(m_item);
        ExpectSameMaterialDemand(actual, demand::Evaluate(m_view, m_object, m_item));
        EXPECT_TRUE(actual.numericUnproven);
        EXPECT_EQ(actual.reasons, static_cast<uint32_t>(demand::NUMERIC_FALLBACK));
    }
}

/// @brief Shared object visibility matches legacy depth bounds and rejection policies.
TEST_F(MaterialDemandContractTest, SharedObjectVisibilityMatchesLegacyDepthBoundsAndRejectionPolicies)
{
    m_view.culling.frustum = nullptr;
    m_view.culling.projectionScaleY = 1.0f;
    m_view.culling.smallObjectScreenHeight = 0.2f;
    m_object.boundsCenter = {0, 0, 10};
    const auto check = [&] {
        const demand::PreparedView prepared(m_view);
        demand::ObjectEvaluator evaluator(prepared, m_object);
        EXPECT_EQ(demand::SafeObjectCulling(prepared, m_object), demand::SafeCulling(m_view, m_object));
        for (int reuse = 0; reuse < 2; ++reuse)
            ExpectSameMaterialDemand(evaluator.Evaluate(m_item), demand::Evaluate(m_view, m_object, m_item));
    };

    for (bool spherical : {false, true}) {
        m_view.culling.distanceSpherical = spherical;
        for (float depth : {-1.0f, -1.0e-12f, 0.0f, 1.0e-12f, 1.0e-10f, 10.0f, 1.0e10f,
                std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
            m_object.boundsCenter.z = depth;
            check();
        }
    }
    m_object.boundsCenter = {0, 0, 10};
    for (float radius : {-1.0f, 0.0f, 1.0f, 1.0e10f, 1.0e30f, std::numeric_limits<float>::quiet_NaN()}) {
        m_object.boundsRadius = radius;
        check();
    }
    m_object.boundsRadius = 1.0f;
    m_view.maxDistance = 5.0f;
    check();
    m_view.hasLayerDistances = true;
    m_view.layerDistances[2] = 20.0f;
    check();
    m_view.culling.orthographic = true;
    check();
    m_view.culling.frustum = &m_frustum;
    m_object.boundsCenter.y = -10.0f;
    m_view.staticGpuFrustumPossible = true;
    check();
    m_object.lodDither = 0.5f;
    check();
    m_object.lodVisible = false;
    check();
    m_object.lodVisible = true;
    m_view.mask = 0;
    m_view.rayPotential = true;
    check();
    m_view.consumerScopeCertified = false;
    check();
    m_view.mask = UINT32_MAX;
    for (uint32_t layer : {0u, 2u, 31u, 32u, UINT32_MAX}) {
        m_object.layer = layer;
        check();
    }
    m_object.colorEligible = false;
    check();
}

/// @brief Checks independent preparations observe direct changes and keep frozen outer view.
TEST_F(MaterialDemandContractTest, IndependentPreparationsObserveDirectChangesAndKeepFrozenOuterView)
{
    const auto frozenFrustum = m_frustum;
    auto frozenView = m_view;
    frozenView.culling.frustum = &frozenFrustum;
    const auto frozenObject = m_object;
    const demand::PreparedView outerView(frozenView);
    demand::ObjectEvaluator outer(outerView, frozenObject);
    const auto before = outer.Evaluate(m_item);
    EXPECT_EQ(before.reasons, 0u);
    EXPECT_TRUE(before.cameraEvaluated);

    m_frustum = math::Frustum::FromViewProjection(math::Matrix4::Identity());
    m_object.boundsCenter = {0, 0, 0.5f};
    {
        const demand::PreparedView currentView(m_view);
        demand::ObjectEvaluator current(currentView, m_object);
        const auto actual = current.Evaluate(m_item);
        ExpectSameMaterialDemand(actual, demand::Evaluate(m_view, m_object, m_item));
        EXPECT_NE(actual.reasons & demand::COLOR, 0u);
    }
    ExpectSameMaterialDemand(outer.Evaluate(m_item), before);
    ExpectSameMaterialDemand(outer.Evaluate(m_item), demand::Evaluate(frozenView, frozenObject, m_item));

    m_view.mask = 0;
    const demand::PreparedView nextView(m_view);
    demand::ObjectEvaluator next(nextView, m_object);
    const auto changed = next.Evaluate(m_item);
    ExpectSameMaterialDemand(changed, demand::Evaluate(m_view, m_object, m_item));
    EXPECT_FALSE(changed.matchesView);
    EXPECT_FALSE(changed.cameraEvaluated);
}

} /// @note namespace

/// @brief Demand diagnostic candidate preserves mask rejected items and mutable slots.
TEST_F(RenderSceneExtractorMaterialTest, DemandDiagnosticCandidatePreservesMaskRejectedItemsAndMutableSlots)
{
    ASSERT_TRUE(WriteShader("Demand.hlsl", true));
    asset::MaterialAssetAuthoring asset;
    asset.shaderPath = ShaderPath("Demand.hlsl");
    const auto handle = LoadMaterial("Demand.mat", asset);
    ASSERT_TRUE(handle.IsValid());
    auto& slot = AddMaterialObject(handle);
    EditMaterialAuthoring(slot, [&](auto& values) { values.hasBlendModeOverride = true; });
    EditMaterialAuthoring(slot, [&](auto& values) { values.blendModeOverride = renderer::BlendMode::ALPHA_BLEND; });
    renderer::RenderSettings settings;
    scene::RenderFrameGeometryCache cache;
    const auto first = ExtractView(settings, cache, 0);
    ASSERT_EQ(first->Objects().size(), 1u);
    ASSERT_EQ(first->items.size(), 1u);
    EXPECT_TRUE(first->items[0].visible);
    EXPECT_TRUE(first->items[0].slotVisible);
    const auto identity = first->Objects()[0].sourceIndex;
    slot.visible = false;
    const auto second = ExtractView(settings, cache, UINT32_MAX);
    ASSERT_EQ(second->Objects().size(), 1u);
    ASSERT_EQ(second->items.size(), 1u);
    EXPECT_EQ(second->Objects()[0].sourceIndex, identity);
    EXPECT_FALSE(second->items[0].slotVisible);
    EXPECT_TRUE(first->items[0].slotVisible);
    EXPECT_TRUE(slot.Authoring().hasBlendModeOverride);
    EXPECT_EQ(slot.Authoring().blendModeOverride, renderer::BlendMode::ALPHA_BLEND);
}


namespace {
class GuidMeshResolutionTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        m_resources = std::make_unique<renderer::ResourceManager>(m_renderer);
        asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
    }
    void TearDown() override
    {
        asset::AssetManager::UnloadAll();
        m_resources.reset();
        EngineFixture::TearDown();
    }
    std::string MakeReference(const std::string& name)
    {
        const auto path = m_temp.File(name).generic_string();
        WriteModel(path);
        const auto guid = asset::AssetDatabase::GuidFromPath(path);
        EXPECT_FALSE(guid.empty());
        return "guid:" + guid;
    }
    void WriteModel(const std::string& path)
    {
        const int faces = m_marker / 3;
        std::string ply = "ply\nformat ascii 1.0\nelement vertex " + std::to_string(m_marker)
            + "\nproperty float x\nproperty float y\nproperty float z\nelement face " + std::to_string(faces)
            + "\nproperty list uchar int vertex_indices\nend_header\n";
        for (int i = 0; i < faces; ++i) {
            const auto x = std::to_string(i * 2);
            ply += x + " 0 0\n" + x + " 1 0\n" + std::to_string(i * 2 + 1) + " 0 0\n";
        }
        for (int i = 0; i < faces; ++i)
            ply += "3 " + std::to_string(i * 3) + " " + std::to_string(i * 3 + 1) + " " + std::to_string(i * 3 + 2) + "\n";
        EXPECT_TRUE(util::file_io::WriteText(path, ply));
    }
    testkit::TempDir m_temp{ "guid-mesh-resolution" };
    ExtractionCpuRenderer m_renderer;
    std::unique_ptr<renderer::ResourceManager> m_resources;
    int m_marker = 3;
};
} /// @note namespace

/// @brief Repeated GUID loads observe explicit unload and current model contents.
TEST_F(GuidMeshResolutionTest, RepeatedGuidLoadsObserveExplicitUnloadAndCurrentModelContents)
{
    const auto reference = MakeReference("first.ply");
    auto* first = scene::ResolveMeshPath(reference, *m_resources);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->indexCount, 3u);
    EXPECT_EQ(scene::ResolveMeshPath(reference, *m_resources), first);
    m_marker = 6;
    WriteModel(m_temp.File("first.ply").generic_string());
    asset::AssetManager::Unload<asset::Model>(reference);
    auto* second = scene::ResolveMeshPath(reference, *m_resources);
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->indexCount, 6u);
    auto* model = asset::AssetManager::LoadAndGet<asset::Model>(reference);
    ASSERT_NE(model, nullptr);
    auto replacement = std::make_unique<renderer::Mesh>();
    replacement->indexCount = 9;
    model->meshes[0] = std::move(replacement);
    auto* third = scene::ResolveMeshPath(reference, *m_resources);
    ASSERT_NE(third, nullptr);
    EXPECT_EQ(third->indexCount, 9u);
}

/// @brief 起動時に指定したプレハブのメッシュは、初回のインスタンス化より先に読み込まれる。
TEST_F(GuidMeshResolutionTest, StandalonePreparesPrefabGeometryBeforeInstantiation)
{
    const auto model = MakeReference("early.ply");
    const auto prefab = m_temp.File("first.prefab");
    ASSERT_TRUE(util::file_io::WriteText(prefab.generic_string(),
        "[[gameobjects]]\n[gameobjects.MeshRenderer]\nmesh = '" + model + "'\n"));
    const auto manifest = m_temp.File("RuntimeWarmup.toml");
    ASSERT_TRUE(util::file_io::WriteText(manifest.generic_string(), "prefabs = ['Assets/first.prefab']\n"));
    scene::PrepareStandaloneShaders(*m_resources, manifest);
    // 初回ロードがここまで遅れたら、差し替えた方のインデックス数になってしまう。
    m_marker = 12;
    WriteModel(m_temp.File("early.ply").generic_string());
    auto* mesh = scene::ResolveMeshPath(model, *m_resources);
    ASSERT_NE(mesh, nullptr);
    EXPECT_EQ(mesh->indexCount, 3u);
    scene::ReleaseStandaloneShaders(*m_resources);
}

/// @brief 先読み済みでもファイルの差し替え・削除による生成エラーを隠さない。
TEST_F(GuidMeshResolutionTest, PreparedPrefabObservesReplacementAndRemoval)
{
    const auto prefab = m_temp.File("changed.prefab");
    const auto manifest = m_temp.File("RuntimeWarmup.toml");
    ASSERT_TRUE(util::file_io::WriteText(prefab.generic_string(), "[[gameobjects]]\nname = 'one'\n"));
    ASSERT_TRUE(util::file_io::WriteText(manifest.generic_string(), "prefabs = ['Assets/changed.prefab']\n"));
    scene::PrepareStandaloneShaders(*m_resources, manifest);
    scene::Scene world;
    world.SetResourceManager(m_resources.get());
    scene::GameObject* object = nullptr;
    const auto stamp = std::filesystem::last_write_time(prefab);
    ASSERT_TRUE(util::file_io::WriteText(prefab.generic_string(), "gameobjects = []\n"));
    std::filesystem::last_write_time(prefab, stamp + std::chrono::seconds(2));
    using Lifecycle = scene::managed_detail::ManagedObjectLifecycle;
    EXPECT_EQ(Lifecycle::Instantiate(world, prefab.generic_string(), object), scene::ManagedBridgeStatus::INVALID_ARGUMENT);
    ASSERT_TRUE(std::filesystem::remove(prefab));
    EXPECT_EQ(Lifecycle::Instantiate(world, prefab.generic_string(), object), scene::ManagedBridgeStatus::NOT_FOUND);
    EXPECT_EQ(object, nullptr);
    scene::ReleaseStandaloneShaders(*m_resources);
}

/// @brief GUID を持たない配置メッシュは通常のパスで読み、毎フレームのパス解決を省く。
TEST_F(GuidMeshResolutionTest, RepeatedDirectMeshLoadsSkipPathResolutionAndObserveUnload)
{
    struct MeshFile {
        asset::FzMeshHeader header{{'F', 'Z', 'M', 'H'}, 1u, 0u, 3u, 3u, {}, 1.0f}; ///< 頂点と索引の件数を指定するヘッダー。
        std::array<asset::FzVertexV1, 3> vertices{}; ///< テスト用の静的頂点。
        std::array<uint32_t, 6> indices{0, 1, 2, 2, 1, 0}; ///< 再ロード時の件数変更用に 2 三角形を保持する。
    } file;
    const auto meshFile = m_temp.File("placed.mesh");
    ASSERT_TRUE(util::file_io::WriteBinary(meshFile, &file, sizeof(file)));
    const std::string reference = "Assets/placed.mesh";
    const auto* first = scene::ResolveMeshPath(reference, *m_resources);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->indexCount, 3u);

    // 無関係な資産の初回登録で、配置済みの全メッシュを再解決しない。
    const auto unrelated = m_temp.File("signal.mat").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(unrelated, "signal"));
    const auto revision = asset::AssetDatabase::Revision();
    ASSERT_FALSE(asset::AssetDatabase::GuidFromPath(unrelated).empty());
    ASSERT_GT(asset::AssetDatabase::Revision(), revision);

    const bool wasEnabled = profiler::Profiler::IsEnabled();
    profiler::Profiler::SetEnabled(true);
    profiler::Profiler::BeginFrame();
    const auto* second = scene::ResolveMeshPath(reference, *m_resources);
    profiler::Profiler::EndFrame();
    const auto& records = profiler::Profiler::GetLastFrameRecords();
    const bool resolvedAgain = std::any_of(records.begin(), records.end(), [](const auto& record) {
        return std::string_view(record.name) == "ResolveMeshPath::ResolveReference";
    });
    profiler::Profiler::SetEnabled(wasEnabled);
    EXPECT_EQ(second, first);
    EXPECT_FALSE(resolvedAgain);

    // 明示的にアンロードした場合は古いメッシュを返さず、ディスクの現在値を読み直す。
    asset::AssetManager::Unload<asset::Model>(reference);
    file.header.indexCount = 6u;
    ASSERT_TRUE(util::file_io::WriteBinary(meshFile, &file, sizeof(file)));
    const auto* reloaded = scene::ResolveMeshPath(reference, *m_resources);
    ASSERT_NE(reloaded, nullptr);
    EXPECT_EQ(reloaded->indexCount, 6u);
}

/// @brief Stable GUID follows index moves and old path hints.
TEST_F(GuidMeshResolutionTest, StableGuidFollowsIndexMovesAndOldPathHints)
{
    const auto reference = MakeReference("before.ply");
    auto* before = scene::ResolveMeshPath(reference, *m_resources);
    ASSERT_NE(before, nullptr);
    EXPECT_EQ(before->indexCount, 3u);
    const auto oldPath = m_temp.File("before.ply").generic_string();
    const auto newPath = m_temp.File("after.ply").generic_string();
    std::error_code error;
    std::filesystem::rename(oldPath, newPath, error);
    ASSERT_FALSE(error);
    std::filesystem::rename(oldPath + ".meta", newPath + ".meta", error);
    ASSERT_FALSE(error);
    asset::AssetDatabase::OnAssetMoved(oldPath, newPath);
    m_marker = 12;
    WriteModel(newPath);
    auto* after = scene::ResolveMeshPath(reference + "|" + oldPath, *m_resources);
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(after->indexCount, 12u);
    EXPECT_EQ(scene::ResolveMeshPath(reference, *m_resources), after);
}

/// @brief Project retirement does not revive cached model handles.
TEST_F(GuidMeshResolutionTest, ProjectRetirementDoesNotReviveCachedModelHandles)
{
    const auto reference = MakeReference("retired.ply");
    ASSERT_NE(scene::ResolveMeshPath(reference, *m_resources), nullptr);
    asset::AssetManager::UnloadAll();
    asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
    m_marker = 15;
    WriteModel(m_temp.File("retired.ply").generic_string());
    auto* current = scene::ResolveMeshPath(reference, *m_resources);
    ASSERT_NE(current, nullptr);
    EXPECT_EQ(current->indexCount, 15u);
}

/// @brief Dense geometry keeps chunk edges shared mesh edits and snapshot ownership.
TEST_F(RenderSceneExtractorTest, DenseGeometryKeepsChunkEdgesSharedMeshEditsAndSnapshotOwnership)
{
    m_mesh.vertexBuffer = {3, 2};
    m_mesh.indexBuffer = {4, 2};
    m_mesh.vertexCount = 42;
    m_mesh.indexCount = 63;
    m_mesh.boundsCenter = {1, 2, 3};
    m_mesh.boundsRadius = 4;
    m_mesh.boundsExtents = {2, 2, 2};
    std::vector<scene::EntityID> ids;
    for (int i = 0; i < 131; ++i) {
        auto& owner = StaticObject();
        ids.push_back(owner.GetID());
        owner.transform.position = {static_cast<float>(i), 0, 0};
        owner.transform.scale = {-2, 3, 1};
    }
    scene::FlushWorldTransforms(m_scene);
    const auto first = CollectSceneMeshInputs(m_scene, 20);
    ASSERT_EQ(first.Objects().size(), ids.size());
    ASSERT_EQ(first.items.size(), ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        EXPECT_EQ(first.Objects()[i].sourceIndex, ids[i].index);
        EXPECT_EQ(first.items[i].Geometry().objectIndex, i);
        EXPECT_EQ(first.items[i].Geometry().vertexCount, 42u);
        EXPECT_EQ(first.items[i].Geometry().boundsRadius, 12.0f);
        EXPECT_VEC3_NEAR(first.items[i].Geometry().boundsCenter, (math::Vector3{static_cast<float>(i)-2, 6, 3}), 0.0f);
    }
    m_mesh.vertexCount = 87;
    m_mesh.indexCount = 120;
    m_mesh.vertexBuffer = {9, 4};
    m_mesh.boundsRadius = 2;
    m_mesh.boundsCenter = {2, 0, 0};
    m_scene.GetGameObject(ids[64])->SetActive(false);
    const auto second = CollectSceneMeshInputs(m_scene, 20);
    ASSERT_EQ(second.items.size(), ids.size()-1);
    EXPECT_EQ(second.Objects()[64].sourceIndex, ids[65].index);
    EXPECT_EQ(second.items[64].Geometry().objectIndex, 64u);
    EXPECT_EQ(second.items[64].Geometry().vertexBuffer, m_mesh.vertexBuffer);
    EXPECT_EQ(second.items[64].Geometry().vertexCount, 87u);
    EXPECT_EQ(second.items[64].Geometry().boundsRadius, 6.0f);
    EXPECT_EQ(first.items[64].Geometry().vertexCount, 42u);
    EXPECT_EQ(first.items[64].Geometry().vertexBuffer, (renderer::ResourceHandle<renderer::BufferTag>{3, 2}));
    EXPECT_EQ(first.items[64].Geometry().boundsRadius, 12.0f);
}

/// @brief Published snapshots stay immutable when the world is edited directly.
TEST_F(RenderStaticGeometryCacheTest, PublishedSnapshotsStayImmutableWhenTheWorldIsEditedDirectly)
{
    StaticObject();
    auto& moving = StaticObject();
    StaticObject();
    const auto warm = Warm();
    const auto unchanged = CollectSceneMeshInputs(m_scene, 11);

    moving.transform.worldPosition = {19, 2, 3};
    const auto moved = CollectSceneMeshInputs(m_scene, 12);
    EXPECT_VEC3_NEAR(moved.Objects()[1].boundsCenter, (math::Vector3{19, 2, 3}), 0.0f);
    EXPECT_VEC3_NEAR(warm.Objects()[1].boundsCenter, math::Vector3::ZERO, 0.0f);
}

/// @brief Follows parent propagation and raw transform restore without notifications.
TEST_F(RenderStaticGeometryCacheTest, FollowsParentPropagationAndRawTransformRestoreWithoutNotifications)
{
    auto& parent = StaticObject();
    auto& child = StaticObject();
    child.SetParent(parent);
    child.transform.position = {2, 0, 0};
    scene::FlushWorldTransforms(m_scene);
    const auto saved = parent.transform;
    (void)Warm();
    parent.transform.position = {5, 0, 0};
    scene::FlushWorldTransforms(parent);
    const auto moved = CollectSceneMeshInputs(m_scene, 11);
    EXPECT_VEC3_NEAR(moved.Objects()[1].boundsCenter, (math::Vector3{7, 0, 0}), 0.0f);

    // Undo restores the public Transform value before the existing hierarchy flush.
    parent.transform = saved;
    scene::FlushWorldTransforms(m_scene);
    const auto restored = CollectSceneMeshInputs(m_scene, 12);
    EXPECT_VEC3_NEAR(restored.Objects()[1].boundsCenter, (math::Vector3{2, 0, 0}), 0.0f);
    EXPECT_VEC3_NEAR(moved.Objects()[1].boundsCenter, (math::Vector3{7, 0, 0}), 0.0f);
}

/// @brief Updates every owner of directly edited shared mesh bounds.
TEST_F(RenderStaticGeometryCacheTest, UpdatesEveryOwnerOfDirectlyEditedSharedMeshBounds)
{
    m_mesh.boundsRadius = 2;
    StaticObject();
    auto& second = StaticObject();
    second.transform.worldPosition = {10, 0, 0};
    const auto warm = Warm();
    m_mesh.boundsCenter = {3, 1, 0};
    m_mesh.boundsRadius = 7;
    const auto edited = CollectSceneMeshInputs(m_scene, 11);
    EXPECT_VEC3_NEAR(edited.Objects()[0].boundsCenter, (math::Vector3{3, 1, 0}), 0.0f);
    EXPECT_VEC3_NEAR(edited.Objects()[1].boundsCenter, (math::Vector3{13, 1, 0}), 0.0f);
    EXPECT_FLOAT_EQ(edited.Objects()[1].boundsRadius, 7);
    EXPECT_FLOAT_EQ(warm.Objects()[1].boundsRadius, 2);
}

/// @brief Follows order, component lifetime, entity reuse and empty transitions.
TEST_F(RenderStaticGeometryCacheTest, FollowsOrderComponentLifetimeEntityReuseAndEmptyTransitions)
{
    auto& first = StaticObject();
    auto& second = StaticObject();
    const auto secondId = second.GetID();
    const auto warm = Warm();
    ASSERT_TRUE(second.SetSiblingIndex(0));
    const auto reordered = CollectSceneMeshInputs(m_scene, 11);
    EXPECT_EQ(reordered.Objects()[0].sourceIndex, secondId.index);

    second.RemoveComponent<scene::MeshRenderer>();
    second.AddComponent<scene::MeshRenderer>().mesh = &m_mesh;
    const auto replaced = CollectSceneMeshInputs(m_scene, 12);
    EXPECT_EQ(replaced.Objects().size(), 2u);
    ASSERT_TRUE(m_scene.DestroyGameObject(secondId));
    auto& reused = StaticObject();
    EXPECT_EQ(reused.GetID().index, secondId.index);
    EXPECT_NE(reused.GetID().generation, secondId.generation);
    const auto recreated = CollectSceneMeshInputs(m_scene, 13);
    ASSERT_EQ(recreated.Objects().size(), 2u);
    EXPECT_TRUE(std::any_of(recreated.Objects().begin(), recreated.Objects().end(), [&](const auto& object) {
        return object.sourceIndex == reused.GetID().index && object.sourceGeneration == reused.GetID().generation;
    }));
    first.SetActive(false);
    reused.SetActive(false);
    EXPECT_TRUE(CollectSceneMeshInputs(m_scene, 14).Objects().empty());
    EXPECT_TRUE(CollectSceneMeshInputs(m_scene, 15).Objects().empty());
    EXPECT_EQ(warm.Objects().size(), 2u);
}

/// @brief Rebuilds after serializer restoration and scene generation change.
TEST_F(RenderStaticGeometryCacheTest, RebuildsAfterSerializerRestorationAndSceneGenerationChange)
{
    auto& owner = StaticObject();
    owner.transform.position = {3, 4, 5};
    scene::FlushWorldTransforms(m_scene);
    const auto warm = Warm();
    const auto text = scene::SceneSerializer::SaveToText(m_scene);
    ASSERT_FALSE(text.empty());
    auto loaded = scene::SceneSerializer::LoadDataFromText(text, "");
    ASSERT_NE(loaded, nullptr);
    auto* restoredOwner = loaded->Find("Mesh");
    ASSERT_NE(restoredOwner, nullptr);
    ASSERT_NE(restoredOwner->GetComponent<scene::MeshRenderer>(), nullptr);
    restoredOwner->GetComponent<scene::MeshRenderer>()->mesh = &m_mesh;
    m_scene = std::move(*loaded);
    scene::FlushWorldTransforms(m_scene);
    const auto restored = CollectSceneMeshInputs(m_scene, 11);
    EXPECT_NE(restored.sceneGeneration, warm.sceneGeneration);
    ASSERT_EQ(restored.Objects().size(), 1u);
    EXPECT_VEC3_NEAR(restored.Objects()[0].boundsCenter, (math::Vector3{3, 4, 5}), 0.0f);
    EXPECT_VEC3_NEAR(warm.Objects()[0].boundsCenter, (math::Vector3{3, 4, 5}), 0.0f);
}

/// @brief Follows skinned bounds on every extraction.
TEST_F(RenderStaticGeometryCacheTest, FollowsSkinnedBoundsOnEveryExtraction)
{
    StaticObject();
    auto& owner = SkinnedObject();
    auto& animator = owner.AddComponent<scene::AnimatorComponent>();
    animator.skinnedBoundsCenter = {1, 0, 0};
    animator.skinnedBoundsRadius = 3;
    const auto warm = Warm();
    animator.skinnedBoundsCenter = {9, 2, 3};
    animator.skinnedBoundsRadius = 8;
    const auto animated = CollectSceneMeshInputs(m_scene, 11);
    EXPECT_VEC3_NEAR(animated.Objects()[1].boundsCenter, (math::Vector3{9, 2, 3}), 0.0f);
    EXPECT_FLOAT_EQ(animated.Objects()[1].boundsRadius, 11);
    EXPECT_FLOAT_EQ(warm.Objects()[1].boundsRadius, 6);
}

/// @brief Follows consecutive motion and the dense fallback until the objects stop.
TEST_F(RenderStaticGeometryCacheTest, FollowsConsecutiveMotionAndDenseFallbackUntilObjectsStop)
{
    std::array<scene::EntityID, 128> ids;
    for (auto& id : ids) id = StaticObject().GetID();
    (void)Warm(1);
    for (uint64_t frame = 2; frame <= 6; ++frame) {
        for (auto id : ids) {
            auto& pose = m_scene.GetGameObject(id)->transform;
            pose.SetWorldPosition({static_cast<float>(frame), pose.worldPosition.y, pose.worldPosition.z});
        }
        const auto moving = CollectSceneMeshInputs(m_scene, frame);
        EXPECT_FLOAT_EQ(moving.Objects().back().boundsCenter.x, static_cast<float>(frame));
    }
    renderer::RenderInputs stopped;
    for (uint64_t frame = 7; frame <= 26; ++frame)
        stopped = CollectSceneMeshInputs(m_scene, frame);
    EXPECT_FLOAT_EQ(stopped.Objects().back().boundsCenter.x, 6);
}

/// @brief キャッシュ退役後のビューを編集しても、元の姿勢・選択添字を保持する。
TEST_F(RenderSceneExtractorMaterialTest, EditingRetiredViewDetachesGeometryAndSelection)
{
    const auto entity = StaticObject().GetID();
    renderer::RenderSettings settings;
    settings.selection.selectedObjects = {{entity.index, entity.generation}};
    const auto original = [&] {
        scene::RenderFrameGeometryCache cache;
        return ExtractView(settings, cache);
    }();
    ASSERT_EQ(original->Objects().size(), 1u);
    ASSERT_TRUE(original->PublishedMeshSelection().has_value());
    ASSERT_EQ(original->PublishedMeshSelection()->size(), 1u);
    auto edited = *original;
    EXPECT_EQ(edited.Objects().data(), original->Objects().data());
    EXPECT_FALSE(edited.PublishedMeshSelection().has_value());
    const float radius = original->Objects()[0].boundsRadius;
    edited.geometry.EditObjects()[0].boundsRadius = radius + 1;
    edited.EditView().selection.EditFlags() = {0};
    EXPECT_NE(edited.Objects().data(), original->Objects().data());
    EXPECT_FLOAT_EQ(edited.Objects()[0].boundsRadius, radius + 1);
    EXPECT_FLOAT_EQ(original->Objects()[0].boundsRadius, radius);
    EXPECT_TRUE(original->IsObjectSelected(0));
    EXPECT_FALSE(edited.IsObjectSelected(0));
}

} /// @note namespace fbzz::tests
