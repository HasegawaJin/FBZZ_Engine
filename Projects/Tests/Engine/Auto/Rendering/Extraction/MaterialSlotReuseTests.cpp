/// @file    MaterialSlotReuseTests.cpp
/// @brief   前のフレームから変わっていない材質スロットを同期せずに使い回し、変わったスロットは必ず作り直すことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-26
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <TestKit/Engine/MaterialAuthoring.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Core/Util/FileIO.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Engine/Asset/Instances/InstanceSetAsset.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Asset/Streaming/TextureStreamCache.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Rendering/Extraction/ViewRenderInputs.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Rendering/RenderSceneSync.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include "../../../../../Engine/src/Rendering/Extraction/MaterialSlotSync.hpp"
#include "../../../Fixtures/SmallTextures.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {

constexpr std::string_view SYNCHRONIZE_MARKER = "RenderSceneExtractor::MaterialSynchronize"; ///< 材質スロットを 1 つ同期するたびに残る計測名。
constexpr uint32_t TEXTURE_EDGE = 16; ///< テストで使う画像の一辺 [px]。
constexpr float OBJECT_DISTANCE = 8.0f; ///< カメラから物体の中心までの距離 [m]。物体の半径は 1 m。
constexpr std::string_view SURFACE_DECLARATION =
    "version=1\nvertex='standard_surface_v1'\nsurface='metallic_roughness_v1'\nopacity='alpha_clip_v1'\nvariants='standard_surface_v1'\n";
constexpr std::string_view SKINNED_DECLARATION =
    "version=1\nvertex='standard_skinned_v1'\nsurface='metallic_roughness_v1'\nopacity='alpha_clip_v1'\nvariants='standard_skinned_v1'\n";

/// @brief 書き込まれた中身を読み返せる定数バッファ。
class RecordingConstantBuffer final : public renderer::IConstantBuffer {
public:
    explicit RecordingConstantBuffer(size_t size) : m_bytes(size) {}
    size_t GetSize() const override { return m_bytes.size(); }
    void Update(const void* data, size_t size) override
    {
        ASSERT_LE(size, m_bytes.size());
        std::memcpy(m_bytes.data(), data, size);
    }
    const std::vector<uint8_t>& Bytes() const { return m_bytes; }

private:
    std::vector<uint8_t> m_bytes; ///< 最後に書き込まれた中身。
};

/// @brief CPU 上にだけ置く、頂点とインデックスのバッファ。
class CpuGeometryBuffer final : public renderer::IBuffer {
public:
    CpuGeometryBuffer(const void* data, size_t size, uint32_t stride) : m_bytes(size), m_stride(stride)
    {
        if (data && size != 0) {
            std::memcpy(m_bytes.data(), data, size);
        }
    }
    void Update(const void* data, size_t size) override
    {
        ASSERT_LE(size, m_bytes.size());
        std::memcpy(m_bytes.data(), data, size);
    }
    size_t GetSize() const override { return m_bytes.size(); }
    uint32_t GetStride() const override { return m_stride; }
    bool CopyData(size_t offset, size_t size, void* output) const override
    {
        if (offset > m_bytes.size() || size > m_bytes.size() - offset) {
            return false;
        }
        std::memcpy(output, m_bytes.data() + offset, size);
        return true;
    }

private:
    std::vector<uint8_t> m_bytes; ///< バッファの中身。
    uint32_t m_stride; ///< 頂点の間隔 [byte]。インデックスでは 0。
};

/// @brief 作るたびに別のバインドレス番号を持つテクスチャ。
class IndexedTexture final : public renderer::ITexture {
public:
    IndexedTexture(uint32_t width, uint32_t height, uint32_t bindlessIndex)
        : m_width(width), m_height(height), m_bindlessIndex(bindlessIndex) {}
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }
    uint32_t GetBindlessIndex() const override { return m_bindlessIndex; }

private:
    uint32_t m_width; ///< 幅 [px]。
    uint32_t m_height; ///< 高さ [px]。
    uint32_t m_bindlessIndex; ///< シェーダーがテクスチャを引く番号。
};

/// @brief 定数の並びだけを持つシェーダー。
class LayoutShader final : public renderer::IShader {
public:
    LayoutShader(std::string path, const renderer::ShaderDescriptor& layout)
        : m_path(std::move(path)), m_layout(std::make_shared<const renderer::ShaderDescriptor>(layout)) {}
    const std::string& GetPath() const override { return m_path; }
    const renderer::ShaderDescriptor& GetDescriptor() const override { return *m_layout; }
    std::shared_ptr<const renderer::ShaderDescriptor> ShareDescriptor() const override { return m_layout; }

private:
    std::string m_path; ///< 読み込みに使ったパス。
    std::shared_ptr<const renderer::ShaderDescriptor> m_layout; ///< 定数とテクスチャの並び。
};

/// @brief 数値の定数 1 つの宣言。
renderer::ShaderVarDesc Number(const char* name, uint32_t offset, uint8_t columns = 1,
    renderer::ShaderVarType type = renderer::ShaderVarType::Float)
{
    const auto varClass = columns == 1 ? renderer::ShaderVarClass::Scalar : renderer::ShaderVarClass::Vector;
    return {name, offset, columns * 4u, 1, columns, varClass, type};
}

/// @brief GBuffer の定数と同じ並び。定数バッファを、そのまま GBuffer の定数として使える。
renderer::ShaderDescriptor OrderedLayout()
{
    renderer::ShaderDescriptor layout;
    layout.vars = {
        Number("albedo", 0, 4), Number("metallic", 16), Number("roughness", 20), Number("normalStrength", 24),
        Number("occlusionStrength", 28), Number("emissiveColor", 32, 3), Number("emissiveScale", 44),
        Number("uvTiling", 48, 2), Number("uvOffset", 56, 2), Number("alphaCutoff", 64), Number("leafWindStrength", 68),
        Number("leafWindFrequency", 72), Number("leafWindRootHeight", 76), Number("backfaceNormal", 88), Number("parallaxDepth", 92),
    };
    layout.textureMaskOffset = 80;
    layout.cbufferSize = 96;
    return layout;
}

/// @brief GBuffer と違う並び。整数の値と、テクスチャの番号も持つ。
/// @param[in] shift 先頭に空ける行の数 (1 行は 16 byte)。値の位置だけが違う版を作る。
renderer::ShaderDescriptor ShuffledLayout(uint32_t shift = 0)
{
    const uint32_t base = shift * 16;
    renderer::ShaderDescriptor layout;
    layout.vars = {
        Number("uvTiling", base, 2), Number("uvOffset", base + 8, 2), Number("albedo", base + 16, 4),
        Number("roughness", base + 32), Number("metallic", base + 36), Number("alphaCutoff", base + 40),
        Number("clearcoat", base + 44), Number("flags", base + 48, 1, renderer::ShaderVarType::UInt),
    };
    layout.textureMaskOffset = base + 52;
    for (uint32_t slot = 0; slot < renderer::kMaterialTextureSlotCount; ++slot) {
        layout.textures.push_back({renderer::kMaterialTextureSlots[slot].field, slot, base + 64 + slot * 4});
    }
    layout.cbufferSize = base + 96;
    return layout;
}

/// @brief 宣言した機能に要る alphaCutoff を欠く並び。この間は、GBuffer へ描けないシェーダーになる。
renderer::ShaderDescriptor LayoutWithoutCutoff()
{
    auto layout = ShuffledLayout();
    std::erase_if(layout.vars, [](const auto& variable) { return variable.name == "alphaCutoff"; });
    return layout;
}

/// @brief 材質の同期に要る資源だけを、CPU 上に作る描画先。
class MaterialTestRenderer final : public renderer::IRenderer {
public:
    std::unordered_map<std::string, renderer::ShaderDescriptor> layouts; ///< シェーダーのファイル名ごとの定数の並び。無い名前は読み込みに失敗する。
    uint32_t nextBindlessIndex = 1; ///< 次に作るテクスチャへ付ける番号。作るたびに 1 増える。

    bool PrepareShaderReload() override { return true; }
    std::unique_ptr<renderer::IShader> CreateNativeShader(const std::string& path) override
    {
        if (renderer::IsErrorShader(path)) {
            return std::make_unique<LayoutShader>(path, renderer::ShaderDescriptor{});
        }
        const auto layout = layouts.find(std::filesystem::path(path).filename().string());
        return layout != layouts.end() ? std::make_unique<LayoutShader>(path, layout->second) : nullptr;
    }
    std::unique_ptr<renderer::IConstantBuffer> CreateNativeConstantBuffer(size_t size) override
    {
        return std::make_unique<RecordingConstantBuffer>(size);
    }
    std::unique_ptr<renderer::IBuffer> CreateNativeVertexBuffer(const void* data, size_t size, uint32_t stride) override
    {
        return std::make_unique<CpuGeometryBuffer>(data, size, stride);
    }
    std::unique_ptr<renderer::IBuffer> CreateNativeIndexBuffer(const void* data, uint32_t count) override
    {
        return std::make_unique<CpuGeometryBuffer>(data, count * sizeof(uint32_t), 0);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTexture(const std::string&) override { return MakeTexture(TEXTURE_EDGE, TEXTURE_EDGE); }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromData(const uint8_t*, uint32_t width, uint32_t height) override
    {
        return MakeTexture(width, height);
    }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromDataMips(const renderer::TextureMipData* mips, uint32_t count) override
    {
        return mips && count != 0 ? MakeTexture(mips[0].width, mips[0].height) : nullptr;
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
    std::unique_ptr<renderer::ITexture> CreateNativeTexture3DFromData(const uint8_t*, uint32_t, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeTextureFromRenderTarget(
        renderer::IRenderTarget&, uint32_t, renderer::RenderTargetTextureKind) override { return {}; }
    std::unique_ptr<renderer::IPipelineState> CreateNativePipelineState(const renderer::PipelineStateDesc&) override { return {}; }
    std::unique_ptr<renderer::IRenderTarget> CreateNativeRenderTarget(uint32_t, uint32_t, const renderer::RenderTargetDesc&) override { return {}; }
    std::unique_ptr<renderer::ITexture> CreateNativeComputeTexture(uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }
    std::unique_ptr<renderer::IStructuredBuffer> CreateNativeRWStructuredBuffer(const void*, uint32_t, uint32_t) override { return {}; }

private:
    std::unique_ptr<renderer::ITexture> MakeTexture(uint32_t width, uint32_t height)
    {
        return std::make_unique<IndexedTexture>(width, height, nextBindlessIndex++);
    }
};

/// @brief 決まった GPU テクスチャを返す読み込み器。返す前に、登録されている処理を 1 回だけ呼び戻す。
class CallbackTextureImporter final : public asset::IAssetImporter<asset::TextureAsset> {
public:
    CallbackTextureImporter(renderer::ResourceHandle<renderer::TextureTag> texture, std::function<void()>& beforeImport)
        : m_texture(texture), m_beforeImport(beforeImport) {}
    std::unique_ptr<asset::TextureAsset> Import(const std::string& path, renderer::ResourceManager*) override
    {
        const auto callback = std::exchange(m_beforeImport, {});
        if (callback) {
            callback();
        }
        auto imported = std::make_unique<asset::TextureAsset>();
        imported->sourcePath = path;
        imported->sourceWidth = TEXTURE_EDGE;
        imported->sourceHeight = TEXTURE_EDGE;
        imported->gpuHandle = m_texture;
        return imported;
    }

private:
    renderer::ResourceHandle<renderer::TextureTag> m_texture; ///< 毎回返すテクスチャ。
    std::function<void()>& m_beforeImport; ///< 次の読み込みの途中で呼ぶ処理。テストが持つ。
};

/// @brief 材質の編集を、本番と同じ下書きと公開の手順で行う。
template<typename Owner, typename Change>
void EditAuthoring(Owner& owner, Change&& change)
{
    auto edit = owner.BeginAuthoringEdit();
    change(edit.Draft());
    EXPECT_NE(edit.Commit(owner), asset::detail::MaterialAuthoringCommitResult::CONFLICT);
}

/// @brief スロットの粗さを、材質アセットの値に代えて使わせる。
template<typename Owner>
void OverrideRoughness(Owner& owner, float roughness)
{
    EditAuthoring(owner, [&](auto& values) { values.paramOverrides["roughness"] = {roughness}; });
}

} // namespace

/// @brief 本番と同じ順に同期段と抽出を行い、材質を同期した回数と、描画入力が指す定数の中身を読むための土台。
class MaterialSlotReuseTest : public testkit::EngineFixture {
protected:
    void SetUp() override
    {
        EngineFixture::SetUp();
        m_resources = std::make_unique<renderer::ResourceManager>(m_renderer);
        m_scene.SetResourceManager(m_resources.get());
        asset::AssetManager::Init(*m_resources, m_temp.Path().generic_string() + "/");
        asset::DataAssetRegistry::ClearCache();
        ASSERT_TRUE(m_temp.IsValid());

        // 使われなくなったテクスチャを、数フレームで解放させる。
        asset::AssetStreamer::Config streaming;
        streaming.evictionGracePumps = 1;
        asset::AssetStreamer::Engine().Configure(streaming);
        auto& resolver = asset::StreamedTextureResolver::Engine();
        resolver.SetReleaseAfterFrames(1);
        m_savedMissPolicy = resolver.GetMissPolicy();
        resolver.SetMissPolicy(asset::StreamedTextureResolver::MissPolicy::Synchronous);

        m_wasProfilerEnabled = profiler::Profiler::IsEnabled();
        m_savedCaptureFilter = profiler::Profiler::GetRequestedCaptureFilter();
        profiler::Profiler::SetEnabled(false);
        profiler::Profiler::SetEnabled(true);
        profiler::Profiler::RequestCaptureFilter({});

        m_mesh.indexCount = 3;
        m_mesh.boundsRadius = 1.0f;
        for (int i = 0; i < 2; ++i) {
            m_model.meshes.push_back(std::make_unique<renderer::Mesh>(m_mesh));
        }
        // 直前のテストが残した配置パーツの材質を、この描画先が資源を作る前に手放させる。
        (void)Extract(m_scene);
    }

    void TearDown() override
    {
        m_scene.Clear();
        m_resources->Lifetime().Reset();
        (void)Extract(m_scene);
        asset::DataAssetRegistry::ClearCache();
        asset::AssetManager::UnloadAll();
        asset::AssetStreamer::Engine().Configure({});
        asset::StreamedTextureResolver::Engine().SetReleaseAfterFrames(300);
        asset::StreamedTextureResolver::Engine().SetMissPolicy(m_savedMissPolicy);
        profiler::Profiler::RequestCaptureFilter(m_savedCaptureFilter);
        profiler::Profiler::SetEnabled(false);
        profiler::Profiler::SetEnabled(m_wasProfilerEnabled);
        m_resources.reset();
        EngineFixture::TearDown();
    }

    /// @brief シェーダーと機能の宣言を書き出し、定数の並びを登録する。
    /// @param[in] declaration `.meta` の [shader] の中身。空なら宣言を付けない。
    /// @return シェーダーのパス。
    std::string MakeShader(const std::string& name, std::string_view declaration, const renderer::ShaderDescriptor& layout)
    {
        const std::string path = m_temp.File(name).generic_string();
        const std::string number = std::to_string(++m_shaderCount);
        std::string meta = "[meta]\nguid='" + std::string(32 - number.size(), '0') + number + "'\n";
        if (!declaration.empty()) {
            meta += "[shader]\n" + std::string(declaration);
        }
        EXPECT_TRUE(util::file_io::WriteText(path, "float4 PSMain() : SV_Target { return 1; }\n"));
        EXPECT_TRUE(util::file_io::WriteText(path + ".meta", meta));
        m_renderer.layouts[name] = layout;
        return path;
    }

    /// @brief 無地の TGA 画像を書き出す。
    /// @param[in] baked 配布用のキャッシュも作るか。作らなければ、登録されている読み込み器が画像を読む。
    /// @return 画像のパス。
    std::string MakeTexture(const std::string& name, bool baked = true)
    {
        const std::string path = m_temp.File(name).generic_string();
        constexpr std::array<uint8_t, 18> HEADER{0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, TEXTURE_EDGE, 0, TEXTURE_EDGE, 0, 32, 0x28};
        std::string image(HEADER.begin(), HEADER.end());
        image.append(static_cast<size_t>(TEXTURE_EDGE) * TEXTURE_EDGE * 4, '\x7f');
        std::ofstream(path, std::ios::binary).write(image.data(), static_cast<std::streamsize>(image.size()));
        if (baked) {
            std::string error;
            EXPECT_TRUE(asset::texturecache::BakeDistributionTexture(path, error)) << error;
        }
        return path;
    }

    /// @brief 右下の正方形を「Corner」という名前の Sprite にする設定を、画像の `.meta` へ書き出す。
    /// @param[in] edge 正方形の一辺 [px]。
    static void WriteCornerSprite(const std::string& path, uint32_t edge)
    {
        asset::SpriteRect corner;
        corner.id = "corner";
        corner.name = "Corner";
        corner.x = TEXTURE_EDGE - edge;
        corner.y = TEXTURE_EDGE - edge;
        corner.width = edge;
        corner.height = edge;
        asset::TextureAsset atlas;
        atlas.sourcePath = path;
        atlas.settings.spriteMode = asset::SpriteMode::Multiple;
        atlas.settings.sprites.push_back(corner);
        EXPECT_TRUE(asset::TexDescSerializer{}.Save(atlas, path + ".meta"));
    }

    /// @brief 右下の 1/4 を「Corner」という名前の Sprite にした画像を書き出す。
    std::string MakeAtlas(const std::string& name)
    {
        const std::string path = MakeTexture(name, false);
        WriteCornerSprite(path, TEXTURE_EDGE / 2);
        std::string error;
        EXPECT_TRUE(asset::texturecache::BakeDistributionTexture(path, error)) << error;
        return path;
    }

    /// @brief 材質アセットを書き出して読み込む。
    /// @param[in] albedo 基準色のテクスチャ。空なら付けない。
    asset::AssetHandle<asset::MaterialAsset> MakeMaterial(const std::string& name, const std::string& shader, const std::string& albedo = {})
    {
        asset::MaterialAssetAuthoring values;
        values.shaderPath = shader;
        values.params["albedo"] = {0.2f, 0.3f, 0.4f, 1.0f};
        values.params["roughness"] = {0.5f};
        values.params["uvTiling"] = {1.0f, 1.0f};
        const std::string path = m_temp.File(name).generic_string();
        EXPECT_TRUE(asset::SaveMaterialAssetToFile(path, values));
        const auto handle = asset::AssetManager::Load<asset::MaterialAsset>(path);
        auto* material = asset::AssetManager::Get<asset::MaterialAsset>(handle);
        EXPECT_NE(material, nullptr);
        if (material && !albedo.empty()) {
            EditAuthoring(*material, [&](auto& draft) { draft.textures["albedo"] = albedo; });
        }
        return handle;
    }

    /// @brief 材質を付けた静的メッシュを、カメラの正面に置く。
    scene::GameObject& AddObject(scene::Scene& scene, asset::AssetHandle<asset::MaterialAsset> material)
    {
        auto& owner = AddOwner(scene, material);
        scene::MeshRenderer body;
        body.mesh = &m_mesh;
        owner.AddComponent<scene::MeshRenderer>(body);
        return owner;
    }

    /// @brief 材質を付けただけの、まだ何も描かない物体を、カメラの正面に置く。
    scene::GameObject& AddOwner(scene::Scene& scene, asset::AssetHandle<asset::MaterialAsset> material)
    {
        auto& owner = scene.CreateGameObject("Painted");
        owner.transform.position = owner.transform.worldPosition = {0.0f, 0.0f, OBJECT_DISTANCE};
        testkit::BindMaterialAsset(owner.AddComponent<scene::MaterialComponent>(), material);
        return owner;
    }

    /// @brief スキンメッシュを足す。i 番目のサブメッシュは、材質スロット i で描く。
    void AddSkin(scene::GameObject& owner, std::vector<uint32_t> submeshes)
    {
        scene::SkinnedMeshRenderer skin;
        skin.model = &m_model;
        skin.submeshIndices = std::move(submeshes);
        owner.AddComponent<scene::SkinnedMeshRenderer>(skin);
    }

    static scene::MaterialComponent& MaterialOf(scene::GameObject& owner) { return *owner.GetComponent<scene::MaterialComponent>(); }

    /// @brief 1 フレームぶんの描画入力を作り、材質を同期した回数を m_synchronizations へ残す。
    std::shared_ptr<const renderer::RenderInputs> Extract(scene::Scene& scene)
    {
        renderer::Camera camera;
        camera.m_position = {};
        renderer::RenderSettings settings;
        scene::RenderViewInputs context(scene, {m_renderer, *m_resources, camera, settings, {}, UINT32_MAX});
        context.isDeferred = true;
        context.cullProjScaleY = 1.0f;
        context.height = m_viewHeight;
        context.frameCount = ++m_frame;
        renderer::RenderPassOutputs outputs;

        profiler::Profiler::BeginFrame();
        scene::SyncRenderSceneState(scene, context.debugView);
        scene::PrepareViewRenderInputs(context, outputs);
        profiler::Profiler::EndFrame();

        const auto& records = profiler::Profiler::GetLastFrameRecords();
        m_synchronizations = static_cast<size_t>(std::count_if(records.begin(), records.end(),
            [](const auto& record) { return SYNCHRONIZE_MARKER == record.name; }));
        return context.renderInputs;
    }

    /// @brief フレームの終わりに本番が行う、テクスチャの利用権の整理と解放を進める。
    static void FinishFrame()
    {
        asset::StreamedTextureResolver::Engine().EndFrame();
        asset::AssetStreamer::Engine().Pump();
    }

    /// @brief 読み込み済みのテクスチャを捨てさせる。次に要求したとき、画像から読み直す。
    static void DropTexture(const std::string& path)
    {
        asset::StreamedTextureResolver::Engine().Reset();
        asset::AssetManager::Unload<asset::TextureAsset>(path);
    }

    /// @brief どの画像とも結び付かないテクスチャを作る。
    renderer::ResourceHandle<renderer::TextureTag> UploadTexture()
    {
        const std::vector<uint8_t> pixels(static_cast<size_t>(TEXTURE_EDGE) * TEXTURE_EDGE * 4, 255);
        return m_resources->Textures().Create(pixels.data(), TEXTURE_EDGE, TEXTURE_EDGE);
    }

    /// @brief 描画入力が指す定数バッファのうち、シェーダーが読む範囲の中身。
    std::vector<uint8_t> Constants(const renderer::RenderMaterial& material)
    {
        const auto* shader = m_resources->Get(material.shader);
        const auto* buffer = m_resources->Get(material.paramsBuffer);
        if (!shader || !buffer) {
            return {};
        }
        auto bytes = static_cast<const RecordingConstantBuffer*>(buffer)->Bytes();
        bytes.resize(std::min<size_t>(bytes.size(), shader->GetDescriptor().cbufferSize));
        return bytes;
    }

    /// @brief 描画入力が指す定数バッファから、名前の付いた数値を読む。
    /// @return シェーダーに無い名前なら NaN。
    float Parameter(const renderer::RenderMaterial& material, std::string_view name)
    {
        float value = std::numeric_limits<float>::quiet_NaN();
        const auto* shader = m_resources->Get(material.shader);
        const auto* variable = shader ? shader->GetDescriptor().FindVar(name) : nullptr;
        const auto bytes = Constants(material);
        if (variable && variable->offset + sizeof(value) <= bytes.size()) {
            std::memcpy(&value, bytes.data() + variable->offset, sizeof(value));
        }
        return value;
    }

    /// @brief 描画入力が指す定数バッファから、基準色のテクスチャの番号を読む。
    uint32_t AlbedoIndex(const renderer::RenderMaterial& material)
    {
        uint32_t index = renderer::INVALID_BINDLESS_INDEX;
        const auto* shader = m_resources->Get(material.shader);
        const auto bytes = Constants(material);
        const bool declared = shader && !shader->GetDescriptor().textures.empty();
        if (declared && shader->GetDescriptor().textures[0].constantOffset + sizeof(index) <= bytes.size()) {
            std::memcpy(&index, bytes.data() + shader->GetDescriptor().textures[0].constantOffset, sizeof(index));
        }
        return index;
    }

    testkit::TempDir m_temp{"material-slot-reuse"}; ///< 画像・シェーダー・材質の置き場。
    MaterialTestRenderer m_renderer; ///< 資源を CPU 上に作る描画先。
    std::unique_ptr<renderer::ResourceManager> m_resources; ///< テストごとに作り直す資源の管理先。
    scene::Scene m_scene; ///< 結果を使い回すシーン。
    renderer::Mesh m_mesh; ///< 半径 1 m の静的メッシュ。
    asset::Model m_model; ///< 半径 1 m のサブメッシュを 2 つ持つスキンメッシュ。
    size_t m_synchronizations = 0; ///< 直前の Extract で材質スロットを同期した回数。
    uint32_t m_viewHeight = 1024; ///< 画面の高さ [px]。物体は、この 1/8 の大きさに写る。

private:
    asset::StreamedTextureResolver::MissPolicy m_savedMissPolicy = asset::StreamedTextureResolver::MissPolicy::Placeholder; ///< テスト前の設定。
    profiler::PerformanceCaptureFilter m_savedCaptureFilter; ///< テスト前の計測の絞り込み。
    bool m_wasProfilerEnabled = false; ///< テスト前に計測が有効だったか。
    uint64_t m_frame = 0; ///< 抽出へ渡したフレーム番号。
    uint32_t m_shaderCount = 0; ///< 書き出したシェーダーの数。GUID に使う。
};

/// @brief 変わっていないスロットは次のフレームから同期せず、1 つを編集したら、そのスロットだけを同期して新しい値を描く。
TEST_F(MaterialSlotReuseTest, UnchangedSlotsAreNotSynchronizedAgain)
{
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto painted = MakeMaterial("Painted.mat", shader, MakeTexture("Paint.tga"));
    AddObject(m_scene, MakeMaterial("Plain.mat", shader));
    auto& edited = MaterialOf(AddObject(m_scene, painted));
    OverrideRoughness(edited, 0.25f);
    OverrideRoughness(MaterialOf(AddObject(m_scene, painted)), 0.375f);
    (void)Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 3u);

    (void)Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 0u);

    OverrideRoughness(edited, 0.75f);
    const auto changed = Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 1u);
    ASSERT_EQ(changed->items.size(), 3u);
    EXPECT_FLOAT_EQ(Parameter(changed->items[0].material, "roughness"), 0.5f);
    EXPECT_FLOAT_EQ(Parameter(changed->items[1].material, "roughness"), 0.75f);
    EXPECT_FLOAT_EQ(Parameter(changed->items[2].material, "roughness"), 0.375f);
    (void)Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 0u);
}

/// @brief 材質の指定を差し替えると、前に解決した材質は返さない。写したスロットは、写し元と同じ材質から始まる。
TEST_F(MaterialSlotReuseTest, SlotsReturnTheMaterialAssignedLast)
{
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto first = MakeMaterial("First.mat", shader);
    const auto second = MakeMaterial("Second.mat", shader);
    const std::string firstPath = m_temp.File("First.mat").generic_string();
    scene::MaterialSlot slot;
    slot.SetMaterialPath(firstPath);
    EXPECT_FALSE(slot.GetMaterialAsset().IsValid());
    ASSERT_TRUE(slot.SyncMaterialAsset());
    EXPECT_EQ(slot.GetMaterialAsset(), first);

    // ハンドルでの指定は、パスから解決した材質より優先する。
    testkit::BindMaterialAsset(slot, second);
    EXPECT_EQ(slot.GetMaterialAsset(), second);
    scene::MaterialSlot copied = slot;
    EXPECT_EQ(copied.GetMaterialAsset(), second);
    testkit::BindMaterialAsset(copied, first);
    EXPECT_EQ(copied.GetMaterialAsset(), first);
    EXPECT_EQ(slot.GetMaterialAsset(), second);

    // ハンドルを外したら、パスから解決し直すまでは材質が無い。
    testkit::BindMaterialAsset(slot, asset::AssetHandle<asset::MaterialAsset>{});
    EXPECT_FALSE(slot.GetMaterialAsset().IsValid());
    ASSERT_TRUE(slot.SyncMaterialAsset());
    EXPECT_EQ(slot.GetMaterialAsset(), first);
}

/// @brief 配置セットの部品も変わらない間は同期せず、材質アセットを編集したら次のフレームで反映する。
TEST_F(MaterialSlotReuseTest, PlacedPartsAreSynchronizedOnlyWhenTheirMaterialChanges)
{
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto leaves = MakeMaterial("Leaves.mat", shader, MakeTexture("Leaf.tga"));
    const auto file = m_temp.File("Placements.fzdata").generic_string();
    ASSERT_TRUE(asset::DataAssetRegistry::Create(file, asset::InstanceSetAsset::TYPE_NAME));
    auto* definition = static_cast<asset::InstanceSetAsset*>(asset::DataAssetRegistry::Resolve(file));
    ASSERT_NE(definition, nullptr);
    const std::array<asset::InstanceMeshPart, 1> parts{{{"primitive:cube", m_temp.File("Leaves.mat").generic_string(), 0}}};
    const std::array<float, 1> heights{0.0f};
    const std::array<renderer::InstancePlacement, 1> placements{{{7, {1.0f, 2.0f, 3.0f}, {}, {1.0f, 1.0f, 1.0f}, true}}};
    ASSERT_TRUE(definition->Replace(parts, heights, placements));
    m_scene.CreateGameObject("Placements").AddComponent<scene::InstancedMeshComponent>().m_instanceSetRef.path = file;
    (void)Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 1u);

    (void)Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 0u);

    auto* material = asset::AssetManager::Get<asset::MaterialAsset>(leaves);
    ASSERT_NE(material, nullptr);
    EditAuthoring(*material, [](auto& values) { values.params["roughness"] = {0.875f}; });
    const auto changed = Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 1u);
    ASSERT_EQ(changed->View().instances.size(), 1u);
    ASSERT_EQ(changed->View().instances[0].parts.size(), 1u);
    EXPECT_FLOAT_EQ(Parameter(changed->View().instances[0].parts[0].mesh.material, "roughness"), 0.875f);
}

/// @brief 使い回している間もテクスチャは解放されず、使う物体が無くなると解放される。
TEST_F(MaterialSlotReuseTest, ReusedSlotsKeepTheirTexturesUntilTheyAreGone)
{
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    AddObject(m_scene, MakeMaterial("Painted.mat", shader, MakeTexture("Paint.tga")));
    const auto first = Extract(m_scene);
    ASSERT_EQ(first->items.size(), 1u);
    const auto texture = first->items[0].material.textures[0];
    ASSERT_NE(m_resources->Get(texture), nullptr);

    for (int frame = 0; frame < 5; ++frame) {
        FinishFrame();
        const auto reused = Extract(m_scene);
        EXPECT_EQ(m_synchronizations, 0u);
        EXPECT_EQ(reused->items[0].material.textures[0], texture);
        EXPECT_NE(m_resources->Get(texture), nullptr);
    }

    m_scene.Clear();
    for (int frame = 0; frame < 5; ++frame) {
        FinishFrame();
    }
    EXPECT_EQ(asset::StreamedTextureResolver::Engine().HeldCount(), 0u);
    EXPECT_EQ(m_resources->Get(texture), nullptr);
}

/// @brief 使い回している間に、テクスチャの読み込みが終わったときと、中身だけが差し替わったときは、新しい番号を定数へ書く。
TEST_F(MaterialSlotReuseTest, ReusedSlotsFollowFinishedLoadsAndReplacedContents)
{
    asset::StreamedTextureResolver::Engine().SetMissPolicy(asset::StreamedTextureResolver::MissPolicy::Placeholder);
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto texture = MakeTexture("Paint.tga");
    AddObject(m_scene, MakeMaterial("Painted.mat", shader, texture));
    (void)Extract(m_scene);
    const auto waiting = Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 0u);
    ASSERT_EQ(waiting->items.size(), 1u);
    EXPECT_EQ(waiting->items[0].material.textures[0], m_resources->Textures().GetWhite());

    auto& streamer = asset::AssetStreamer::Engine();
    const auto lease = streamer.Request<asset::TextureAsset>(texture);
    ASSERT_TRUE(streamer.CompleteNow(lease.Handle()));
    const auto loaded = Extract(m_scene);
    const auto loadedTexture = loaded->items[0].material.textures[0];
    ASSERT_NE(m_resources->Get(loadedTexture), nullptr);
    EXPECT_NE(loadedTexture, m_resources->Textures().GetWhite());
    EXPECT_EQ(AlbedoIndex(loaded->items[0].material), m_resources->Get(loadedTexture)->GetBindlessIndex());

    (void)Extract(m_scene);
    EXPECT_EQ(m_synchronizations, 0u);
    ASSERT_TRUE(m_resources->Textures().ReplaceContents(loadedTexture, UploadTexture()));
    const auto replaced = Extract(m_scene);
    EXPECT_EQ(replaced->items[0].material.textures[0], loadedTexture);
    EXPECT_EQ(AlbedoIndex(replaced->items[0].material), m_resources->Get(loadedTexture)->GetBindlessIndex());
}

/// @brief テクスチャの読み込みから呼び戻された処理がスロットを編集したら、覚えていた結果を捨てて、編集した値を描く。
TEST_F(MaterialSlotReuseTest, EditsMadeWhileATextureReloadsAreDrawn)
{
    std::function<void()> beforeImport;
    asset::AssetManager::RegisterImporter<asset::TextureAsset>(std::make_unique<CallbackTextureImporter>(UploadTexture(), beforeImport));
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto texture = MakeTexture("Paint.tga", false);
    auto& component = MaterialOf(AddObject(m_scene, MakeMaterial("Painted.mat", shader, texture)));
    OverrideRoughness(component, 0.25f);
    (void)Extract(m_scene);
    (void)Extract(m_scene);
    ASSERT_EQ(m_synchronizations, 0u);

    beforeImport = [&] { OverrideRoughness(component, 0.875f); };
    DropTexture(texture);
    const auto edited = Extract(m_scene);

    ASSERT_FALSE(beforeImport) << "読み直しが起きていない";
    ASSERT_EQ(edited->items.size(), 1u);
    EXPECT_FLOAT_EQ(Parameter(edited->items[0].material, "roughness"), 0.875f);
}

/// @brief 呼び戻された処理がスロットの並びを変えたら、番号で引き直して、いまその番号にあるスロットの材質を描く。
TEST_F(MaterialSlotReuseTest, SlotsMovedWhileATextureReloadsAreLookedUpAgain)
{
    std::function<void()> beforeImport;
    asset::AssetManager::RegisterImporter<asset::TextureAsset>(std::make_unique<CallbackTextureImporter>(UploadTexture(), beforeImport));
    const auto shader = MakeShader("Skin.hlsl", SKINNED_DECLARATION, ShuffledLayout());
    const auto texture = MakeTexture("Paint.tga", false);
    const auto painted = MakeMaterial("Painted.mat", shader, texture);
    const std::string paintedPath = m_temp.File("Painted.mat").generic_string();
    auto& owner = AddOwner(m_scene, MakeMaterial("Plain.mat", shader));
    AddSkin(owner, {0, 1});
    auto& component = MaterialOf(owner);
    component.ResizeSlots(2);
    testkit::BindMaterialReference(component.RawSlotAt(1), paintedPath, painted);
    OverrideRoughness(component.RawSlotAt(1), 0.25f);
    (void)Extract(m_scene);
    (void)Extract(m_scene);
    ASSERT_EQ(m_synchronizations, 0u);

    beforeImport = [&] {
        scene::MaterialSlot inserted;
        testkit::BindMaterialReference(inserted, paintedPath, painted);
        OverrideRoughness(inserted, 0.875f);
        component.extraSlots.insert(component.extraSlots.begin(), std::move(inserted));
    };
    DropTexture(texture);
    const auto moved = Extract(m_scene);

    ASSERT_FALSE(beforeImport) << "読み直しが起きていない";
    ASSERT_EQ(moved->items.size(), 2u);
    EXPECT_FLOAT_EQ(Parameter(moved->items[1].material, "roughness"), 0.875f);
}

/// @brief テクスチャの読み込みから呼び戻された処理が材質を無効にしたら、覚えていた結果では描かない。
TEST_F(MaterialSlotReuseTest, MaterialsDisabledWhileATextureReloadsAreNotDrawn)
{
    std::function<void()> beforeImport;
    asset::AssetManager::RegisterImporter<asset::TextureAsset>(std::make_unique<CallbackTextureImporter>(UploadTexture(), beforeImport));
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto texture = MakeTexture("Paint.tga", false);
    auto& component = MaterialOf(AddObject(m_scene, MakeMaterial("Painted.mat", shader, texture)));
    (void)Extract(m_scene);
    (void)Extract(m_scene);
    ASSERT_EQ(m_synchronizations, 0u);

    beforeImport = [&] { component.enabled = false; };
    DropTexture(texture);
    const auto disabled = Extract(m_scene);

    ASSERT_FALSE(beforeImport) << "読み直しが起きていない";
    ASSERT_EQ(disabled->items.size(), 1u);
    EXPECT_FALSE(disabled->items[0].material.valid);
}

/// @brief 読み直したテクスチャが解放された番号を引き継いでも、古いハンドルではなく、読み直した方を渡す。
/// @note バインドレス番号は、解放されると次に作るテクスチャへ回る。番号だけを比べると、差し替わりに気付けない。
TEST_F(MaterialSlotReuseTest, ReloadedTexturesAreTakenEvenWhenTheyInheritTheReleasedNumber)
{
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto path = MakeTexture("Paint.tga");
    AddObject(m_scene, MakeMaterial("Painted.mat", shader, path));
    const auto first = Extract(m_scene);
    ASSERT_EQ(first->items.size(), 1u);
    const auto released = first->items[0].material.textures[0];
    ASSERT_NE(m_resources->Get(released), nullptr);
    const uint32_t number = m_resources->Get(released)->GetBindlessIndex();

    // GPU のテクスチャまで解放すると、次に作る物が同じ番号を引き継ぐ。
    m_renderer.nextBindlessIndex = number;
    DropTexture(path);
    m_resources->Release(released);
    const auto reloaded = Extract(m_scene);

    const auto current = reloaded->items[0].material.textures[0];
    EXPECT_NE(current, released);
    ASSERT_NE(m_resources->Get(current), nullptr);
    EXPECT_EQ(m_resources->Get(current)->GetBindlessIndex(), number) << "番号を引き継いでいないので、この検査の意味が無い";
}

/// @brief 呼び戻された処理が同じスロットを同期して中身を書き換えたら、設定が元へ戻っていても、覚えていた結果は使わない。
TEST_F(MaterialSlotReuseTest, SynchronizingWhileATextureReloadsForgetsTheRememberedResult)
{
    std::function<void()> beforeImport;
    asset::AssetManager::RegisterImporter<asset::TextureAsset>(std::make_unique<CallbackTextureImporter>(UploadTexture(), beforeImport));
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto texture = MakeTexture("Paint.tga", false);
    auto& component = MaterialOf(AddObject(m_scene, MakeMaterial("Painted.mat", shader, texture)));
    const auto first = Extract(m_scene);
    ASSERT_EQ(first->items.size(), 1u);
    const uint32_t painted = AlbedoIndex(first->items[0].material);
    (void)Extract(m_scene);
    ASSERT_EQ(m_synchronizations, 0u);

    beforeImport = [&] {
        component.runtimeTextureOverrides["albedo"] = {UploadTexture(), m_resources->Lifetime().CurrentEpoch(), "albedo"};
        EXPECT_NE(scene::SyncMaterialSlotPrepared(component, 0, *m_resources, false, 0.0f, nullptr), nullptr);
        component.runtimeTextureOverrides.clear();
    };
    DropTexture(texture);
    const auto restored = Extract(m_scene);

    ASSERT_FALSE(beforeImport) << "読み直しが起きていない";
    EXPECT_EQ(AlbedoIndex(restored->items[0].material), painted);
}

/// @brief 描画用の材質を入れ替えた 2 つのスロットは、片方だけを編集しても、もう片方の値を変えない。
TEST_F(MaterialSlotReuseTest, SwappedMaterialsDoNotShareTheirValues)
{
    const auto plain = MakeMaterial("Plain.mat", MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout()));
    auto& kept = MaterialOf(AddObject(m_scene, plain));
    auto& edited = MaterialOf(AddObject(m_scene, plain));
    OverrideRoughness(kept, 0.25f);
    OverrideRoughness(edited, 0.375f);
    (void)Extract(m_scene);

    std::swap(kept.material, edited.material);
    OverrideRoughness(edited, 0.75f);
    const auto swapped = Extract(m_scene);
    ASSERT_EQ(swapped->items.size(), 2u);
    EXPECT_FLOAT_EQ(Parameter(swapped->items[0].material, "roughness"), 0.25f);
    EXPECT_FLOAT_EQ(Parameter(swapped->items[1].material, "roughness"), 0.75f);
}

/// @brief 実行時に付けたテクスチャを外したら、次のフレームからはもう貼らない。
/// @note 画像を割り当てていない材質では、読み込んだ画像を比べても、外れたことに気付けない。
TEST_F(MaterialSlotReuseTest, RemovedRuntimeTexturesAreNotDrawnAgain)
{
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    auto& component = MaterialOf(AddObject(m_scene, MakeMaterial("Plain.mat", shader)));
    component.runtimeTextureOverrides["albedo"] = {UploadTexture(), m_resources->Lifetime().CurrentEpoch(), "albedo"};
    const auto covered = Extract(m_scene);
    ASSERT_EQ(covered->items.size(), 1u);
    ASSERT_TRUE(covered->items[0].material.textures[0].IsValid());

    component.runtimeTextureOverrides.clear();
    const auto removed = Extract(m_scene);
    EXPECT_FALSE(removed->items[0].material.textures[0].IsValid());
}

/// @brief 抽出を通さない同期が材質の中身を書き換えたら、その前に覚えた結果は使わない。
TEST_F(MaterialSlotReuseTest, SynchronizingOutsideTheExtractionForgetsTheRememberedResult)
{
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    auto& component = MaterialOf(AddObject(m_scene, MakeMaterial("Painted.mat", shader, MakeTexture("Paint.tga"))));
    const auto first = Extract(m_scene);
    ASSERT_EQ(first->items.size(), 1u);
    const uint32_t painted = AlbedoIndex(first->items[0].material);

    // 実行時のテクスチャを付けて同期すると、同じ定数バッファの中の番号が書き換わる。
    component.runtimeTextureOverrides["albedo"] = {UploadTexture(), m_resources->Lifetime().CurrentEpoch(), "albedo"};
    ASSERT_NE(scene::SyncMaterialSlotPrepared(component, 0, *m_resources, false, 0.0f, nullptr), nullptr);
    ASSERT_NE(AlbedoIndex(first->items[0].material), painted);
    component.runtimeTextureOverrides.clear();

    const auto restored = Extract(m_scene);
    EXPECT_EQ(AlbedoIndex(restored->items[0].material), painted);
}

/// @brief 画像はそのままで Sprite の範囲だけを変えても、次のフレームから新しい範囲を貼る。
TEST_F(MaterialSlotReuseTest, EditedSpriteRectanglesAreDrawnInTheNextFrame)
{
    const auto shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
    const auto atlas = MakeAtlas("Atlas.tga");
    AddObject(m_scene, MakeMaterial("Painted.mat", shader, asset::MakeSpriteReference(atlas, "Corner")));
    const auto half = Extract(m_scene);
    ASSERT_EQ(half->items.size(), 1u);
    EXPECT_FLOAT_EQ(Parameter(half->items[0].material, "uvTiling"), 0.5f);

    WriteCornerSprite(atlas, TEXTURE_EDGE / 4);
    asset::InvalidateTextureImportSettings(atlas);
    const auto quarter = Extract(m_scene);
    EXPECT_FLOAT_EQ(Parameter(quarter->items[0].material, "uvTiling"), 0.25f);
}

/// @brief 縮めて読める画像を貼った物体を 1 つ置き、その画像に選ばれた画質を読む。
class MaterialSlotQualityTest : public MaterialSlotReuseTest {
protected:
    void SetUp() override
    {
        MaterialSlotReuseTest::SetUp();
        // 画質を下げて読めるのは、ミップを自動で作る形式の画像だけ。
        const std::string texture = m_temp.File("Paint.png").generic_string();
        std::string error;
        ASSERT_TRUE(WriteStripedPng(texture));
        ASSERT_TRUE(asset::texturecache::BakeDistributionTexture(texture, error)) << error;
        m_shader = MakeShader("Surface.hlsl", SURFACE_DECLARATION, ShuffledLayout());
        m_component = &MaterialOf(AddObject(m_scene, MakeMaterial("Painted.mat", m_shader, texture)));

        // 画質を希望しない利用権で、台帳が選んだ画質だけを読む。
        asset::AssetRequestOptions observer;
        observer.quality = std::nullopt;
        m_observer = asset::AssetStreamer::Engine().Request<asset::TextureAsset>(texture, observer);
        ASSERT_TRUE(m_observer.IsHeld());
    }

    void TearDown() override
    {
        m_observer.Release();
        MaterialSlotReuseTest::TearDown();
    }

    /// @brief 画面の高さを変えて 1 フレーム描き、そのフレームの要求だけから選ばれた画質の段を返す。
    asset::AssetQuality RequestedQuality(uint32_t viewHeight)
    {
        m_viewHeight = viewHeight;
        (void)Extract(m_scene);
        asset::StreamedTextureResolver::Engine().EndFrame();
        return asset::AssetStreamer::Engine().GetStatus(m_observer.Handle()).desiredQuality;
    }

    /// @brief 材質が使うシェーダーの、不透明度の宣言を書き換えて読み直させる。
    /// @param[in] opacity `.meta` に書く宣言。
    /// @param[in] released true なら、いったん解放して次の描画で読ませる。false なら、同じハンドルのまま差し替える。
    void DeclareOpacity(const std::string& opacity, bool released)
    {
        const std::string meta = m_shader + ".meta";
        const auto written = std::filesystem::last_write_time(meta);
        std::string text;
        ASSERT_TRUE(util::file_io::ReadText(meta, text));
        const size_t declaration = text.find("opacity=");
        ASSERT_NE(declaration, std::string::npos);
        text.replace(declaration, text.find('\n', declaration) - declaration, "opacity='" + opacity + "'");
        ASSERT_TRUE(util::file_io::WriteText(meta, text));
        // 更新時刻が同じ間は、前に読んだ宣言が使われる。
        std::filesystem::last_write_time(meta, written + std::chrono::seconds(1));

        if (released) {
            m_resources->Release(m_component->material->shader);
        }
        else {
            ASSERT_TRUE(m_resources->Shaders().ReloadAll());
        }
    }

    scene::MaterialComponent* m_component = nullptr; ///< 画像を貼った物体の材質。シーンが持つ。

private:
    std::string m_shader; ///< 材質が使うシェーダーのパス。
    asset::AssetLease<asset::TextureAsset> m_observer; ///< 選ばれた画質を読むための利用権。
};

/// @brief 使い回している間も、テクスチャの画質は、その時に画面へ写る大きさに合わせて要求する。
TEST_F(MaterialSlotQualityTest, ReusedSlotsRequestTheQualityOfTheCurrentView)
{
    EXPECT_EQ(RequestedQuality(1024), 0u) << "128 px に写る。8 px の画像はそのまま使う";
    EXPECT_EQ(RequestedQuality(8), 2u) << "1 px に写る。余裕を 1 段残して 1/4 まで縮める";
    EXPECT_EQ(m_synchronizations, 0u);

    // 編集した直後のフレームは同期し直す。確かめたいのは、その次の、使い回したフレームの要求。
    EditAuthoring(*m_component, [](auto& values) { values.paramOverrides["uvTiling"] = {0.5f, 1.0f}; });
    (void)RequestedQuality(8);
    EXPECT_EQ(RequestedQuality(8), 1u) << "画像の半分を 1 px に広げるので、画像全体では 2 px ぶん要る";
    EXPECT_EQ(m_synchronizations, 0u);
    EXPECT_EQ(RequestedQuality(1024), 0u);
    EXPECT_EQ(m_synchronizations, 0u);
}

/// @brief シェーダーが GBuffer へ描けない物に変わったら、そのフレームから元の画質で要求する。描ける物へ戻れば、また縮める。
/// @note 写る大きさに合わせて縮めるのは、GBuffer へ描く材質だけ。
TEST_F(MaterialSlotQualityTest, ChangedShadersChangeTheQualityInTheSameFrame)
{
    for (const bool released : {false, true}) {
        SCOPED_TRACE(released ? "解放してから読み直す" : "同じハンドルのまま読み直す");
        (void)RequestedQuality(8);
        ASSERT_EQ(RequestedQuality(8), 2u);

        DeclareOpacity("opaque_v1", released);
        EXPECT_EQ(RequestedQuality(8), 0u);

        DeclareOpacity("alpha_clip_v1", released);
        EXPECT_EQ(RequestedQuality(8), 2u);
    }
}

/// @brief 同じ編集を 2 つのシーンへ加える。片方だけ、前のフレームの結果を毎回捨てさせる。
class MaterialSlotRandomEditTest : public MaterialSlotReuseTest {
protected:
    /// @brief 2 つのシーンで同じ位置にある材質スロット。
    struct SlotPlace {
        size_t object = 0; ///< m_components の中の、材質を持つ物体の番号。
        size_t slot = 0; ///< その物体の材質スロットの番号。
    };

    void SetUp() override
    {
        MaterialSlotReuseTest::SetUp();
        m_rebuiltScene.SetResourceManager(m_resources.get());
        m_shaderNames = {"Ordered.hlsl", "Shuffled.hlsl", "Skinned.hlsl", "Undeclared.hlsl"};
        m_shaders = {
            MakeShader(m_shaderNames[0], SURFACE_DECLARATION, OrderedLayout()),
            MakeShader(m_shaderNames[1], SURFACE_DECLARATION, ShuffledLayout()),
            MakeShader(m_shaderNames[2], SKINNED_DECLARATION, ShuffledLayout()),
            MakeShader(m_shaderNames[3], {}, ShuffledLayout()),
        };
        m_textures = {MakeTexture("First.tga"), MakeTexture("Second.tga"), MakeAtlas("Atlas.tga")};
        m_references = {m_textures[0], m_textures[1], m_textures[2], asset::MakeSpriteReference(m_textures[2], "Corner"), ""};
        m_runtimeTextures = {UploadTexture(), UploadTexture()};
        for (size_t i = 0; i < m_shaders.size(); ++i) {
            m_materialPaths.push_back("Material" + std::to_string(i) + ".mat");
            m_materials.push_back(MakeMaterial(m_materialPaths.back(), m_shaders[i], m_textures[i % m_textures.size()]));
        }
        AddObjects(m_scene, m_components[0]);
        AddObjects(m_rebuiltScene, m_components[1]);
    }

    void TearDown() override
    {
        m_rebuiltScene.Clear();
        MaterialSlotReuseTest::TearDown();
    }

    /// @brief 編集を 1 つ選んで、両方のシーンへ加える。
    void ApplyRandomEdit()
    {
        switch (Pick(4)) {
        case 0:
            EditSlotSettings();
            break;
        case 1:
            EditMaterialAsset();
            break;
        case 2:
            EditSlotState();
            break;
        default:
            EditResources();
            break;
        }

        // 読み込む前のシェーダーの機能は、宣言だけで判定する。2 つのシーンの抽出の間に読み込みが入ると答えが変わるので、先に読んでおく。
        for (const auto handle : m_materials) {
            (void)m_resources->Shaders().Load(asset::AssetManager::Get<asset::MaterialAsset>(handle)->Authoring().shaderPath);
        }
    }

    /// @brief 作り直す側のシーンに、前のフレームから持ち越した結果をすべて捨てさせる。
    void ForgetRebuiltResults()
    {
        for (auto* component : m_components[1]) {
            for (size_t slot = 0; slot < component->SlotCount(); ++slot) {
                component->RawSlotAt(slot).InvalidateResolvedMaterialReference();
            }
        }
    }

    /// @brief 2 つの描画入力が、同じ境界の物体を、定数バッファの中身まで同じ材質で描くことを確かめる。
    void ExpectSameInputs(const renderer::RenderInputs& actual, const renderer::RenderInputs& expected)
    {
        ASSERT_EQ(actual.Objects().size(), expected.Objects().size());
        for (size_t i = 0; i < expected.Objects().size(); ++i) {
            SCOPED_TRACE(testing::Message() << "物体 " << i);
            EXPECT_EQ(actual.Objects()[i].leafWindBoundsPadding, expected.Objects()[i].leafWindBoundsPadding);
            EXPECT_EQ(actual.Objects()[i].boundsRadius, expected.Objects()[i].boundsRadius);
        }
        ASSERT_EQ(actual.items.size(), expected.items.size());
        for (size_t i = 0; i < expected.items.size(); ++i) {
            SCOPED_TRACE(testing::Message() << "描画項目 " << i);
            EXPECT_EQ(actual.items[i].visible, expected.items[i].visible);
            EXPECT_EQ(actual.items[i].slotVisible, expected.items[i].slotVisible);
            ExpectSameMaterial(actual.items[i].material, expected.items[i].material);
        }
    }

    scene::Scene m_rebuiltScene; ///< 材質を毎フレーム作り直すシーン。

private:
    size_t Pick(size_t count) { return static_cast<size_t>(m_random()) % count; }
    /// @brief 0〜1 の値。編集が前と同じ値に当たることもあるように、1/8 刻みにする。
    float PickFraction() { return static_cast<float>(Pick(9)) / 8.0f; }
    SlotPlace PickSlot()
    {
        SlotPlace place;
        place.object = Pick(m_components[0].size());
        place.slot = Pick(m_components[0][place.object]->SlotCount());
        return place;
    }

    /// @brief 両方のシーンの同じ位置にあるスロットへ、同じ変更をする。
    template<typename Change>
    void ChangeSlots(const SlotPlace& place, Change&& change)
    {
        for (auto& components : m_components) {
            change(components[place.object]->RawSlotAt(place.slot));
        }
    }

    /// @brief 両方のシーンの同じ位置にある 2 つのスロットへ、同じ変更をする。
    template<typename Change>
    void ChangeSlotPairs(const SlotPlace& first, const SlotPlace& second, Change&& change)
    {
        for (auto& components : m_components) {
            change(components[first.object]->RawSlotAt(first.slot), components[second.object]->RawSlotAt(second.slot));
        }
    }

    /// @brief index 番の材質アセットを、本番と同じくパスとハンドルの両方でスロットに割り当てる。
    /// @note 2 番目以降のスロットは、パスが空だと 1 番目のスロットに読み替えられる。
    template<typename Slot>
    void BindMaterial(Slot& slot, size_t index)
    {
        testkit::BindMaterialReference(slot, m_temp.File(m_materialPaths[index]).generic_string(), m_materials[index]);
    }

    /// @brief 静的メッシュ、静的とスキンの両方が同じスロットを使う物、スロットを 2 つ使うスキンメッシュを置く。
    void AddObjects(scene::Scene& scene, std::vector<scene::MaterialComponent*>& components)
    {
        for (const auto material : m_materials) {
            components.push_back(&MaterialOf(AddObject(scene, material)));
        }
        auto& shared = AddObject(scene, m_materials[1]);
        AddSkin(shared, {0});
        components.push_back(&MaterialOf(shared));

        auto& skinned = AddOwner(scene, m_materials[2]);
        AddSkin(skinned, {0, 1});
        MaterialOf(skinned).ResizeSlots(2);
        BindMaterial(MaterialOf(skinned).RawSlotAt(1), 3);
        components.push_back(&MaterialOf(skinned));
    }

    /// @brief スロットの設定を変える。
    void EditSlotSettings()
    {
        const auto place = PickSlot();
        const float value = PickFraction();
        const size_t choice = Pick(5);
        const char* const textureKey = renderer::kMaterialTextureSlots[Pick(3)].key;
        const std::string& reference = m_references[Pick(m_references.size())];
        const size_t material = Pick(m_materials.size());
        const auto edit = [&](const auto& change) { ChangeSlots(place, [&](auto& slot) { EditAuthoring(slot, change); }); };
        switch (Pick(9)) {
        case 0:
            edit([&](auto& values) { values.paramOverrides["roughness"] = {value}; });
            break;
        case 1:
            edit([&](auto& values) {
                values.paramOverrides["uvTiling"] = {0.5f + value, 1.0f};
                values.paramOverrides["clearcoat"] = {value};
            });
            break;
        case 2:
            edit([&](auto& values) { values.integerParamOverrides["flags"] = {static_cast<int64_t>(choice)}; });
            break;
        case 3:
            edit([&](auto& values) { values.textureOverrides[textureKey] = reference; });
            break;
        case 4:
            edit([&](auto& values) {
                values.hasBlendModeOverride = choice < 2;
                values.blendModeOverride = choice == 0 ? renderer::BlendMode::ALPHA_BLEND : renderer::BlendMode::OPAQUE_BLEND;
                values.hasDoubleSidedOverride = choice % 2 == 0;
                values.doubleSidedOverride = choice == 2;
                values.hasRenderQueueOverride = choice > 2;
                values.renderQueueOverride = 2000 + static_cast<int32_t>(choice);
            });
            break;
        case 5:
            ChangeSlots(place, [&](auto& slot) {
                slot.SetPresentationDefaults({}, {value, 0.5f, 0.25f, 1.0f}, reference, static_cast<int64_t>(choice), choice % 2 == 0);
            });
            break;
        case 6:
            ChangeSlots(place, [&](auto& slot) { BindMaterial(slot, material); });
            break;
        case 7:
            edit([&](auto& values) {
                if (choice % 2 == 0) {
                    values.paramOverrides["leafWindStrength"] = {value};
                }
                else {
                    values.integerParamOverrides["leafWindStrength"] = {static_cast<int64_t>(choice)};
                }
            });
            break;
        default:
            // 材質アセットの指定だけを残して、上書きをすべて外す。
            edit([](auto& values) {
                scene::MaterialSlotAuthoring kept;
                kept.materialPath = values.materialPath;
                kept.materialAsset = values.materialAsset;
                values = std::move(kept);
            });
            break;
        }
    }

    /// @brief 両方のシーンが共有する材質アセットを変える。
    void EditMaterialAsset()
    {
        const size_t index = Pick(m_materials.size());
        auto* material = asset::AssetManager::Get<asset::MaterialAsset>(m_materials[index]);
        ASSERT_NE(material, nullptr);
        const float value = PickFraction();
        const size_t choice = Pick(3);
        const std::string& reference = m_references[Pick(m_references.size())];
        const std::string& shader = m_shaders[Pick(m_shaders.size())];
        switch (Pick(7)) {
        case 0:
            EditAuthoring(*material, [&](auto& values) {
                values.params["roughness"] = {value};
                values.params["albedo"] = {value, 0.5f, 0.25f, 1.0f};
            });
            break;
        case 1:
            EditAuthoring(*material, [&](auto& values) { values.textures[renderer::kMaterialTextureSlots[choice].key] = reference; });
            break;
        case 2:
            EditAuthoring(*material, [&](auto& values) {
                values.blendMode = choice == 0 ? renderer::BlendMode::ALPHA_BLEND : renderer::BlendMode::OPAQUE_BLEND;
                values.doubleSided = choice == 1;
                values.renderQueue = 2100 + static_cast<int32_t>(choice);
                values.depthBias = static_cast<int32_t>(choice);
                values.depthBiasSlope = value;
            });
            break;
        case 3:
            EditAuthoring(*material, [&](auto& values) { values.shaderPath = shader; });
            break;
        case 4: {
            constexpr std::array<asset::MeshType, 3> MESH_TYPES{asset::MeshType::Any, asset::MeshType::Surface, asset::MeshType::Skinned};
            EditAuthoring(*material, [&](auto& values) { values.meshType = MESH_TYPES[choice]; });
            break;
        }
        case 5:
            EditAuthoring(*material, [&](auto& values) { values.params["leafWindStrength"] = {value}; });
            break;
        default: {
            // ファイルから読み直す。ハンドルは同じままで、原本だけが入れ替わる。
            auto values = material->Authoring();
            values.params["roughness"] = {value};
            const std::string path = m_temp.File(m_materialPaths[index]).generic_string();
            ASSERT_TRUE(asset::SaveMaterialAssetToFile(path, values));
            ASSERT_EQ(asset::AssetManager::ReloadPath(path), 1);
            break;
        }
        }
    }

    /// @brief スロットの、保存されない状態を変える。
    void EditSlotState()
    {
        const auto place = PickSlot();
        const auto other = PickSlot();
        const bool shown = Pick(4) != 0;
        const auto runtimeTexture = m_runtimeTextures[Pick(m_runtimeTextures.size())];
        switch (Pick(8)) {
        case 0:
            ChangeSlots(place, [&](auto& slot) {
                slot.runtimeTextureOverrides["albedo"] = {runtimeTexture, m_resources->Lifetime().CurrentEpoch(), "albedo"};
            });
            break;
        case 1:
            ChangeSlots(place, [](auto& slot) { slot.runtimeTextureOverrides.clear(); });
            break;
        case 2:
            ChangeSlots(place, [&](auto& slot) { slot.visible = shown; });
            break;
        case 3:
            for (auto& components : m_components) {
                components[place.object]->enabled = shown;
            }
            break;
        case 4:
            m_viewHeight = shown ? 1024 : 8;
            break;
        case 5:
            ChangeSlotPairs(place, other, [](auto& target, const auto& source) { target = source; });
            break;
        case 6:
            ChangeSlotPairs(place, other, [](auto& first, auto& second) {
                if (&first != &second) {
                    std::swap(first, second);
                }
            });
            break;
        default:
            // 描画用の材質だけが、ほかのスロットの物と入れ替わる。
            ChangeSlotPairs(place, other, [](auto& first, auto& second) { std::swap(first.material, second.material); });
            break;
        }
    }

    /// @brief シェーダーとテクスチャの実体を、材質の設定は変えずに入れ替える。
    void EditResources()
    {
        const size_t shader = Pick(m_shaders.size());
        const std::string& texture = m_textures[Pick(m_textures.size())];
        const size_t shift = Pick(4);
        const auto declared = shift == 3 ? OrderedLayout() : ShuffledLayout(static_cast<uint32_t>(shift));
        const bool complete = Pick(4) != 0;
        const auto layout = complete ? declared : LayoutWithoutCutoff();
        switch (Pick(4)) {
        case 0:
            // ハンドルは同じままで、中身とシェーダーの版が変わる。
            m_renderer.layouts[m_shaderNames[shader]] = layout;
            EXPECT_TRUE(m_resources->Shaders().ReloadAll());
            break;
        case 1:
            // シェーダーの版は同じままで、中身とハンドルが変わる。
            m_renderer.layouts[m_shaderNames[shader]] = layout;
            ReleaseShader(m_shaderNames[shader]);
            break;
        case 2:
            // ハンドルは同じままで、中身とバインドレス番号だけが変わる。
            if (const auto loaded = m_resources->Textures().FindCached(texture); loaded.IsValid()) {
                EXPECT_TRUE(m_resources->Textures().ReplaceContents(loaded, UploadTexture()));
            }
            break;
        default:
            DropTexture(texture);
            break;
        }
    }

    /// @brief 材質が描画に使っているシェーダーのうち、指定したファイルから作った物を解放する。
    /// @note 材質はシェーダーをパスか GUID で指し、指し方ごとに別のハンドルになる。
    void ReleaseShader(const std::string& name)
    {
        for (auto* component : m_components[0]) {
            for (size_t slot = 0; slot < component->SlotCount(); ++slot) {
                const auto& material = component->RawSlotAt(slot).material;
                const auto* shader = material ? m_resources->Get(material->shader) : nullptr;
                if (shader && std::filesystem::path(shader->GetPath()).filename() == name) {
                    m_resources->Release(material->shader);
                }
            }
        }
    }

    void ExpectSameMaterial(const renderer::RenderMaterial& actual, const renderer::RenderMaterial& expected)
    {
        EXPECT_EQ(actual.valid, expected.valid);
        EXPECT_EQ(actual.shader, expected.shader);
        EXPECT_EQ(actual.shaderCapabilities.vertex, expected.shaderCapabilities.vertex);
        EXPECT_EQ(actual.shaderCapabilities.surface, expected.shaderCapabilities.surface);
        EXPECT_EQ(actual.shaderCapabilities.opacity, expected.shaderCapabilities.opacity);
        EXPECT_EQ(actual.shaderCapabilities.variants, expected.shaderCapabilities.variants);
        EXPECT_EQ(actual.capabilities.blend, expected.capabilities.blend);
        EXPECT_EQ(actual.capabilities.gbufferEquivalentShader, expected.capabilities.gbufferEquivalentShader);
        EXPECT_EQ(actual.capabilities.advancedLobe, expected.capabilities.advancedLobe);
        EXPECT_EQ(actual.renderQueue, expected.renderQueue);
        EXPECT_EQ(actual.doubleSided, expected.doubleSided);
        EXPECT_EQ(actual.depthBias, expected.depthBias);
        EXPECT_EQ(actual.depthBiasSlope, expected.depthBiasSlope);
        EXPECT_EQ(actual.textures, expected.textures);
        EXPECT_EQ(actual.gbufferParams, expected.gbufferParams);
        EXPECT_EQ(actual.directGBufferParams, expected.directGBufferParams);
        EXPECT_EQ(actual.paramsBuffer.IsValid(), expected.paramsBuffer.IsValid());
        EXPECT_EQ(Constants(actual), Constants(expected));
    }

    std::mt19937 m_random{20261226}; ///< 編集を選ぶ乱数。毎回同じ順に出る。
    std::array<std::vector<scene::MaterialComponent*>, 2> m_components; ///< 使い回すシーンと作り直すシーンの材質。同じ番号が同じ物体。
    std::vector<std::string> m_shaderNames; ///< シェーダーのファイル名。
    std::vector<std::string> m_shaders; ///< シェーダーのパス。
    std::vector<std::string> m_textures; ///< 画像のパス。
    std::vector<std::string> m_references; ///< 材質が使うテクスチャの参照。画像の一部と、割り当てなしも含む。
    std::vector<std::string> m_materialPaths; ///< 材質アセットのファイル名。
    std::vector<asset::AssetHandle<asset::MaterialAsset>> m_materials; ///< 両方のシーンが共有する材質アセット。
    std::array<renderer::ResourceHandle<renderer::TextureTag>, 2> m_runtimeTextures; ///< 実行時に割り当てるテクスチャ。
};

/// @brief 編集をでたらめに重ねても、使い回した描画入力は、毎フレーム作り直した描画入力と同じになる。
TEST_F(MaterialSlotRandomEditTest, ReusedMaterialsMatchTheOnesRebuiltEveryFrame)
{
    constexpr size_t FRAME_COUNT = 600;
    size_t reused = 0;
    size_t rebuilt = 0;

    for (size_t frame = 0; frame < FRAME_COUNT && !HasFailure(); ++frame) {
        SCOPED_TRACE(testing::Message() << "フレーム " << frame);
        // 何も変わらないフレームも、3 回に 2 回は挟む。
        if (frame % 3 == 0) {
            ApplyRandomEdit();
        }
        const auto actual = Extract(m_scene);
        reused += m_synchronizations;
        ForgetRebuiltResults();
        const auto expected = Extract(m_rebuiltScene);
        rebuilt += m_synchronizations;
        ExpectSameInputs(*actual, *expected);
        FinishFrame();
    }

    // エラー材質と、実行時テクスチャや Sprite を使う材質は、使い回さずに毎回同期する。それを引いても 4 分の 1 は減る。
    EXPECT_LT(reused * 4, rebuilt * 3);
}

} // namespace fbzz::tests
