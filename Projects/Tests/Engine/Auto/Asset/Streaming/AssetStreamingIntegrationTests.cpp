/// @file    AssetStreamingIntegrationTests.cpp
/// @brief   配布キャッシュの実ロードと描画利用権による常駐・解放を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/MaterialAuthoring.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/PlayAssetLoadScope.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Asset/Streaming/TextureStreamCache.hpp>
#include <Engine/Asset/Streaming/TextureStreamChannel.hpp>
#include <TestKit/Engine/LogSinks.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include "../../../../../Engine/src/Rendering/Extraction/MaterialSlotSync.hpp"
#include <functional>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Material/MatAssetImporter.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Assets/ScriptMaterialProxy.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServicesBridge.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/Rendering/ManagedMaterialTransfers.hpp"
#include "../../../../../Engine/src/Scene/Managed/Services/ManagedServiceCall.hpp"
#include <bit>
#include <array>
#include <cstring>
#include <limits>
#include <fstream>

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


class CpuTexture final : public renderer::ITexture {
public:
    CpuTexture(uint32_t width, uint32_t height) : m_width(width), m_height(height) {}
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }

private:
    uint32_t m_width, m_height;
};
class CpuMaterialShader final : public renderer::IShader {
public:
    explicit CpuMaterialShader(std::string path) : m_path(std::move(path)) {
        renderer::ShaderVarDesc values;
        values.name = "values";
        values.varClass = renderer::ShaderVarClass::Vector;
        values.varType = renderer::ShaderVarType::UInt;
        values.columns = 4;
        values.elements = 2251;
        values.arrayStride = 16;
        values.size = 9004 * 4;
        renderer::ShaderVarDesc matrix;
        matrix.name = "matrix";
        matrix.varClass = renderer::ShaderVarClass::Matrix;
        matrix.rows = matrix.columns = 4;
        matrix.rowMajor = true;
        matrix.offset = values.size;
        matrix.size = 64;
        m_descriptor.vars = {values, matrix};
        m_descriptor.cbufferSize = values.size + 64;
    }
    const std::string& GetPath() const override { return m_path; }
    const renderer::ShaderDescriptor& GetDescriptor() const override { return m_descriptor; }

private:
    std::string m_path;
    renderer::ShaderDescriptor m_descriptor;
};
/// @note A real SyncMaterialSlotPrepared call needs a native descriptor and CB shadow; unrelated streaming fixtures keep their original renderer behavior.
class CpuPathMaterialShader final : public renderer::IShader {
public:
    CpuPathMaterialShader(std::string path, std::function<void()>& callback):m_path(std::move(path)),m_callback(callback)
    {
        renderer::ShaderVarDesc albedo;
        albedo.name = "albedo";
        albedo.varClass = renderer::ShaderVarClass::Vector;
        albedo.columns = 4;
        albedo.size = 16;
        renderer::ShaderVarDesc tiling;
        tiling.name = "uvTiling";
        tiling.varClass = renderer::ShaderVarClass::Vector;
        tiling.columns = 2;
        tiling.offset = 16;
        tiling.size = 8;
        renderer::ShaderVarDesc offset=tiling;
        offset.name = "uvOffset";
        offset.offset = 24;
        m_descriptor.vars={albedo,tiling,offset};
        m_descriptor.textureMaskOffset = 32;
        m_descriptor.cbufferSize = 80;
        for(uint32_t index=0;index<renderer::kMaterialTextureSlotCount;++index)
            m_descriptor.textures.push_back({renderer::kMaterialTextureSlots[index].field,index,36+index*4});
    }
    const std::string& GetPath() const override { return m_path; }
    const renderer::ShaderDescriptor& GetDescriptor() const override
    {
        auto callback = std::move(m_callback);
        if (callback) {
            callback();
        }
        return m_descriptor;
    }
private:
    std::string m_path;
    renderer::ShaderDescriptor m_descriptor;
    std::function<void()>& m_callback;
};
class CpuPathMaterialBuffer final : public renderer::IConstantBuffer {
public:
    CpuPathMaterialBuffer(size_t size,std::vector<uint8_t>& uploaded):m_size(size),m_uploaded(uploaded){}
    size_t GetSize() const override { return m_size; }
    void Update(const void* data,size_t size) override
    {
        ASSERT_LE(size,m_size);
        m_uploaded.resize(size);
        if (size != 0) {
            std::memcpy(m_uploaded.data(), data, size);
        }
    }
private:
    size_t m_size;
    std::vector<uint8_t>& m_uploaded;
};

class StreamingCpuRenderer final : public renderer::IRenderer {
public:
    int fileLoads = 0;
    int memoryLoads = 0;
    bool materialPathFixture=false;
    std::function<void()> beforeTextureCreate;
    std::function<void()> beforeMaterialDescriptor;
    std::vector<uint8_t> materialUpload;
    void RunTextureCallback()
    {
        auto callback=std::move(beforeTextureCreate);
        if (callback) {
            callback();
        }
    }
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
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string& path) override {
        if (path == "ManagedMaterialFixture.hlsl") {
            return std::make_unique<CpuMaterialShader>(path);
        }
        if(materialPathFixture && path.ends_with("MaterialPathScratchFixture.hlsl")) {
            return std::make_unique<CpuPathMaterialShader>(path, beforeMaterialDescriptor);
        }
        return {};
    }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t size) override {
        return materialPathFixture?std::make_unique<CpuPathMaterialBuffer>(size,materialUpload):nullptr;
    }
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void*, size_t size, uint32_t stride) override
    { return {}; }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void*, uint32_t count) override
    { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override
    {
        RunTextureCallback();
        ++fileLoads;
        return std::make_unique<CpuTexture>(16, 16);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t width, uint32_t height) override
    {
        RunTextureCallback();
        ++memoryLoads;
        return std::make_unique<CpuTexture>(width, height);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromDataMips(const renderer::TextureMipData* mips, uint32_t count) override {
        if (!mips || count == 0) {
            return {};
        }
        RunTextureCallback();
        ++memoryLoads;
        return std::make_unique<CpuTexture>(mips[0].width, mips[0].height);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
};
class AssetStreamingIntegrationTest : public testkit::EngineFixture {
protected:
    testkit::TempDir m_temp{"StreamIntegration"};
    StreamingCpuRenderer m_renderer;
    renderer::ResourceManager m_resources{m_renderer};
    void SetUp() override {
        testkit::EngineFixture::SetUp();
        asset::AssetManager::Init(m_resources, m_temp.File("Assets/").generic_string());
        asset::AssetStreamer::Config config;
        config.evictionGracePumps = 1;
        asset::AssetStreamer::Engine().Configure(config);
        asset::StreamedTextureResolver::Engine().SetReleaseAfterFrames(1);
    }
    void TearDown() override {
        asset::AssetManager::UnloadAll();
        asset::AssetStreamer::Engine().Configure({});
        asset::StreamedTextureResolver::Engine().SetReleaseAfterFrames(300);
        testkit::EngineFixture::TearDown();
    }
    std::string TexturePath() {
        const auto path = m_temp.File("sample.tga");
        std::ofstream file(path, std::ios::binary);
        const uint8_t header[18] = {0,0,2,0,0,0,0,0,0,0,0,0,16,0,16,0,32,0x28};
        file.write(static_cast<const char*>(static_cast<const void*>(header)), sizeof(header));
        for (unsigned i = 0; i < 1024; ++i) file.put(static_cast<char>(i % 256));
        return path.generic_string();
    }
};

class MaterialPathScratchTest : public AssetStreamingIntegrationTest {
protected:
    void SetUp() override
    {
        AssetStreamingIntegrationTest::SetUp();
        m_renderer.materialPathFixture=true;
        auto& resolver=asset::StreamedTextureResolver::Engine();
        m_savedPolicy=resolver.GetMissPolicy();
        resolver.SetMissPolicy(asset::StreamedTextureResolver::MissPolicy::Synchronous);
    }
    void TearDown() override
    {
        m_renderer.beforeTextureCreate={};
        m_renderer.beforeMaterialDescriptor={};
        asset::StreamedTextureResolver::Engine().SetMissPolicy(m_savedPolicy);
        AssetStreamingIntegrationTest::TearDown();
    }
    std::string MakeTexture(const std::string& name)
    {
        const auto path=m_temp.File(name);
        std::ofstream file(path,std::ios::binary);
        const uint8_t header[18]={0,0,2,0,0,0,0,0,0,0,0,0,16,0,16,0,32,0x28};
        file.write(static_cast<const char*>(static_cast<const void*>(header)),sizeof(header));
        for(unsigned index=0;index<1024;++index)file.put(static_cast<char>(index%256));
        file.close();
        std::string error;
        EXPECT_TRUE(asset::texturecache::BakeDistributionTexture(path.generic_string(),error))<<error;
        return path.generic_string();
    }
    asset::AssetHandle<asset::MaterialAsset> MakeMaterial(const std::string& name)
    {
        asset::MaterialAssetAuthoring material;
        material.shaderPath="MaterialPathScratchFixture.hlsl";
        material.params["albedo"]={0.2f,0.3f,0.4f,1.0f};
        const auto path=m_temp.File(name).generic_string();
        EXPECT_TRUE(asset::SaveMaterialAssetToFile(path,material));
        return asset::AssetManager::Load<asset::MaterialAsset>(path);
    }
    /// @note The native synchronization path requires the same explicit surface metadata as the existing nested-sync fixture.
    std::string MakeMaterialShader()
    {
        const auto shaderPath = m_temp.File("MaterialPathScratchFixture.hlsl").generic_string();
        EXPECT_TRUE(util::file_io::WriteText(shaderPath, "float4 PSMain() : SV_Target { return 1; }\n"));
        EXPECT_TRUE(util::file_io::WriteText(shaderPath + ".meta",
            "[meta]\nguid='00000000000000000000000000000011'\n[shader]\nversion=1\n"
            "vertex='standard_surface_v1'\nsurface='lambert_v1'\nopacity='opaque_v1'\nvariants='standard_surface_v1'\n"));
        return shaderPath;
    }
    uint32_t TextureMask(const renderer::Material& material)
    {
        uint32_t result=0;
        if (material.paramData.size() >= 36) {
            std::memcpy(&result, material.paramData.data() + 32, 4);
        }
        return result;
    }
private:
    asset::StreamedTextureResolver::MissPolicy m_savedPolicy=asset::StreamedTextureResolver::MissPolicy::Placeholder;
};

/// @note Exercises the actual AssetManager::Load importer boundary without introducing production test access.
class RelocatingMaterialImporter final : public asset::IAssetImporter<asset::MaterialAsset> {
public:
    explicit RelocatingMaterialImporter(std::string shaderPath) : m_shaderPath(std::move(shaderPath)) {}
    std::function<void()> beforeImport;
    std::unique_ptr<asset::MaterialAsset> Import(const std::string&, renderer::ResourceManager*) override
    {
        auto callback = std::move(beforeImport);
        if (callback) {
            callback();
        }
        asset::MaterialAssetAuthoring values;
        values.shaderPath = m_shaderPath;
        values.params["albedo"] = {0.2f, 0.3f, 0.4f, 1.0f};
        return std::make_unique<asset::MaterialAsset>(values);
    }
private:
    std::string m_shaderPath;
};

/// @brief Material load reacquires relocated and replaced selected slots.
TEST_F(MaterialPathScratchTest, MaterialLoadReacquiresRelocatedAndReplacedSelectedSlots)
{
    // This fixture's Init installs MatAssetImporter in the DLL; restore that known dependency on every exit.
    struct RestoreImporter final {
        ~RestoreImporter() { asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::make_unique<asset::MatAssetImporter>()); }
    } restore;
    auto importer = std::make_unique<RelocatingMaterialImporter>(MakeMaterialShader());
    auto* callbacks = importer.get();
    asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::move(importer));
    const auto firstPath = m_temp.File("MoveOnLoad.mat").generic_string();
    const auto stalePath = m_temp.File("ReplaceOnLoad.mat").generic_string();
    const auto replacementPath = m_temp.File("CurrentAfterLoad.mat").generic_string();
    scene::MaterialComponent component;
    component.ResizeSlots(2);
    component.RawSlotAt(1).SetMaterialPath(firstPath);
    const auto movedSnapshot = component.RawSlotAt(1).ReadAuthoring();
    const size_t previousCapacity = component.extraSlots.capacity();
    bool moved = false;
    callbacks->beforeImport = [&] {
        component.extraSlots.reserve(previousCapacity + 16u);
        moved = true;
    };
    // 材質資産の同期 (読み込み) は準備の前の同期段で行う。読み込み中にスロットが移動しても、番号で取り直す。
    ASSERT_TRUE(component.SyncRawMaterialAsset(1));
    const auto* first = scene::SyncMaterialSlotPrepared(component, 1, m_resources, false, 200, nullptr);
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(moved);
    EXPECT_GT(component.extraSlots.capacity(), previousCapacity);
    EXPECT_EQ(component.RawSlotAt(1).ReadAuthoring(), movedSnapshot);
    EXPECT_TRUE(component.RawSlotAt(1).GetMaterialAsset().IsValid());
    float color = 0;
    std::memcpy(&color, first->paramData.data(), sizeof(color));
    EXPECT_FLOAT_EQ(color, 0.2f);

    component.RawSlotAt(1).SetMaterialPath(stalePath);
    const auto replacedSnapshot = component.RawSlotAt(1).ReadAuthoring();
    bool replaced = false;
    callbacks->beforeImport = [&] {
        component.RawSlotAt(1) = scene::MaterialSlot{};
        component.RawSlotAt(1).SetMaterialPath(replacementPath);
        EditMaterialAuthoring(component.RawSlotAt(1), [&](auto& values) {
            values.paramOverrides["albedo"] = {0.75f, 0.6f, 0.5f, 1.0f};
        });
        replaced = true;
    };
    // 読み込み中にスロットが差し替えられると 1 回目は古い版を公開せず、2 回目の同期で現在のパスを読み込む。
    (void)component.SyncRawMaterialAsset(1);
    ASSERT_TRUE(component.SyncRawMaterialAsset(1));
    const auto* current = scene::SyncMaterialSlotPrepared(component, 1, m_resources, false, 75, nullptr);
    ASSERT_NE(current, nullptr);
    ASSERT_TRUE(replaced);
    EXPECT_NE(component.RawSlotAt(1).ReadAuthoring()->OwnerToken(), replacedSnapshot->OwnerToken());
    EXPECT_EQ(component.RawSlotAt(1).GetMaterialPath(), replacementPath);
    EXPECT_EQ(component.RawSlotAt(1).GetMaterialAsset(), asset::AssetManager::Load<asset::MaterialAsset>(replacementPath));
    EXPECT_EQ(replacedSnapshot->Data().materialPath, stalePath);
    EXPECT_TRUE(replacedSnapshot->Data().paramOverrides.empty());
    std::memcpy(&color, current->paramData.data(), sizeof(color));
    EXPECT_FLOAT_EQ(color, 0.75f);
    EXPECT_EQ(m_renderer.materialUpload, current->paramData);
}

/// @brief Managed transfer reacquires load owners and honors reflection callback cancellation.
TEST_F(MaterialPathScratchTest, ManagedTransferReacquiresLoadOwnersAndHonorsReflectionCallbackCancellation)
{
    // This fixture's Init installs MatAssetImporter in the DLL; restore that known dependency on every exit.
    struct RestoreImporter final {
        ~RestoreImporter() { asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::make_unique<asset::MatAssetImporter>()); }
    } restore;
    auto importer = std::make_unique<RelocatingMaterialImporter>(MakeMaterialShader());
    auto* callbacks = importer.get();
    asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::move(importer));
    scene::Scene testScene;
    testScene.SetResourceManager(&m_resources);
    auto& target = testScene.CreateGameObject("MaterialTransferOwner");
    auto& component = target.AddComponent<scene::MaterialComponent>();
    component.ResizeSlots(2);
    component.RawSlotAt(1).SetMaterialPath(m_temp.File("TransferMove.mat").generic_string());
    scene::Script caller;
    caller.SetContext(&testScene, &target);
    scene::managed_detail::ManagedMaterialTransfers transfers;
    scene::ManagedBridgeRequest request;
    request.index = 30;
    request.flags = 1;
    request.callId = 13;
    request.ownerId = 9;
    request.instanceId = 11;
    request.generation = 7;
    scene::managed_detail::ManagedServiceResult result;
    const std::array<std::string, 1> property = {"albedo"};
    const auto initial = component.RawSlotAt(1).ReadAuthoring();
    const size_t capacity = component.extraSlots.capacity();
    bool moved = false;
    callbacks->beforeImport = [&] { component.extraSlots.reserve(capacity + 16u); moved = true; };
    ASSERT_EQ(transfers.Open(scene::managed_detail::ManagedServiceCall{testScene, caller, caller, target, nullptr, request, 1, {}, property, false}, result), scene::ManagedBridgeStatus::OK);
    ASSERT_TRUE(moved);
    EXPECT_GT(component.extraSlots.capacity(), capacity);
    EXPECT_GT(result.integer, 0);
    EXPECT_EQ(result.text, std::vector<std::string>{"4"});
    EXPECT_EQ(component.RawSlotAt(1).ReadAuthoring(), initial);

    const auto replacementPath = m_temp.File("TransferReplacement.mat").generic_string();
    component.RawSlotAt(1).SetMaterialPath(replacementPath);
    const auto replaced = component.RawSlotAt(1).ReadAuthoring();
    callbacks->beforeImport = [&] {
        component.RawSlotAt(1) = scene::MaterialSlot{};
        component.RawSlotAt(1).SetMaterialPath(replacementPath);
    };
    EXPECT_EQ(transfers.Open(scene::managed_detail::ManagedServiceCall{testScene, caller, caller, target, nullptr, request, 1, {}, property, false}, result), scene::ManagedBridgeStatus::INVALID_ARGUMENT);
    EXPECT_NE(component.RawSlotAt(1).ReadAuthoring()->OwnerToken(), replaced->OwnerToken());
    ASSERT_EQ(transfers.Open(scene::managed_detail::ManagedServiceCall{testScene, caller, caller, target, nullptr, request, 1, {}, property, false}, result), scene::ManagedBridgeStatus::OK);
    const uint64_t token = static_cast<uint64_t>(result.integer);
    ASSERT_NE(token, 0u);
    const auto append = []<typename T>(std::string& bytes, const T& value) {
        bytes.append(std::bit_cast<const char*>(&value), sizeof(T));
    };
    std::string packet;
    append(packet, token);
    append(packet, uint64_t{0});
    append(packet, uint32_t{4});
    append(packet, uint32_t{0});
    std::array<double, 4> output = {-7.0, -7.0, -7.0, -7.0};
    request.index = 31;
    request.input = packet.data();
    request.inputBytes = static_cast<uint32_t>(packet.size());
    request.output = static_cast<char*>(static_cast<void*>(output.data()));
    request.outputCapacity = static_cast<uint32_t>(sizeof(output));
    scene::ManagedBridgeReply reply;
    bool cancelled = false;
    m_renderer.beforeMaterialDescriptor = [&] { cancelled = true; transfers.EndCall(request.callId); };
    EXPECT_EQ(transfers.Run(testScene, target, caller, request, result, &reply), scene::ManagedBridgeStatus::NOT_FOUND);
    EXPECT_TRUE(cancelled);
    EXPECT_EQ(output, (std::array<double, 4>{-7.0, -7.0, -7.0, -7.0}));
}

/// @brief Managed numeric write resolves lazy material before its commit fence.
TEST_F(MaterialPathScratchTest, ManagedNumericWriteResolvesLazyMaterialBeforeItsCommitFence)
{
    struct RestoreImporter final {
        ~RestoreImporter() { asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::make_unique<asset::MatAssetImporter>()); }
    } restore;
    asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::make_unique<RelocatingMaterialImporter>(MakeMaterialShader()));
    for (const uint32_t count : {3u, 4u}) {
        SCOPED_TRACE(count);
        scene::Scene testScene;
        testScene.SetResourceManager(&m_resources);
        auto& target = testScene.CreateGameObject("LazyNumericWrite");
        auto& component = target.AddComponent<scene::MaterialComponent>();
        component.SetMaterialPath(m_temp.File("LazyWrite" + std::to_string(count) + ".mat").generic_string());
        ASSERT_FALSE(component.GetMaterialAsset().IsValid());
        scene::Script caller;
        caller.SetContext(&testScene, &target);
        scene::managed_detail::ManagedMaterialTransfers transfers;
        scene::ManagedBridgeRequest request;
        request.index = 32;
        request.callId = 13;
        request.ownerId = 9;
        request.instanceId = 11;
        request.generation = 7;
        scene::managed_detail::ManagedServiceResult result;
        const std::array<std::string, 2> property{"albedo", std::to_string(count)};
        ASSERT_EQ(transfers.Open(scene::managed_detail::ManagedServiceCall{testScene, caller, caller, target, nullptr, request, 0, {}, property, false}, result), scene::ManagedBridgeStatus::OK);
        const uint64_t reception = static_cast<uint64_t>(result.integer);
        ASSERT_NE(reception, 0u);
        const auto append = []<typename T>(std::string& bytes, const T& value) {
            bytes.append(static_cast<const char*>(static_cast<const void*>(&value)), sizeof(T));
        };
        std::string packet;
        append(packet, reception);
        append(packet, uint64_t{0});
        append(packet, count);
        append(packet, uint32_t{0});
        for (uint32_t index = 0; index < count; ++index) append(packet, double{0.75});
        request.index = 33;
        request.input = packet.data();
        request.inputBytes = static_cast<uint32_t>(packet.size());
        ASSERT_EQ(transfers.Run(testScene, target, caller, request, result), scene::ManagedBridgeStatus::OK);
        packet.resize(sizeof(reception));
        request.index = 34;
        request.input = packet.data();
        request.inputBytes = static_cast<uint32_t>(packet.size());

        EXPECT_EQ(transfers.Run(testScene, target, caller, request, result), scene::ManagedBridgeStatus::OK);

        EXPECT_EQ(result.integer, count == 4 ? 1 : 0);
        const auto& overrides = component.Authoring().paramOverrides;
        if (count == 4) {
            const auto found = overrides.find("albedo");
            ASSERT_NE(found, overrides.end());
            ASSERT_EQ(found->second.size(), 4u);
            for (const float value : found->second) EXPECT_FLOAT_EQ(value, 0.75f);
        } else EXPECT_TRUE(overrides.empty());
    }
}

/// @brief Managed numeric write rejects owner replacement during lazy load.
TEST_F(MaterialPathScratchTest, ManagedNumericWriteRejectsOwnerReplacementDuringLazyLoad)
{
    struct RestoreImporter final {
        ~RestoreImporter() { asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::make_unique<asset::MatAssetImporter>()); }
    } restore;
    auto importer = std::make_unique<RelocatingMaterialImporter>(MakeMaterialShader());
    auto* callbacks = importer.get();
    asset::AssetManager::RegisterImporter<asset::MaterialAsset>(std::move(importer));
    scene::Scene testScene;
    testScene.SetResourceManager(&m_resources);
    auto& target = testScene.CreateGameObject("ReplacedNumericWrite");
    auto& component = target.AddComponent<scene::MaterialComponent>();
    component.ResizeSlots(2);
    const auto path = m_temp.File("ReplacedNumericWrite.mat").generic_string();
    component.RawSlotAt(1).SetMaterialPath(path);
    const auto previous = component.RawSlotAt(1).ReadAuthoring();
    scene::Script caller;
    caller.SetContext(&testScene, &target);
    scene::managed_detail::ManagedMaterialTransfers transfers;
    scene::ManagedBridgeRequest request;
    request.index = 32;
    request.callId = 13;
    request.ownerId = 9;
    request.instanceId = 11;
    request.generation = 7;
    const std::array<std::string, 2> property{"albedo", "4"};
    scene::managed_detail::ManagedServiceResult result;
    bool replaced = false;
    callbacks->beforeImport = [&] {
        component.RawSlotAt(1) = scene::MaterialSlot{};
        component.RawSlotAt(1).SetMaterialPath(path);
        EditMaterialAuthoring(component.RawSlotAt(1), [](auto& draft) { draft.paramOverrides["albedo"] = {0.5f, 0.5f, 0.5f, 1.0f}; });
        replaced = true;
    };

    EXPECT_EQ(transfers.Open(scene::managed_detail::ManagedServiceCall{testScene, caller, caller, target, nullptr, request, 1, {}, property, false}, result), scene::ManagedBridgeStatus::INVALID_ARGUMENT);

    EXPECT_TRUE(replaced);
    const auto current = component.RawSlotAt(1).ReadAuthoring();
    EXPECT_NE(current->OwnerToken(), previous->OwnerToken());
    const auto found = current->Data().paramOverrides.find("albedo");
    ASSERT_NE(found, current->Data().paramOverrides.end());
    EXPECT_FLOAT_EQ(found->second[0], 0.5f);
}

/// @brief Texture backend callback preserves outer snapshot across mutation and nested sync.
/// @note Mutating defaults/overrides and reentering from native texture creation must not replace the outer call's already-owned path snapshot.
TEST_F(MaterialPathScratchTest, TextureBackendCallbackPreservesOuterSnapshotAcrossMutationAndNestedSync)
{
    const auto first=MakeTexture("FirstLongOwnedTextureReference.tga");
    const auto previous=MakeTexture("PreviousLongOwnedTextureReference.tga");
    const auto changed=MakeTexture("ChangedLongOwnedTextureReference.tga");
    const auto handle=MakeMaterial("Snapshot.mat");
    ASSERT_TRUE(handle.IsValid());
    auto* source=asset::AssetManager::Get<asset::MaterialAsset>(handle);
    ASSERT_NE(source,nullptr);
    EditMaterialAuthoring(*source, [&](auto& values) { values.textures["albedo"] = first; });
    EditMaterialAuthoring(*source, [&](auto& values) { values.textures["normal"] = previous; });
    scene::MaterialComponent outer,inner;
    testkit::BindMaterialAsset(outer, handle);
    testkit::BindMaterialAsset(inner, handle);
    EditMaterialAuthoring(outer, [&](auto& values) { values.presentationTextureDefaults["albedo"] = previous; });
    EditMaterialAuthoring(outer, [&](auto& values) { values.textureOverrides["albedo"] = first; });
    EditMaterialAuthoring(outer, [&](auto& values) { values.textureOverrides["metallic"] = previous; });
    bool callbackRan=false;
    m_renderer.beforeTextureCreate=[&]{
        callbackRan=true;
        EditMaterialAuthoring(*source, [&](auto& values) { values.textures["normal"] = changed; });
        EditMaterialAuthoring(outer, [&](auto& values) { values.textureOverrides["metallic"] = changed; });
        EditMaterialAuthoring(outer, [&](auto& values) { values.paramOverrides["albedo"] = {0.9f, 0.8f, 0.7f, 1.0f}; });
        for(const auto* name:asset::kMaterialTextureSlotNames)EditMaterialAuthoring(inner, [&](auto& values) { values.textureOverrides[name]=""; });
        auto* nested=scene::SyncMaterialSlotPrepared(inner, 0, m_resources, false, 50, nullptr);
        ASSERT_NE(nested,nullptr);
        EXPECT_EQ(TextureMask(*nested),0u);
        for(const auto texture:nested->textures)EXPECT_FALSE(texture.IsValid());
    };
    auto* material=scene::SyncMaterialSlotPrepared(outer, 0, m_resources, false, 200, nullptr);
    ASSERT_NE(material,nullptr);
    ASSERT_TRUE(callbackRan);
    ASSERT_EQ(material->textures.size(),8u);
    auto& resolver=asset::StreamedTextureResolver::Engine();
    const auto firstHandle=resolver.ResolveGpu(m_resources,first);
    const auto previousHandle=resolver.ResolveGpu(m_resources,previous);
    EXPECT_EQ(material->textures[0],firstHandle);
    EXPECT_EQ(material->textures[1],previousHandle);
    EXPECT_EQ(material->textures[2],previousHandle);
    EXPECT_EQ(TextureMask(*material),7u);
    EXPECT_EQ(m_renderer.materialUpload,material->paramData);
    float originalAlbedo=0;
    std::memcpy(&originalAlbedo,material->paramData.data(),sizeof(float));
    EXPECT_FLOAT_EQ(originalAlbedo,0.2f);

    material=scene::SyncMaterialSlotPrepared(outer, 0, m_resources, false, 75, nullptr);
    ASSERT_NE(material,nullptr);
    const auto changedHandle=resolver.ResolveGpu(m_resources,changed);
    EXPECT_EQ(material->textures[1],changedHandle);
    EXPECT_EQ(material->textures[2],changedHandle);
    float updatedAlbedo=0;
    std::memcpy(&updatedAlbedo,material->paramData.data(),sizeof(float));
    EXPECT_FLOAT_EQ(updatedAlbedo,0.9f);
}

/// @brief Checks late texture callback after empty slots reacquires the replaced slot.
TEST_F(MaterialPathScratchTest, LateTextureCallbackAfterEmptySlotsReacquiresTheReplacedSlot)
{
    const auto texture = MakeTexture("LastSlotAfterEmptyTextures.tga");
    const auto handle = MakeMaterial("LateTextureCallback.mat");
    const auto materialPath = m_temp.File("LateTextureCallback.mat").generic_string();
    ASSERT_TRUE(handle.IsValid());
    auto* source = asset::AssetManager::Get<asset::MaterialAsset>(handle);
    ASSERT_NE(source, nullptr);
    EditMaterialAuthoring(*source, [&](auto& values) {
        values.shaderPath = MakeMaterialShader();
        values.textures["tex7"] = texture;
    });
    scene::MaterialComponent component;
    component.ResizeSlots(2);
    testkit::BindMaterialReference(component.RawSlotAt(1), materialPath, handle);
    ASSERT_EQ(&component.SlotAt(1), &component.RawSlotAt(1));
    const auto oldOwner = component.RawSlotAt(1).ReadAuthoring()->OwnerToken();
    const auto oldCapacity = component.extraSlots.capacity();
    int callbacks = 0;
    m_renderer.beforeTextureCreate = [&] {
        ++callbacks;
        component.extraSlots.reserve(oldCapacity + 16u);
        component.RawSlotAt(1) = scene::MaterialSlot{};
        testkit::BindMaterialReference(component.RawSlotAt(1), materialPath, handle);
        EditMaterialAuthoring(component.RawSlotAt(1), [&](auto& values) {
            values.paramOverrides["albedo"] = {0.75f, 0.5f, 0.25f, 1.0f};
        });
    };
    const auto* material = scene::SyncMaterialSlotPrepared(component, 1, m_resources, false, 200, nullptr);
    ASSERT_NE(material, nullptr);
    EXPECT_EQ(callbacks, 1);
    EXPECT_GT(component.extraSlots.capacity(), oldCapacity);
    EXPECT_NE(component.RawSlotAt(1).ReadAuthoring()->OwnerToken(), oldOwner);
    EXPECT_EQ(material, component.RawSlotAt(1).material.get());
    ASSERT_EQ(material->textures.size(), 8u);
    for (size_t index = 0; index < 7; ++index) EXPECT_FALSE(material->textures[index].IsValid());
    EXPECT_TRUE(material->textures[7].IsValid());
    EXPECT_EQ(TextureMask(*material), 1u << 7);
    float color = 0;
    std::memcpy(&color, material->paramData.data(), sizeof(color));
    EXPECT_FLOAT_EQ(color, 0.75f);
    EXPECT_EQ(m_renderer.materialUpload, material->paramData);

    EditMaterialAuthoring(component.RawSlotAt(1), [&](auto& values) { values.textureOverrides["tex7"] = ""; });
    material = scene::SyncMaterialSlotPrepared(component, 1, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material, nullptr);
    EXPECT_EQ(TextureMask(*material), 0u);
    for (const auto current : material->textures) EXPECT_FALSE(current.IsValid());
}

/// @brief albedo が画像の一部 (Sprite) を指す間だけ、その範囲へ UV を合わせる。何度同期しても重ねて掛けず、参照を画像全体へ戻すと UV も戻る。
TEST_F(MaterialPathScratchTest, SpriteAlbedoNarrowsTheUvUntilThePlainTextureReturns)
{
    // 16 × 16 の画像から、右半分の上 1/4 を切り出す。
    const auto texture = MakeTexture("SpriteAtlas.tga");
    asset::SpriteRect rect;
    rect.id = "right-top";
    rect.name = "RightTop";
    rect.x = 8;
    rect.width = 8;
    rect.height = 4;
    asset::TextureAsset atlas;
    atlas.sourcePath = texture;
    atlas.settings.spriteMode = asset::SpriteMode::Multiple;
    atlas.settings.sprites.push_back(rect);
    ASSERT_TRUE(asset::TexDescSerializer{}.Save(atlas, texture + ".meta"));
    std::string error;
    ASSERT_TRUE(asset::texturecache::BakeDistributionTexture(texture, error)) << error;
    const auto handle = MakeMaterial("SpriteAlbedo.mat");
    ASSERT_TRUE(handle.IsValid());
    scene::MaterialComponent component;
    testkit::BindMaterialAsset(component, handle);
    EditMaterialAuthoring(component, [](auto& values) {
        values.paramOverrides["uvTiling"] = {2.0f, 2.0f};
        values.paramOverrides["uvOffset"] = {0.25f, 0.5f};
    });
    const auto useAlbedo = [&](const std::string& reference) {
        EditMaterialAuthoring(component, [&](auto& values) { values.textureOverrides["albedo"] = reference; });
    };
    // 繰り返しの倍率 x, y と、ずれ x, y。
    using Uv = std::array<float, 4>;
    const auto synchronizedUv = [&] {
        Uv uv{};
        const auto* material = scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
        EXPECT_TRUE(material && material->paramData.size() >= 32 && material->textures.size() == 8u && material->textures[0].IsValid());
        if (material && material->paramData.size() >= 32) {
            std::memcpy(uv.data(), material->paramData.data() + 16, sizeof(uv));
        }
        return uv;
    };
    const Uv whole{2.0f, 2.0f, 0.25f, 0.5f};
    const Uv narrowed{1.0f, 0.5f, 0.625f, 0.125f};

    useAlbedo(texture);
    EXPECT_EQ(synchronizedUv(), whole);
    useAlbedo(asset::MakeSpriteReference(texture, "RightTop"));
    EXPECT_EQ(synchronizedUv(), narrowed);
    EXPECT_EQ(synchronizedUv(), narrowed);
    useAlbedo(texture);
    EXPECT_EQ(synchronizedUv(), whole);
}

/// @brief ハッシュを持ち越した鍵で引いても、文字列で引いたときと同じ画像を返し、保持する件数は増えない。
TEST_F(MaterialPathScratchTest, KnownHashKeysShareTheEntryOfThePlainReference)
{
    const auto first = MakeTexture("KeyFirst.tga");
    const auto second = MakeTexture("KeySecond.tga");
    auto& resolver = asset::StreamedTextureResolver::Engine();
    const auto firstHandle = resolver.ResolveGpu(m_resources, first);
    const auto secondHandle = resolver.ResolveGpu(m_resources, second);
    ASSERT_TRUE(firstHandle.IsValid());
    ASSERT_NE(firstHandle, secondHandle);
    const size_t held = resolver.HeldCount();

    const asset::TextureReferenceKey firstKey(first);
    const asset::TextureReferenceKey secondKey(second, asset::TextureReferenceKey(second).hash);
    EXPECT_EQ(resolver.ResolveGpu(m_resources, firstKey), firstHandle);
    EXPECT_EQ(resolver.ResolveGpu(m_resources, secondKey), secondHandle);
    EXPECT_FALSE(resolver.ResolveGpu(m_resources, asset::TextureReferenceKey("")).IsValid());
    EXPECT_EQ(resolver.HeldCount(), held);
}

/// @brief Short empty and oversized references keep independent bindings.
/// @note Shorter/removed paths start from an empty snapshot, and distinct oversized references remain untruncated local values.
TEST_F(MaterialPathScratchTest, ShortEmptyAndOversizedReferencesKeepIndependentBindings)
{
    const auto longPath=MakeTexture(std::string(96,'l')+".tga");
    const auto shortPath=MakeTexture("S.tga");
    const auto handle=MakeMaterial("Lengths.mat");
    ASSERT_TRUE(handle.IsValid());
    auto* source=asset::AssetManager::Get<asset::MaterialAsset>(handle);
    ASSERT_NE(source,nullptr);
    EditMaterialAuthoring(*source, [&](auto& values) { values.textures["albedo"] = longPath; });
    EditMaterialAuthoring(*source, [&](auto& values) { values.textures["normal"] = shortPath; });
    scene::MaterialComponent component;
    testkit::BindMaterialAsset(component, handle);
    auto* material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    auto& resolver=asset::StreamedTextureResolver::Engine();
    EXPECT_EQ(material->textures[0],resolver.ResolveGpu(m_resources,longPath));
    EXPECT_EQ(material->textures[1],resolver.ResolveGpu(m_resources,shortPath));
    EditMaterialAuthoring(*source, [&](auto& values) { values.textures.erase("normal"); });
    EditMaterialAuthoring(component, [&](auto& values) { values.textureOverrides["albedo"] = shortPath; });
    material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    EXPECT_EQ(material->textures[0],resolver.ResolveGpu(m_resources,shortPath));
    EXPECT_FALSE(material->textures[1].IsValid());
    EXPECT_EQ(TextureMask(*material),1u);
    EditMaterialAuthoring(component, [&](auto& values) { values.textureOverrides["albedo"] = ""; });
    material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    EXPECT_EQ(TextureMask(*material),0u);
    for(const auto texture:material->textures)EXPECT_FALSE(texture.IsValid());

    resolver.SetMissPolicy(asset::StreamedTextureResolver::MissPolicy::Placeholder);
    const size_t heldBefore=resolver.HeldCount();
    const std::string oversized="Textures/"+std::string(5000,'x');
    EditMaterialAuthoring(component, [&](auto& values) { values.textureOverrides["albedo"] = oversized + "A.tga"; });
    material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    EXPECT_EQ(material->textures[0],resolver.ResolveGpu(m_resources,oversized+"A.tga"));
    EXPECT_EQ(resolver.HeldCount(),heldBefore+1);
    EditMaterialAuthoring(component, [&](auto& values) { values.textureOverrides["albedo"] = oversized + "B.tga"; });
    material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    EXPECT_EQ(material->textures[0],resolver.ResolveGpu(m_resources,oversized+"B.tga"));
    EXPECT_EQ(resolver.HeldCount(),heldBefore+2);
    EditMaterialAuthoring(component, [&](auto& values) { values.textureOverrides.clear(); });
    EditMaterialAuthoring(*source, [&](auto& values) { values.textures.clear(); });
    material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    EXPECT_EQ(TextureMask(*material),0u);
}

/// @brief Shader release and resource reset do not reuse retired bindings.
/// @note The string scratch contains no resource owner; shader release and manager reset still create current shader/CB generations.
TEST_F(MaterialPathScratchTest, ShaderReleaseAndResourceResetDoNotReuseRetiredBindings)
{
    const auto handle=MakeMaterial("Lifecycle.mat");
    ASSERT_TRUE(handle.IsValid());
    scene::MaterialComponent component;
    testkit::BindMaterialAsset(component, handle);
    auto* material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    const auto shader=material->shader;
    const auto buffer=material->paramsBuffer;
    ASSERT_TRUE(shader.IsValid());
    ASSERT_TRUE(buffer.IsValid());
    m_resources.Release(shader);
    material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    EXPECT_NE(material->shader,shader);
    EXPECT_EQ(material->paramsBuffer,buffer);
    EXPECT_TRUE(m_resources.Shaders().Reload("MaterialPathScratchFixture.hlsl").IsValid());
    material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    EXPECT_EQ(TextureMask(*material),0u);
    m_resources.Lifetime().Reset();
    material=scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 0.0f, nullptr);
    ASSERT_NE(material,nullptr);
    EXPECT_NE(material->paramsBuffer,buffer);
    EXPECT_NE(m_resources.Get(material->shader),nullptr);
    EXPECT_NE(m_resources.Get(material->paramsBuffer),nullptr);
    EXPECT_EQ(m_renderer.materialUpload,material->paramData);
    EXPECT_EQ(TextureMask(*material),0u);
}

/// @brief Cache publication failure still uploads and publishes decoded source pixels.
TEST_F(AssetStreamingIntegrationTest, CachePublicationFailureStillUploadsAndPublishesDecodedSourcePixels)
{
    SetLogLevel(core::LogLevel::WARNING);
    testkit::RecordingLogSink sink;
    testkit::ScopedLogSink recording(&sink);
    const std::string path = TexturePath();
    auto channel = asset::CreateTextureStreamChannel(m_resources);
    const std::string key = channel->MakeKey(path);
    asset::AssetJobInput input;
    std::string error;
    ASSERT_TRUE(channel->Snapshot(key, input, error)) << error;
    const auto cachePath = util::path_util::FromUtf8(asset::AssetManager::StreamCacheDir())
        / asset::texturecache::CacheFileName(input.resolvedPath);
    ASSERT_TRUE(std::filesystem::create_directories(cachePath));
    const auto sentinel = cachePath / "untouched.txt";
    ASSERT_TRUE(util::file_io::WriteText(sentinel.generic_string(), "keep"));

    auto decoded = channel->Decode(input);

    EXPECT_EQ(decoded.error, asset::AssetLoadError::None);
    ASSERT_NE(decoded.decoded, nullptr);
    EXPECT_EQ(decoded.decoded->CpuBytes(), 16u * 16u * 4u);
    ASSERT_NE(sink.Find("stage=rename"), nullptr);
    ASSERT_NE(sink.Find("using decoded pixels"), nullptr);
    const auto handle = channel->Reserve(key);
    uint64_t token = 0;
    auto candidate = channel->BeginUpload(*decoded.decoded, token, error);
    ASSERT_NE(candidate, nullptr) << error;
    ASSERT_TRUE(channel->IsUploadComplete(token));
    ASSERT_TRUE(channel->Publish(handle, *candidate));
    const auto* texture = static_cast<const asset::TextureAsset*>(channel->Get(handle));
    ASSERT_NE(texture, nullptr);
    EXPECT_EQ(texture->sourceWidth, 16u);
    EXPECT_EQ(texture->sourceHeight, 16u);
    ASSERT_NE(m_resources.Get(texture->gpuHandle), nullptr);
    EXPECT_EQ(m_resources.Get(texture->gpuHandle)->GetWidth(), 16u);
    EXPECT_EQ(m_resources.Get(texture->gpuHandle)->GetHeight(), 16u);
    EXPECT_EQ(m_renderer.memoryLoads, 1);
    EXPECT_EQ(m_renderer.fileLoads, 0);
    std::string preserved;
    ASSERT_TRUE(util::file_io::ReadText(sentinel.generic_string(), preserved));
    EXPECT_EQ(preserved, "keep");
    std::size_t temporaries = 0;
    for (const auto& entry : std::filesystem::directory_iterator(cachePath.parent_path()))
        if (entry.path().wstring().find(L".tmp") != std::wstring::npos) {
            ++temporaries;
        }
    EXPECT_EQ(temporaries, 0u);
}

/// @brief Play 先行の同期ロードだけを停止時に返す。編集中の取得と同一スロットの再利用も保護する。
TEST_F(AssetStreamingIntegrationTest, StopOnlyReleasesExclusivePlayLoads)
{
    using asset::AssetManager;
    using asset::MaterialAsset;
    using asset::PlayAssetLoadScope;
    for (const char* file : {"Edit.mat", "Play.mat", "Browser.mat", "Replaced.mat"}) {
        asset::MaterialAssetAuthoring material;
        material.params["roughness"] = {0.4f};
        ASSERT_TRUE(asset::SaveMaterialAssetToFile(m_temp.File(file).generic_string(), material));
    }
    const auto editPath = m_temp.File("Edit.mat").generic_string();
    const auto playPath = m_temp.File("Play.mat").generic_string();
    const auto browserPath = m_temp.File("Browser.mat").generic_string();
    const auto replacedPath = m_temp.File("Replaced.mat").generic_string();
    const auto edit = AssetManager::Load<MaterialAsset>(editPath);
    ASSERT_TRUE(edit.IsValid());
    asset::AssetHandle<MaterialAsset> play;
    asset::AssetHandle<MaterialAsset> browser;
    {
        PlayAssetLoadScope scope;
        EXPECT_EQ(AssetManager::Load<MaterialAsset>(editPath), edit);
        browser = AssetManager::Load<MaterialAsset>(browserPath);
        ASSERT_TRUE(browser.IsValid());
        {
            PlayAssetLoadScope editor(false);
            EXPECT_EQ(AssetManager::Load<MaterialAsset>(browserPath), browser);
        }
        play = AssetManager::Load<MaterialAsset>(playPath);
        ASSERT_TRUE(play.IsValid());
        ASSERT_TRUE(AssetManager::Load<MaterialAsset>(replacedPath).IsValid());
    }
    AssetManager::Unload<MaterialAsset>(replacedPath);
    const auto replacement = AssetManager::Load<MaterialAsset>(replacedPath);
    PlayAssetLoadScope::ReleasePlayAssets();
    PlayAssetLoadScope::ReleasePlayAssets();
    EXPECT_EQ(AssetManager::Get(play), nullptr);
    EXPECT_NE(AssetManager::Get(edit), nullptr);
    EXPECT_NE(AssetManager::Get(browser), nullptr);
    EXPECT_NE(AssetManager::Get(replacement), nullptr);
    EXPECT_NE(AssetManager::Load<MaterialAsset>(playPath), play);
}

/// @brief 編集側の予約取消後に Play が同期読み込みした画像を再要求しても、空きスロットで上書きしない。
TEST_F(AssetStreamingIntegrationTest, CanceledRequestAdoptsSynchronousPlayTexture)
{
    auto& streamer = asset::AssetStreamer::Engine();
    const auto path = TexturePath();
    const auto type = asset::AssetStreamTypeName<asset::TextureAsset>();
    auto canceled = streamer.Request<asset::TextureAsset>(path);
    ASSERT_TRUE(canceled.IsHeld());
    canceled.Release();
    EXPECT_FALSE(streamer.IsTrackedRaw(type, path));

    streamer.BeginTransientSession();
    renderer::ResourceHandle<renderer::TextureTag> gpu;
    {
        asset::PlayAssetLoadScope scope;
        const auto loaded = asset::AssetManager::Load<asset::TextureAsset>(path);
        const auto* image = asset::AssetManager::Get(loaded);
        ASSERT_NE(image, nullptr);
        gpu = image->gpuHandle;
        auto draw = streamer.Request<asset::TextureAsset>(path);
        EXPECT_EQ(draw.Handle(), loaded);
        EXPECT_EQ(streamer.TryGet(draw.Handle()), image);
    }
    asset::PlayAssetLoadScope::ReleasePlayAssets();
    streamer.EndTransientSession();
    EXPECT_FALSE(streamer.IsTrackedRaw(type, path));
    EXPECT_EQ(m_resources.Get(gpu), nullptr);
}

/// @brief Play で読み込んだ画像は CPU と GPU の双方を返し、別途取得した利用権の寿命を守る。
TEST_F(AssetStreamingIntegrationTest, StopReleasesSyncTextureButKeepsStreamConsumer)
{
    using asset::AssetManager;
    using asset::PlayAssetLoadScope;
    using asset::TextureAsset;
    const auto path = TexturePath();
    asset::AssetHandle<TextureAsset> texture;
    renderer::ResourceHandle<renderer::TextureTag> gpu;
    {
        PlayAssetLoadScope scope;
        texture = AssetManager::Load<TextureAsset>(path);
        const auto* image = AssetManager::Get(texture);
        ASSERT_NE(image, nullptr);
        gpu = image->gpuHandle;
        ASSERT_NE(m_resources.Get(gpu), nullptr);
    }
    PlayAssetLoadScope::ReleasePlayAssets();
    EXPECT_EQ(AssetManager::Get(texture), nullptr);
    EXPECT_EQ(m_resources.Get(gpu), nullptr);

    auto& streamer = asset::AssetStreamer::Engine();
    auto lease = streamer.Request<TextureAsset>(path);
    ASSERT_TRUE(lease.IsHeld());
    {
        PlayAssetLoadScope scope;
        EXPECT_EQ(AssetManager::Load<TextureAsset>(path), lease.Handle());
    }
    PlayAssetLoadScope::ReleasePlayAssets();
    ASSERT_NE(streamer.TryGet(lease.Handle()), nullptr);
    const auto heldGpu = streamer.TryGet(lease.Handle())->gpuHandle;
    ASSERT_NE(m_resources.Get(heldGpu), nullptr);
    lease.Release();
    EXPECT_TRUE(streamer.EvictUnusedRaw(asset::AssetStreamTypeName<TextureAsset>(), path));
    EXPECT_EQ(m_resources.Get(heldGpu), nullptr);
}

/// @brief 元画像を編集側が使っていても、Play で初めて作った緑反転版は停止時に返す。
TEST_F(AssetStreamingIntegrationTest, StopReleasesOnlyPlayTextureVariant)
{
    const auto path = TexturePath();
    ASSERT_TRUE(util::file_io::WriteText(path + ".meta", "[texture]\nflip_green = true\n"));
    auto& textures = m_resources.Textures();
    const auto original = textures.LoadUnpinned(path);
    ASSERT_NE(m_resources.Get(original), nullptr);
    renderer::ResourceHandle<renderer::TextureTag> flipped;
    {
        asset::PlayAssetLoadScope scope;
        const auto handle = asset::AssetManager::Load<asset::TextureAsset>(path);
        const auto* image = asset::AssetManager::Get(handle);
        ASSERT_NE(image, nullptr);
        ASSERT_TRUE(image->settings.flipGreen);
        flipped = image->gpuHandle;
        ASSERT_NE(flipped, original);
        ASSERT_NE(m_resources.Get(flipped), nullptr);
    }

    asset::PlayAssetLoadScope::ReleasePlayAssets();
    EXPECT_EQ(m_resources.Get(flipped), nullptr);
    EXPECT_FALSE(textures.FindCached(path, true).IsValid());
    EXPECT_EQ(textures.FindCached(path), original);
    EXPECT_NE(m_resources.Get(original), nullptr);
}

/// @brief Relative absolute GUID and dot paths share material and unload.
TEST_F(AssetStreamingIntegrationTest, RelativeAbsoluteGuidAndDotPathsShareMaterialAndUnload)
{
    const auto absolute = m_temp.File("Assets/Aliases.mat").generic_string();
    asset::MaterialAssetAuthoring material;
    material.shaderPath.clear();
    material.params["roughness"] = {0.25f};
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(absolute, material));
    const auto guid = asset::AssetDatabase::GuidFromPath(absolute);
    ASSERT_FALSE(guid.empty());
    const auto relative = asset::AssetManager::Load<asset::MaterialAsset>("Assets/Aliases.mat");
    ASSERT_TRUE(relative.IsValid());
    EXPECT_EQ(asset::AssetManager::Load<asset::MaterialAsset>(absolute), relative);
    EXPECT_EQ(asset::AssetManager::Load<asset::MaterialAsset>("guid:" + guid), relative);
    EXPECT_EQ(asset::AssetManager::Load<asset::MaterialAsset>("Assets/Sub/../aliases.mat"), relative);
    auto* shared = asset::AssetManager::Get<asset::MaterialAsset>(relative);
    ASSERT_NE(shared, nullptr);
    EditMaterialAuthoring(*shared, [&](auto& values) { values.params["roughness"] = {0.75f}; });
    const auto* viaAbsolute = asset::AssetManager::Get<asset::MaterialAsset>(
        asset::AssetManager::Load<asset::MaterialAsset>(absolute));
    ASSERT_NE(viaAbsolute, nullptr);
    EXPECT_FLOAT_EQ(viaAbsolute->Authoring().params.at("roughness")[0], 0.75f);
    asset::AssetManager::Unload<asset::MaterialAsset>("guid:" + guid);
    EXPECT_EQ(asset::AssetManager::Get<asset::MaterialAsset>(relative), nullptr);
}

/// @brief 起動時は今回描く未公開の画像だけを待ち、先読みと前の画面の参照は待たない。
TEST_F(AssetStreamingIntegrationTest, StartupWaitsOnlyForDrawnUnpublishedTextures)
{
    const auto path = TexturePath();
    std::string error;
    ASSERT_TRUE(asset::texturecache::BakeDistributionTexture(path, error)) << error;
    auto& resolver = asset::StreamedTextureResolver::Engine();
    auto& streamer = asset::AssetStreamer::Engine();
    auto request = streamer.Request<asset::TextureAsset>(path);
    ASSERT_TRUE(request.IsHeld());
    EXPECT_EQ(resolver.PendingTextureCountThisFrame(), 0u);

    const auto white = m_resources.Textures().GetWhite();
    EXPECT_EQ(resolver.ResolveGpu(m_resources, path), white);
    EXPECT_EQ(resolver.ResolveGpu(m_resources, path), white);
    EXPECT_EQ(resolver.PendingTextureCountThisFrame(), 1u);

    resolver.EndFrame();
    EXPECT_EQ(resolver.PendingTextureCountThisFrame(), 0u);
    EXPECT_EQ(resolver.ResolveGpu(m_resources, path), white);
    EXPECT_EQ(resolver.PendingTextureCountThisFrame(), 1u);

    ASSERT_TRUE(streamer.CompleteNow(request.Handle()));
    EXPECT_NE(resolver.ResolveGpu(m_resources, path), white);
    EXPECT_EQ(resolver.PendingTextureCountThisFrame(), 0u);
}

/// @brief Play 中に初めて表示した画像だけを Stop で返し、猶予を超えた編集側の画像も再利用できる。
TEST_F(MaterialPathScratchTest, TransientSessionRestoresEditTexturesWithoutWaitingForCacheExpiry)
{
    auto& resolver = asset::StreamedTextureResolver::Engine();
    auto& streamer = asset::AssetStreamer::Engine();
    streamer.Configure({});
    const auto editPath = MakeTexture("edit.tga");
    const auto playPath = MakeTexture("play.tga");
    const auto edit = resolver.ResolveGpu(m_resources, editPath);
    ASSERT_NE(edit, m_resources.Textures().GetWhite());

    resolver.BeginTransientSession();
    resolver.EndFrame();
    resolver.EndFrame();
    const auto play = resolver.ResolveGpu(m_resources, playPath);
    ASSERT_NE(play, m_resources.Textures().GetWhite());
    ASSERT_NE(m_resources.Get(play), nullptr);
    resolver.EndTransientSession();

    EXPECT_EQ(m_resources.Get(play), nullptr);
    EXPECT_EQ(resolver.HeldCount(), 1u);
    EXPECT_NE(m_resources.Get(edit), nullptr);
    EXPECT_EQ(resolver.ResolveGpu(m_resources, editPath), edit);
}

/// @brief 画像とその .meta が同じ GPU 実体を指す場合、最初の退役で別名だけ、最後の退役で GPU も返す。
TEST_F(AssetStreamingIntegrationTest, TextureAliasRetiresBeforeTheLastGpuConsumer)
{
    auto& streamer = asset::AssetStreamer::Engine();
    const auto type = asset::AssetStreamTypeName<asset::TextureAsset>();
    const auto path = TexturePath();
    const auto sidecar = path + ".meta";
    auto original = streamer.Request<asset::TextureAsset>(path);
    ASSERT_TRUE(streamer.CompleteNow(original.Handle()));
    auto alias = streamer.Request<asset::TextureAsset>(sidecar);
    ASSERT_TRUE(streamer.CompleteNow(alias.Handle()));
    ASSERT_NE(alias.Handle(), original.Handle());
    const auto* image = streamer.TryGet(original.Handle());
    const auto* viaSidecar = streamer.TryGet(alias.Handle());
    ASSERT_NE(image, nullptr);
    ASSERT_NE(viaSidecar, nullptr);
    const auto gpu = image->gpuHandle;
    ASSERT_EQ(viaSidecar->gpuHandle, gpu);
    ASSERT_NE(m_resources.Get(gpu), nullptr);

    alias.Release();
    EXPECT_TRUE(streamer.EvictUnusedRaw(type, sidecar));
    EXPECT_FALSE(streamer.IsTrackedRaw(type, sidecar));
    EXPECT_EQ(m_resources.Textures().FindCached(path), gpu);
    EXPECT_NE(m_resources.Get(gpu), nullptr);

    original.Release();
    EXPECT_TRUE(streamer.EvictUnusedRaw(type, path));
    EXPECT_FALSE(m_resources.Textures().FindCached(path).IsValid());
    EXPECT_EQ(m_resources.Get(gpu), nullptr);
}

/// @brief 外部で同じパスの画像を作り直した後、古い CPU スロットの退役で新しい GPU 実体を消さない。
TEST_F(AssetStreamingIntegrationTest, TextureRetirementPreservesReplacedPathGeneration)
{
    auto& streamer = asset::AssetStreamer::Engine();
    auto& textures = m_resources.Textures();
    const auto path = TexturePath();
    auto request = streamer.Request<asset::TextureAsset>(path);
    ASSERT_TRUE(streamer.CompleteNow(request.Handle()));
    const auto* image = streamer.TryGet(request.Handle());
    ASSERT_NE(image, nullptr);
    const auto oldGpu = image->gpuHandle;
    ASSERT_NE(m_resources.Get(oldGpu), nullptr);
    ASSERT_EQ(textures.Evict(path), 1u);
    const auto replacement = textures.LoadUnpinned(path);
    ASSERT_NE(replacement, oldGpu);
    ASSERT_NE(m_resources.Get(replacement), nullptr);

    request.Release();
    EXPECT_TRUE(streamer.EvictUnusedRaw(asset::AssetStreamTypeName<asset::TextureAsset>(), path));
    EXPECT_EQ(textures.FindCached(path), replacement);
    EXPECT_NE(m_resources.Get(replacement), nullptr);
}

/// @brief Checks consumer lease prevents eviction and reloads after unused frames.
TEST_F(AssetStreamingIntegrationTest, ConsumerLeasePreventsEvictionAndReloadsAfterUnusedFrames)
{
    const auto path = TexturePath();
    std::string error;
    ASSERT_TRUE(asset::texturecache::BakeDistributionTexture(path, error)) << error;
    auto& resolver = asset::StreamedTextureResolver::Engine();
    auto& streamer = asset::AssetStreamer::Engine();
    struct MissPolicyRestore {
        asset::StreamedTextureResolver& resolver;
        asset::StreamedTextureResolver::MissPolicy saved;
        ~MissPolicyRestore() { resolver.SetMissPolicy(saved); }
    } restore{resolver, resolver.GetMissPolicy()};
    resolver.SetMissPolicy(asset::StreamedTextureResolver::MissPolicy::Placeholder);
    const auto white = m_resources.Textures().GetWhite();
    ASSERT_TRUE(white.IsValid());
    uint32_t width = 0, height = 0;
    const auto pending = resolver.ResolveGpuWithSourceSize(m_resources, path, width, height);
    EXPECT_EQ(pending, white);
    EXPECT_EQ(width, 1u);
    EXPECT_EQ(height, 1u);
    EXPECT_EQ(m_renderer.fileLoads, 0);
    EXPECT_EQ(m_renderer.memoryLoads, 1);
    // Complete a temporary typed request explicitly; its lease ends before retention is tested, leaving only the Resolver consumer.
    const auto completeReady = [&] {
        auto request = streamer.Request<asset::TextureAsset>(path);
        if (!request.IsHeld()) {
            return false;
        }
        return streamer.CompleteNow(request.Handle());
    };
    ASSERT_TRUE(completeReady());
    const auto handle = resolver.ResolveGpuWithSourceSize(m_resources, path, width, height);
    ASSERT_TRUE(handle.IsValid());
    EXPECT_NE(handle, white);
    EXPECT_EQ(width, 16u);
    EXPECT_EQ(height, 16u);
    EXPECT_EQ(m_renderer.fileLoads, 0);
    EXPECT_EQ(m_renderer.memoryLoads, 2);
    for (unsigned i = 0; i < 5; ++i) {
        EXPECT_EQ(resolver.ResolveGpu(m_resources, path), handle);
        resolver.EndFrame();
        streamer.Pump();
        EXPECT_NE(m_resources.Get(handle), nullptr);
    }
    for (unsigned i = 0; i < 5; ++i) {
        resolver.EndFrame();
        streamer.Pump();
    }
    EXPECT_EQ(resolver.HeldCount(), 0u);
    EXPECT_EQ(m_resources.Get(handle), nullptr);
    EXPECT_NE(m_resources.Get(white), nullptr);
    const auto reloadPending = resolver.ResolveGpuWithSourceSize(m_resources, path, width, height);
    EXPECT_EQ(reloadPending, white);
    EXPECT_EQ(width, 1u);
    EXPECT_EQ(height, 1u);
    ASSERT_TRUE(completeReady());
    const auto reloaded = resolver.ResolveGpuWithSourceSize(m_resources, path, width, height);
    EXPECT_TRUE(reloaded.IsValid());
    EXPECT_NE(reloaded, white);
    EXPECT_NE(reloaded, handle);
    EXPECT_EQ(width, 16u);
    EXPECT_EQ(height, 16u);
    EXPECT_NE(m_resources.Get(reloaded), nullptr);
    EXPECT_EQ(m_resources.Get(handle), nullptr);
    EXPECT_EQ(m_renderer.fileLoads, 0);
    EXPECT_EQ(m_renderer.memoryLoads, 3);
}

/// @brief Pending texture uses placeholder without synchronous file load.
TEST_F(AssetStreamingIntegrationTest, PendingTextureUsesPlaceholderWithoutSynchronousFileLoad)
{
    auto& resolver = asset::StreamedTextureResolver::Engine();
    const auto savedPolicy = resolver.GetMissPolicy();
    resolver.SetMissPolicy(asset::StreamedTextureResolver::MissPolicy::Placeholder);
    const auto white = m_resources.Textures().GetWhite();
    EXPECT_TRUE(white.IsValid());
    if (!white.IsValid()) {
        resolver.SetMissPolicy(savedPolicy);
        return;
    }

    const uint64_t syncAttemptsBefore = m_resources.Textures().GetSynchronousLoadStats().attempts;
    const auto missingPath = m_temp.File("missing-texture.tga").generic_string();
    const auto resolved = resolver.ResolveGpu(m_resources, missingPath);
    EXPECT_EQ(resolved, white);
    EXPECT_EQ(m_renderer.fileLoads, 0);
    EXPECT_EQ(m_resources.Textures().GetSynchronousLoadStats().attempts, syncAttemptsBefore);
    resolver.SetMissPolicy(savedPolicy);
}

/// @brief Managed material numeric pages validate real property shape and publish one candidate.
TEST_F(AssetStreamingIntegrationTest, ManagedMaterialNumericPagesValidateRealPropertyShapeAndPublishOneCandidate)
{
    asset::MaterialAssetAuthoring shared;
    shared.shaderPath = "ManagedMaterialFixture.hlsl";
    shared.blendMode = renderer::BlendMode::ALPHA_BLEND;
    shared.doubleSided = true;
    shared.renderQueue = 2450;
    shared.integerParams["values"].resize(9004, 17);
    shared.integerParams["values"].back() = UINT32_MAX;
    const std::string materialPath = m_temp.File("fixture.mat").generic_string();
    ASSERT_TRUE(asset::SaveMaterialAssetToFile(materialPath, shared));
    scene::Scene scene;
    scene.SetResourceManager(&m_resources);
    auto& target = scene.CreateGameObject("Material");
    auto& component = target.AddComponent<scene::MaterialComponent>();
    component.SetMaterialPath(materialPath);
    scene::Script caller;
    caller.SetContext(&scene, &target);
    scene::managed_detail::ManagedServicesBridge services;
    scene::managed_detail::ManagedServiceResult result;
    const auto append = []<typename T>(std::string& bytes, const T& value) { bytes.append(std::bit_cast<const char*>(&value), sizeof(T)); };
    const auto request = [&](uint32_t index, bool read, const std::string& input) {
        scene::ManagedBridgeRequest value;
        value.op = scene::ManagedBridgeOp::SERVICE_MATERIAL;
        value.index = index;
        value.flags = read ? 1u : 0u;
        value.ownerId = 9;
        value.instanceId = 11;
        value.generation = 7;
        value.callId = 13;
        value.input = input.data();
        value.inputBytes = static_cast<uint32_t>(input.size());
        return value;
    };
    const auto run = [&](uint32_t index, bool read, std::initializer_list<std::string> texts) {
        std::string input;
        append(input, uint64_t{0});
        append(input, int64_t{0});
        append(input, uint32_t{0});
        append(input, static_cast<uint32_t>(texts.size()));
        for (const auto& text : texts) {
            append(input, static_cast<uint32_t>(text.size()));
            input += text;
        }
        return services.Run({scene, caller, target, nullptr, false}, request(index, read, input), result);
    };
    ASSERT_EQ(run(37, true, {}), scene::ManagedBridgeStatus::OK);
    EXPECT_EQ(result.integer, 1);
    ASSERT_EQ(run(39, true, {}), scene::ManagedBridgeStatus::OK);
    EXPECT_EQ(result.integer, 1);
    ASSERT_EQ(run(41, true, {}), scene::ManagedBridgeStatus::OK);
    EXPECT_EQ(result.integer, 2450);
    size_t count = 73;
    ASSERT_TRUE(scene::ScriptProxyFor<scene::ScriptMaterialProxy>(caller).Instance().TryGetValueCount(scene::MaterialPropertyId("values"), count));
    EXPECT_EQ(count, 9004u);
    ASSERT_EQ(run(30, true, {"values"}), scene::ManagedBridgeStatus::OK);
    const auto token = static_cast<uint64_t>(result.integer);
    ASSERT_GT(token, 0u);
    ASSERT_EQ(result.text.size(), 1u);
    EXPECT_EQ(result.text[0], "9004");
    std::string packet;
    append(packet, token);
    append(packet, uint64_t{0});
    append(packet, uint32_t{8189});
    append(packet, uint32_t{0});
    std::array<double, 8189> page;
    page.fill(-77);
    auto read = request(31, true, packet);
    read.output = std::bit_cast<char*>(page.data());
    read.outputCapacity = 8;
    scene::ManagedBridgeReply reply;
    EXPECT_EQ(services.ReadMaterialPacket(scene, caller, target, read, reply), scene::ManagedBridgeStatus::BUFFER_TOO_SMALL);
    EXPECT_EQ(reply.outputBytes, 8189u * 8u);
    EXPECT_EQ(page.front(), -77);
    EXPECT_EQ(page.back(), -77);
    read.outputCapacity = static_cast<uint32_t>(sizeof(page));
    ASSERT_EQ(services.ReadMaterialPacket(scene, caller, target, read, reply), scene::ManagedBridgeStatus::OK);
    EXPECT_EQ(page.front(), 17);
    EXPECT_EQ(page.back(), 17);
    packet.clear();
    append(packet, token);
    append(packet, uint64_t{8189});
    append(packet, uint32_t{815});
    append(packet, uint32_t{0});
    read = request(31, true, packet);
    read.output = std::bit_cast<char*>(page.data());
    read.outputCapacity = static_cast<uint32_t>(sizeof(page));
    ASSERT_EQ(services.ReadMaterialPacket(scene, caller, target, read, reply), scene::ManagedBridgeStatus::OK);
    EXPECT_EQ(page[814], UINT32_MAX);
    packet.clear();
    append(packet, token);
    ASSERT_EQ(services.Run({scene, caller, target, nullptr, false}, request(35, true, packet), result), scene::ManagedBridgeStatus::OK);
    ASSERT_EQ(run(32, false, {"values", "9004"}), scene::ManagedBridgeStatus::OK);
    const auto writeToken = static_cast<uint64_t>(result.integer);
    const auto stage = [&](uint64_t offset, uint32_t size, double last) {
        std::string bytes;
        append(bytes, writeToken);
        append(bytes, offset);
        append(bytes, size);
        append(bytes, uint32_t{0});
        for (uint32_t index = 0; index < size; ++index) {
            append(bytes, index + 1 == size ? last : 42.0);
        }
        return services.Run({scene, caller, target, nullptr, false}, request(33, false, bytes), result);
    };
    ASSERT_EQ(stage(0, 8189, 42), scene::ManagedBridgeStatus::OK);
    EXPECT_TRUE(component.Authoring().integerParamOverrides.empty());
    ASSERT_EQ(stage(8189, 815, UINT32_MAX), scene::ManagedBridgeStatus::OK);
    EXPECT_TRUE(component.Authoring().integerParamOverrides.empty());
    packet.clear();
    append(packet, writeToken);
    ASSERT_EQ(services.Run({scene, caller, target, nullptr, false}, request(34, false, packet), result), scene::ManagedBridgeStatus::OK);
    EXPECT_EQ(result.integer, 1);
    ASSERT_EQ(component.Authoring().integerParamOverrides.at("values").size(), 9004u);
    EXPECT_EQ(component.Authoring().integerParamOverrides.at("values").back(), UINT32_MAX);
    ASSERT_EQ(run(32, false, {"values", "9004"}), scene::ManagedBridgeStatus::OK);
    const auto invalidToken = static_cast<uint64_t>(result.integer);
    std::string invalid;
    append(invalid, invalidToken);
    append(invalid, uint64_t{0});
    append(invalid, uint32_t{2});
    append(invalid, uint32_t{0});
    append(invalid, 1.0);
    append(invalid, std::numeric_limits<double>::quiet_NaN());
    EXPECT_EQ(services.Run({scene, caller, target, nullptr, false}, request(33, false, invalid), result), scene::ManagedBridgeStatus::INVALID_ARGUMENT);
    EXPECT_EQ(component.Authoring().integerParamOverrides.at("values").front(), 42);
    EXPECT_EQ(component.Authoring().integerParamOverrides.at("values").back(), UINT32_MAX);
    math::Matrix4 matrix; for (unsigned row = 0; row < 4; ++row) for (unsigned column = 0; column < 4; ++column) matrix.m[row][column] = static_cast<float>(row * 4 + column);
    ASSERT_TRUE(scene::ScriptProxyFor<scene::ScriptMaterialProxy>(caller).Instance().SetMatrix(scene::MaterialPropertyId("matrix"), matrix));
    math::Matrix4 copied;
    ASSERT_TRUE(scene::ScriptProxyFor<scene::ScriptMaterialProxy>(caller).Instance().TryGetMatrix(scene::MaterialPropertyId("matrix"), copied));
    EXPECT_EQ(copied.m[2][3], 11);
    EXPECT_EQ(copied.m[3][3], 15);
}

/// @brief Managed asset leases bind to caller and cancel before owner retirement.
TEST_F(AssetStreamingIntegrationTest, ManagedAssetLeasesBindToCallerAndCancelBeforeOwnerRetirement)
{
    const auto path = TexturePath();
    std::string error;
    ASSERT_TRUE(asset::texturecache::BakeDistributionTexture(path, error)) << error;
    const std::string guid = asset::AssetDatabase::GuidFromPath(path);
    ASSERT_FALSE(guid.empty());
    scene::Scene testScene;
    auto& target = testScene.CreateGameObject("AssetOwner");
    scene::Script caller;
    caller.SetContext(&testScene, &target);
    scene::Script foreign;
    foreign.SetContext(&testScene, &target);
    struct RestorePlayMode final {
        bool previous;
        ~RestorePlayMode() { scene::Script::SetInPlayMode(previous); }
    } restore{scene::Script::IsInPlayMode()};
    scene::Script::SetInPlayMode(true);
    scene::managed_detail::ManagedServicesBridge services;
    scene::managed_detail::ManagedServiceResult result;
    const auto append = []<typename T>(std::string& bytes, const T& value) { bytes.append(std::bit_cast<const char*>(&value), sizeof(T)); };
    const auto invoke = [&](scene::Script& script, uint32_t index, bool readOnly, int64_t integer,
                            std::initializer_list<float> values = {}, std::initializer_list<std::string> text = {}) {
        std::string input;
        append(input, uint64_t{0});
        append(input, integer);
        append(input, static_cast<uint32_t>(values.size()));
        append(input, static_cast<uint32_t>(text.size()));
        for (float value : values) {
            append(input, value);
        }
        for (const std::string& value : text) {
            append(input, static_cast<uint32_t>(value.size()));
            input += value;
        }
        scene::ManagedBridgeRequest request;
        request.op = scene::ManagedBridgeOp::SERVICE_ASSETS;
        request.index = index;
        request.flags = readOnly ? 1u : 0u;
        request.generation = 7;
        request.ownerId = 9;
        request.instanceId = 11;
        request.callId = 13;
        request.input = input.data();
        request.inputBytes = static_cast<uint32_t>(input.size());
        return services.Run({testScene, script, target, nullptr, false}, request, result);
    };
    ASSERT_EQ(invoke(caller, 0, false, 0, {0}, {"guid:" + guid}), scene::ManagedBridgeStatus::OK);
    const uint64_t lease = std::bit_cast<uint64_t>(result.integer);
    ASSERT_NE(lease, 0u);
    EXPECT_EQ(invoke(foreign, 1, true, std::bit_cast<int64_t>(lease)), scene::ManagedBridgeStatus::INVALID_SCOPE);
    ASSERT_EQ(invoke(caller, 1, true, std::bit_cast<int64_t>(lease)), scene::ManagedBridgeStatus::OK);
    ASSERT_EQ(result.values.size(), 5u);
    services.CancelOwner(9, &caller);
    EXPECT_EQ(invoke(caller, 1, true, std::bit_cast<int64_t>(lease)), scene::ManagedBridgeStatus::NOT_FOUND);

    ASSERT_EQ(invoke(caller, 0, false, 0, {0}, {"guid:" + guid}), scene::ManagedBridgeStatus::OK);
    const uint64_t retiredLease = std::bit_cast<uint64_t>(result.integer);
    ASSERT_NE(retiredLease, 0u);
    services.RetireGeneration(7);
    EXPECT_EQ(invoke(caller, 1, true, std::bit_cast<int64_t>(retiredLease)), scene::ManagedBridgeStatus::NOT_FOUND);
    services.CancelOwner(9, &caller);
}
} /// @note namespace
/// @brief Nested same slot sync keeps current publication and outer immutable call snapshot.
TEST_F(MaterialPathScratchTest, NestedSameSlotSyncKeepsCurrentPublicationAndOuterImmutableCallSnapshot)
{
    const auto first = MakeTexture("TemplateFirst.tga"), previous = MakeTexture("TemplatePrevious.tga");
    const auto handle = MakeMaterial("TemplateReentry.mat");
    const auto shaderPath = m_temp.File("MaterialPathScratchFixture.hlsl").generic_string();
    ASSERT_TRUE(util::file_io::WriteText(shaderPath, "float4 PSMain() : SV_Target { return 1; }\n"));
    ASSERT_TRUE(util::file_io::WriteText(shaderPath + ".meta",
        "[meta]\nguid='00000000000000000000000000000011'\n[shader]\nversion=1\n"
        "vertex='standard_surface_v1'\nsurface='lambert_v1'\nopacity='opaque_v1'\nvariants='standard_surface_v1'\n"));
    auto* source = asset::AssetManager::Get<asset::MaterialAsset>(handle);
    ASSERT_NE(source, nullptr);
    EditMaterialAuthoring(*source, [&](auto& values) { values.shaderPath = shaderPath; });
    scene::MaterialComponent component;
    testkit::BindMaterialAsset(component, handle);
    EditMaterialAuthoring(component, [&](auto& values) {
        values.textureOverrides["albedo"] = first;
        values.textureOverrides["metallic"] = previous;
    });
    const auto outerSnapshot = component.ReadAuthoring();
    bool nestedRan = false;
    m_renderer.beforeTextureCreate = [&] {
        nestedRan = true;
        EditMaterialAuthoring(component, [&](auto& values) {
            for (const auto* name : asset::kMaterialTextureSlotNames) values.textureOverrides[name] = "";
            values.paramOverrides["albedo"] = {0.9f, 0.8f, 0.7f, 1.0f};
        });
        const auto* nested = scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 50, nullptr);
        ASSERT_NE(nested, nullptr);
        EXPECT_EQ(TextureMask(*nested), 0u);
    };
    const auto* outer = scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 200, nullptr);
    ASSERT_NE(outer, nullptr);
    ASSERT_TRUE(nestedRan);
    EXPECT_EQ(m_resources.Shaders().GetCapabilities(outer->shader).vertex, renderer::ShaderVertexContract::STANDARD_SURFACE);
    EXPECT_EQ(TextureMask(*outer), 5u);
    float color = 0;
    std::memcpy(&color, outer->paramData.data(), sizeof(color));
    EXPECT_FLOAT_EQ(color, 0.2f);
    EXPECT_EQ(outerSnapshot->Data().textureOverrides.at("albedo"), first);
    ASSERT_NE(component.ReadAuthoring(), outerSnapshot);
    std::fill(component.material->paramData.begin(), component.material->paramData.end(), uint8_t{0xCD});
    const auto* current = scene::SyncMaterialSlotPrepared(component, 0, m_resources, false, 75, nullptr);
    ASSERT_NE(current, nullptr);
    EXPECT_EQ(TextureMask(*current), 0u);
    std::memcpy(&color, current->paramData.data(), sizeof(color));
    EXPECT_FLOAT_EQ(color, 0.9f);
    EXPECT_EQ(m_renderer.materialUpload, current->paramData);
}


} /// @note namespace fbzz::tests
