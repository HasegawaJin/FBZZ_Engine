/// @file    MaterialPreviewCore.cpp
/// @brief   .mat プレビューのパラメータ解決・メッシュ生成・オフスクリーン描画。
/// @author  Hasegawa Jin
/// @date    2026-09-16
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderFiberInput.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Water/WaterOpticalSettings.hpp>
#include <Engine/Asset/Material/ShaderCapabilities.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Editor/Material/MaterialPreviewCache.hpp>

#include <Engine/Asset/Material/FiberMaterialSettings.hpp>
#include <Engine/Fluid/Rendering/VelocityFieldAtlas.hpp>
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <Engine/Rendering/Extraction/Effects/RenderFiberMask.hpp>
#include <Engine/Rendering/Extraction/Terrain/RenderTerrainMaterials.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/Frame/View/Lighting/LightSystem.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/PrimitiveMesh.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/ShaderDescriptor.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterDetailNoise.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/Frame/Constants/DecalConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/TerrainConstantsCB.hpp>
#include <Graphics/Frame/Constants/TrailConstantsCB.hpp>
#include <Graphics/Frame/Constants/WaterConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Engine/Scene/Systems/Water/WaterSystem.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Memory/Allocators/MakeUnique.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

namespace fbzz::editor::matpreview {

namespace {

constexpr const char* kFallbackShader = "Assets/Shaders/Material/Surface/Fallback.hlsl";
constexpr const char* kMeshFallbackShader = "Assets/Shaders/Material/Surface/Lit.hlsl";
constexpr const char* kChannelShader = "Assets/Shaders/Debug/MaterialChannel.hlsl";
constexpr const char* PARTICLE_PREVIEW_SHADER = "Assets/Shaders/Material/Effects/Particle.hlsl";
constexpr float WATER_PREVIEW_EXTENT = 32.0f;

/// @note Lighting.hlsli の LIGHT_UNIT_SCALE。距離補正で相殺する。
constexpr float kLightUnitScale = std::numbers::pi_v<float>;

/// @note Decal の受け面 / PostProcess の入力シーンを焼く中間 RT の一辺。どちらも画面 UV で引くので
/// @note 描画先と解像度が違っても位置は合う (プレビューごとに RT を作り分けるほうが VRAM を食う)。
constexpr std::uint32_t kEffectRtSize = 512;

/// @note t0-t15 は標準 Material スロット。Terrain / Water は専用名で解決される。
constexpr std::array<const char*, 16> kSlotNames = {
    "albedo", "normal", "metallic", "emissive", "ao",
    "tex5", "tex6", "tex7", "tex8", "tex9",
    "tex10", "tex11", "tex12", "tex13", "tex14", "tex15",
};

std::string Lower(std::string value)
{
    std::replace(value.begin(), value.end(), '\\', '/');
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

/// @note UI プレビューは Engine の UI 合成と同じ定数バッファを使う。
using scene::UIConstantsCB;

struct SkinningCB {
    math::Matrix4 boneMatrices[128]; ///< スキニング用ボーン行列。添字はボーン index。
};

/// @note LAYOUT: Assets/Shaders/Debug/MaterialChannel.hlsl の MaterialChannelConstants。
struct ChannelCB {
    math::Vector4 baseColor; ///< ベースカラー (RGBA)。
    math::Vector4 pbr;      ///< x は金属度、y は粗さ、z は遮蔽の強さ、w は法線マップの強さ。
    math::Vector4 uv;       ///< xy は UV の繰り返し倍率、zw は UV のオフセット。
    math::Vector4 emissive; ///< rgb は発光色、a は発光強度の倍率。
    std::uint32_t textureMask = 0; ///< 有効なテクスチャのビットマスク。
    std::uint32_t mode = 0; ///< 表示するチャンネルの種別。
    float         parallaxDepth = 0.0f; ///< 視差マッピングの深さ。
    float         _pad = 0.0f; ///< 16 バイト境界合わせの詰め物。
};


/// @note 単色フォールバック材質 (Lit.hlsl) の MaterialConstants。
struct FallbackMaterialCB {
    math::Vector4 albedo{ 1.0f, 1.0f, 1.0f, 1.0f };
    std::uint32_t textureMask = 0; ///< 有効なテクスチャのビットマスク。
    float         _pad[3] = {}; ///< 16 バイト境界合わせの詰め物。
};

/// @name 共有 GPU リソース

struct SharedResources {
    renderer::ResourceHandle<renderer::ShaderTag>         fallbackShader; ///< 単色フォールバック用シェーダー。
    renderer::ResourceHandle<renderer::ShaderTag>         channelShader; ///< チャンネル表示用シェーダー。
    renderer::ResourceHandle<renderer::PipelineStateTag>  solidPso; ///< ソリッド描画の PSO。
    renderer::ResourceHandle<renderer::PipelineStateTag>  wireframePso; ///< ワイヤーフレーム描画の PSO。
    renderer::ResourceHandle<renderer::PipelineStateTag>  uiPso; ///< UI プレビュー用の PSO。
    renderer::ResourceHandle<renderer::ConstantBufferTag> frameCB; ///< フレーム共通の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> objectCB; ///< オブジェクト単位の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> fallbackMaterialCB; ///< フォールバック材質の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> channelCB; ///< チャンネル表示の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> parallaxOffCB; ///< 視差マッピングを無効にした定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> lightCB; ///< ライトの定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> advancedCB; ///< 拡張マテリアルパラメーターの定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> shadowCB; ///< シャドウの定数バッファ。
    /// @note Spot / Point シャドウ (b12) の無効化用。中身は 0 のまま使う。
    /// @note 定数バッファの束縛は DrawCall をまたいで残るがテクスチャ SRV はドローごとにクリアされる。
    /// @note b12 だけシーン描画のものが残ると punctualShadowCount > 0 のままアトラス (t28) が未束縛になり、
    /// @note 比較サンプルが 0 (完全な影) を返してプレビューが黒く潰れる。
    renderer::ResourceHandle<renderer::ConstantBufferTag> punctualShadowCB; ///< Spot / Point シャドウの無効化用定数バッファ。
    /// @note ライト供給モード (b9) の無効化用。中身は 0 = FBZZ_LIGHT_MODE_LEGACY のまま使う。
    /// @note シーン描画は Forward でも統合配列を使う。b9 の束縛は残る一方ライト配列 (t29) は毎回
    /// @note クリアされるため、渡さないと «本数は残っているのに中身が全部ゼロ» を読み光が当たらない。
    renderer::ResourceHandle<renderer::ConstantBufferTag> clusterCB; ///< ライト供給モードの無効化用定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> terrainCB; ///< Terrain プレビューの定数バッファ。
    /// @name 地形 (本編と同じ層配列 + 番号 / 重みマップ)
    scene::TerrainFallbackTextures                         terrainFallback; ///< Terrain のレイヤー未設定時に使う代替テクスチャ。
    renderer::ResourceHandle<renderer::StructuredBufferTag> terrainLayerBuffer; ///< Terrain レイヤー情報の構造化バッファ。
    std::uint32_t                                          terrainLayerCount = 0; ///< terrainLayerBuffer のレイヤー数。
    /// @note 1x1 の «全面が層 0»。プレビューは層ごとに 1 枚の平面なので塗り分けを持たない。
    renderer::ResourceHandle<renderer::TextureTag>        terrainSplatIndices; ///< Terrain のスプラット添字テクスチャ。
    renderer::ResourceHandle<renderer::TextureTag>        terrainSplatWeights; ///< Terrain のスプラット重みテクスチャ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> waterCB; ///< 水面プレビューの定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> skinningCB; ///< ボーン行列の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> uiCB; ///< UI プレビューの定数バッファ。
    renderer::ResourceHandle<renderer::BufferTag>         uiVertexBuffer; ///< UI プレビューの頂点バッファ。
    renderer::ResourceHandle<renderer::BufferTag>         uiIndexBuffer; ///< UI プレビューのインデックスバッファ。

    /// @name エフェクト系
    renderer::ResourceHandle<renderer::PipelineStateTag>  alphaPso; ///< アルファブレンド用の PSO。
    renderer::ResourceHandle<renderer::PipelineStateTag>  additivePso; ///< 加算ブレンド用の PSO。
    renderer::ResourceHandle<renderer::PipelineStateTag>  premultipliedPso; ///< 乗算済みアルファ用の PSO。
    renderer::ResourceHandle<renderer::ConstantBufferTag> particleCB; ///< パーティクルプレビューの定数バッファ。
    renderer::ResourceHandle<renderer::BufferTag>         particleVertexBuffer; ///< パーティクルプレビューの頂点バッファ。
    renderer::ResourceHandle<renderer::BufferTag>         particleIndexBuffer; ///< パーティクルプレビューのインデックスバッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> trailCB; ///< トレイルプレビューの定数バッファ。
    renderer::ResourceHandle<renderer::BufferTag>         trailVertexBuffer; ///< トレイルプレビューの頂点バッファ。
    renderer::ResourceHandle<renderer::BufferTag>         trailIndexBuffer; ///< トレイルプレビューのインデックスバッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> decalCB; ///< デカールプレビューの定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> postProcCB; ///< ポストプロセスプレビューの定数バッファ。
    /// @note Decal の受け面深度と PostProcess の入力シーン。プレビュー内で 1 枚ずつ焼く。
    renderer::ResourceHandle<renderer::RenderTargetTag>   sceneRT; ///< プレビューを描くシーン用レンダーターゲット。

    renderer::ResourceHandle<renderer::TextureTag>        whiteTexture; ///< 白の 1x1 テクスチャ。
    renderer::ResourceHandle<renderer::TextureTag>        blackTexture; ///< 黒の 1x1 テクスチャ。
    renderer::ResourceHandle<renderer::TextureTag>        flatNormalTexture; ///< 平坦な法線 (0, 0, 1) のテクスチャ。
    /// @note 波紋テクスチャの «何も起きていない» 値。RG = 平らな法線, B = 高さ 0。
    /// @note 黒で埋めてはいけない。RG は (-1,-1) の強い傾きへ、B は -0.5 m の沈みへ復号され、
    /// @note プレビューの水面だけが傾いて沈む。
    renderer::ResourceHandle<renderer::TextureTag>        neutralRippleTexture; ///< さざ波なしの中立な水面法線テクスチャ。
};

/// @name パラメータ解決

const std::vector<float>* FindParam(const asset::MaterialAssetAuthoring& material, std::string_view name)
{
    auto it = material.params.find(std::string(name));
    if (it != material.params.end()) {
        return &it->second;
    }

    // .mat は PBR 寄りの名前、HLSL は shader ごとの短い変数名を使う場合があるため、
    // プレビューも本編描画と同じ別名吸収を行う。
    if (name == "albedo") {
        it = material.params.find("base_color");
    } else if (name == "metallic") {
        it = material.params.find("metallic_factor");
    } else if (name == "roughness") {
        it = material.params.find("roughness_factor");
    } else if (name == "normalStrength") {
        it = material.params.find("normal_strength");
    } else if (name == "emissiveColor") {
        it = material.params.find("emissive_color");
    } else if (name == "emissiveScale") {
        it = material.params.find("emissive_scale");
    }

    return it != material.params.end() ? &it->second : nullptr;
}

float ParamFloat(const asset::MaterialAssetAuthoring* material, std::string_view name, float fallback)
{
    if (!material) {
        return fallback;
    }
    const auto* values = FindParam(*material, name);
    return (values && !values->empty() && std::isfinite((*values)[0])) ? (*values)[0] : fallback;
}

math::Vector3 ParamFloat3(const asset::MaterialAssetAuthoring* material, std::string_view name, math::Vector3 fallback)
{
    if (!material) {
        return fallback;
    }
    const auto* values = FindParam(*material, name);
    if (!values || values->size() < 3 || !std::isfinite((*values)[0])
        || !std::isfinite((*values)[1]) || !std::isfinite((*values)[2])) {
        return fallback;
    }
    return { (*values)[0], (*values)[1], (*values)[2] };
}

std::string FindTexturePath(const asset::MaterialAssetAuthoring& material,
                            const renderer::ShaderTexBindDesc& binding)
{
    if (auto it = material.textures.find(binding.name); it != material.textures.end()) {
        return it->second;
    }

    const std::string name = Lower(binding.name);
    const auto slotOf = [&material](const std::string& slot) -> std::string {
        auto it = material.textures.find(slot);
        return it != material.textures.end() ? it->second : std::string{};
    };

    if (name == "g_normalmap1") {
        return slotOf("normalMap1");
    }
    if (name == "g_normalmap2") {
        return slotOf("normalMap2");
    }
    if (name == "g_foamtex") {
        return slotOf("foamTex");
    }
    if (name == "g_foammask") {
        return slotOf("foamMask");
    }
    if (name == "g_envtex") {
        return slotOf("envCubemap");
    }
    if (name == "g_flowmap") {
        return slotOf("flowMap");
    }
    if (name == "g_splatmap") {
        return slotOf("splatmap");
    }
    if (name.starts_with("g_diffuse") && binding.slot >= 1 && binding.slot <= 4) {
        return slotOf("layer" + std::to_string(binding.slot - 1) + "_diffuse");
    }
    if (name.starts_with("g_normal") && binding.slot >= 5 && binding.slot <= 8) {
        return slotOf("layer" + std::to_string(binding.slot - 5) + "_normal");
    }
    if (name.starts_with("g_aoroughness") && binding.slot >= 9 && binding.slot <= 12) {
        return slotOf("layer" + std::to_string(binding.slot - 9) + "_ao_roughness");
    }

    if (binding.slot < kSlotNames.size()) {
        const std::string standard = slotOf(kSlotNames[binding.slot]);
        if (!standard.empty()) {
            return standard;
        }
        // Terrain レイヤーの fzmat はプレフィックスなし ("diffuse" / "ao_roughness") を使う。
        if (std::string_view(kSlotNames[binding.slot]) == "albedo") {
            return slotOf("diffuse");
        }
        if (std::string_view(kSlotNames[binding.slot]) == "ao") {
            return slotOf("ao_roughness");
        }
    }
    return {};
}

void InitDefaultParams(const renderer::ShaderDescriptor& descriptor, std::vector<std::uint8_t>& data)
{
    asset::InitDefaultMaterialParams(descriptor, data);
}

void ApplyAssetParams(const asset::MaterialAssetAuthoring& material,
                      const renderer::ShaderDescriptor& descriptor,
                      std::vector<std::uint8_t>& data)
{
    if (asset::ResolveShaderCapabilities(material.shaderPath).surface == renderer::ShaderSurfaceContract::WATER) {
        asset::InitializeWaterAppearanceParameters(material, descriptor, data);
    } else {
        asset::ApplyMaterialAssetParams(material, descriptor, data);
    }
    // 古いプレビュー専用の別名も共通の型検証と転送を通す。
    for (const auto& variable : descriptor.vars) {
        if (material.params.contains(variable.name) || material.integerParams.contains(variable.name)) {
            continue;
        }
        if (const auto* values = FindParam(material, variable.name)) {
            const std::vector<double> converted(values->begin(), values->end());
            (void)asset::WriteMaterialValues(variable, converted, data);
        }
    }
}

/// @name メッシュ生成

/// @brief プレビュー形状 1 つぶんの Fin / Blade の GPU データ。形状メッシュはプロセス内キャッシュなので鍵は VB の世代。
struct FiberPreviewGeometry {
    bool finBuilt = false; ///< フィン用ジオメトリを作成済みなら true。
    renderer::ResourceHandle<renderer::BufferTag> finVertices; ///< フィン用の頂点バッファ。
    renderer::ResourceHandle<renderer::BufferTag> finIndices; ///< フィン用のインデックスバッファ。
    std::uint32_t finIndexCount = 0; ///< フィン用のインデックス数。
    bool bladeBuilt = false; ///< ブレード用データを作成済みなら true。
    float bladeDensity = 0.0f; ///< ブレード作成時の密度。変わったら作り直す。
    float bladeWidth = 0.0f; ///< ブレード作成時の幅。変わったら作り直す。
    renderer::ResourceHandle<renderer::StructuredBufferTag> blades; ///< ブレードの構造化バッファ。
    std::uint32_t bladeCount = 0; ///< ブレード数。
};

struct FiberPreviewShared {
    PreviewResourceLifetime lifetime; ///< GPU リソースの寿命管理。
    renderer::ResourceHandle<renderer::ConstantBufferTag> materialCB; ///< マテリアルの定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> frameCB; ///< フレーム共通の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> contactCB; ///< 接触情報の定数バッファ。
    renderer::ResourceHandle<renderer::ConstantBufferTag> appearanceCB; ///< 外観パラメーターの定数バッファ。
    std::vector<uint8_t> appearanceBytes; ///< appearanceCB へ書き込む外観パラメーターのバイト列。
    std::string familyPath, familyWarning; ///< Fiber ファミリーのシェーダーパス。
    renderer::ResourceHandle<renderer::ShaderTag> familyPrimary; ///< Fiber ファミリーの主シェーダー。
    std::array<renderer::ResourceHandle<renderer::ShaderTag>, 10> familyShaders{}, familyFinShaders{};
    uint64_t familyVersion = UINT64_MAX; ///< 読み込んだ Fiber ファミリーの版。UINT64_MAX は未読込。
    bool familyValid = false, familyFinValid = false; ///< Fiber ファミリーを使えるなら true。
    /// @note 局所 FlowField は 0 本。VS が未束縛の SRV を参照しないよう 1 要素の空バッファを差す。
    renderer::ResourceHandle<renderer::StructuredBufferTag> emptyFlow; ///< フローデータがないときに束縛する空のバッファ。
    std::map<std::array<std::uint32_t, 2>, FiberPreviewGeometry> geometry; ///< 分割数の組ごとに作ったジオメトリ。
    /// @note 全プレビューで 1 枠を共有する。別の .mat へ切り替わると読み直すが、実体は ResourceManager がパスでキャッシュしている。
    scene::FiberMaskSlot mask; ///< Fiber マスクのスロット。
};

class PreviewMeshCache {
public:
    renderer::Mesh* Find(renderer::ResourceManager& resources, int key)
    {
        // 旧 Manager / Reset 前のハンドルを現在の資源プールへ返さない。
        const auto lifetime = PreviewResourceLifetime::Read(resources);
        if (m_lifetime != lifetime) {
            m_meshes.clear();
            m_lifetime = lifetime;
        }
        const auto found = m_meshes.find(key);
        return found != m_meshes.end() ? found->second.get() : nullptr;
    }

    /// @brief 保持するメッシュを全て捨てる。ResourceManager のリセットで GPU ハンドルが無効になったときに呼ぶ。
    void Clear()
    {
        m_meshes.clear();
        m_lifetime = {};
    }

    renderer::Mesh* Insert(int key, std::unique_ptr<renderer::Mesh> mesh)
    {
        auto* result = mesh.get();
        m_meshes[key] = std::move(mesh);
        return result;
    }

private:
    PreviewResourceLifetime m_lifetime; ///< 既定の印は現在の Manager と一致しない。
    std::map<int, std::unique_ptr<renderer::Mesh>> m_meshes; ///< プレビュー用メッシュの種別ごとのキャッシュ。
};

/// @brief .mat プレビューが ResourceManager ごとに持つ GPU 資源と形状キャッシュの持ち主。
/// @note 共有 GPU 資源・Fiber 資源・形状メッシュを 1 か所に束ねる。持ち主は `ResourceManager::Lifetime().AcquireOwnedSystem` が作り、その Manager と同じ寿命を持つため、別の Manager (サムネイル用・Editor 用) が同じハンドルを取り違えない。
/// @note ResourceManager のリセットでは ReleaseResources が全てを捨て、次の描画で作り直す。
struct PreviewGpuOwner final : renderer::IGpuResourceOwner {
    SharedResources         shared;                ///< 全材質種別が共有する PSO・定数バッファ・既定テクスチャ。
    PreviewResourceLifetime sharedLifetime;        ///< shared を作った資源世代。既定の印は現在の Manager と一致しない。
    FiberPreviewShared      fiber;                 ///< Fiber プレビューの共有資源。
    PreviewMeshCache        primitiveMeshes;       ///< 標準形状のアップロード済みコピー。
    PreviewMeshCache        gridMeshes;            ///< Terrain / Water 用の細分割平面。
    PreviewMeshCache        skinnedMeshes;         ///< スキニング確認用の複製メッシュ。
    PreviewMeshCache        waterMeshes;           ///< Water 用の格子。

    void CreateResources(renderer::ResourceManager&) override {}

    /// @note Reset 前のハンドルは Manager が一括で無効にするため、個別の Release はせず参照だけを捨てる。
    void ReleaseResources(renderer::ResourceManager&) override
    {
        shared = SharedResources{};
        sharedLifetime = PreviewResourceLifetime{};
        fiber = FiberPreviewShared{};
        primitiveMeshes.Clear();
        gridMeshes.Clear();
        skinnedMeshes.Clear();
        waterMeshes.Clear();
    }
};

/// @brief resources 専用の持ち主を返す。無ければ ResourceManager が作って登録する。
/// @param[in,out] resources 持ち主の登録先。
[[nodiscard]] PreviewGpuOwner& Owner(renderer::ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<PreviewGpuOwner>();
}

bool UploadPreviewMesh(renderer::ResourceManager& resources, renderer::Mesh& mesh)
{
    const void* vertices = mesh.isSkinned
        ? static_cast<const void*>(mesh.cpuSkinnedVertices.data())
        : static_cast<const void*>(mesh.cpuVertices.data());
    const std::size_t vertexCount = mesh.isSkinned ? mesh.cpuSkinnedVertices.size()
                                                  : mesh.cpuVertices.size();
    const std::uint32_t stride = mesh.isSkinned
        ? static_cast<std::uint32_t>(sizeof(renderer::SkinnedVertex))
        : static_cast<std::uint32_t>(sizeof(renderer::Vertex));
    mesh.vertexBuffer = resources.Buffers().CreateVertex(vertices, vertexCount * stride, stride);
    mesh.indexBuffer = resources.Buffers().CreateIndex(mesh.cpuIndices.data(),
                                                    static_cast<std::uint32_t>(mesh.cpuIndices.size()));
    if (!mesh.vertexBuffer.IsValid() || !mesh.indexBuffer.IsValid()) {
        resources.Buffers().ReleaseMeshBuffers(mesh);
        return false;
    }
    mesh.vertexCount = static_cast<std::uint32_t>(vertexCount);
    mesh.indexCount = static_cast<std::uint32_t>(mesh.cpuIndices.size());
    mesh.ComputeBounds();
    return true;
}

/// @note PrimitiveMesh の process キャッシュは CPU 正本としてだけ使い、GPU ハンドルを引き継がない。
renderer::Mesh* PrimitiveSourceFor(renderer::ResourceManager& resources, Shape shape)
{
    switch (shape) {
    case Shape::Cube:
        return renderer::PrimitiveMesh::Cube(resources);
    case Shape::Plane:
        return renderer::PrimitiveMesh::Plane(resources);
    case Shape::Quad:
        return renderer::PrimitiveMesh::Quad(resources);
    case Shape::Cylinder:
        return renderer::PrimitiveMesh::Cylinder(resources, 48);
    case Shape::Cone:
        return renderer::PrimitiveMesh::Cone(resources, 48);
    case Shape::Torus:
        return renderer::PrimitiveMesh::Torus(resources, 48);
    case Shape::Capsule:
        return renderer::PrimitiveMesh::Capsule(resources, 32);
    case Shape::Sphere:
    default:
        return renderer::PrimitiveMesh::Sphere(resources, 64);
    }
}

renderer::Mesh* PrimitiveFor(renderer::ResourceManager& resources, Shape shape)
{
    auto& cache = Owner(resources).primitiveMeshes;
    const int key = static_cast<int>(shape);
    if (auto* mesh = cache.Find(resources, key)) {
        return mesh;
    }
    const auto* source = PrimitiveSourceFor(resources, shape);
    if (!source) {
        return nullptr;
    }

    auto mesh = core::MakeUnique<renderer::Mesh>();
    if (!mesh) {
        return nullptr;
    }
    mesh->cpuVertices = source->cpuVertices;
    mesh->cpuIndices = source->cpuIndices;
    if (!UploadPreviewMesh(resources, *mesh)) {
        return nullptr;
    }
    return cache.Insert(key, std::move(mesh));
}

/// @note Terrain / Water 用の細分割された平面。4 頂点の PrimitiveMesh::Plane では Water の Gerstner 波
/// @note (頂点変位) が «平らな板» にしかならず、Terrain も陰影の補間に頂点密度が要る。
renderer::Mesh* GridMesh(renderer::ResourceManager& resources, int segments)
{
    auto& cache = Owner(resources).gridMeshes;
    if (auto* mesh = cache.Find(resources, segments)) {
        return mesh;
    }

    std::vector<renderer::Vertex> vertices;
    std::vector<std::uint32_t> indices;
    vertices.reserve(static_cast<std::size_t>(segments + 1) * (segments + 1));
    for (int z = 0; z <= segments; ++z) {
        for (int x = 0; x <= segments; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(segments);
            const float v = static_cast<float>(z) / static_cast<float>(segments);
            renderer::Vertex vertex{};
            vertex.position = { u - 0.5f, 0.0f, v - 0.5f };
            vertex.normal   = { 0.0f, 1.0f, 0.0f };
            vertex.tangent  = { 1.0f, 0.0f, 0.0f };
            vertex.uv       = { u, v };
            vertices.push_back(vertex);
        }
    }
    for (int z = 0; z < segments; ++z) {
        for (int x = 0; x < segments; ++x) {
            const std::uint32_t base = static_cast<std::uint32_t>(z * (segments + 1) + x);
            const std::uint32_t next = base + static_cast<std::uint32_t>(segments + 1);
            indices.insert(indices.end(), { base, next, next + 1, base, next + 1, base + 1 });
        }
    }

    auto mesh = core::MakeUnique<renderer::Mesh>();
    if (!mesh) {
        return nullptr;
    }
    mesh->vertexBuffer = resources.Buffers().CreateVertex(
        vertices.data(), vertices.size() * sizeof(renderer::Vertex), sizeof(renderer::Vertex));
    mesh->indexBuffer = resources.Buffers().CreateIndex(
        indices.data(), static_cast<std::uint32_t>(indices.size()));
    mesh->vertexCount = static_cast<std::uint32_t>(vertices.size());
    mesh->indexCount  = static_cast<std::uint32_t>(indices.size());
    mesh->cpuVertices = std::move(vertices);
    mesh->cpuIndices  = std::move(indices);
    mesh->ComputeBounds();
    return cache.Insert(segments, std::move(mesh));
}

renderer::Mesh* SkinnedCopy(renderer::ResourceManager& resources, Shape shape)
{
    auto& cache = Owner(resources).skinnedMeshes;
    const int key = static_cast<int>(shape);
    if (auto* mesh = cache.Find(resources, key)) {
        return mesh;
    }

    const auto* surface = PrimitiveSourceFor(resources, shape);
    if (!surface) {
        return nullptr;
    }

    std::vector<renderer::SkinnedVertex> vertices;
    vertices.reserve(surface->cpuVertices.size());
    for (const auto& source : surface->cpuVertices) {
        renderer::SkinnedVertex skinned{};
        skinned.position = source.position;
        skinned.normal   = source.normal;
        skinned.tangent  = source.tangent;
        skinned.uv       = source.uv;
        skinned.boneIndices[0] = 0;
        skinned.boneWeights[0] = 1.0f;
        vertices.push_back(skinned);
    }

    auto mesh = core::MakeUnique<renderer::Mesh>();
    if (!mesh) {
        return nullptr;
    }
    mesh->isSkinned   = true;
    mesh->cpuSkinnedVertices = std::move(vertices);
    mesh->cpuIndices  = surface->cpuIndices;
    if (!UploadPreviewMesh(resources, *mesh)) {
        return nullptr;
    }
    return cache.Insert(key, std::move(mesh));
}

renderer::Mesh* WaterGrid(renderer::ResourceManager& resources, int segments)
{
    auto& cache = Owner(resources).waterMeshes;
    if (auto* mesh = cache.Find(resources, segments)) {
        return mesh;
    }

    auto* surface = GridMesh(resources, segments);
    if (!surface) {
        return nullptr;
    }

    std::vector<renderer::WaterVertex> vertices;
    vertices.reserve(surface->cpuVertices.size());
    for (const auto& source : surface->cpuVertices) {
        vertices.push_back({ source.position * WATER_PREVIEW_EXTENT, source.uv });
    }

    auto mesh = core::MakeUnique<renderer::Mesh>();
    if (!mesh) {
        return nullptr;
    }
    mesh->vertexBuffer = resources.Buffers().CreateVertex(
        vertices.data(), vertices.size() * sizeof(renderer::WaterVertex), sizeof(renderer::WaterVertex));
    mesh->indexBuffer = resources.Buffers().CreateIndex(
        surface->cpuIndices.data(), static_cast<std::uint32_t>(surface->cpuIndices.size()));
    mesh->vertexCount = static_cast<std::uint32_t>(vertices.size());
    mesh->indexCount  = static_cast<std::uint32_t>(surface->cpuIndices.size());
    mesh->cpuVertices = surface->cpuVertices;
    for (auto& vertex : mesh->cpuVertices) {
        vertex.position = vertex.position * WATER_PREVIEW_EXTENT;
    }
    mesh->cpuIndices  = surface->cpuIndices;
    mesh->ComputeBounds();
    return cache.Insert(segments, std::move(mesh));
}

/// @name 境界

math::Vector3 BoundsCenter(const renderer::Mesh& mesh)
{
    if (mesh.boundsRadius > 0.0f) {
        return mesh.boundsCenter;
    }

    constexpr float big = (std::numeric_limits<float>::max)();
    math::Vector3 minP{ big, big, big };
    math::Vector3 maxP{ -big, -big, -big };
    const auto visit = [&](const math::Vector3& p) {
        minP = { std::min(minP.x, p.x), std::min(minP.y, p.y), std::min(minP.z, p.z) };
        maxP = { std::max(maxP.x, p.x), std::max(maxP.y, p.y), std::max(maxP.z, p.z) };
    };
    if (mesh.isSkinned) {
        for (const auto& v : mesh.cpuSkinnedVertices) {
            visit(v.position);
        }
    } else {
        for (const auto& v : mesh.cpuVertices) {
            visit(v.position);
        }
    }
    if (minP.x > maxP.x) {
        return {};
    }
    return (minP + maxP) * 0.5f;
}

float BoundsRadius(const renderer::Mesh& mesh, const math::Vector3& center)
{
    if (mesh.boundsRadius > 0.0f) {
        return mesh.boundsRadius;
    }

    float radiusSq = 0.0f;
    const auto visit = [&](const math::Vector3& p) {
        radiusSq = std::max(radiusSq, (p - center).LengthSq());
    };
    if (mesh.isSkinned) {
        for (const auto& v : mesh.cpuSkinnedVertices) {
            visit(v.position);
        }
    } else {
        for (const auto& v : mesh.cpuVertices) {
            visit(v.position);
        }
    }
    return std::sqrt(std::max(radiusSq, 0.0001f));
}

/// @name 照明

struct RigProfile {
    math::Vector3 keyColor; ///< キーライトの色。
    float         keyIntensity; ///< キーライトの強さ。
    math::Vector3 ambient; ///< 環境光の色。
    math::Vector3 fillColor; ///< フィルライトの色。
    float         fillIntensity; ///< フィルライトの強さ。
    math::Vector3 rimColor; ///< リムライトの色。
    float         rimIntensity; ///< リムライトの強さ。
};

RigProfile ProfileFor(LightPreset preset)
{
    switch (preset) {
    case LightPreset::Outdoor:
        return {{1.0f, 0.95f, 0.84f}, 3.1f, {0.16f, 0.20f, 0.28f}, {0.45f, 0.62f, 1.0f}, 0.8f, {1.0f, 0.98f, 0.92f}, 0.7f};
    case LightPreset::Night:
        return {{0.55f, 0.66f, 1.0f}, 0.5f, {0.03f, 0.035f, 0.05f}, {0.30f, 0.40f, 0.80f}, 0.2f, {0.70f, 0.90f, 1.0f}, 1.8f};
    case LightPreset::Flat:
        // 陰影をほぼ消してテクスチャの絵柄だけを読ませる。リムは輪郭を歪めるので切る。
        return {{1.0f, 1.0f, 1.0f}, 0.8f, {0.55f, 0.55f, 0.58f}, {1.0f, 1.0f, 1.0f}, 0.35f, {1.0f, 1.0f, 1.0f}, 0.0f};
    case LightPreset::Studio:
    default:
        return {{1.0f, 0.96f, 0.90f}, 1.8f, {0.10f, 0.11f, 0.14f}, {0.55f, 0.65f, 1.0f}, 0.4f, {1.0f, 1.0f, 1.0f}, 1.1f};
    }
}

/// @note リグ全体をワールド Y 回り → ワールド X 回りの順で回す。
math::Vector3 RotateRig(const math::Vector3& v, float yaw, float pitch)
{
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    const math::Vector3 afterYaw{ v.x * cy + v.z * sy, v.y, -v.x * sy + v.z * cy };
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    return { afterYaw.x, afterYaw.y * cp - afterYaw.z * sp, afterYaw.y * sp + afterYaw.z * cp };
}

/// @name 共有リソースの確保

bool EnsureDefaultTextures(renderer::ResourceManager& resources)
{
    auto& owner = Owner(resources);
    if (!owner.shared.whiteTexture.IsValid()) {
        const std::uint8_t rgba[4] = { 255, 255, 255, 255 };
        owner.shared.whiteTexture = resources.Textures().Create(rgba, 1, 1);
    }
    if (!owner.shared.blackTexture.IsValid()) {
        const std::uint8_t rgba[4] = { 0, 0, 0, 255 };
        owner.shared.blackTexture = resources.Textures().Create(rgba, 1, 1);
    }
    if (!owner.shared.flatNormalTexture.IsValid()) {
        const std::uint8_t rgba[4] = { 128, 128, 255, 255 };
        owner.shared.flatNormalTexture = resources.Textures().Create(rgba, 1, 1);
    }
    if (!owner.shared.neutralRippleTexture.IsValid()) {
        const std::uint8_t rgba[4] = { 128, 128, 128, 255 };
        owner.shared.neutralRippleTexture = resources.Textures().Create(rgba, 1, 1);
    }
    return owner.shared.whiteTexture.IsValid() && owner.shared.blackTexture.IsValid() &&
           owner.shared.flatNormalTexture.IsValid() && owner.shared.neutralRippleTexture.IsValid();
}

renderer::ResourceHandle<renderer::TextureTag> DefaultTextureForSlot(const SharedResources& shared, Flavor flavor, std::uint32_t slot)
{
    if (flavor == Flavor::Water) {
        if (slot == 0 || slot == 1 || slot == 7) {
            return shared.flatNormalTexture;
        }
        // t8 は着水の波紋。RG = 法線, B = 頂点へ乗せる高さなので «中央値» でなければならない。
        if (slot == 8) {
            return shared.neutralRippleTexture;
        }
        if (slot == 4 || slot == 6) {
            return shared.blackTexture;
        }
        return shared.whiteTexture;
    }
    if (flavor == Flavor::Terrain) {
        // t0 / t1 は層番号 / 重みマップ。«全面が層 0» の 1x1 を差す。
        if (slot == 0) {
            return shared.terrainSplatIndices;
        }
        if (slot == 1) {
            return shared.terrainSplatWeights;
        }
        return shared.whiteTexture;
    }
    return {};
}

bool EnsureShared(renderer::ResourceManager& resources, bool needFallbackShader)
{
    auto& owner = Owner(resources);
    // 資源管理インスタンスの交代やデバイス資源の再作成後は、同じ数値でも別のハンドルとして扱う。
    const auto current = PreviewResourceLifetime::Read(resources);
    if (owner.sharedLifetime != current) {
        owner.shared = {};
        owner.sharedLifetime = current;
    }
    if (needFallbackShader && !owner.shared.fallbackShader.IsValid()) {
        owner.shared.fallbackShader = resources.Shaders().Load(kMeshFallbackShader);
    }
    if (needFallbackShader && !owner.shared.fallbackShader.IsValid()) {
        return false;
    }

    if (!owner.shared.solidPso.IsValid()) {
        // 材質自身の blend / depth を使わない: そうすると同じ .mat でも表示場所によって
        // 輪郭・透過・陰影が変わってしまう。
        owner.shared.solidPso = resources.Pipelines().Create({
            renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::OPAQUE_BLEND,
            renderer::DepthMode::DEPTH_ON });
    }
    if (!owner.shared.frameCB.IsValid()) {
        owner.shared.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::PerFrameCB));
    }
    if (!owner.shared.objectCB.IsValid()) {
        owner.shared.objectCB = resources.Buffers().CreateConstant(sizeof(renderer::PerObjectCB));
    }
    if (!owner.shared.lightCB.IsValid()) {
        owner.shared.lightCB = resources.Buffers().CreateConstant(sizeof(renderer::LightConstantsCB));
    }
    if (!owner.shared.advancedCB.IsValid()) {
        owner.shared.advancedCB = resources.Buffers().CreateConstant(sizeof(renderer::AdvancedGraphicsCB));
        const renderer::AdvancedGraphicsCB isolated{};
        resources.Update(owner.shared.advancedCB, &isolated, sizeof(isolated));
    }
    if (!owner.shared.shadowCB.IsValid()) {
        owner.shared.shadowCB = resources.Buffers().CreateConstant(sizeof(renderer::ShadowConstantsCB));
    }
    if (needFallbackShader && !owner.shared.fallbackMaterialCB.IsValid()) {
        owner.shared.fallbackMaterialCB = resources.Buffers().CreateConstant(sizeof(FallbackMaterialCB));
    }
    if (!owner.shared.punctualShadowCB.IsValid()) {
        owner.shared.punctualShadowCB =
            resources.Buffers().CreateConstant(sizeof(renderer::PunctualShadowConstantsCB));
        const renderer::PunctualShadowConstantsCB empty{};
        resources.Update(owner.shared.punctualShadowCB, &empty, sizeof(empty));
    }
    if (!owner.shared.clusterCB.IsValid()) {
        owner.shared.clusterCB = resources.Buffers().CreateConstant(sizeof(renderer::ClusterConstantsCB));
        // プレビューではクラスタを作らず、従来の照明経路を使う。
        const renderer::ClusterConstantsCB legacy{};
        resources.Update(owner.shared.clusterCB, &legacy, sizeof(legacy));
    }

    return owner.shared.solidPso.IsValid() && owner.shared.frameCB.IsValid() &&
           owner.shared.objectCB.IsValid() && owner.shared.lightCB.IsValid() &&
           owner.shared.shadowCB.IsValid() &&
           (!needFallbackShader || owner.shared.fallbackMaterialCB.IsValid());
}

/// @name Terrain / Water の定数

/// @brief プレビュー用の層配列を StructuredBuffer へ置き、b1 を組む。
/// @note 層 .mat (Layer0_Ground.mat 等) は接頭辞なしのキーを持つので 1 層として焼く。
/// @note 旧形式の «layer0_diffuse» のような接頭辞付きキーを持つ .mat は、続く番号がある限り層を並べる。
/// @return 層配列を置けなかったら false。
bool BuildTerrainCB(renderer::ResourceManager& resources, const asset::MaterialAssetAuthoring* material,
                    const math::Matrix4& viewProjection, renderer::TerrainObjectCB& outCb)
{
    auto& owner = Owner(resources);
    if (!owner.shared.terrainFallback.IsValid()) {
        owner.shared.terrainFallback = scene::CreateTerrainFallbackTextures(resources);
    }
    if (!owner.shared.terrainSplatIndices.IsValid()) {
        const std::uint8_t indices[4] = { 0, 0, 0, 0 };
        owner.shared.terrainSplatIndices = resources.Textures().Create(indices, 1, 1);
    }
    if (!owner.shared.terrainSplatWeights.IsValid()) {
        const std::uint8_t weights[4] = { 255, 0, 0, 0 };
        owner.shared.terrainSplatWeights = resources.Textures().Create(weights, 1, 1);
    }

    const auto hasPrefix = [material](const std::string& prefix) {
        if (!material) {
            return false;
        }
        for (const auto& [key, value] : material->textures)
            if (key.starts_with(prefix)) {
                return true;
            }
        for (const auto& [key, value] : material->params)
            if (key.starts_with(prefix)) {
                return true;
            }
        return false;
    };
    std::vector<renderer::TerrainLayerGpu> layers;
    for (int i = 0; hasPrefix("layer" + std::to_string(i) + "_"); ++i) {
        const std::string prefix = "layer" + std::to_string(i) + "_";
        renderer::TerrainLayerGpu layer = scene::ReadTerrainLayerParams(*material, prefix);
        scene::FillTerrainLayerTextureIndices(resources, *material, prefix, owner.shared.terrainFallback, layer);
        layers.push_back(layer);
    }
    if (layers.empty()) {
        renderer::TerrainLayerGpu layer = material ? scene::ReadTerrainLayerParams(*material)
            : scene::ReadTerrainLayerParams(static_cast<const asset::MaterialAsset*>(nullptr));
        if (material) {
            scene::FillTerrainLayerTextureIndices(resources, *material, {}, owner.shared.terrainFallback, layer);
        } else {
            scene::FillTerrainLayerTextureIndices(resources, static_cast<const asset::MaterialAsset*>(nullptr), {}, owner.shared.terrainFallback, layer);
        }
        layers.push_back(layer);
    }

    const std::uint32_t count = static_cast<std::uint32_t>(layers.size());
    const std::size_t bytes = layers.size() * sizeof(renderer::TerrainLayerGpu);
    if (!owner.shared.terrainLayerBuffer.IsValid() || owner.shared.terrainLayerCount != count) {
        resources.Release(owner.shared.terrainLayerBuffer);
        owner.shared.terrainLayerBuffer = resources.Buffers().CreateStructured(
            layers.data(), count, static_cast<std::uint32_t>(sizeof(renderer::TerrainLayerGpu)));
        owner.shared.terrainLayerCount = count;
    } else {
        resources.Update(owner.shared.terrainLayerBuffer, layers.data(), bytes);
    }
    const renderer::IStructuredBuffer* buffer = resources.Get(owner.shared.terrainLayerBuffer);
    if (!buffer || buffer->GetBindlessIndex() == renderer::INVALID_BINDLESS_INDEX) {
        return false;
    }

    bool anyAutoBlend = false;
    for (const auto& layer : layers) {
        anyAutoBlend |= layer.autoBlendEnabled > 0.0f && layer.autoBlendStrength > 0.0f;
    }

    // GridMesh は 1 × 1 のローカル平面。三方向投影の «1 m あたり» の換算もこの寸法で行う。
    outCb = renderer::TerrainObjectCB{};
    outCb.worldMatrix      = math::Matrix4::Identity();
    outCb.wvpMatrix        = viewProjection;
    outCb.terrainParams    = { 1.0f, 1.0f, 0.2f, anyAutoBlend ? 1.0f : 0.0f };
    outCb.layerBufferIndex = buffer->GetBindlessIndex();
    outCb.layerCount       = count;
    outCb.splatColumns     = 1;
    outCb.splatRows        = 1;
    return true;
}

renderer::WaterCB BuildWaterCB(const asset::MaterialAssetAuthoring* material,
                           const math::Matrix4& viewProjection,
                           float time,
                           const renderer::WaterDetailNoise& detailNoise)
{
    renderer::WaterCB cb{};
    cb.worldMatrix = math::Matrix4::Identity();
    cb.wvpMatrix = viewProjection;
    const math::Vector3 shallow = ParamFloat3(material, "shallowColor", { 0.20f, 0.60f, 0.70f });
    const math::Vector3 deep    = ParamFloat3(material, "deepColor",    { 0.00f, 0.10f, 0.30f });
    cb.shallowColorDepth = { shallow.x, shallow.y, shallow.z, ParamFloat(material, "shallowDepth", 0.5f) };
    cb.deepColorDepth    = { deep.x, deep.y, deep.z, ParamFloat(material, "deepDepth", 5.0f) };
    cb.surfaceParams = { ParamFloat(material, "opacity", 0.85f),
                         ParamFloat(material, "reflectivity", 0.35f),
                         ParamFloat(material, "fresnelBias", 0.02f),
                         ParamFloat(material, "fresnelPower", 5.0f) };
    const auto optics = material ? asset::ResolveWaterOpticalSettings(*material) : asset::WaterOpticalSettings{};
    cb.absorptionCoefficients = {optics.absorption.x, optics.absorption.y, optics.absorption.z, 0.0f};
    cb.scatteringCoefficients = {optics.scattering.x, optics.scattering.y, optics.scattering.z, 0.0f};
    cb.opticalParams = {optics.enabled ? 1.0f : 0.0f, optics.phaseG, 0.0f, 0.0f};
    cb.waveControls = {4.0f, 0.0f, 0.0f, 1.0f};
    cb.normalParams = { WATER_PREVIEW_EXTENT, WATER_PREVIEW_EXTENT, detailNoise.derivativeScale,
                        ParamFloat(material, "normalStrength", 0.75f) };
    cb.timeParams = { WATER_PREVIEW_EXTENT / 64.0f, WATER_PREVIEW_EXTENT / 64.0f,
                      detailNoise.invTileCells, time };
    cb.foamParams = { ParamFloat(material, "foamThreshold", 0.3f),
                      ParamFloat(material, "foamFade", 0.5f),
                      ParamFloat(material, "foamStrength", 0.6f),
                      ParamFloat(material, "foamNoiseScale", 0.5f) };
    cb.crestFoamParams = { math::Clamp01(ParamFloat(material, "crestFoamThreshold", 0.25f)),
        (std::clamp)(ParamFloat(material, "crestFoamFade", 0.15f), 0.001f, 1.0f),
        (std::clamp)(ParamFloat(material, "crestFoamStrength", 0.9f), 0.0f, 4.0f),
        (std::clamp)(ParamFloat(material, "crestFoamLifetime", 1.2f), 0.0f, 10.0f) };
    const math::Vector3 foamColor = ParamFloat3(material, "foamColor", { 0.95f, 0.98f, 1.0f });
    cb.foamColorRoughness = { math::Clamp01(foamColor.x), math::Clamp01(foamColor.y),
        math::Clamp01(foamColor.z), (std::clamp)(ParamFloat(material, "foamRoughness", 0.7f), 0.05f, 1.0f) };
    cb.refractionFlowParams = { ParamFloat(material, "refractionStrength", 0.02f),
                                ParamFloat(material, "flowSpeed", 0.3f), 0.0f, 0.0f };
    cb.detailParams = { ParamFloat(material, "detailScale", 0.35f),
                        ParamFloat(material, "detailSpeed", 0.6f),
                        ParamFloat(material, "detailStrength", 1.0f),
                        ParamFloat(material, "smoothness", 0.92f) };
    const math::Vector3 sss = ParamFloat3(material, "sssColor", { 0.12f, 0.50f, 0.46f });
    cb.sssParams = { sss.x, sss.y, sss.z, ParamFloat(material, "sssStrength", 0.6f) };
    // シーンの IBL キューブを持たないため、水面はシェーダー内の空の近似色を使う。
    cb.reflectParams = { ParamFloat(material, "skyReflection", 1.0f), 0.0f, 0.0f, 0.0f };
    cb.flowParams    = { 1.0f, 0.0f,
                         (std::max)(ParamFloat(material, "detailAnisotropy", 2.0f), 1.0f),
                         (std::max)(ParamFloat(material, "detailWarp",       0.5f), 0.0f) };

    // Flat と設定済みの波をサムネイルでも見分けられるよう、実行時と同じ材質解決を使う。
    /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/single-layer-water-shading-model-in-unreal-engine Water material parameters.
    scene::WaterComponent water;
    if (material) {
        scene::ResolveWaterWaves(water, *material, {});
    } else {
        scene::ResolveWaterWaves(water, static_cast<const asset::MaterialAsset*>(nullptr), {});
    }
    cb.waveControls.x = static_cast<float>(water.waveCount);
    cb.reflectParams.y = water.waveGrouping;
    cb.waveShapeParams.x = water.waveSpread;
    for (size_t index = 0; index < water.waveCount; ++index) {
        const auto& wave = water.waves[index];
        const bool enabled = wave.amplitude > 0.0001f && wave.direction.LengthSq() > 1.0e-8f;
        const auto direction = enabled ? wave.direction.Normalized() : math::Vector2{1.0f, 0.0f};
        const float k = enabled ? math::TWO_PI / wave.wavelength : 0.0f;
        cb.waveDir[index] = {direction.x, direction.y, math::Clamp01(wave.steepness), enabled ? 1.0f : 0.0f};
        cb.waveParams[index] = {enabled ? wave.amplitude : 0.0f, wave.wavelength, std::sqrt(9.8f * k), k};
        cb.reflectParams.w += std::abs(wave.amplitude) * (1.0f + water.waveGrouping);
    }
    return cb;
}

/// @name チャンネル表示

std::uint32_t ChannelModeValue(Channel channel)
{
    switch (channel) {
    case Channel::Normal:
        return 1;
    case Channel::Roughness:
        return 2;
    case Channel::Metallic:
        return 3;
    case Channel::Occlusion:
        return 4;
    case Channel::Emissive:
        return 5;
    case Channel::Uv:
        return 6;
    case Channel::HeightMap:
        return 7;
    case Channel::Albedo:
    default:
        return 0;
    }
}

ChannelCB BuildChannelCB(const asset::MaterialAssetAuthoring* material, const GpuData* gpu,
    Channel channel, bool showParallax)
{
    ChannelCB cb{};
    const math::Vector4 albedo = material ? AlbedoColor(*material) : math::Vector4{ 0.8f, 0.8f, 0.8f, 1.0f };
    cb.baseColor = albedo;
    cb.pbr = { ParamFloat(material, "metallic", 0.0f),
               ParamFloat(material, "roughness", 0.65f),
               ParamFloat(material, "occlusionStrength", 1.0f),
               ParamFloat(material, "normalStrength", 1.0f) };
    cb.uv = { 1.0f, 1.0f, 0.0f, 0.0f };
    if (material) {
        if (const auto* tiling = FindParam(*material, "uvTiling"); tiling && tiling->size() >= 2) {
            cb.uv.x = (*tiling)[0];
            cb.uv.y = (*tiling)[1];
        }
        if (const auto* offset = FindParam(*material, "uvOffset"); offset && offset->size() >= 2) {
            cb.uv.z = (*offset)[0];
            cb.uv.w = (*offset)[1];
        }
    }
    const math::Vector3 emissive = ParamFloat3(material, "emissiveColor", { 1.0f, 1.0f, 1.0f });
    cb.emissive = { emissive.x, emissive.y, emissive.z, ParamFloat(material, "emissiveScale", 0.0f) };
    cb.mode = ChannelModeValue(channel);
    if (gpu) {
        for (std::uint32_t slot = 0; slot < 5 && slot < gpu->textures.size(); ++slot) {
            if (gpu->textures[slot].IsValid()) {
                cb.textureMask |= (1u << slot);
            }
        }
        if (gpu->parallaxDepthOffset != UINT32_MAX && gpu->textures.size() > 5 && gpu->textures[renderer::srv::FIBER_MASK].IsValid()) {
            cb.textureMask |= 1u << 5;
            if (showParallax) {
                std::memcpy(&cb.parallaxDepth, gpu->paramData.data() + gpu->parallaxDepthOffset, sizeof(float));
            }
        }
    }
    return cb;
}

/// @name フレーム / 照明の共通セットアップ
/// @note Decal は «受け面» を、PostProcess は «入力シーン» を先に焼くが、どちらも本番と同じ
/// @note カメラ・同じ照明で焼かないと後段のパスが別の絵を読む。

struct FrameState {
    renderer::Camera  camera; ///< プレビュー用カメラ。
    renderer::PerFrameCB frame{};
    math::Vector3     center{};
    float             radius = 0.5f; ///< 対象を囲む球の半径。
};

FrameState UploadFrame(renderer::ResourceManager& resources,
                       const Orbit& orbit,
                       const math::Vector3& center,
                       float radius)
{
    auto& owner = Owner(resources);
    FrameState state;
    state.center = center;
    state.radius = std::max(radius, 0.0001f);
    const float distance = state.radius * std::max(orbit.distance, 0.05f);

    // 望遠にしない: FOV 30 + 遠距離はパースがほぼ消えて正射影に近づき、球が円板のように
    // 平坦に見えるため、FOV を広げてカメラを寄せる。
    const float cosPitch = std::cos(orbit.pitch);
    state.camera.m_position = center + math::Vector3{
        cosPitch * std::sin(orbit.yaw) * distance,
        std::sin(orbit.pitch) * distance,
        cosPitch * std::cos(orbit.yaw) * distance };
    // 描画先は常に正方形 RT
    state.camera.m_aspect = 1.0f;
    state.camera.m_fovY   = 38.0f;
    state.camera.m_near   = 0.01f;
    state.camera.m_far    = std::max(10.0f, distance + state.radius * 6.0f);
    state.camera.LookAt(center);

    state.frame = renderer::MakeCameraFrameCB(state.camera, 0.0f, 0.0f);
    resources.Update(owner.shared.frameCB, &state.frame, sizeof(state.frame));
    return state;
}

/// @name 3 点照明リグ (キー / フィル / リム)
/// @note 単一平行光 + 高いアンビエントだと球が円板に見えるため、アンビエントを落として明暗差を
/// @note 作り、寒色フィルで陰側の丸みを、リムで輪郭を背景から分離する。
void UploadRig(renderer::ResourceManager& resources, const Rig& rig, const FrameState& fs)
{
    auto& owner = Owner(resources);
    const RigProfile profile = ProfileFor(rig.preset);
    const float exposure = std::max(rig.exposure, 0.0f);
    const float radius = fs.radius;

    renderer::LightConstantsCB lightData{};
    const math::Vector3 keyOffset = RotateRig(
        fs.camera.m_position + math::Vector3{ radius * 1.4f, radius * 1.8f, radius * 0.8f } - fs.center,
        rig.yaw, rig.pitch);
    const math::Vector3 keyDirection = keyOffset.Normalized();
    lightData.lightDir = { -keyDirection.x, -keyDirection.y, -keyDirection.z };
    lightData.lightColor = profile.keyColor;
    lightData.lightIntensity = profile.keyIntensity * exposure / kLightUnitScale;
    lightData.ambientColor = profile.ambient * exposure;

    // LightAttenuation は 1/dist^2 を含むためメッシュ半径で効きが変わる。range = radius*20 に
    // 対し dist は radius*3 前後で range 窓はほぼ 1.0 なので、逆二乗と LIGHT_UNIT_SCALE だけ打ち消す。
    const auto placeLight = [&](renderer::PointLight& light,
                                const math::Vector3& offsetFromCenter,
                                const math::Vector3& color,
                                float targetIntensity) {
        const math::Vector3 rotated = RotateRig(offsetFromCenter, rig.yaw, rig.pitch);
        light.position = fs.center + rotated;
        light.color    = color;
        light.range    = radius * 20.0f;
        // シェーダー側の特異点ガード max(d*d, 0.01) と同じ下限を掛け、
        // 極小メッシュで補正が過剰にならないようにする。
        light.intensity = targetIntensity * exposure *
            std::max(rotated.LengthSq(), 0.01f) / kLightUnitScale;
    };
    placeLight(lightData.pointLights[0],
               { radius * 2.6f, -radius * 1.4f, -radius * 2.2f },
               profile.fillColor, profile.fillIntensity);
    placeLight(lightData.pointLights[1],
               { radius * 1.6f, radius * 2.4f, radius * 2.8f },
               profile.rimColor, profile.rimIntensity);
    lightData.pointLightCount = profile.rimIntensity > 0.0f ? 2 : 1;
    lightData.spotLightCount = 0;
    resources.Update(owner.shared.lightCB, &lightData, sizeof(lightData));

    renderer::ShadowConstantsCB shadowData{};
    shadowData.lightViewProjection = math::Matrix4::Translate({ 16.0f, 16.0f, 0.0f });
    shadowData.shadowMapTexelSize[0] = 0.0f;
    shadowData.shadowMapTexelSize[1] = 0.0f;
    // NDC 深度最大値 (1.0) をバイアスにすると depth - bias <= 0 が常に成立し、
    // SampleCmpLevelZero が必ず 1.0 (照らされている) を返して影を無効化できる。
    shadowData.shadowBias = 1.0f;
    resources.Update(owner.shared.shadowCB, &shadowData, sizeof(shadowData));
}

/// @note b0 / b3 / b4 を埋めたあとに呼ぶ、単色 Lit のメッシュ 1 枚。
/// @note Decal の受け面と PostProcess の入力シーンがこれで «舞台» を作る。
void DrawNeutralMesh(renderer::IRenderer& renderer,
                     renderer::ResourceManager& resources,
                     const renderer::Mesh& mesh,
                     const math::Vector4& color)
{
    auto& owner = Owner(resources);
    FallbackMaterialCB materialData{};
    materialData.albedo = color;
    materialData.textureMask = 0;
    resources.Update(owner.shared.fallbackMaterialCB, &materialData, sizeof(materialData));

    renderer::DrawCall drawCall;
    drawCall.vertexBuffer = mesh.vertexBuffer;
    drawCall.indexBuffer  = mesh.indexBuffer;
    drawCall.indexCount   = mesh.indexCount;
    drawCall.vertexCount  = mesh.vertexCount;
    drawCall.shader        = owner.shared.fallbackShader;
    drawCall.pipelineState = owner.shared.solidPso;
    drawCall.constantBuffers[renderer::cb::CAMERA]  = owner.shared.frameCB;
    drawCall.constantBuffers[renderer::cb::OBJECT]  = owner.shared.objectCB;
    drawCall.constantBuffers[renderer::cb::MATERIAL]  = owner.shared.fallbackMaterialCB;
    drawCall.constantBuffers[renderer::cb::LIGHT]  = owner.shared.lightCB;
    drawCall.constantBuffers[renderer::cb::SHADOW]  = owner.shared.shadowCB;
    drawCall.constantBuffers[renderer::cb::ADVANCED_GRAPHICS]  = owner.shared.advancedCB;
    drawCall.constantBuffers[renderer::cb::CLUSTER]  = owner.shared.clusterCB;
    drawCall.constantBuffers[renderer::cb::PUNCTUAL_SHADOW] = owner.shared.punctualShadowCB;
    renderer.Submit(drawCall, resources);
}

void UploadObjectCB(renderer::ResourceManager& resources, const math::Matrix4& world)
{
    auto& owner = Owner(resources);
    renderer::PerObjectCB objectData{};
    objectData.world = world;
    objectData.worldInvTranspose = math::Matrix4::InverseTransposeAffine(world);
    resources.Update(owner.shared.objectCB, &objectData, sizeof(objectData));
}

void UploadIdentityObjectCB(renderer::ResourceManager& resources)
{
    UploadObjectCB(resources, math::Matrix4::Identity());
}

renderer::ResourceHandle<renderer::PipelineStateTag> BlendPso(
    renderer::ResourceManager& resources, renderer::BlendMode blend)
{
    auto& owner = Owner(resources);
    const auto make = [&](renderer::ResourceHandle<renderer::PipelineStateTag>& slot,
                          renderer::BlendMode mode) {
        if (!slot.IsValid()) {
            // DEPTH_OFF: プレビューには遮蔽物が無く、粒子どうしの前後も «重なって見える»
            // ほうが素材を読み取りやすい。
            slot = resources.Pipelines().Create({
                renderer::RasterizerMode::SOLID_NOCULL, mode, renderer::DepthMode::DEPTH_OFF });
        }
        return slot;
    };
    switch (blend) {
    case renderer::BlendMode::ADDITIVE:
        return make(owner.shared.additivePso, renderer::BlendMode::ADDITIVE);
    case renderer::BlendMode::PREMULTIPLIED:
        return make(owner.shared.premultipliedPso, renderer::BlendMode::PREMULTIPLIED);
    default:
        return make(owner.shared.alphaPso, renderer::BlendMode::ALPHA_BLEND);
    }
}

/// @name UI マテリアル
/// @note UI パスは b0 を CameraConstants ではなく UIConstants として使い、頂点も
/// @note float2 pos / float2 uv / float4 color しか持たない。3D 経路とは別の描画にする。

/// @note プレビューの Canvas 寸法 [px]。矩形の角丸・枠線は «何ピクセルぶん» で決まるので、
/// @note 表示サイズに依らず同じ形になるよう固定値にする。
constexpr float kUiCanvasSize = 256.0f;
constexpr float kUiMargin     = 18.0f;

bool EnsureUiResources(renderer::ResourceManager& resources)
{
    auto& owner = Owner(resources);
    if (!owner.shared.uiPso.IsValid()) {
        owner.shared.uiPso = resources.Pipelines().Create({
            renderer::RasterizerMode::SOLID_NOCULL,
            renderer::BlendMode::ALPHA_BLEND,
            renderer::DepthMode::DEPTH_OFF });
    }
    if (!owner.shared.uiCB.IsValid()) {
        owner.shared.uiCB = resources.Buffers().CreateConstant(sizeof(UIConstantsCB));
    }
    if (!owner.shared.uiVertexBuffer.IsValid()) {
        const float lo = kUiMargin;
        const float hi = kUiCanvasSize - kUiMargin;
        const scene::UIVertex2D vertices[4] = {
            { { lo, lo }, { 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
            { { hi, lo }, { 1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
            { { hi, hi }, { 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
            { { lo, hi }, { 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
        };
        owner.shared.uiVertexBuffer = resources.Buffers().CreateVertex(
            vertices, sizeof(vertices), sizeof(scene::UIVertex2D));
    }
    if (!owner.shared.uiIndexBuffer.IsValid()) {
        const std::uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
        owner.shared.uiIndexBuffer = resources.Buffers().CreateIndex(indices, 6);
    }
    return owner.shared.uiPso.IsValid() && owner.shared.uiCB.IsValid() &&
           owner.shared.uiVertexBuffer.IsValid() && owner.shared.uiIndexBuffer.IsValid();
}

bool RenderUi(renderer::IRenderer& renderer,
              renderer::ResourceManager& resources,
              const RenderDesc& desc)
{
    auto& owner = Owner(resources);
    if (!desc.gpu || !desc.gpu->shader.IsValid()) {
        return false;
    }
    if (!EnsureUiResources(resources) || !EnsureDefaultTextures(resources)) {
        return false;
    }

    const float rectSize = kUiCanvasSize - kUiMargin * 2.0f;
    UIConstantsCB uiData{};
    uiData.ortho  = math::Matrix4::Orthographic(0.0f, kUiCanvasSize, kUiCanvasSize, 0.0f, 0.0f, 1.0f);
    uiData.color  = { 1.0f, 1.0f, 1.0f, 1.0f };
    uiData.uvRect = { 0.0f, 0.0f, 1.0f, 1.0f };
    uiData.rect   = { rectSize, rectSize, 0.0f, 0.0f };
    resources.Update(owner.shared.uiCB, &uiData, sizeof(uiData));

    renderer.SetRenderTarget(desc.target, resources);
    if (desc.clear) {
        renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
        renderer.ClearDepth();
    }

    renderer::DrawCall drawCall;
    drawCall.vertexBuffer = owner.shared.uiVertexBuffer;
    drawCall.indexBuffer  = owner.shared.uiIndexBuffer;
    drawCall.indexCount   = 6;
    drawCall.vertexCount  = 4;
    drawCall.shader        = desc.gpu->shader;
    drawCall.pipelineState = owner.shared.uiPso;
    drawCall.constantBuffers[renderer::cb::UI] = owner.shared.uiCB;
    drawCall.constantBuffers[renderer::cb::MATERIAL] = desc.gpu->materialCB;
    // 素材を持たない UI マテリアルでも図形は描ける。白 1px を差して
    // «テクスチャ未束縛で真っ黒» にならないようにする。
    drawCall.textures[renderer::srv::ALBEDO] = (desc.gpu->textures.size() > renderer::srv::ALBEDO && desc.gpu->textures[renderer::srv::ALBEDO].IsValid())
        ? desc.gpu->textures[renderer::srv::ALBEDO] : owner.shared.whiteTexture;
    for (std::size_t i = 1; i < std::min(drawCall.textures.size(), desc.gpu->textures.size()); ++i) {
        drawCall.textures[i] = desc.gpu->textures[i];
    }

    renderer.Submit(drawCall, resources);
    renderer.SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>{}, resources);
    return true;
}

/// @name Particle
/// @note ビルボードは ParticleBillboardVS が VS で展開する。CPU 側は «粒子 1 個 = 四隅»
/// @note を ParticleVertex で積むだけ。本編の ParticlePass とまったく同じ入力になる。

/// @note プレビューに置く粒子。1 個だけだと «重なったときの合成» が読めないので、
/// @note 大きい 1 個を先に描き、その手前へ小さい 2 個を重ねる (深度は切ってあるので描画順が前後)。
struct PreviewParticle {
    math::Vector3 center; ///< 粒子の中心位置。
    float         size; ///< 粒子の大きさ。
    float         alpha; ///< 粒子の不透明度 (0..1)。
};
constexpr std::array<PreviewParticle, 3> kPreviewParticles = {{
    { {  0.00f,  0.00f,  0.00f }, 0.70f, 1.00f },
    { { -0.22f, -0.10f,  0.12f }, 0.42f, 0.75f },
    { {  0.24f,  0.14f,  0.10f }, 0.34f, 0.65f },
}};

bool EnsureParticleGeometry(renderer::ResourceManager& resources)
{
    auto& owner = Owner(resources);
    if (owner.shared.particleVertexBuffer.IsValid() && owner.shared.particleIndexBuffer.IsValid()) {
        return true;
    }

    std::vector<renderer::ParticleVertex> vertices;
    std::vector<std::uint32_t>  indices;
    vertices.reserve(kPreviewParticles.size() * 4);
    indices.reserve(kPreviewParticles.size() * 6);
    for (const PreviewParticle& particle : kPreviewParticles) {
        const auto base = static_cast<std::uint32_t>(vertices.size());
        constexpr float kCornerUv[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
        for (const auto& uv : kCornerUv) {
            renderer::ParticleVertex vertex{};
            vertex.center[0] = particle.center.x;
            vertex.center[1] = particle.center.y;
            vertex.center[2] = particle.center.z;
            vertex.uv[0] = uv[0];
            vertex.uv[1] = uv[1];
            vertex.color[0] = vertex.color[1] = vertex.color[2] = 1.0f;
            vertex.color[3] = particle.alpha;
            vertex.size = particle.size;
            vertex.rotation = 0.0f;
            vertex.uvRect[2] = vertex.uvRect[3] = 1.0f;
            vertex.nextUvRect[2] = vertex.nextUvRect[3] = 1.0f;
            vertices.push_back(vertex);
        }
        indices.insert(indices.end(),
                       { base, base + 1, base + 2, base, base + 2, base + 3 });
    }

    owner.shared.particleVertexBuffer = resources.Buffers().CreateVertex(
        vertices.data(), vertices.size() * sizeof(renderer::ParticleVertex), sizeof(renderer::ParticleVertex));
    owner.shared.particleIndexBuffer = resources.Buffers().CreateIndex(
        indices.data(), static_cast<std::uint32_t>(indices.size()));
    return owner.shared.particleVertexBuffer.IsValid() && owner.shared.particleIndexBuffer.IsValid();
}

bool RenderParticle(renderer::IRenderer& renderer,
                    renderer::ResourceManager& resources,
                    const RenderDesc& desc)
{
    auto& owner = Owner(resources);
    if (!desc.gpu || !desc.gpu->shader.IsValid()) {
        return false;
    }
    if (!EnsureShared(resources, false) || !EnsureParticleGeometry(resources)) {
        return false;
    }
    if (!owner.shared.particleCB.IsValid()) {
        owner.shared.particleCB = resources.Buffers().CreateConstant(sizeof(renderer::ParticleRenderCB));
    }
    if (!owner.shared.particleCB.IsValid()) {
        return false;
    }

    const FrameState frameState = UploadFrame(resources, desc.orbit, math::Vector3::ZERO, 0.5f);
    UploadRig(resources, desc.rig, frameState);
    UploadIdentityObjectCB(resources);

    const renderer::BlendMode blend = desc.material
        ? desc.material->blendMode : renderer::BlendMode::ALPHA_BLEND;

    renderer::ParticleRenderCB particleData{};
    particleData.maxParticles = static_cast<std::uint32_t>(kPreviewParticles.size());
    particleData.screenWidth  = static_cast<float>(kEffectRtSize);
    particleData.screenHeight = static_cast<float>(kEffectRtSize);
    // 影・ソフトパーティクル・歪みはシーンの深度とカラーを要る。プレビューには
    // どちらも無いので切る (未束縛 SRV を読むと真っ黒になる)。
    particleData.softParticles = 0;
    particleData.shadowStrength = 0.0f;
    particleData.selfShadowStrength = 0.0f;
    particleData.effectsFlags = 0;
    if (blend == renderer::BlendMode::ADDITIVE) {
        particleData.effectsFlags |= renderer::kParticleFxAdditive;
    }
    if (blend == renderer::BlendMode::PREMULTIPLIED) {
        particleData.effectsFlags |= renderer::kParticleFxPremultiplied;
    }
    if (desc.material) {
        const auto& settings = desc.material->particle;
        particleData.effectsFlags |= (settings.sixWayLighting ? renderer::kParticleFxSixWay : 0u)
            | (settings.punctualLighting ? renderer::kParticleFxPunctual : 0u)
            | (settings.volumetric ? renderer::kParticleFxVolumetric : 0u)
            | ((static_cast<std::uint32_t>(settings.alphaSource) & renderer::kParticleAlphaMask)
               << renderer::kParticleAlphaShift);
        particleData.emissiveScale = (std::max)(settings.emissiveScale, 0.0f);
        particleData.lightingStrength = (std::max)(settings.lightingStrength, 0.0f);
        particleData.smokeWrap = math::Clamp01(settings.smokeWrap);
        particleData.smokeTransmission = (std::max)(settings.smokeTransmission, 0.0f);
        particleData.smokeBackScatterPower = (std::max)(settings.smokeBackScatterPower, 0.1f);
        particleData.volumetricSteps = static_cast<std::uint32_t>(std::clamp(settings.volumetricSteps, 1, 64));
        particleData.volumetricDensity = (std::max)(settings.volumetricDensity, 0.0f);
        particleData.volumetricAnisotropy = std::clamp(settings.volumetricAnisotropy, -0.95f, 0.95f);
        particleData.volumetricNoiseScale = (std::max)(settings.volumetricNoiseScale, 0.0f);
        particleData.sixWayEmission = {settings.sixWayEmissionColor.x, settings.sixWayEmissionColor.y,
            settings.sixWayEmissionColor.z, (std::max)(settings.sixWayEmissionScale, 0.0f)};
        if (auto it = desc.material->textures.find("albedo");
            it != desc.material->textures.end() && !it->second.empty() &&
            scene::IsEffectTextureSrgb(it->second)) {
            particleData.effectsFlags |= renderer::kParticleFxSrgbTexture;
        }
        particleData.tintColor = AlbedoColor(*desc.material);
    }
    resources.Update(owner.shared.particleCB, &particleData, sizeof(particleData));

    renderer.SetRenderTarget(desc.target, resources);
    if (desc.clear) {
        renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
        renderer.ClearDepth();
    }

    renderer::DrawCall drawCall;
    drawCall.vertexBuffer = owner.shared.particleVertexBuffer;
    drawCall.indexBuffer  = owner.shared.particleIndexBuffer;
    drawCall.indexCount   = static_cast<std::uint32_t>(kPreviewParticles.size() * 6);
    drawCall.vertexCount  = static_cast<std::uint32_t>(kPreviewParticles.size() * 4);
    drawCall.shader        = desc.gpu->shader;
    drawCall.pipelineState = BlendPso(resources, blend);
    drawCall.constantBuffers[renderer::cb::CAMERA]  = owner.shared.frameCB;
    drawCall.constantBuffers[renderer::cb::OBJECT]  = owner.shared.objectCB;
    drawCall.constantBuffers[renderer::cb::MATERIAL]  = desc.gpu->materialCB;
    drawCall.constantBuffers[renderer::cb::LIGHT]  = owner.shared.lightCB;
    drawCall.constantBuffers[renderer::cb::SHADOW]  = owner.shared.shadowCB;
    drawCall.constantBuffers[renderer::cb::CLUSTER]  = owner.shared.clusterCB;
    drawCall.constantBuffers[renderer::cb::PUNCTUAL_SHADOW] = owner.shared.punctualShadowCB;
    drawCall.constantBuffers[renderer::kParticleConstantSlot] = owner.shared.particleCB;
    const std::size_t count = std::min(drawCall.textures.size(), desc.gpu->textures.size());
    for (std::size_t i = 0; i < count; ++i) {
        drawCall.textures[i] = desc.gpu->textures[i];
    }
    if (!drawCall.textures[renderer::srv::ALBEDO].IsValid() && EnsureDefaultTextures(resources)) {
        drawCall.textures[renderer::srv::ALBEDO] = owner.shared.whiteTexture;
    }

    renderer.Submit(drawCall, resources);
    renderer.SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>{}, resources);
    return true;
}

/// @name Trail
/// @note Trail.hlsl の b2 は材質ではなく TrailConstants (エンジンが埋める)。帯の形も
/// @note CPU で作るので、ここは ParticlePass / TrailRenderPass と同じ形を一本作るだけ。

constexpr int kTrailSegments = 48;

bool EnsureTrailGeometry(renderer::ResourceManager& resources)
{
    auto& owner = Owner(resources);
    if (owner.shared.trailVertexBuffer.IsValid() && owner.shared.trailIndexBuffer.IsValid()) {
        return true;
    }

    // XZ 平面の弧。既定カメラが斜め上から見るので、帯の «面» がそのまま見える。
    std::vector<renderer::TrailVertex> vertices;
    std::vector<std::uint32_t> indices;
    vertices.reserve((kTrailSegments + 1) * 2);
    for (int i = 0; i <= kTrailSegments; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kTrailSegments);
        const float angle = (t - 0.5f) * 2.4f;
        const math::Vector3 center{ std::sin(angle) * 0.55f, 0.0f, std::cos(angle) * 0.35f - 0.3f };
        // 先端へ向かって細くする。幅が一定だと «軌跡» ではなく «板» に見える。
        const float halfWidth = 0.20f * (1.0f - t * 0.85f);
        const math::Vector3 across{ std::cos(angle), 0.0f, -std::sin(angle) };
        vertices.push_back({ center + across * halfWidth, t, 0.0f, t });
        vertices.push_back({ center - across * halfWidth, t, 1.0f, t });
        if (i == 0) {
            continue;
        }
        const auto base = static_cast<std::uint32_t>((i - 1) * 2);
        indices.insert(indices.end(),
                       { base, base + 1, base + 2, base + 1, base + 3, base + 2 });
    }

    owner.shared.trailVertexBuffer = resources.Buffers().CreateVertex(
        vertices.data(), vertices.size() * sizeof(renderer::TrailVertex), sizeof(renderer::TrailVertex));
    owner.shared.trailIndexBuffer = resources.Buffers().CreateIndex(
        indices.data(), static_cast<std::uint32_t>(indices.size()));
    return owner.shared.trailVertexBuffer.IsValid() && owner.shared.trailIndexBuffer.IsValid();
}

math::Vector4 TrailParamColor(const asset::MaterialAssetAuthoring* material,
                              std::string_view name,
                              const math::Vector4& fallback)
{
    if (!material) {
        return fallback;
    }
    const auto* values = FindParam(*material, name);
    if (!values || values->size() < 3) {
        return fallback;
    }
    return { (*values)[0], (*values)[1], (*values)[2],
             values->size() >= 4 ? (*values)[3] : 1.0f };
}

bool RenderTrail(renderer::IRenderer& renderer,
                 renderer::ResourceManager& resources,
                 const RenderDesc& desc)
{
    auto& owner = Owner(resources);
    if (!desc.gpu || !desc.gpu->shader.IsValid()) {
        return false;
    }
    if (!EnsureShared(resources, false) || !EnsureTrailGeometry(resources)) {
        return false;
    }
    if (!owner.shared.trailCB.IsValid()) {
        owner.shared.trailCB = resources.Buffers().CreateConstant(sizeof(renderer::TrailCB));
    }
    if (!owner.shared.trailCB.IsValid()) {
        return false;
    }

    const FrameState frameState = UploadFrame(resources, desc.orbit, math::Vector3::ZERO, 0.6f);
    UploadRig(resources, desc.rig, frameState);
    UploadIdentityObjectCB(resources);

    renderer::TrailCB trailData{};
    // 帯の色は TrailComponent が持つ値で、.mat には無いことが多い。
    // 同名の [params] があればそれを使い、無ければ «白 → 透明» の既定で形を見せる。
    trailData.colorStart = TrailParamColor(desc.material.get(), "colorStart", { 1.0f, 1.0f, 1.0f, 1.0f });
    trailData.colorEnd   = TrailParamColor(desc.material.get(), "colorEnd",   { 1.0f, 1.0f, 1.0f, 0.0f });
    trailData.uvScrollSpeed = ParamFloat(desc.material.get(), "uvScrollSpeed", 0.0f);
    trailData.uvTiling      = ParamFloat(desc.material.get(), "uvTiling", 1.0f);
    trailData.time          = desc.time;
    if (desc.material) {
        if (auto it = desc.material->textures.find("albedo");
            it != desc.material->textures.end() && !it->second.empty() &&
            scene::IsEffectTextureSrgb(it->second)) {
            trailData.flags |= renderer::kTrailFlagSrgbTexture;
        }
    }
    resources.Update(owner.shared.trailCB, &trailData, sizeof(trailData));

    renderer.SetRenderTarget(desc.target, resources);
    if (desc.clear) {
        renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
        renderer.ClearDepth();
    }

    renderer::DrawCall drawCall;
    drawCall.vertexBuffer = owner.shared.trailVertexBuffer;
    drawCall.indexBuffer  = owner.shared.trailIndexBuffer;
    drawCall.indexCount   = static_cast<std::uint32_t>(kTrailSegments * 6);
    drawCall.vertexCount  = static_cast<std::uint32_t>((kTrailSegments + 1) * 2);
    drawCall.shader        = desc.gpu->shader;
    drawCall.pipelineState = BlendPso(resources,
        desc.material ? desc.material->blendMode : renderer::BlendMode::ALPHA_BLEND);
    drawCall.constantBuffers[renderer::cb::CAMERA] = owner.shared.frameCB;
    drawCall.constantBuffers[renderer::cb::OBJECT] = owner.shared.objectCB;
    drawCall.constantBuffers[renderer::cb::MATERIAL] = owner.shared.trailCB;
    drawCall.constantBuffers[renderer::cb::LIGHT] = owner.shared.lightCB;
    const std::size_t count = std::min(drawCall.textures.size(), desc.gpu->textures.size());
    for (std::size_t i = 0; i < count; ++i) {
        drawCall.textures[i] = desc.gpu->textures[i];
    }
    if (!drawCall.textures[renderer::srv::ALBEDO].IsValid() && EnsureDefaultTextures(resources)) {
        drawCall.textures[renderer::srv::ALBEDO] = owner.shared.whiteTexture;
    }

    renderer.Submit(drawCall, resources);
    renderer.SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>{}, resources);
    return true;
}

/// @name Decal
/// @note デカールは «受け面の深度からワールド座標を復元して OBB へ投影する» ので、
/// @note 投影先が要る。受け面を 1 枚別の RT へ焼き、その深度を読ませて本番と同じ経路を通す。

bool EnsureSceneRT(renderer::ResourceManager& resources)
{
    auto& owner = Owner(resources);
    if (!owner.shared.sceneRT.IsValid())
        owner.shared.sceneRT = resources.RenderTargets().Create(kEffectRtSize, kEffectRtSize,
                                                        renderer::CameraDepthTargetDesc(1));
    return owner.shared.sceneRT.IsValid();
}

bool RenderDecal(renderer::IRenderer& renderer,
                 renderer::ResourceManager& resources,
                 const RenderDesc& desc)
{
    auto& owner = Owner(resources);
    if (!desc.gpu || !desc.gpu->shader.IsValid()) {
        return false;
    }
    if (!EnsureShared(resources, true) || !EnsureSceneRT(resources)) {
        return false;
    }
    if (!owner.shared.decalCB.IsValid()) {
        owner.shared.decalCB = resources.Buffers().CreateConstant(sizeof(renderer::DecalCB));
    }
    if (!owner.shared.decalCB.IsValid()) {
        return false;
    }

    renderer::Mesh* receiver = GridMesh(resources, 8);
    if (!receiver) {
        return false;
    }

    // 受け面は投影ボリュームより広く取る: 同じ大きさだとデカールが画面いっぱいになり
    // «どこまで乗るか» が見えないため、周囲を残して投影範囲と角の落ち方を読めるようにする。
    constexpr float kReceiverScale = 2.2f;
    const FrameState frameState =
        UploadFrame(resources, desc.orbit, math::Vector3::ZERO, kReceiverScale * 0.5f);
    UploadRig(resources, desc.rig, frameState);
    UploadObjectCB(resources, math::Matrix4::Scale(
        { kReceiverScale, kReceiverScale, kReceiverScale }));

    // 受け面 (中性グレー) を 2 回焼く。描画先の深度バッファは同時に SRV として読めないため、
    // 1 回目は深度を SRV として読む別 RT へ、2 回目は «デカールが乗る下地» としてプレビュー本体へ。
    constexpr math::Vector4 kReceiverColor{ 0.62f, 0.63f, 0.66f, 1.0f };
    renderer.SetRenderTarget(owner.shared.sceneRT, resources);
    renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    renderer.ClearDepth();
    DrawNeutralMesh(renderer, resources, *receiver, kReceiverColor);

    renderer.SetRenderTarget(desc.target, resources);
    if (desc.clear) {
        renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
        renderer.ClearDepth();
    }
    DrawNeutralMesh(renderer, resources, *receiver, kReceiverColor);

    // 投影ボリュームは受け面 (1x1 の平面) をちょうど覆う立方体。
    // デカールローカルは [-0.5, 0.5]^3 で、+Y が投影軸・+X/+Z が UV 軸。
    renderer::DecalCB decalData{};
    decalData.invDecalWorld     = math::Matrix4::Identity();
    decalData.decalTangent      = { 1.0f, 0.0f, 0.0f };
    decalData.decalBitangent    = { 0.0f, 0.0f, 1.0f };
    decalData.decalNormal       = { 0.0f, 1.0f, 0.0f };
    decalData.alpha             = 1.0f;
    // 受け面は平らなので角度フェードは掛けない
    decalData.angleFadeStrength = 0.0f;
    // 受信レイヤーフィルタなし (t13 を読ませない)
    decalData.flags             = 0;
    decalData.receiverLayerMask = ~0u;
    resources.Update(owner.shared.decalCB, &decalData, sizeof(decalData));

    // 頂点バッファを持たない全画面三角形 (DecalVertexMain が SV_VertexID から組む)。
    renderer::DrawCall drawCall;
    drawCall.shader        = desc.gpu->shader;
    drawCall.pipelineState = BlendPso(resources, renderer::BlendMode::ALPHA_BLEND);
    drawCall.vertexCount   = 3;
    drawCall.constantBuffers[renderer::cb::CAMERA]  = owner.shared.frameCB;
    drawCall.constantBuffers[renderer::cb::MATERIAL]  = desc.gpu->materialCB;
    drawCall.constantBuffers[renderer::cb::LIGHT]  = owner.shared.lightCB;
    drawCall.constantBuffers[renderer::cb::DECAL] = owner.shared.decalCB;
    const std::size_t count = std::min(drawCall.textures.size(), desc.gpu->textures.size());
    for (std::size_t i = 0; i < count; ++i) {
        drawCall.textures[i] = desc.gpu->textures[i];
    }
    // TEX_DEPTH
    drawCall.textures[renderer::srv::DEPTH] = resources.RenderTargets().GetDepthTexture(owner.shared.sceneRT);

    renderer.Submit(drawCall, resources);
    renderer.SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>{}, resources);
    return true;
}

/// @name PostProcess
/// @note 全画面フィルタは «通す絵» が無いと何も分からない。標準の球をいつものリグで
/// @note 焼き、その結果を入力 (t5) にして材質のシェーダーを 1 回通す。

bool RenderPostProcess(renderer::IRenderer& renderer,
                       renderer::ResourceManager& resources,
                       const RenderDesc& desc)
{
    auto& owner = Owner(resources);
    if (!desc.gpu || !desc.gpu->shader.IsValid()) {
        return false;
    }
    if (!EnsureShared(resources, true) || !EnsureSceneRT(resources)) {
        return false;
    }
    if (!owner.shared.postProcCB.IsValid()) {
        owner.shared.postProcCB = resources.Buffers().CreateConstant(sizeof(renderer::PostProcCB));
    }
    if (!owner.shared.postProcCB.IsValid()) {
        return false;
    }

    renderer::Mesh* subject = PrimitiveFor(resources, Shape::Sphere);
    if (!subject) {
        return false;
    }

    const FrameState frameState = UploadFrame(resources, desc.orbit, math::Vector3::ZERO, 0.5f);
    UploadRig(resources, desc.rig, frameState);
    UploadIdentityObjectCB(resources);

    renderer.SetRenderTarget(owner.shared.sceneRT, resources);
    renderer.Clear({ 0.06f, 0.07f, 0.09f, 1.0f });
    renderer.ClearDepth();
    DrawNeutralMesh(renderer, resources, *subject, { 0.62f, 0.66f, 0.72f, 1.0f });

    renderer::PostProcCB postProcData = renderer::MakeScreenPostProcCB(kEffectRtSize, kEffectRtSize);
    postProcData.time            = desc.time;
    postProcData.exposure        = 1.0f;
    postProcData.customIntensity = 1.0f;
    postProcData.customBlend     = 1.0f;
    // customPassInfo.x は «縮小して走った割合»。等倍で焼くので 1。
    postProcData.customPassInfo[0] = 1.0f;

    // .mat の [params] を b5 の custom* へ名前で束縛する。オフセットはリフレクション
    // (ShaderDescriptor::postProcessVars) 由来なので、ここで名前を書き並べずに済む。
    if (auto* shader = resources.Get(desc.gpu->shader); shader && desc.material) {
        auto* raw = static_cast<uint8_t*>(static_cast<void*>(&postProcData));
        renderer::ShaderDescriptor descriptor;
        descriptor.vars = shader->GetDescriptor().postProcessVars;
        std::vector<uint8_t> bytes(raw, raw + sizeof(postProcData));
        asset::ApplyMaterialAssetParams(*desc.material, descriptor, bytes);
        std::memcpy(raw, bytes.data(), sizeof(postProcData));
    }
    resources.Update(owner.shared.postProcCB, &postProcData, sizeof(postProcData));

    renderer.SetRenderTarget(desc.target, resources);
    if (desc.clear) {
        renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
        renderer.ClearDepth();
    }

    renderer::DrawCall drawCall;
    drawCall.shader        = desc.gpu->shader;
    drawCall.pipelineState = owner.shared.solidPso;
    drawCall.vertexCount   = 3;
    drawCall.constantBuffers[renderer::cb::CAMERA] = owner.shared.frameCB;
    drawCall.constantBuffers[renderer::cb::MATERIAL] = desc.gpu->materialCB;
    drawCall.constantBuffers[renderer::cb::POSTPROC] = owner.shared.postProcCB;
    // TEX_GBUFFER0
    drawCall.textures[renderer::srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(owner.shared.sceneRT);
    // 深度を読むフィルタ (被写界深度・フォグ) も «この絵» の深度で通せるようにする。
    drawCall.textures[renderer::srv::DEPTH] = resources.RenderTargets().GetDepthTexture(owner.shared.sceneRT);

    renderer.Submit(drawCall, resources);
    renderer.SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>{}, resources);
    return true;
}

/// @name Fiber (表面繊維)
/// @note 本編の FiberRenderPass と同じシェーダー・同じ b2 / b5 / b10 のレイアウトで焼く。環境風・接触・局所 FlowField は «無し» の値を差す。
/// @see Docs/design/fiber-rendering.md

constexpr const char* kFiberShellShader = "Assets/Shaders/Fiber/FiberShell.hlsl";
constexpr const char* kFiberFinShader   = "Assets/Shaders/Fiber/FiberFin.hlsl";
constexpr const char* kFiberBladeShader = "Assets/Shaders/Fiber/FiberBlade.hlsl";

bool EnsureFiberShared(renderer::ResourceManager& resources)
{
    auto& owner = Owner(resources);
    // 別 Manager の同じ Reset 世代も別資源。旧ハンドルは Release せず捨てる。
    const auto lifetime = PreviewResourceLifetime::Read(resources);
    if (owner.fiber.lifetime != lifetime) {
        owner.fiber = FiberPreviewShared{};
        owner.fiber.lifetime = lifetime;
    }
    if (!owner.fiber.materialCB.IsValid()) {
        owner.fiber.materialCB = resources.Buffers().CreateConstant(sizeof(asset::FiberMaterialSettings));
    }
    if (!owner.fiber.frameCB.IsValid()) {
        owner.fiber.frameCB = resources.Buffers().CreateConstant(sizeof(renderer::FiberFrameCB));
    }
    if (!owner.fiber.contactCB.IsValid()) {
        owner.fiber.contactCB = resources.Buffers().CreateConstant(sizeof(renderer::FiberContactCB));
        const renderer::FiberContactCB none{};
        if (owner.fiber.contactCB.IsValid()) {
            resources.Update(owner.fiber.contactCB, &none, sizeof(none));
        }
    }
    if (!owner.fiber.emptyFlow.IsValid()) {
        const renderer::GpuFlowField none{};
        owner.fiber.emptyFlow = resources.Buffers().CreateGpuLocalStructured(&none, 1, sizeof(none));
    }
    return owner.fiber.materialCB.IsValid() && owner.fiber.frameCB.IsValid()
        && owner.fiber.contactCB.IsValid() && owner.fiber.emptyFlow.IsValid();
}

/// @brief Fin は辺の板を CPU で組む。Blade は根元だけを作り、VS が SV_VertexID から葉を組み立てる。
/// @note 生成上限 (32768 葉) を超える形状では密度を半分ずつ下げる。プレビューで «何も出ない» にしない。
FiberPreviewGeometry& FiberGeometryFor(renderer::ResourceManager& resources, const renderer::Mesh& mesh,
                                       bool needFins, bool needBlades, float bladeDensity, float bladeWidth)
{
    auto& owner = Owner(resources);
    auto& geometry = owner.fiber.geometry[{ mesh.vertexBuffer.id, mesh.vertexBuffer.gen }];
    if (needFins && !geometry.finBuilt) {
        geometry.finBuilt = true;
        renderer::FiberFinMesh fins;
        if (renderer::BuildFiberFins(mesh, fins) && !fins.m_indices.empty()) {
            geometry.finVertices = resources.Buffers().CreateVertex(fins.m_vertices.data(),
                fins.m_vertices.size() * sizeof(renderer::FiberFinVertex), sizeof(renderer::FiberFinVertex));
            geometry.finIndices = resources.Buffers().CreateIndex(fins.m_indices.data(),
                static_cast<std::uint32_t>(fins.m_indices.size()));
            geometry.finIndexCount = static_cast<std::uint32_t>(fins.m_indices.size());
        }
    }
    if (needBlades && (!geometry.bladeBuilt || geometry.bladeDensity != bladeDensity || geometry.bladeWidth != bladeWidth)) {
        geometry.bladeBuilt = true;
        geometry.bladeDensity = bladeDensity;
        geometry.bladeWidth = bladeWidth;
        if (geometry.blades.IsValid()) {
            resources.Release(geometry.blades);
        }
        geometry.blades = {};
        geometry.bladeCount = 0;
        std::vector<renderer::FiberBladeRoot> roots;
        float density = bladeDensity;
        for (int attempt = 0; attempt < 8; ++attempt, density *= 0.5f) {
            if (renderer::BuildFiberBlades(mesh, density, bladeWidth, 1u, roots)) {
                break;
            }
            roots.clear();
        }
        if (!roots.empty()) {
            geometry.blades = resources.Buffers().CreateGpuLocalStructured(roots.data(),
                static_cast<std::uint32_t>(roots.size()), sizeof(renderer::FiberBladeRoot));
            geometry.bladeCount = geometry.blades.IsValid() ? static_cast<std::uint32_t>(roots.size()) : 0;
        }
    }
    return geometry;
}

void FiberPreviewWarning(FiberPreviewShared& fiber, const char* message)
{
    if (fiber.familyWarning == message) {
        return;
    }
    fiber.familyWarning = message;
    FBZZ_LOG_WARN("Fiber material preview: %s; using the compatible built-in family", message);
}

bool ResolveFiberPreviewFamily(renderer::ResourceManager& resources, const GpuData& gpu, FiberMode mode,
    renderer::ResourceHandle<renderer::ShaderTag>& shader, renderer::ResourceHandle<renderer::ShaderTag>& finShader)
{
    auto& owner = Owner(resources);
    const auto* primary = resources.Get(gpu.shader);
    if (!primary || gpu.paramData.size() < primary->GetDescriptor().cbufferSize) {
        FiberPreviewWarning(owner.fiber, "material data has not been rebuilt for the shader layout");
        return false;
    }
    const auto capability = resources.Shaders().GetCapabilities(gpu.shader);
    const bool compatible = (capability.vertex == renderer::ShaderVertexContract::FIBER_SHELL
            && (mode == FiberMode::Shell || mode == FiberMode::Hybrid))
        || (capability.vertex == renderer::ShaderVertexContract::FIBER_FIN && mode == FiberMode::Fin)
        || (capability.vertex == renderer::ShaderVertexContract::FIBER_BLADE && mode == FiberMode::Blade);
    if (!compatible) {
        const bool legacy = capability.vertex == renderer::ShaderVertexContract::UNKNOWN
            && (capability.preview == renderer::ShaderPreviewKind::FIBER_SHELL
                || capability.preview == renderer::ShaderPreviewKind::FIBER_FIN
                || capability.preview == renderer::ShaderPreviewKind::FIBER_BLADE);
        if (!legacy) {
            FiberPreviewWarning(owner.fiber, "component mode does not match the declared project geometry");
        }
        return false;
    }
    const std::string path = asset::AssetDatabase::IsGuidRef(gpu.shaderPath)
        ? asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(gpu.shaderPath))
        : asset::AssetManager::ResolveAssetPath(gpu.shaderPath);
    if (owner.fiber.familyPath != path || owner.fiber.familyPrimary != gpu.shader
        || owner.fiber.familyVersion != resources.Shaders().Version()) {
        owner.fiber.familyPath = path;
        owner.fiber.familyPrimary = gpu.shader;
        owner.fiber.familyShaders = {};
        owner.fiber.familyFinShaders = {};
        owner.fiber.familyValid = false;
        owner.fiber.familyFinValid = false;
        owner.fiber.familyWarning.clear();
        if (!path.ends_with(".hlsl")) {
            owner.fiber.familyVersion = resources.Shaders().Version();
            FiberPreviewWarning(owner.fiber, "project family requires a .hlsl primary shader");
            return false;
        }
        const std::string stem = path.substr(0, path.size() - 5);
        const auto* reference = resources.Get(gpu.shader);
        bool valid = reference && renderer::HasFiberMaterialPrefix(reference->GetDescriptor());
        constexpr const char* suffixes[]{"", "GBuffer", "Velocity", "Shadow", "Selection"};
        const size_t skinCount = capability.vertex == renderer::ShaderVertexContract::FIBER_BLADE ? 1 : 2;
        for (size_t pass = 0; pass < 5; ++pass) {
            for (size_t skin = 0; skin < skinCount; ++skin) {
                const auto handle = resources.Shaders().Load(stem + (skin ? "Skinned" : "") + suffixes[pass] + ".hlsl");
                const auto* native = resources.Get(handle);
                if (!native || resources.Shaders().GetCapabilities(handle).vertex != capability.vertex
                    || !renderer::HasFiberMaterialPrefix(native->GetDescriptor()) || !reference
                    || !renderer::HaveMatchingFiberMaterialLayouts(reference->GetDescriptor(), native->GetDescriptor())) {
                    valid = false;
                }
                owner.fiber.familyShaders[pass * 2 + skin] = handle;
            }
        }
        owner.fiber.familyValid = valid;
        std::error_code error;
        if (valid && capability.vertex == renderer::ShaderVertexContract::FIBER_SHELL
            && std::filesystem::is_regular_file(stem + "Fin.hlsl", error)) {
            bool validFins = true;
            for (size_t pass = 0; pass < 5; ++pass) {
                for (size_t skin = 0; skin < 2; ++skin) {
                    const auto handle = resources.Shaders().Load(stem + "Fin" + (skin ? "Skinned" : "") + suffixes[pass] + ".hlsl");
                    const auto* native = resources.Get(handle);
                    if (!native || resources.Shaders().GetCapabilities(handle).vertex != renderer::ShaderVertexContract::FIBER_FIN
                        || !renderer::HasFiberMaterialPrefix(native->GetDescriptor())
                        || !renderer::HaveMatchingFiberMaterialLayouts(reference->GetDescriptor(), native->GetDescriptor())) {
                        validFins = false;
                    }
                    owner.fiber.familyFinShaders[pass * 2 + skin] = handle;
                }
            }
            owner.fiber.familyFinValid = validFins;
            if (!validFins) {
                owner.fiber.familyFinShaders = {};
            }
        }
        owner.fiber.familyVersion = resources.Shaders().Version();
    }
    if (!owner.fiber.familyValid) {
        FiberPreviewWarning(owner.fiber, "incomplete family, mismatched capability or material layout");
        return false;
    }
    if (mode == FiberMode::Hybrid && !owner.fiber.familyFinValid) {
        FiberPreviewWarning(owner.fiber, "Hybrid requires a Shell primary and a complete matching StemFin static/skinned family");
        return false;
    }
    shader = owner.fiber.familyShaders[0];
    finShader = mode == FiberMode::Hybrid ? owner.fiber.familyFinShaders[0] : shader;
    return shader.IsValid() && finShader.IsValid();
}

bool RenderFiber(renderer::IRenderer& renderer, renderer::ResourceManager& resources, const RenderDesc& desc)
{
    auto& owner = Owner(resources);
    if (!desc.mesh || !desc.material || desc.mesh->isSkinned) {
        return false;
    }
    const renderer::Mesh& mesh = *desc.mesh;
    if (!mesh.vertexBuffer.IsValid() || !mesh.indexBuffer.IsValid()) {
        return false;
    }
    if (!EnsureShared(resources, true) || !EnsureFiberShared(resources)) {
        return false;
    }

    // 本編と同じ値の丸め (範囲外・非有限の除去) を通す。生の params を CB へ写さない。
    asset::FiberMaterialSettings settings = asset::ResolveFiberMaterial(*desc.material);
    const auto mask = desc.material->textures.find(asset::FIBER_MASK_TEXTURE_KEY);
    const std::string maskPath = mask != desc.material->textures.end() ? mask->second : std::string{};
    scene::ResolveFiberMaskTexture(settings, maskPath, resources, owner.fiber.mask);
    resources.Update(owner.fiber.materialCB, &settings, sizeof(settings));
    renderer::ResourceHandle<renderer::ShaderTag> appearanceShader, appearanceFinShader;
    renderer::ResourceHandle<renderer::ConstantBufferTag> appearanceMaterial;
    if (desc.gpu && desc.gpu->shader.IsValid() && desc.gpu->paramData.size() >= sizeof(settings)) {
        if (ResolveFiberPreviewFamily(resources, *desc.gpu, desc.fiberMode, appearanceShader, appearanceFinShader)) {
            auto bytes = desc.gpu->paramData;
            std::memcpy(bytes.data(), &settings, sizeof(settings));
            const auto* buffer = resources.Get(owner.fiber.appearanceCB);
            if (!buffer || buffer->GetSize() < bytes.size()) {
                if (owner.fiber.appearanceCB.IsValid()) {
                    resources.Release(owner.fiber.appearanceCB);
                }
                owner.fiber.appearanceCB = resources.Buffers().CreateConstant(static_cast<uint32_t>(bytes.size()));
                owner.fiber.appearanceBytes.clear();
            }
            if (owner.fiber.appearanceBytes != bytes) {
                resources.Update(owner.fiber.appearanceCB, bytes.data(), static_cast<uint32_t>(bytes.size()));
                owner.fiber.appearanceBytes = std::move(bytes);
            }
            appearanceMaterial = owner.fiber.appearanceCB;
        }
    }

    // 毛先と曲げまで枠へ収める。形状の境界だけで寄ると長い草の先が切れる。
    const math::Vector3 center = BoundsCenter(mesh);
    const float radius = std::max(0.0001f, BoundsRadius(mesh, center) + settings.m_length + settings.m_maxBend);
    const FrameState frameState = UploadFrame(resources, desc.orbit, center, radius);
    UploadIdentityObjectCB(resources);
    UploadRig(resources, desc.rig, frameState);

    renderer.SetRenderTarget(desc.target, resources);
    if (desc.clear) {
        renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
        renderer.ClearDepth();
    }

    // 土台。本編では MeshRenderer の材質が描くが .mat 単体には無いので、根元色を暗くした単色で塞ぐ。
    const math::Vector4 rootColor = settings.m_rootColor;
    DrawNeutralMesh(renderer, resources, mesh, { rootColor.x * 0.7f, rootColor.y * 0.7f, rootColor.z * 0.7f, 1.0f });
    UploadIdentityObjectCB(resources);

    renderer::FiberFrameCB frame;
    frame.m_time = std::isfinite(desc.time) ? desc.time : 0.0f;
    const float wind = std::isfinite(desc.fiberWind) ? std::clamp(desc.fiberWind, 0.0f, 50.0f) : 0.0f;
    frame.m_wind = { wind, 0.0f, 0.0f };
    // 一定の風だけでは静止画と区別が付かないため、風速に比例した突風を足す。
    frame.m_turbulence = wind * 0.5f;
    frame.m_pulseFrequency = wind > 0.0f ? 0.8f : 0.0f;
    frame.m_shellCount = static_cast<float>(std::clamp(desc.fiberShellCount, 1, 64));
    frame.m_hybrid = desc.fiberMode == FiberMode::Hybrid ? 1.0f : 0.0f;
    resources.Update(owner.fiber.frameCB, &frame, sizeof(frame));

    const bool drawFins = desc.fiberMode == FiberMode::Fin || desc.fiberMode == FiberMode::Hybrid;
    const bool drawShells = desc.fiberMode == FiberMode::Shell || desc.fiberMode == FiberMode::Hybrid;
    const bool drawBlades = desc.fiberMode == FiberMode::Blade;
    auto& geometry = FiberGeometryFor(resources, mesh, drawFins, drawBlades,
        std::max(desc.fiberBladeDensity, 1.0f), std::max(desc.fiberBladeWidth, 0.001f));

    renderer::DrawCall call;
    call.pipelineState = owner.shared.solidPso;
    call.constantBuffers[renderer::cb::CAMERA]  = owner.shared.frameCB;
    call.constantBuffers[renderer::cb::OBJECT]  = owner.shared.objectCB;
    call.constantBuffers[renderer::cb::MATERIAL]  = appearanceMaterial.IsValid() ? appearanceMaterial : owner.fiber.materialCB;
    call.constantBuffers[renderer::cb::LIGHT]  = owner.shared.lightCB;
    call.constantBuffers[renderer::cb::SHADOW]  = owner.shared.shadowCB;
    call.constantBuffers[renderer::cb::FIBER_FRAME]  = owner.fiber.frameCB;
    call.constantBuffers[renderer::cb::CLUSTER]  = owner.shared.clusterCB;
    call.constantBuffers[renderer::cb::FIBER_CONTACT] = owner.fiber.contactCB;
    call.constantBuffers[renderer::cb::PUNCTUAL_SHADOW] = owner.shared.punctualShadowCB;
    call.vsBuffers[renderer::VertexBufferIndex(renderer::vsSlot::BUFFER1)] = owner.fiber.emptyFlow;
    // t26 は Texture3D 宣言。2D の既定で埋まらないよう常に本物のアトラスを差す。
    call.textures[renderer::srv::VELOCITY_FIELD] = asset::VelocityFieldAtlas::Texture(resources);

    bool drew = false;
    if (drawFins && geometry.finIndexCount > 0) {
        call.shader = appearanceFinShader.IsValid() ? appearanceFinShader : resources.Shaders().Load(kFiberFinShader);
        call.vertexBuffer = geometry.finVertices;
        call.indexBuffer = geometry.finIndices;
        call.indexCount = geometry.finIndexCount;
        if (call.shader.IsValid()) {
            renderer.Submit(call, resources);
            drew = true;
        }
    }
    if (drawShells) {
        call.shader = appearanceShader.IsValid() ? appearanceShader : resources.Shaders().Load(kFiberShellShader);
        call.vertexBuffer = mesh.vertexBuffer;
        call.indexBuffer = mesh.indexBuffer;
        call.indexCount = mesh.indexCount;
        call.instanceCount = static_cast<std::uint32_t>(frame.m_shellCount);
        if (call.shader.IsValid()) {
            renderer.Submit(call, resources);
            drew = true;
        }
    }
    if (drawBlades && geometry.bladeCount > 0) {
        call.shader = appearanceShader.IsValid() ? appearanceShader : resources.Shaders().Load(kFiberBladeShader);
        call.vertexBuffer = {};
        call.indexBuffer = {};
        call.indexCount = 0;
        call.instanceCount = 1;
        call.vsBuffers[renderer::VertexBufferIndex(renderer::vsSlot::BUFFER0)] = geometry.blades;
        call.vertexCount = geometry.bladeCount * renderer::FIBER_BLADE_VERTICES;
        if (call.shader.IsValid()) {
            renderer.Submit(call, resources);
            drew = true;
        }
    }

    renderer.SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>{}, resources);
    return drew;
}

} // namespace


Flavor DetectFlavor(const asset::MaterialAssetAuthoring& material)
{
    using renderer::ShaderPreviewKind;
    const auto preview = asset::ResolveShaderCapabilities(material.shaderPath).preview;
    // render_path より頂点入力の宣言を優先し、メッシュ残像や GPU 粒子をリボン頂点で描かない。
    if (preview == ShaderPreviewKind::MESH_TRAIL || preview == ShaderPreviewKind::GPU_PARTICLE) {
        return Flavor::Unsupported;
    }

    // 専用の render_path は材質が選んだ入力であり、標準メッシュ用の球へ流さない。
    switch (material.renderPath) {
    case asset::RenderPath::UI:
        return Flavor::Ui;
    case asset::RenderPath::Particle:
        return Flavor::Particle;
    case asset::RenderPath::Trail:
        return Flavor::Trail;
    case asset::RenderPath::Decal:
        return Flavor::Decal;
    case asset::RenderPath::PostProcess:
        return Flavor::PostProcess;
    default:
        break;
    }
    switch (preview) {
    case ShaderPreviewKind::SURFACE:
        return Flavor::Surface;
    case ShaderPreviewKind::SKINNED:
        return Flavor::Skinned;
    case ShaderPreviewKind::WATER:
        return Flavor::Water;
    case ShaderPreviewKind::TERRAIN:
        return Flavor::Terrain;
    case ShaderPreviewKind::UI:
        return Flavor::Ui;
    case ShaderPreviewKind::PARTICLE:
        return Flavor::Particle;
    case ShaderPreviewKind::TRAIL:
        return Flavor::Trail;
    case ShaderPreviewKind::DECAL:
        return Flavor::Decal;
    case ShaderPreviewKind::POST_PROCESS:
        return Flavor::PostProcess;
    case ShaderPreviewKind::FIBER_SHELL:
    case ShaderPreviewKind::FIBER_FIN:
    case ShaderPreviewKind::FIBER_BLADE:
        return Flavor::Fiber;
    default:
        return Flavor::Unsupported;
    }
}

const char* UnsupportedBadge(const asset::MaterialAssetAuthoring& material)
{
    using renderer::ShaderPreviewKind;
    const auto preview = asset::ResolveShaderCapabilities(material.shaderPath).preview;
    if (preview == ShaderPreviewKind::MESH_TRAIL) {
        return "TRAIL";
    }
    if (preview == ShaderPreviewKind::GPU_PARTICLE) {
        return "PARTICLE";
    }
    switch (material.renderPath) {
    case asset::RenderPath::Particle:
        return "PARTICLE";
    case asset::RenderPath::Trail:
        return "TRAIL";
    case asset::RenderPath::UI:
        return "UI";
    case asset::RenderPath::Decal:
        return "DECAL";
    case asset::RenderPath::PostProcess:
        return "POST";
    default:
        break;
    }
    switch (preview) {
    case ShaderPreviewKind::DECAL:
        return "DECAL";
    case ShaderPreviewKind::TRAIL:
        return "TRAIL";
    case ShaderPreviewKind::PARTICLE:
        return "PARTICLE";
    case ShaderPreviewKind::UI:
        return "UI";
    case ShaderPreviewKind::POST_PROCESS:
        return "POST";
    default:
        return "FX";
    }
}

math::Vector4 SwatchColor(const asset::MaterialAssetAuthoring& material)
{
    static constexpr const char* kPriority[] = {
        "base_color", "baseColor", "albedo", "coreColor", "tint", "color",
        "startColor", "mainColor", "emissiveColor", "edgeColor",
    };
    const std::vector<float>* found = nullptr;
    for (const char* name : kPriority) {
        if (auto it = material.params.find(name); it != material.params.end() && it->second.size() >= 3) {
            found = &it->second;
            break;
        }
    }
    if (!found) {
        // 名前が独自でも «...Color» は色として扱える。params は unordered なので、
        // 名前の小さい方に決めておかないと起動のたびに色が変わる。
        const std::string* pick = nullptr;
        for (const auto& [name, values] : material.params) {
            if (values.size() < 3) {
                continue;
            }
            if (!name.ends_with("Color") && !name.ends_with("color")) {
                continue;
            }
            if (pick == nullptr || name < *pick) {
                pick = &name;
                found = &values;
            }
        }
    }
    if (!found) {
        return { 0.55f, 0.58f, 0.66f, 1.0f };
    }

    const float peak = (std::max)({ (*found)[0], (*found)[1], (*found)[2], 1.0f });
    return { (*found)[0] / peak, (*found)[1] / peak, (*found)[2] / peak, 1.0f };
}

math::Vector4 AlbedoColor(const asset::MaterialAssetAuthoring& material)
{
    const auto find = [&material]() -> const std::vector<float>* {
        for (const char* name : { "base_color", "baseColor", "albedo" }) {
            if (auto it = material.params.find(name); it != material.params.end() && it->second.size() >= 3) {
                return &it->second;
            }
        }
        return nullptr;
    };
    if (const std::vector<float>* values = find()) {
        const float alpha = values->size() >= 4 ? (*values)[3] : 1.0f;
        return { (*values)[0], (*values)[1], (*values)[2], alpha };
    }
    return { 0.20f, 0.70f, 0.80f, 1.0f };
}

std::string RepresentativeTexturePath(const asset::MaterialAssetAuthoring& material)
{
    static constexpr const char* kPriority[] = {
        "albedo", "base_color", "diffuse", "layer0_diffuse", "foamTex"
    };
    for (const char* slot : kPriority) {
        if (auto it = material.textures.find(slot); it != material.textures.end() && !it->second.empty()) {
            return it->second;
        }
    }
    for (const auto& [slot, path] : material.textures) {
        if (!path.empty()) {
            return path;
        }
    }
    return {};
}

std::string TextureLoadPath(const std::string& path, std::string_view projectRoot)
{
    const std::string normalized = util::path_util::NormalizePathSeparators(path);
    if (normalized.starts_with("guid:")) {
        return asset::AssetManager::ResolveAssetPath(normalized);
    }
    const std::string root = util::path_util::NormalizePathSeparators(std::string(projectRoot));
    // .mat 内のテクスチャ参照は Assets/ 相対で保存される。
    if (normalized.starts_with("Assets/") && !root.empty()) {
        return root + "/" + normalized;
    }
    return normalized;
}

/// @brief 列挙子と表示名の表から表示名を引く。表に無ければ fallback を返す。
/// @tparam E 列挙型。
/// @tparam N 表の行数。
/// @param[in] table 列挙子と表示名の対応表。
/// @param[in] value 引く列挙子。
/// @param[in] fallback 表に無いときの表示名。
/// @return 表示名。
template <typename E, std::size_t N>
const char* LookupLabel(const std::pair<E, const char*> (&table)[N], E value, const char* fallback)
{
    for (const auto& [key, label] : table) {
        if (key == value) {
            return label;
        }
    }
    return fallback;
}

const char* ShapeLabel(Shape shape)
{
    static constexpr std::pair<Shape, const char*> TABLE[] = {
        { Shape::Cube, "Cube" },
        { Shape::Plane, "Plane" },
        { Shape::Quad, "Quad" },
        { Shape::Cylinder, "Cylinder" },
        { Shape::Cone, "Cone" },
        { Shape::Torus, "Torus" },
        { Shape::Capsule, "Capsule" },
        { Shape::Sphere, "Sphere" },
    };
    return LookupLabel(TABLE, shape, "Sphere");
}

const char* FiberModeLabel(FiberMode mode)
{
    static constexpr std::pair<FiberMode, const char*> TABLE[] = {
        { FiberMode::Fin, "Fin" },
        { FiberMode::Hybrid, "Hybrid" },
        { FiberMode::Blade, "Blade" },
        { FiberMode::Shell, "Shell" },
    };
    return LookupLabel(TABLE, mode, "Shell");
}

FiberMode DefaultFiberMode(const asset::MaterialAssetAuthoring& material)
{
    switch (asset::ResolveShaderCapabilities(material.shaderPath).preview) {
    case renderer::ShaderPreviewKind::FIBER_FIN:
        return FiberMode::Fin;
    case renderer::ShaderPreviewKind::FIBER_BLADE:
        return FiberMode::Blade;
    default:
        return FiberMode::Shell;
    }
}

Shape ThumbnailShape(const asset::MaterialAssetAuthoring& material, Flavor flavor)
{
    if (flavor == Flavor::Water || flavor == Flavor::Terrain) {
        return Shape::Plane;
    }
    // 草は地面に生える前提 (worldMapping で根元の分布が XZ)。球では «苔むした玉» になり何の素材か読めない。
    if (flavor == Flavor::Fiber && asset::ResolveFiberMaterial(material).m_planarShading >= 0.5f) {
        return Shape::Plane;
    }
    return Shape::Sphere;
}

const char* ChannelLabel(Channel channel)
{
    static constexpr std::pair<Channel, const char*> TABLE[] = {
        { Channel::Albedo, "Albedo" },
        { Channel::Normal, "Normal" },
        { Channel::Roughness, "Roughness" },
        { Channel::Metallic, "Metallic" },
        { Channel::Occlusion, "Occlusion" },
        { Channel::Emissive, "Emissive" },
        { Channel::Uv, "UV Checker" },
        { Channel::HeightMap, "Height Map" },
        { Channel::Wireframe, "Wireframe" },
        { Channel::Shaded, "Shaded" },
    };
    return LookupLabel(TABLE, channel, "Shaded");
}

const char* LightPresetLabel(LightPreset preset)
{
    static constexpr std::pair<LightPreset, const char*> TABLE[] = {
        { LightPreset::Outdoor, "Outdoor" },
        { LightPreset::Night, "Night" },
        { LightPreset::Flat, "Flat" },
        { LightPreset::Studio, "Studio" },
    };
    return LookupLabel(TABLE, preset, "Studio");
}

bool ChannelSupported(Flavor flavor, Channel channel)
{
    if (channel == Channel::Shaded) {
        return true;
    }
    // Fiber は専用シェーダーで繊維を重ねるため、差し替えチャンネル (MaterialChannel.hlsl) の前提が無い。
    if (flavor == Flavor::Unsupported || flavor == Flavor::Fiber) {
        return false;
    }
    // Wireframe は材質自身のシェーダーのまま RasterizerMode だけ差し替える経路なので、
    // 3D メッシュを焼く Flavor にしか効かない (矩形・ビルボード・リボン・全画面は対象外)。
    if (channel == Channel::Wireframe) {
        return !UsesOwnGeometry(flavor);
    }
    // Terrain / Water / UI / エフェクト系はテクスチャスロットの意味が標準と違い、
    // MaterialChannel.hlsl の t0-t4 の前提が成立しない。
    return flavor == Flavor::Surface || flavor == Flavor::Skinned;
}

bool UsesOwnGeometry(Flavor flavor)
{
    switch (flavor) {
    case Flavor::Ui:
    case Flavor::Particle:
    case Flavor::Trail:
    case Flavor::Decal:
    case Flavor::PostProcess:
        return true;
    default:
        return false;
    }
}

renderer::Mesh* ShapeMesh(renderer::ResourceManager& resources, Shape shape, Flavor flavor)
{
    switch (flavor) {
    case Flavor::Skinned:
        return SkinnedCopy(resources, shape);
    // Terrain / Water は «地面» と «水面» なので形状指定を無視して平面へ焼く。
    case Flavor::Water:
        return WaterGrid(resources, 64);
    case Flavor::Terrain:
        return GridMesh(resources, 32);
    case Flavor::Unsupported:
        return nullptr;
    // 矩形・ビルボード・リボン・全画面は Render が自前で持つ。
    default:
        return UsesOwnGeometry(flavor) ? nullptr : PrimitiveFor(resources, shape);
    }
}

bool BuildGpuData(GpuData& gpu,
                  asset::MaterialAssetAuthoring material,
                  renderer::ResourceManager& resources,
                  std::string_view projectRoot)
{
    asset::MaterialAssetAuthoring fallbackAsset;
    const asset::MaterialAssetAuthoring* renderAsset = &material;
    if (material.shaderPath.empty()) {
        fallbackAsset = material;
        if (material.renderPath == asset::RenderPath::Particle) {
            fallbackAsset.shaderPath = PARTICLE_PREVIEW_SHADER;
        } else {
            fallbackAsset.shaderPath = kFallbackShader;
            fallbackAsset.params["albedo"] = {1.0f, 0.0f, 1.0f, 1.0f};
        }
        renderAsset = &fallbackAsset;
    }

    if (DetectFlavor(*renderAsset) == Flavor::Water
        && !asset::ResolveShaderCapabilities(renderAsset->shaderPath).SupportsWaterGeometry()) {
        // 共通水面シェーダーに互換性のない材質レイアウトを渡さないよう、組み込み定義で b2 とテクスチャ束縛を作り直す。
        fallbackAsset = *renderAsset;
        fallbackAsset.shaderPath = "Assets/Shaders/Water/Water.hlsl";
        renderAsset = &fallbackAsset;
    }

    const std::string shaderPath = renderAsset->shaderPath;
    if (shaderPath != gpu.shaderPath) {
        gpu.shaderPath = shaderPath;
        gpu.shader = {};
        if (gpu.materialCB.IsValid()) {
            resources.Release(gpu.materialCB);
            gpu.materialCB = {};
        }
        gpu.textures.clear();
        gpu.paramData.clear();
    }

    if (!gpu.shader.IsValid()) {
        gpu.shader = resources.Shaders().Load(gpu.shaderPath);
    }
    auto* shader = resources.Get(gpu.shader);
    if (!shader) {
        return false;
    }

    const renderer::ShaderDescriptor descriptor = shader->GetDescriptor();
    const Flavor flavor = DetectFlavor(*renderAsset);
    if (flavor == Flavor::Unsupported) {
        return false;
    }

    // b2 をエンジンが所有するシェーダーは «MaterialConstants» という名前の cbuffer を
    // 持たないため、リフレクションが空で返る。これは «壊れている» ではないので通す。
    // (Terrain は b1 の TerrainObjectCB、Trail は b2 の TrailConstants が正本)
    const bool engineOwnsMaterialCB = flavor == Flavor::Terrain || flavor == Flavor::Trail
        || flavor == Flavor::Water || flavor == Flavor::Particle;
    if (!descriptor.IsValid() && !engineOwnsMaterialCB) {
        return false;
    }

    gpu.textures.assign(16, {});
    for (const auto& binding : descriptor.textures) {
        if (binding.slot >= gpu.textures.size()) {
            continue;
        }
        const std::string path = FindTexturePath(*renderAsset, binding);
        if (path.empty()) {
            continue;
        }
        const std::string loadPath = TextureLoadPath(path, projectRoot);
        asset::TextureImportSettings settings;
        const bool flipGreen = asset::GetCachedTextureImportSettings(loadPath, settings)
            && settings.flipGreen;
        gpu.textures[binding.slot] = resources.Textures().Load(loadPath, flipGreen);
    }
    gpu.parallaxDepthOffset = UINT32_MAX;
    if (!descriptor.IsValid()) {
        // cbuffer のリフレクションが無い分、標準スロット名だけは名前で解決しておく。
        // 素材が 1 枚も付かないと «何の絵か» が消えてしまう。
        for (std::uint32_t slot = 0; slot < 5; ++slot) {
            if (gpu.textures[slot].IsValid()) {
                continue;
            }
            auto it = renderAsset->textures.find(kSlotNames[slot]);
            if (it != renderAsset->textures.end() && !it->second.empty()) {
                const std::string loadPath = TextureLoadPath(it->second, projectRoot);
                asset::TextureImportSettings settings;
                const bool flipGreen = asset::GetCachedTextureImportSettings(loadPath, settings)
                    && settings.flipGreen;
                gpu.textures[slot] = resources.Textures().Load(loadPath, flipGreen);
            }
        }
    }
    // 地形の層テクスチャは BuildTerrainCB が bindless 添字として層配列へ詰める。枠へは差さない。

    if (!descriptor.IsValid()) {
        if (gpu.materialCB.IsValid()) {
            resources.Release(gpu.materialCB);
        }
        gpu.materialCB = {};
        gpu.paramData.clear();
        return true;
    }

    gpu.paramData.assign(descriptor.cbufferSize, 0u);
    InitDefaultParams(descriptor, gpu.paramData);
    ApplyAssetParams(*renderAsset, descriptor, gpu.paramData);
    const auto* parallax = descriptor.FindVar("parallaxDepth");
    if (parallax && parallax->IsWritable() && parallax->varType == renderer::ShaderVarType::Float
        && parallax->varClass == renderer::ShaderVarClass::Scalar && parallax->elements == 0
        && parallax->offset + sizeof(float) <= gpu.paramData.size()) {
        gpu.parallaxDepthOffset = parallax->offset;
    }

    std::uint32_t mask = 0;
    for (const auto& binding : descriptor.textures) {
        if (binding.slot >= gpu.textures.size()) {
            continue;
        }
        if (binding.slot < 8 && gpu.textures[binding.slot].IsValid()) {
            mask |= 1u << binding.slot;
        }
        if (binding.constantOffset == UINT32_MAX ||
            binding.constantOffset + sizeof(std::uint32_t) > gpu.paramData.size()) {
            continue;
        }
        const auto* texture = resources.Get(gpu.textures[binding.slot]);
        const std::uint32_t index = texture ? texture->GetBindlessIndex() : renderer::INVALID_BINDLESS_INDEX;
        std::memcpy(gpu.paramData.data() + binding.constantOffset, &index, sizeof(index));
    }
    if (descriptor.textureMaskOffset != UINT32_MAX &&
        descriptor.textureMaskOffset + sizeof(std::uint32_t) <= gpu.paramData.size()) {
        std::memcpy(gpu.paramData.data() + descriptor.textureMaskOffset, &mask, sizeof(mask));
    }

    if (!gpu.materialCB.IsValid()) {
        gpu.materialCB = resources.Buffers().CreateConstant(descriptor.cbufferSize);
    }
    if (!gpu.materialCB.IsValid()) {
        return false;
    }
    resources.Update(gpu.materialCB, gpu.paramData.data(), gpu.paramData.size());
    return true;
}

void ResetGpuData(GpuData& gpu, renderer::ResourceManager* resources)
{
    gpu.shaderPath.clear();
    gpu.shader = {};
    if (resources && gpu.materialCB.IsValid()) {
        resources->Release(gpu.materialCB);
    }
    gpu.materialCB = {};
    gpu.textures.clear();
    gpu.paramData.clear();
    gpu.parallaxDepthOffset = UINT32_MAX;
}

bool Render(renderer::IRenderer& renderer, renderer::ResourceManager& resources, const RenderDesc& desc)
{
    auto& owner = Owner(resources);
    if (!desc.target.IsValid()) {
        return false;
    }
    // 自前の形を持つ経路は先に分岐させる。ここから下はメッシュ 1 枚の描画に閉じる。
    switch (desc.flavor) {
    case Flavor::Ui:
        return RenderUi(renderer, resources, desc);
    case Flavor::Particle:
        return RenderParticle(renderer, resources, desc);
    case Flavor::Trail:
        return RenderTrail(renderer, resources, desc);
    case Flavor::Decal:
        return RenderDecal(renderer, resources, desc);
    case Flavor::PostProcess:
        return RenderPostProcess(renderer, resources, desc);
    case Flavor::Fiber:
        return RenderFiber(renderer, resources, desc);
    case Flavor::Unsupported:
        return false;
    default:
        break;
    }
    if (!desc.mesh) {
        return false;
    }
    const renderer::Mesh& mesh = *desc.mesh;
    if (!mesh.vertexBuffer.IsValid() || !mesh.indexBuffer.IsValid()) {
        return false;
    }

    const bool useMaterial = desc.gpu && desc.gpu->shader.IsValid();
    if (!EnsureShared(resources, !useMaterial || desc.flavor == Flavor::Water)) {
        return false;
    }

    const bool useChannel = useMaterial && desc.channel != Channel::Shaded &&
                            desc.channel != Channel::Wireframe &&
                            ChannelSupported(desc.flavor, desc.channel);
    if (useChannel && !owner.shared.channelShader.IsValid()) {
        owner.shared.channelShader = resources.Shaders().Load(kChannelShader);
    }
    const bool channelReady = useChannel && owner.shared.channelShader.IsValid();

    const bool wireframe = desc.channel == Channel::Wireframe &&
                           ChannelSupported(desc.flavor, Channel::Wireframe);
    if (wireframe && !owner.shared.wireframePso.IsValid()) {
        owner.shared.wireframePso = resources.Pipelines().Create({
            renderer::RasterizerMode::WIREFRAME,
            renderer::BlendMode::OPAQUE_BLEND,
            renderer::DepthMode::DEPTH_ON });
    }

    const math::Vector3 center = (desc.overrideRadius >= 0.0f) ? desc.overrideCenter : BoundsCenter(mesh);
    const float radius = std::max(0.0001f,
        (desc.overrideRadius >= 0.0f) ? desc.overrideRadius : BoundsRadius(mesh, center));
    Orbit orbit = desc.orbit;
    if (desc.flavor == Flavor::Water) {
        orbit.distance *= 0.72f;
    }
    const FrameState frameState = UploadFrame(resources, orbit, center, radius);
    const renderer::PerFrameCB& frameData = frameState.frame;

    // b1: Flavor ごとに別の ObjectCB を差す
    renderer::ResourceHandle<renderer::ConstantBufferTag> objectCBForDraw = owner.shared.objectCB;
    if (desc.flavor == Flavor::Terrain && !channelReady) {
        if (!owner.shared.terrainCB.IsValid()) {
            owner.shared.terrainCB = resources.Buffers().CreateConstant(sizeof(renderer::TerrainObjectCB));
        }
        if (!owner.shared.terrainCB.IsValid()) {
            return false;
        }
        renderer::TerrainObjectCB terrainData{};
        if (!BuildTerrainCB(resources, desc.material.get(), frameData.viewProjection, terrainData)) {
            return false;
        }
        resources.Update(owner.shared.terrainCB, &terrainData, sizeof(terrainData));
        objectCBForDraw = owner.shared.terrainCB;
    } else if (desc.flavor == Flavor::Water && !channelReady) {
        if (!owner.shared.waterCB.IsValid()) {
            owner.shared.waterCB = resources.Buffers().CreateConstant(sizeof(renderer::WaterCB));
        }
        if (!owner.shared.waterCB.IsValid()) {
            return false;
        }
        const renderer::WaterCB waterData = BuildWaterCB(desc.material.get(), frameData.viewProjection, desc.time,
                                               renderer::GetWaterDetailNoise(resources));
        resources.Update(owner.shared.waterCB, &waterData, sizeof(waterData));
        objectCBForDraw = owner.shared.waterCB;
    } else {
        UploadObjectCB(resources, desc.world);
    }

    if (desc.flavor == Flavor::Skinned) {
        if (!owner.shared.skinningCB.IsValid()) {
            owner.shared.skinningCB = resources.Buffers().CreateConstant(sizeof(SkinningCB));
        }
        if (!owner.shared.skinningCB.IsValid()) {
            return false;
        }
        SkinningCB skinningData{};
        for (auto& bone : skinningData.boneMatrices) {
            bone = math::Matrix4::Identity();
        }
        resources.Update(owner.shared.skinningCB, &skinningData, sizeof(skinningData));
    }

    // b2: 材質 / チャンネル / 単色フォールバック
    renderer::ResourceHandle<renderer::ConstantBufferTag> materialCBForDraw;
    if (channelReady) {
        if (!owner.shared.channelCB.IsValid()) {
            owner.shared.channelCB = resources.Buffers().CreateConstant(sizeof(ChannelCB));
        }
        if (!owner.shared.channelCB.IsValid()) {
            return false;
        }
        const ChannelCB channelData = BuildChannelCB(desc.material.get(), desc.gpu, desc.channel, desc.showParallax);
        resources.Update(owner.shared.channelCB, &channelData, sizeof(channelData));
        materialCBForDraw = owner.shared.channelCB;
    } else if (useMaterial) {
        materialCBForDraw = desc.gpu->materialCB;
        if (!desc.showParallax && desc.gpu->parallaxDepthOffset != UINT32_MAX) {
            // キャッシュ済みの材質と後続のサムネイルで設定済みの深度が維持されるよう、専用バッファへ転送する。
            auto bytes = desc.gpu->paramData;
            const float disabled = 0.0f;
            std::memcpy(bytes.data() + desc.gpu->parallaxDepthOffset, &disabled, sizeof(disabled));
            const auto* buffer = resources.Get(owner.shared.parallaxOffCB);
            if (!buffer || buffer->GetSize() < bytes.size()) {
                if (buffer) {
                    resources.Release(owner.shared.parallaxOffCB);
                }
                owner.shared.parallaxOffCB = resources.Buffers().CreateConstant(static_cast<std::uint32_t>(bytes.size()));
            }
            if (!owner.shared.parallaxOffCB.IsValid()) {
                return false;
            }
            resources.Update(owner.shared.parallaxOffCB, bytes.data(), bytes.size());
            materialCBForDraw = owner.shared.parallaxOffCB;
        }
    } else {
        FallbackMaterialCB fallbackData{};
        fallbackData.albedo = { std::clamp(desc.fallbackColor.x, 0.0f, 1.0f),
                                std::clamp(desc.fallbackColor.y, 0.0f, 1.0f),
                                std::clamp(desc.fallbackColor.z, 0.0f, 1.0f),
                                std::clamp(desc.fallbackColor.w, 0.0f, 1.0f) };
        fallbackData.textureMask = desc.fallbackTexture.IsValid() ? 1u : 0u;
        resources.Update(owner.shared.fallbackMaterialCB, &fallbackData, sizeof(fallbackData));
        materialCBForDraw = owner.shared.fallbackMaterialCB;
    }

    UploadRig(resources, desc.rig, frameState);

    if (desc.flavor == Flavor::Water && !channelReady) {
        // 水面は不透明な床の色と逆 Z 深度を読む。白い 1×1 テクスチャでは近クリップ面の深度になる。
        if (!EnsureSceneRT(resources)) {
            return false;
        }
        renderer.SetRenderTarget(owner.shared.sceneRT, resources);
        renderer.Clear({0.025f, 0.055f, 0.08f, 1.0f});
        renderer.ClearDepth();
        auto* floor = GridMesh(resources, 8);
        if (!floor) {
            return false;
        }
        UploadObjectCB(resources, math::Matrix4::Translate({0.0f, -3.0f, 0.0f})
            * math::Matrix4::Scale({WATER_PREVIEW_EXTENT, 1.0f, WATER_PREVIEW_EXTENT}));
        DrawNeutralMesh(renderer, resources, *floor, {0.42f, 0.37f, 0.25f, 1.0f});
    }

    renderer.SetRenderTarget(desc.target, resources);
    if (desc.clear) {
        renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
        renderer.ClearDepth();
    }

    renderer::DrawCall drawCall;
    drawCall.vertexBuffer = mesh.vertexBuffer;
    drawCall.indexBuffer  = mesh.indexBuffer;
    drawCall.indexCount   = mesh.indexCount;
    drawCall.vertexCount  = mesh.vertexCount;
    drawCall.shader = channelReady ? owner.shared.channelShader
                    : useMaterial  ? desc.gpu->shader
                                   : owner.shared.fallbackShader;
    drawCall.pipelineState = (wireframe && owner.shared.wireframePso.IsValid())
        ? owner.shared.wireframePso : owner.shared.solidPso;
    drawCall.constantBuffers[renderer::cb::CAMERA]  = owner.shared.frameCB;
    drawCall.constantBuffers[renderer::cb::OBJECT]  = channelReady ? owner.shared.objectCB : objectCBForDraw;
    drawCall.constantBuffers[renderer::cb::MATERIAL]  = materialCBForDraw;
    drawCall.constantBuffers[renderer::cb::LIGHT]  = owner.shared.lightCB;
    drawCall.constantBuffers[renderer::cb::SHADOW]  = owner.shared.shadowCB;
    drawCall.constantBuffers[renderer::cb::ADVANCED_GRAPHICS]  = owner.shared.advancedCB;
    drawCall.constantBuffers[renderer::cb::CLUSTER]  = owner.shared.clusterCB;
    drawCall.constantBuffers[renderer::cb::PUNCTUAL_SHADOW] = owner.shared.punctualShadowCB;
    if (desc.flavor == Flavor::Skinned && !channelReady) {
        drawCall.constantBuffers[renderer::cb::SKINNING] = owner.shared.skinningCB;
    }

    if (useMaterial) {
        const std::size_t count = std::min(drawCall.textures.size(), desc.gpu->textures.size());
        for (std::size_t i = 0; i < count; ++i) {
            drawCall.textures[i] = desc.gpu->textures[i];
        }
        if ((desc.flavor == Flavor::Terrain || desc.flavor == Flavor::Water) &&
            !channelReady && EnsureDefaultTextures(resources)) {
            for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(drawCall.textures.size()); ++i) {
                if (drawCall.textures[i].IsValid()) {
                    continue;
                }
                drawCall.textures[i] = DefaultTextureForSlot(owner.shared, desc.flavor, i);
            }
        }
        // t4 は Water ではさざ波タイル。白や黒で埋めると勾配が一様な傾きへ復号され、
        // プレビューの水面だけ «斜めに倒れた鏡» になるため上書きする。
        if (desc.flavor == Flavor::Water && !channelReady) {
            drawCall.textures[renderer::srv::WATER_SCENE_DEPTH] = resources.RenderTargets().GetDepthTexture(owner.shared.sceneRT);
            drawCall.textures[renderer::srv::WATER_SCENE_COLOR] = resources.RenderTargets().GetColorTexture(owner.shared.sceneRT);
            const auto& detailNoise = renderer::GetWaterDetailNoise(resources);
            if (detailNoise.texture.IsValid()) {
                drawCall.textures[renderer::srv::WATER_DETAIL_NOISE] = detailNoise.texture;
            }
            // t26 は Water では速度場アトラス (Texture3D)。上の穴埋めが 2D の既定を
            // 差すと宣言と次元が食い違うので、本物のアトラスで上書きする。
            drawCall.textures[renderer::srv::VELOCITY_FIELD] = asset::VelocityFieldAtlas::Texture(resources);
        }
    } else {
        drawCall.textures[renderer::srv::ALBEDO] = desc.fallbackTexture;
    }

    renderer.Submit(drawCall, resources);
    // ImGui 描画の途中で一時 RT へ切り替えているため、必ずバックバッファへ戻す。
    renderer.SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>{}, resources);
    return true;
}

} // namespace fbzz::editor::matpreview
