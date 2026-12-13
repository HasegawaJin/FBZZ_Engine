/// @file    SceneGeometryPassHelpers.cpp
/// @brief   ジオメトリパス共有ヘルパー関数。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "SceneGeometryPasses.hpp"
#include <vector>
#include <Engine/Asset/VFX/Particles/ParticleColorSpace.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include <Graphics/Frame/Visibility/RenderVisibility.hpp>
#include "Engine/Asset/AssetManager.hpp"
#include "Engine/Asset/Material/MaterialAsset.hpp"
#include "Engine/Asset/Material/MaterialParamBinding.hpp"
#include "Engine/Asset/Streaming/StreamedTextureResolver.hpp"
#include "Engine/Asset/Texture/TexDescSerializer.hpp"
#include "Engine/Asset/Texture/TextureAsset.hpp"
#include <Core/Logger/Logger.hpp>
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/Components/Animation/AnimatorComponent.hpp"
#include "Engine/Scene/Components/Geometry/MaterialComponent.hpp"
#include "Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp"
#include "Engine/Scene/Components/Environment/WeatherComponent.hpp"
#include <Engine/Scene/Rendering/CameraCullingSettings.hpp>
#include "Graphics/RHI/Materials/Material.hpp"
#include "Graphics/RHI/Shaders/IShader.hpp"
#include "Graphics/RHI/Resources/Textures/ITexture.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include "Graphics/RHI/State/RenderState.hpp"
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::scene {

namespace {

/// @note 束縛の規則そのものは `Engine/Asset/Material/MaterialParamBinding.hpp` が持つ。UI のように「同じ .mat 形式を、違う頂点入力とパスで描く」側が増えると、無名名前空間に置いた実装は写経するしかなくなり写した先だけが追従しなくなるため、規則は 1 箇所に置く。
using asset::ApplyMaterialAssetParams;
using asset::ApplyMaterialParamOverrides;
using asset::FindMaterialParam;
using asset::InitDefaultMaterialParams;
constexpr auto& kTextureSlotNames = asset::kMaterialTextureSlotNames;

/// @note 上限付きのバイト容量をスレッドごとに再利用し、入れ子の呼び出しは別のバッファで外側のスナップショットを保持する。
constexpr size_t MATERIAL_PARAMETER_SCRATCH_MAX_CAPACITY = 4096;
struct MaterialParameterScratchStorage {
    std::vector<uint8_t> bytes;
    bool borrowed = false;
};
MaterialParameterScratchStorage& MaterialParameterScratch()
{
    thread_local MaterialParameterScratchStorage storage;
    return storage;
}

class OwnedMaterialParameterSnapshot {
public:
    explicit OwnedMaterialParameterSnapshot(const std::vector<uint8_t>& values)
    {
        auto& storage = MaterialParameterScratch();
        if (!storage.borrowed && values.size() <= MATERIAL_PARAMETER_SCRATCH_MAX_CAPACITY) {
            storage.borrowed = true;
            m_storage = &storage;
            m_bytes = &storage.bytes;
        }
        m_bytes->assign(values.begin(), values.end());
        if (m_storage && m_bytes->capacity() > MATERIAL_PARAMETER_SCRATCH_MAX_CAPACITY) {
            m_local.swap(*m_bytes);
            m_bytes = &m_local;
        }
    }
    ~OwnedMaterialParameterSnapshot()
    {
        if (m_storage) {
            m_storage->bytes.clear();
            m_storage->borrowed = false;
        }
    }
    OwnedMaterialParameterSnapshot(const OwnedMaterialParameterSnapshot&) = delete;
    OwnedMaterialParameterSnapshot& operator=(const OwnedMaterialParameterSnapshot&) = delete;
    std::vector<uint8_t>& Bytes() { return *m_bytes; }

private:
    std::vector<uint8_t> m_local;
    std::vector<uint8_t>* m_bytes = &m_local;
    MaterialParameterScratchStorage* m_storage = nullptr;
};

/// @brief albedo に Sprite サブアセットが指定された場合、Sprite 矩形を標準 UV 変換へ合成する。
/// @note GPU Texture は atlas 全体を共有するため、3D Material で個別 Sprite を使うには頂点 UV を矩形の scale/offset へ写像する必要がある。
/// @note 共有 .mat でなく実効 albedo 参照を受け取る。textureOverrides で GameObject 単位に albedo を差し替えると、共有 .mat 側を見ていては矩形が元のスプライトのまま残り「別のコマを指定したのに絵が変わらない」という原因不明の壊れ方をする。表情・目パチのようにコマをランタイムで切り替える用途はこの経路しか通らないため実効値で解決する。
void ApplyAlbedoSpriteUv(std::string_view albedoReference,
                         const renderer::ShaderDescriptor& desc,
                         renderer::ResourceManager& resources,
                         std::vector<uint8_t>& paramData)
{
    if (albedoReference.empty()) {
        return;
    }

    std::string texturePath;
    std::string spriteToken;
    if (!asset::ParseSpriteReference(albedoReference, texturePath, spriteToken)) {
        return;
    }

    // 矩形の取り出しは ResolveSpriteReference が持つ (ID / 名前 / 暗黙 Single と
    // .meta のキャッシュまで含めて 1 箇所)。ここは UV への合成だけを受け持つ。
    // 矩形はピクセル単位なので元画像の寸法で換算する。品質段で縮小して常駐していても GPU 実体の寸法は使わない。
    asset::StreamedTextureResolver& resolver = asset::StreamedTextureResolver::Engine();
    uint32_t sourceWidth = 0;
    uint32_t sourceHeight = 0;
    if (const asset::TextureAsset* textureAsset = resolver.ResolveAsset(resources, texturePath)) {
        sourceWidth = textureAsset->sourceWidth;
        sourceHeight = textureAsset->sourceHeight;
        if ((sourceWidth == 0 || sourceHeight == 0) && resources.Get(textureAsset->gpuHandle)) {
            sourceWidth = resources.Get(textureAsset->gpuHandle)->GetWidth();
            sourceHeight = resources.Get(textureAsset->gpuHandle)->GetHeight();
        }
    } else if (resolver.GetMissPolicy() == asset::StreamedTextureResolver::MissPolicy::Synchronous) {
        const std::string absoluteTexturePath = asset::AssetManager::ResolveAssetPath(texturePath);
        if (const renderer::ITexture* texture = resources.Get(resources.Textures().Load(absoluteTexturePath))) {
            sourceWidth = texture->GetWidth();
            sourceHeight = texture->GetHeight();
        }
    }
    if (sourceWidth == 0 || sourceHeight == 0) {
        return;
    }

    const asset::ResolvedSprite resolved = asset::ResolveSpriteReference(
        albedoReference,
        static_cast<float>(sourceWidth),
        static_cast<float>(sourceHeight));
    if (!resolved.resolved) {
        return;
    }

    // 矩形が画像からはみ出していても UV は画像内へ収める。
    // はみ出した分を素通しすると Clamp サンプリングで端の 1 列が伸びる。
    struct { float scaleX, scaleY, offsetX, offsetY; } transform{
        std::clamp(resolved.uvMax.x - resolved.uvMin.x, 0.0f, 1.0f),
        std::clamp(resolved.uvMax.y - resolved.uvMin.y, 0.0f, 1.0f),
        std::clamp(resolved.uvMin.x, 0.0f, 1.0f),
        std::clamp(resolved.uvMin.y, 0.0f, 1.0f),
    };

    const auto* tilingVar = desc.FindVar("uvTiling");
    const auto* offsetVar = desc.FindVar("uvOffset");
    if (!tilingVar || !offsetVar) {
        return;
    }

    // UV の X/Y 成分を読み書きできる型と定数バッファの範囲を確認する。
    const bool hasUvComponents = tilingVar->varType == renderer::ShaderVarType::Float && tilingVar->columns >= 2
        && offsetVar->varType == renderer::ShaderVarType::Float && offsetVar->columns >= 2;
    if (!hasUvComponents) {
        return;
    }
    if (tilingVar->offset + 2u * sizeof(float) > paramData.size()
        || offsetVar->offset + 2u * sizeof(float) > paramData.size()) {
        return;
    }

    float tiling[2] = { 1.0f, 1.0f };
    float offset[2] = { 0.0f, 0.0f };
    std::memcpy(tiling, paramData.data() + tilingVar->offset, sizeof(tiling));
    std::memcpy(offset, paramData.data() + offsetVar->offset, sizeof(offset));
    tiling[0] *= transform.scaleX;
    tiling[1] *= transform.scaleY;
    offset[0] = offset[0] * transform.scaleX + transform.offsetX;
    offset[1] = offset[1] * transform.scaleY + transform.offsetY;
    std::memcpy(paramData.data() + tilingVar->offset, tiling, sizeof(tiling));
    std::memcpy(paramData.data() + offsetVar->offset, offset, sizeof(offset));
}

/// @note UV の一部分を拡大して描くとテクスチャ全体に必要な解像度が上がる。繰り返しは品質を落とす根拠にしない。
float TextureRequestPixels(float pixels, const renderer::ShaderDescriptor& descriptor,
                           const std::vector<uint8_t>& params)
{
    if (pixels <= 0.0f) {
        return pixels;
    }
    const auto* tilingVar = descriptor.FindVar("uvTiling");
    if (!tilingVar) {
        return pixels;
    }
    if (tilingVar->varType != renderer::ShaderVarType::Float || tilingVar->columns != 2
        || static_cast<size_t>(tilingVar->offset) + 2 * sizeof(float) > params.size()) {
        return 0.0f;
    }
    float tiling[2];
    std::memcpy(tiling, params.data() + tilingVar->offset, sizeof(tiling));
    if (!std::isfinite(tiling[0]) || !std::isfinite(tiling[1])) {
        return 0.0f;
    }
    const float coverage = std::min({1.0f, std::abs(tiling[0]), std::abs(tiling[1])});
    return coverage > 0.0f ? pixels / coverage : 0.0f;
}

}

AnimatorComponent* FindAnimator(GameObject& go)
{
    // Skinned submesh はモデル構造により複数階層下へ配置されるため、直親だけで打ち切らない。Animator を見失うと bind pose 用 CB へフォールバックし、Trail の初期位置もずれる。
    for (GameObject* current = &go; current; current = current->GetParent())
        if (auto* animator = current->GetComponent<AnimatorComponent>()) {
            return animator;
        }
    return nullptr;
}

const char* GetFallbackMaterialPath(bool skinned)
{
    return skinned ? renderer::ERROR_SKINNED_SHADER : renderer::ERROR_SURFACE_SHADER;
}

void LogSkinnedSurfaceFallbackWarningOnce(std::string_view shaderPath)
{
    static std::unordered_set<std::string> s_warnedSurfaceOnSkinned;
    std::string path(shaderPath);
    if (path.empty()) {
        path = "<empty>";
    }
    if (!s_warnedSurfaceOnSkinned.insert(path).second) {
        return;
    }
    FBZZ_LOG_WARN("SkinnedMeshRenderer has a Surface shader assigned: %s -> using %s. Use shaders under Skinned/.",
                  path.c_str(),
                  GetFallbackMaterialPath(true));
}

namespace material_detail {

/// @note ストリーミング前に作る不変データには Sprite の UV、テクスチャの常駐状態・マスク・バインドレス番号、GPU バッファを含めない。
struct EffectiveMaterialTemplate {
    MaterialSlot::AuthoringSnapshotPtr slot;
    asset::MaterialAsset::AuthoringSnapshotPtr asset;
    asset::AssetHandle<asset::MaterialAsset> assetHandle;
    uint64_t resourceOwner = 0, shaderVersion = 0;
    renderer::ResourceEpoch resourceEpoch; ///< 作成時の ResourceManager の世代。
    renderer::ResourceHandle<renderer::ShaderTag> shader;
    std::shared_ptr<const renderer::ShaderDescriptor> descriptor;
    std::vector<uint8_t> bytes;
    std::array<std::string, asset::kMaterialTextureSlotNames.size()> texturePaths;
    bool skinned = false;
    renderer::ShaderVertexContract vertex;
};

/// @note 保持する 2 件の項目はこの関数だけが操作し、公開時には生成前に観測した項目と照合する。
class EffectiveMaterialCache {
public:
    static std::shared_ptr<const EffectiveMaterialTemplate> Read(const MaterialSlot& slot, bool skinned)
    {
        return slot.m_effectiveTemplates[skinned ? 1u : 0u];
    }
    static void Publish(MaterialSlot& slot, bool skinned,
        const std::shared_ptr<const EffectiveMaterialTemplate>& expected,
        std::shared_ptr<const EffectiveMaterialTemplate> value)
    {
        auto& current = slot.m_effectiveTemplates[skinned ? 1u : 0u];
        if (current == expected && slot.ReadAuthoring() == value->slot && slot.GetMaterialAsset() == value->assetHandle) {
            current = std::move(value);
        }
    }
};

} // namespace material_detail

namespace {

/// @brief 定数バッファ変数 2 列が、名前・オフセット・型・配列情報まで同じか。
template<class VariableList>
bool ShaderVariablesEqual(const VariableList& a, const VariableList& b)
{
    for (size_t i = 0; i < a.size(); ++i) {
        const auto& x = a[i];
        const auto& y = b[i];
        if (x.name != y.name || x.offset != y.offset || x.size != y.size || x.rows != y.rows
            || x.columns != y.columns || x.varClass != y.varClass || x.varType != y.varType
            || x.elements != y.elements || x.arrayStride != y.arrayStride || x.matrixStride != y.matrixStride
            || x.rowMajor != y.rowMajor || x.unsupportedReason != y.unsupportedReason) {
            return false;
        }
    }
    return true;
}

/// @brief テクスチャ宣言 2 列が、名前・スロット・定数オフセットまで同じか。
bool ShaderTexturesEqual(const renderer::ShaderDescriptor& lhs, const renderer::ShaderDescriptor& rhs)
{
    for (size_t i = 0; i < lhs.textures.size(); ++i) {
        const auto& a = lhs.textures[i];
        const auto& b = rhs.textures[i];
        if (a.name != b.name || a.slot != b.slot || a.constantOffset != b.constantOffset) {
            return false;
        }
    }
    return true;
}

bool MaterialShaderLayoutEqual(const renderer::ShaderDescriptor& lhs, const renderer::ShaderDescriptor& rhs)
{
    if (&lhs == &rhs) {
        return true;
    }
    if (lhs.cbufferSize != rhs.cbufferSize || lhs.textureMaskOffset != rhs.textureMaskOffset
        || lhs.vars.size() != rhs.vars.size() || lhs.postProcessVars.size() != rhs.postProcessVars.size()
        || lhs.textures.size() != rhs.textures.size()) {
        return false;
    }
    if (!ShaderVariablesEqual(lhs.vars, rhs.vars) || !ShaderVariablesEqual(lhs.postProcessVars, rhs.postProcessVars)) {
        return false;
    }
    return ShaderTexturesEqual(lhs, rhs);
}

/// @brief 有効な材質のテンプレートを再利用してよいか照合するための、今回の入力。
struct EffectiveMaterialWitness {
    const MaterialSlot::AuthoringSnapshotPtr& slot;                 ///< スロットの原本。
    const asset::MaterialAsset::AuthoringSnapshotPtr& material;     ///< 材質アセットの原本。
    asset::AssetHandle<asset::MaterialAsset> handle;                ///< 材質アセットのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> shader;           ///< 解決したシェーダー。
    const renderer::ShaderDescriptor& descriptor;                   ///< シェーダーの記述子。
    bool skinned;                                                   ///< スキンメッシュ用か。
};

bool EffectiveMaterialWitnessMatches(const material_detail::EffectiveMaterialTemplate& value,
    const EffectiveMaterialWitness& witness, renderer::ResourceManager& resources)
{
    return value.slot == witness.slot && value.asset == witness.material && value.assetHandle == witness.handle
        && value.resourceOwner == resources.GetInstanceId() && value.resourceEpoch.IsCurrent(resources)
        && value.shaderVersion == resources.Shaders().Version() && value.shader == witness.shader
        && value.skinned == witness.skinned
        && value.descriptor && MaterialShaderLayoutEqual(*value.descriptor, witness.descriptor);
}

bool EffectiveMaterialInputsCurrent(const MaterialComponent& component, size_t slotIndex,
    const material_detail::EffectiveMaterialTemplate& value, const renderer::ResourceManager& resources)
{
    const auto& currentSlot = component.SlotAt(slotIndex);
    const auto current = currentSlot.ReadAuthoring();
    // 同じ所有者が編集されても今回のスナップショットは変わらず、公開時にだけ現在の版との一致を求める。
    return current && current->OwnerToken() == value.slot->OwnerToken()
        && resources.GetInstanceId() == value.resourceOwner && value.resourceEpoch.IsCurrent(resources)
        && resources.Shaders().Version() == value.shaderVersion && resources.Shaders().GetCapabilities(value.shader).vertex == value.vertex;
}

bool EffectiveMaterialLayoutCurrent(const material_detail::EffectiveMaterialTemplate& value,
    renderer::ResourceManager& resources)
{
    const auto* shader = resources.Get(value.shader);
    const bool matches = shader && value.descriptor && MaterialShaderLayoutEqual(*value.descriptor, shader->GetDescriptor());
    return matches && resources.GetInstanceId() == value.resourceOwner && value.resourceEpoch.IsCurrent(resources)
        && resources.Shaders().Version() == value.shaderVersion;
}

} // namespace

namespace {

/// @brief 頂点契約が標準のサーフェス / スキン付きのどちらかか。
bool IsStandardVertexContract(renderer::ShaderVertexContract vertex)
{
    return vertex == renderer::ShaderVertexContract::STANDARD_SURFACE
        || vertex == renderer::ShaderVertexContract::STANDARD_SKINNED;
}

/// @brief 頂点契約がメッシュの種類と合わないか (静的メッシュにスキン用、スキンメッシュにサーフェス用)。
bool VertexContractMismatchesMesh(renderer::ShaderVertexContract vertex, bool skinnedMesh)
{
    return (skinnedMesh && vertex == renderer::ShaderVertexContract::STANDARD_SURFACE)
        || (!skinnedMesh && vertex == renderer::ShaderVertexContract::STANDARD_SKINNED);
}

/// @brief 準備済みの既定値が、同じ原本・資源・シェーダー版・シェーダーパスで作られた候補か。
bool IsPreparationCandidate(const PreparedMaterialParams* prepared, const asset::MaterialAsset::AuthoringSnapshotPtr& source,
    uint64_t owner, const renderer::ResourceEpoch& epoch, uint64_t shaderVersion, const std::string& shaderPath)
{
    return prepared && prepared->source == source
        && prepared->resourceOwner == owner && prepared->resourceEpoch == epoch && prepared->shaderVersion == shaderVersion
        && prepared->shaderPath == shaderPath && prepared->shader.IsValid() && prepared->descriptor;
}

/// @brief 材質同期の 1 工程の結果。次へ進む・結果を返す・再試行・エラー材質へ切り替える。
struct SyncStep {
    enum class Kind { NEXT, RETURN, RETRY, ERROR_MATERIAL };
    Kind kind = Kind::NEXT;                  ///< 工程の結果の種類。
    renderer::Material* material = nullptr;  ///< RETURN のときに返す材質。
    const char* reason = nullptr;            ///< ERROR_MATERIAL のときの理由。

    static SyncStep Next() { return {}; }
    static SyncStep Return(renderer::Material* value) { return { Kind::RETURN, value, nullptr }; }
    static SyncStep Retry() { return { Kind::RETRY, nullptr, nullptr }; }
    static SyncStep Error(const char* why) { return { Kind::ERROR_MATERIAL, nullptr, why }; }
    bool Proceeds() const { return kind == Kind::NEXT; }
};

/// @brief 材質スロット 1 つを、検証・シェーダー解決・テンプレート・テクスチャ・公開の順に同期する。
/// @note 資源コールバックの間に編集が入り得るため、スロットは毎回コンポーネントから引き直す。
class MaterialSlotSynchronizer {
public:
    MaterialSlotSynchronizer(MaterialComponent& component, size_t slotIndex, renderer::ResourceManager& resources,
        bool preferSkinnedFallback, float screenPixels, const PreparedMaterialParams* prepared)
        : m_component(component), m_slotIndex(slotIndex), m_resources(resources),
          m_skinned(preferSkinnedFallback), m_screenPixels(screenPixels), m_prepared(prepared)
    {
    }

    renderer::Material* Run()
    {
        // 再入による編集後は再計算し、再試行の上限まで編集が続けば公開を見送る。
        for (size_t attempt = 0; attempt < 2; ++attempt) {
            const SyncStep step = Attempt();
            m_viewParameters.reset();
            if (step.kind == SyncStep::Kind::RETURN) {
                return step.material;
            }
            if (step.kind == SyncStep::Kind::ERROR_MATERIAL) {
                return UseErrorMaterial(step.reason);
            }
        }
        return UseErrorMaterial("authoring or resource changed during synchronization");
    }

private:
    MaterialSlot& Slot() const { return m_component.SlotAt(m_slotIndex); }
    const asset::MaterialAssetAuthoring& AssetData() const { return m_assetSnapshot->Data(); }

    /// @brief エラー材質への切り替え: 理由を 1 度だけ警告に出し、代替材質を返す。
    renderer::Material* UseErrorMaterial(const char* reason)
    {
        static std::unordered_set<std::string> warned;
        const std::string reference = Slot().GetMaterialPath().empty()
            ? "<unassigned>" : Slot().GetMaterialPath();
        if (warned.insert(reference + "|" + reason).second)
            FBZZ_LOG_WARN("Material '%s': %s -> using %s.", reference.c_str(), reason,
                GetFallbackMaterialPath(m_skinned));
        return m_resources.Shaders().GetErrorMaterial(m_skinned);
    }

    bool InputsCurrent() const
    {
        return EffectiveMaterialInputsCurrent(m_component, m_slotIndex, *m_effective, m_resources);
    }

    bool LayoutCurrent() const { return EffectiveMaterialLayoutCurrent(*m_effective, m_resources); }

    SyncStep Attempt()
    {
        SyncStep step = Gate();
        if (step.Proceeds()) {
            step = Validate();
        }
        if (step.Proceeds()) {
            step = ResolveShader();
        }
        if (step.Proceeds()) {
            step = BuildTemplate();
        }
        if (step.Proceeds()) {
            step = ResolveTextures();
        }
        if (step.Proceeds()) {
            step = Publish();
        }
        return step;
    }

    /// @brief コンポーネントとスロットが有効で、材質アセットが同期済みかを確かめる。
    SyncStep Gate() const
    {
        if (!m_component.enabled || !Slot().visible) {
            return SyncStep::Return(nullptr);
        }
        // 材質資産は抽出の前に SyncRenderSceneState が同期済み。未解決ならここで読み込まず代替材質にする。
        if (!Slot().GetMaterialAsset().IsValid()) {
            return SyncStep::Error("material load failed or not synchronized");
        }
        if (!m_component.enabled || !Slot().visible) {
            return SyncStep::Return(nullptr);
        }
        return SyncStep::Next();
    }

    /// @brief 材質の検証: スロットと材質アセットを読み、シェーダー・RenderPath・メッシュ種別が合わなければエラー材質を返す。
    SyncStep Validate()
    {
        m_slotSnapshot = Slot().ReadAuthoring();
        m_handle = Slot().GetMaterialAsset();
        m_assetSnapshot = asset::ReadMaterialAuthoring(m_handle);
        if (!m_slotSnapshot || !m_assetSnapshot) {
            return SyncStep::Error("material load failed");
        }
        const auto& assetData = AssetData();
        if (assetData.shaderPath.empty()) {
            return SyncStep::Error("empty shader path");
        }
        if (assetData.renderPath != asset::RenderPath::Auto) {
            return SyncStep::Error("material is not declared for mesh rendering");
        }
        if (!m_skinned && assetData.meshType == asset::MeshType::Skinned) {
            return SyncStep::Error("skinned material assigned to a static mesh");
        }
        if (m_skinned && assetData.meshType == asset::MeshType::Surface) {
            LogSkinnedSurfaceFallbackWarningOnce(assetData.shaderPath);
            return SyncStep::Return(m_resources.Shaders().GetErrorMaterial(true));
        }
        return SyncStep::Next();
    }

    /// @brief シェーダーの解決: 準備済みの結果が今の資源・シェーダー版と一致すれば再利用し、そうでなければシェーダーを読み込む。
    /// @note 頂点の契約がメッシュと合わなければエラー材質を返す。
    SyncStep ResolveShader()
    {
        const auto& assetData = AssetData();
        const auto* prepared = m_prepared;
        m_owner = m_resources.GetInstanceId();
        m_epoch = m_resources.Lifetime().CurrentEpoch();
        m_shaderVersion = m_resources.Shaders().Version();
        const bool preparationCandidate = IsPreparationCandidate(prepared, m_assetSnapshot, m_owner, m_epoch,
            m_shaderVersion, assetData.shaderPath);
        const auto preparedVertex = preparationCandidate ? m_resources.Shaders().GetCapabilities(prepared->shader).vertex
            : renderer::ShaderVertexContract{};
        const auto* preparedNative = preparationCandidate ? m_resources.Get(prepared->shader) : nullptr;
        const bool preparationLayoutMatches = preparedNative && MaterialShaderLayoutEqual(*prepared->descriptor, preparedNative->GetDescriptor());
        const bool preparedReady = preparationCandidate && preparationLayoutMatches && prepared->standardDescriptorVerified
            && IsStandardVertexContract(preparedVertex)
            && prepared->bytes.size() == prepared->descriptor->cbufferSize;
        m_preparationMatches = preparationCandidate && preparationLayoutMatches && (preparedReady || preparedNative);
        m_shaderHandle = m_preparationMatches ? prepared->shader : m_resources.Shaders().LoadForScene(assetData.shaderPath);
        const auto* shader = preparedReady ? nullptr : m_resources.Get(m_shaderHandle);
        if (!preparedReady && !shader) {
            return SyncStep::Error("shader load failed");
        }
        m_vertex = preparedReady ? preparedVertex : m_resources.Shaders().GetCapabilities(m_shaderHandle).vertex;
        if (VertexContractMismatchesMesh(m_vertex, m_skinned)) {
            return SyncStep::Error("shader vertex contract does not match mesh");
        }
        // 不変の公開版を保持し、共有を提供しない実装ではコールバック前に記述子を複製する。
        m_descriptor = preparedReady ? prepared->descriptor : shader->ShareDescriptor();
        if (!m_descriptor) {
            m_descriptor = std::make_shared<const renderer::ShaderDescriptor>(shader->GetDescriptor());
        }
        if (ResourcesOrAuthoringChanged()) {
            return SyncStep::Retry();
        }
        return SyncStep::Next();
    }

    /// @brief 試行の開始後に、資源の世代・シェーダー版・スロットや材質の原本が変わったか。
    bool ResourcesOrAuthoringChanged() const
    {
        return m_resources.GetInstanceId() != m_owner || !m_epoch.IsCurrent(m_resources)
            || m_resources.Shaders().Version() != m_shaderVersion
            || Slot().ReadAuthoring() != m_slotSnapshot || Slot().GetMaterialAsset() != m_handle
            || asset::ReadMaterialAuthoring(m_handle) != m_assetSnapshot;
    }

    /// @brief 既定値・材質アセット・スロットの上書きの順に、パラメーターとテクスチャのパスを組み直したテンプレートを作る。
    std::shared_ptr<const material_detail::EffectiveMaterialTemplate> DeriveTemplate()
    {
        const auto& assetData = AssetData();
        const auto& slotData = m_slotSnapshot->Data();
        material_detail::EffectiveMaterialTemplate derived;
        derived.slot = m_slotSnapshot;
        derived.asset = m_assetSnapshot;
        derived.assetHandle = m_handle;
        derived.resourceOwner = m_owner;
        derived.resourceEpoch = m_epoch;
        derived.shaderVersion = m_shaderVersion;
        derived.shader = m_shaderHandle;
        derived.descriptor = std::move(m_descriptor);
        derived.skinned = m_skinned;
        derived.vertex = m_vertex;
        if (m_preparationMatches && MaterialShaderLayoutEqual(*m_prepared->descriptor, *derived.descriptor)
            && m_prepared->bytes.size() == derived.descriptor->cbufferSize) {
            derived.bytes = m_prepared->bytes;
        }
        else {
            derived.bytes.assign(derived.descriptor->cbufferSize, 0u);
            InitDefaultMaterialParams(*derived.descriptor, derived.bytes);
            ApplyMaterialAssetParams(assetData, *derived.descriptor, derived.bytes);
        }
        ApplyMaterialParamOverrides(slotData.presentationParamDefaults, *derived.descriptor, derived.bytes);
        ApplyMaterialParamOverrides(slotData.paramOverrides, *derived.descriptor, derived.bytes);
        asset::ApplyMaterialIntegerOverrides(slotData.integerParamOverrides, *derived.descriptor, derived.bytes);
        for (size_t i = 0; i < derived.texturePaths.size(); ++i) {
            const auto* key = kTextureSlotNames[i];
            if (const auto found = assetData.textures.find(key); found != assetData.textures.end()) {
                derived.texturePaths[i] = found->second;
            }
            if (const auto found = slotData.presentationTextureDefaults.find(key); found != slotData.presentationTextureDefaults.end()) {
                derived.texturePaths[i] = found->second;
            }
            if (const auto found = slotData.textureOverrides.find(key); found != slotData.textureOverrides.end()) {
                derived.texturePaths[i] = found->second;
            }
        }
        return std::make_shared<const material_detail::EffectiveMaterialTemplate>(std::move(derived));
    }

    /// @brief 有効な材質のテンプレート: 前回のものが今の入力と一致すれば再利用し、そうでなければ組み直す。
    SyncStep BuildTemplate()
    {
        m_cacheable = IsStandardVertexContract(m_vertex);
        m_previous = material_detail::EffectiveMaterialCache::Read(Slot(), m_skinned);
        const EffectiveMaterialWitness witness{ m_slotSnapshot, m_assetSnapshot, m_handle, m_shaderHandle, *m_descriptor, m_skinned };
        if (m_cacheable && m_previous && EffectiveMaterialWitnessMatches(*m_previous, witness, m_resources)) {
            m_effective = m_previous;
        }
        else {
            m_effective = DeriveTemplate();
        }
        if (!InputsCurrent() || !LayoutCurrent()) {
            return SyncStep::Retry();
        }
        return SyncStep::Next();
    }

    /// @brief テクスチャの解決: パラメーターの写しを取り、スプライト UV を適用してから、各テクスチャを要求する。
    /// @note Sprite やテクスチャのコールバックをまたいで Material を参照せず、各呼び出しの CPU 結果を所有する。コールバックで状態が変わったら、同期をやり直す。
    SyncStep ResolveTextures()
    {
        m_viewParameters.emplace(m_effective->bytes);
        auto& viewBytes = m_viewParameters->Bytes();
        m_viewTextures = {};
        ApplyAlbedoSpriteUv(m_effective->texturePaths[0], *m_effective->descriptor, m_resources, viewBytes);
        if (!InputsCurrent()) {
            return SyncStep::Retry();
        }
        auto& resolver = asset::StreamedTextureResolver::Engine();
        float texturePixels = 0.0f;
        bool hasTextureRequest = false;
        for (size_t i = 0; i < m_effective->texturePaths.size(); ++i) {
            // 空のパスでは解決器を呼ばないが、最終照合はテクスチャ処理全体を対象とする。
            if (m_effective->texturePaths[i].empty()) {
                continue;
            }
            if (!hasTextureRequest) {
                texturePixels = TextureRequestPixels(m_screenPixels, *m_effective->descriptor, viewBytes);
                hasTextureRequest = true;
            }
            m_viewTextures[i] = resolver.ResolveGpu(m_resources, m_effective->texturePaths[i], texturePixels);
            if (!InputsCurrent()) {
                break;
            }
        }
        if (!InputsCurrent()) {
            return SyncStep::Retry();
        }
        return SyncStep::Next();
    }

    /// @brief 実行時の上書き: スクリプトなどが差し込んだテクスチャを、現在の資源で有効なものだけ反映する。
    /// @note コールバック後に解決し直し、再入した同期が公開した GPU 資源の単独所有権と Upload の寿命契約を守る。
    void ApplyRuntimeTextureOverrides()
    {
        const auto& runtimeTextures = Slot().runtimeTextureOverrides;
        for (size_t i = 0; i < m_viewTextures.size(); ++i) {
            const auto found = runtimeTextures.find(kTextureSlotNames[i]);
            if (found == runtimeTextures.end()) {
                continue;
            }
            const auto& binding = found->second;
            if (binding.resourceEpoch.IsCurrent(m_resources)
                && m_resources.Get(binding.texture)) {
                m_viewTextures[i] = binding.texture;
            }
        }
    }

    /// @brief 材質の公開: 解決した値を材質へ書き、GPU へ転送し、同期中に入力が変わっていなければテンプレートを次回のために公開する。
    SyncStep Publish()
    {
        ApplyRuntimeTextureOverrides();
        auto& viewBytes = m_viewParameters->Bytes();
        auto& target = Slot().material;
        if (!target) {
            target = std::make_unique<renderer::Material>();
        }
        auto* material = target.get();
        material->shaderPath = AssetData().shaderPath;
        material->dielectric = AssetData().dielectric;
        material->shader = m_shaderHandle;
        material->paramData.assign(viewBytes.begin(), viewBytes.end());
        material->textures.assign(m_viewTextures.begin(), m_viewTextures.end());
        if (!LayoutCurrent()) {
            return SyncStep::Retry();
        }
        material->Upload(m_resources, *m_effective->descriptor);
        if (!LayoutCurrent() || !InputsCurrent()) {
            return SyncStep::Retry();
        }
        if (m_effective->descriptor->cbufferSize > 0 && !m_resources.Get(material->paramsBuffer)) {
            return SyncStep::Error("material constant buffer unavailable");
        }
        if (!InputsCurrent()) {
            return SyncStep::Retry();
        }
        // キャッシュへの公開: 同期中に入力が変わっていなければ、有効な材質のテンプレートを次回の再利用のために公開する。
        if (m_cacheable && Slot().ReadAuthoring() == m_slotSnapshot
            && Slot().GetMaterialAsset() == m_handle && asset::ReadMaterialAuthoring(m_handle) == m_assetSnapshot) {
            material_detail::EffectiveMaterialCache::Publish(Slot(), m_skinned, m_previous, m_effective);
        }
        return SyncStep::Return(Slot().material.get());
    }

    MaterialComponent& m_component;                              ///< 同期するコンポーネント。
    size_t m_slotIndex;                                          ///< 同期するスロットの番号。
    renderer::ResourceManager& m_resources;                      ///< GPU 資源の管理器。
    bool m_skinned;                                              ///< スキンメッシュ用の代替材質を優先するか。
    float m_screenPixels;                                        ///< 画面上の推定画素数。テクスチャ要求に使う。
    const PreparedMaterialParams* m_prepared;                    ///< 抽出内で準備済みの既定値 (無ければ nullptr)。
    MaterialSlot::AuthoringSnapshotPtr m_slotSnapshot;           ///< 今回の試行で読んだスロットの原本。
    asset::AssetHandle<asset::MaterialAsset> m_handle;           ///< 今回の試行で読んだ材質アセットのハンドル。
    asset::MaterialAsset::AuthoringSnapshotPtr m_assetSnapshot;  ///< 今回の試行で読んだ材質アセットの原本。
    uint64_t m_owner = 0;                                        ///< 試行開始時の ResourceManager のインスタンス ID。
    renderer::ResourceEpoch m_epoch;                             ///< 試行開始時の ResourceManager の世代。
    uint64_t m_shaderVersion = 0;                                ///< 試行開始時のシェーダー再読み込みの版。
    bool m_preparationMatches = false;                           ///< 準備済みの既定値が今回のシェーダーと一致するか。
    renderer::ResourceHandle<renderer::ShaderTag> m_shaderHandle; ///< 解決したシェーダー。
    renderer::ShaderVertexContract m_vertex{};                   ///< シェーダーの頂点契約。
    std::shared_ptr<const renderer::ShaderDescriptor> m_descriptor; ///< シェーダーの記述子。
    bool m_cacheable = false;                                    ///< テンプレートを再利用・公開できるか。
    std::shared_ptr<const material_detail::EffectiveMaterialTemplate> m_previous;  ///< スロットが保持していた前回のテンプレート。
    std::shared_ptr<const material_detail::EffectiveMaterialTemplate> m_effective; ///< 今回使うテンプレート。
    std::optional<OwnedMaterialParameterSnapshot> m_viewParameters; ///< パラメーターの所有する写し。
    std::array<renderer::ResourceHandle<renderer::TextureTag>, asset::kMaterialTextureSlotNames.size()> m_viewTextures{}; ///< 解決したテクスチャ。
};

} // namespace

/// @pre 実行中はコンポーネントが生存すること。資源コールバック後にスロットを再取得し、その前の参照を使わない。
static renderer::Material* SyncMaterialSlotImpl(MaterialComponent& component, size_t slotIndex,
    renderer::ResourceManager& resources, bool preferSkinnedFallback, float screenPixels,
    const PreparedMaterialParams* prepared = nullptr)
{
    return MaterialSlotSynchronizer(component, slotIndex, resources, preferSkinnedFallback, screenPixels, prepared).Run();
}

renderer::Material* SyncMaterialSlotPrepared(MaterialComponent& mc, size_t slotIndex,
    renderer::ResourceManager& resources, bool preferSkinnedFallback, float screenPixels,
    const PreparedMaterialParams* prepared)
{
    return SyncMaterialSlotImpl(mc, slotIndex, resources, preferSkinnedFallback, screenPixels, prepared);
}

bool ShouldRenderGameObject(const GameObject& go, fbzz::LayerMask mask)
{
    return go.activeInHierarchy() && fbzz::Layer::Contains(mask, go.layer);
}

/// @note かつてここに IsForwardOnly があった。GBuffer に入れるかどうかの判断は
/// @note ResolveGeometryRoute (Engine/Rendering/Passes/GeometryRoute.hpp) が唯一の正本。
/// @note 判定が 2 つあると片方だけ古くなり、物が二重に描かれるか黙って消える。
/// @note mesh_type だけで静的メッシュ専用かを決める IsSurfaceMaterial も、呼び出し元が無くなったため置かない (境界リファクタ フェーズ 4)。
/// @see Docs/design/pipeline-boundary.md

/// @name カリング ヘルパー

bool IsReliableOccluder(const renderer::Mesh& mesh)
{
    if (mesh.boundsRadius <= 0.0f) {
        return false;
    }

    // 立方体で 0.577、球で 1.0。板・壁・棒はこれを大きく下回る。
    // 0.40 は「立方体は通し、厚み比 1:4 を超える扁平は落とす」あたりの線。
    constexpr float kMinFillRatio = 0.40f;
    const float minExtent = std::min({ mesh.boundsExtents.x,
                                       mesh.boundsExtents.y,
                                       mesh.boundsExtents.z });
    return minExtent / mesh.boundsRadius >= kMinFillRatio;
}

renderer::WorldBounds ComputeWorldBounds(const Transform& tf, const renderer::Mesh& mesh, float padding)
{
    const math::Matrix4 world = tf.GetWorldMatrix();
    return ComputeWorldBounds(world, ComputeWorldBoundsScale(world), mesh, padding);
}

float ComputeWorldBoundsScale(const math::Matrix4& world)
{
    // 各軸の最大ノルムを使うと、非一様・負スケールでも境界球が小さくなり過ぎない。
    const float sx = std::sqrt(world.m[0][0]*world.m[0][0] + world.m[1][0]*world.m[1][0] + world.m[2][0]*world.m[2][0]);
    const float sy = std::sqrt(world.m[0][1]*world.m[0][1] + world.m[1][1]*world.m[1][1] + world.m[2][1]*world.m[2][1]);
    const float sz = std::sqrt(world.m[0][2]*world.m[0][2] + world.m[1][2]*world.m[1][2] + world.m[2][2]*world.m[2][2]);
    return std::max({ sx, sy, sz });
}

namespace {

/// @brief 材質の風強度を読み、設定がない場合と無効な値を区別せず空値に戻す。
/// @param[in] parameters 材質原本またはスロット上書きのパラメーター。
template<class ParameterMap>
std::optional<float> ReadLeafWindStrength(const ParameterMap& parameters)
{
    const auto found = parameters.find("leafWindStrength");
    if (found == parameters.end() || found->second.size() != 1) {
        return std::nullopt;
    }
    const float strength = static_cast<float>(found->second.front());
    if (!std::isfinite(strength)) {
        return std::nullopt;
    }
    return strength;
}

/// @brief 同じ材質原本の風強度を形状抽出とコールバック後の境界確認で共有する。
/// @param[in] source 読み取り中の有効な材質スナップショット。
float GetDefaultLeafWindStrength(const asset::MaterialAsset::AuthoringSnapshotPtr& source)
{
    using Snapshot = asset::MaterialAsset::AuthoringSnapshotPtr;
    struct CachedStrength {
        std::weak_ptr<Snapshot::element_type> owner; ///< 元スナップショットの所有者識別。原本を延命しない。
        float value = 0.0f; ///< 元材質の風強度。
    };
    constexpr size_t CACHE_CAPACITY = 257;
    static thread_local std::array<CachedStrength, CACHE_CAPACITY> cache;
    auto& entry = cache[std::hash<Snapshot>{}(source) % cache.size()];
    if (!entry.owner.owner_before(source) && !source.owner_before(entry.owner)) {
        return entry.value;
    }

    // 原本がホットリロードされれば同じハンドルでも所有者が変わる。
    const auto& data = source->Data();
    const auto strength = data.integerParams.contains("leafWindStrength")
        ? ReadLeafWindStrength(data.integerParams) : ReadLeafWindStrength(data.params);
    entry = {source, strength.value_or(0.0f)};
    return entry.value;
}

} // namespace

float ComputeLeafWindBoundsPadding(const GameObject& go, size_t slotCount)
{
    const auto* component = const_cast<GameObject&>(go).GetComponent<MaterialComponent>();
    if (!component) {
        return 0.0f;
    }
    float maximumStrength = 0.0f;
    for (size_t index = 0; index < slotCount; ++index) {
        const auto& slot = component->SlotAt(index);
        const auto source = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
        const auto authoring = slot.ReadAuthoring();
        const auto& values = authoring->Data();
        bool known = source || (values.materialPath.empty() && !values.materialAsset.IsValid());
        float strength = source ? GetDefaultLeafWindStrength(source) : 0.0f;
        // 車両材質や Editor の上書きは、そのフレームに公開された値で既定値を置き換える。
        const auto apply = [&](const auto& parameters) {
            if (!parameters.empty()) {
                if (const auto value = ReadLeafWindStrength(parameters)) {
                    strength = *value;
                    known = true;
                }
            }
        };
        apply(values.presentationParamDefaults);
        apply(values.paramOverrides);
        apply(values.integerParamOverrides);
        if (!known) {
            return -1.0f;
        }
        maximumStrength = (std::max)(maximumStrength, strength);
    }
    // |gust| ≤ 1、|flutter| ≤ 0.5 なので局所の葉の変位は 2 × strength 未満。シェーダーの変形後にワールドスケールを掛ける。
    /// @see Assets/Shaders/Rendering/LeafWind.hlsli の FbzzLeafWind の変位。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-sin HLSL の正弦関数の値域。
    const auto& scale = go.transform.worldScale;
    const float padding = maximumStrength * 2.0f * (std::max)({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)});
    return std::isfinite(padding) ? padding : -1.0f;
}

renderer::WorldBounds ComputeWorldBounds(const math::Matrix4& world, float maximumScale,
                               const renderer::Mesh& mesh, float padding)
{

    // ローカル空間バウンディング球中心をワールド空間に変換する。
    // 行列は列ベクトル規則 (M * v) なので:
    // wx = m[0][0]*bx + m[0][1]*by + m[0][2]*bz + m[0][3]
    const float bx = mesh.boundsCenter.x;
    const float by = mesh.boundsCenter.y;
    const float bz = mesh.boundsCenter.z;
    const math::Vector3 worldCenter = {
        world.m[0][0]*bx + world.m[0][1]*by + world.m[0][2]*bz + world.m[0][3],
        world.m[1][0]*bx + world.m[1][1]*by + world.m[1][2]*bz + world.m[1][3],
        world.m[2][0]*bx + world.m[2][1]*by + world.m[2][2]*bz + world.m[2][3],
    };

    return { worldCenter, mesh.boundsRadius * maximumScale + (padding > 0.0f ? padding : 0.0f) };
}

namespace {

/// @brief 骨から作った球があれば、それをワールド球として書く。
/// @return 骨の球を使えたら true。使えなければ false で、呼び出し側がバインドポーズの球へ進む。
bool TryAnimatorSkinnedBounds(const GameObject& go, const SkinnedMeshRenderer& smr, float padding,
                              renderer::WorldBounds& outBounds)
{
    // 骨から作った球があればそちらを使う。下のループはバインドポーズの submesh バウンズを Renderer の Transform で運ぶだけで骨の移動を見ないため、Script が骨を数十 m 動かす構成では球がバインドポーズの場所に取り残され部位ごとに明滅する。
    // Animator が持つのは骨の広がりだけで周囲のジオメトリは submesh のバインド半径ぶん外へ出るため、この Renderer が描く submesh の最大値を肉の厚みとして足す。
    // GetComponent に const 版が無いので剥がす。ここは読むだけ。
    for (GameObject* current = const_cast<GameObject*>(&go); current;
         current = current->GetParent()) {
        const auto* animator = current->GetComponent<AnimatorComponent>();
        if (!animator) {
            continue;
        }
        if (animator->skinnedBoundsRadius <= 0.0f) {
            break;
        }

        float flesh = 0.0f;
        for (size_t slot = 0; slot < smr.SubmeshCount(); ++slot)
            if (const renderer::Mesh* meshPtr = smr.SubmeshMesh(slot)) {
                flesh = (std::max)(flesh, meshPtr->boundsRadius);
            }

        // 球は Animator の owner のローカル空間にある。運ぶのもその Transform。
        const math::Matrix4 world = current->transform.GetWorldMatrix();
        const math::Vector3& c = animator->skinnedBoundsCenter;
        outBounds.center = {
            world.m[0][0]*c.x + world.m[0][1]*c.y + world.m[0][2]*c.z + world.m[0][3],
            world.m[1][0]*c.x + world.m[1][1]*c.y + world.m[1][2]*c.z + world.m[1][3],
            world.m[2][0]*c.x + world.m[2][1]*c.y + world.m[2][2]*c.z + world.m[2][3],
        };
        const float maxScale = ComputeWorldBoundsScale(world);

        outBounds.radius = (animator->skinnedBoundsRadius + flesh) * maxScale;
        if (padding > 0.0f) {
            outBounds.radius += padding;
        }
        return true;
    }
    return false;
}

/// @brief この Renderer が描く submesh のバインドポーズ球を、半径重みで平均した中心と全体を包む半径へ合成する。
/// @return 描く submesh が無ければ false。
bool ComputeBindPoseBounds(const GameObject& go, const SkinnedMeshRenderer& smr, float padding,
                           renderer::WorldBounds& outBounds)
{
    const Transform& tf = go.transform;
    bool hasBounds = false;
    math::Vector3 weightedCenter = math::Vector3::ZERO;
    float totalWeight = 0.0f;
    math::Matrix4 world;
    float maximumScale = 0.0f;

    // 各 submesh のワールド球を半径重みで平均し、最後に全 submesh を包む半径へ拡張する。毎フレーム CPU スキニングして厳密 bounds を取ると頂点数に比例して重いため、視錐台外の遠いキャラクターを安く除外できる保守的なバインドポーズ球を使う。
    // この Renderer が描く submesh だけを包む。ノードごとに子 GameObject へ分けた構成ではモデル全体の球はどの子にとっても過大になり画面外の部位のぶんまで視錐台に残るため、カリングの単位は「実際に描くもの」に揃える。
    for (size_t slot = 0; slot < smr.SubmeshCount(); ++slot) {
        const renderer::Mesh* meshPtr = smr.SubmeshMesh(slot);
        if (!meshPtr || meshPtr->boundsRadius <= 0.0f) {
            continue;
        }
        if (!hasBounds) {
            world = tf.GetWorldMatrix();
            maximumScale = ComputeWorldBoundsScale(world);
        }
        const renderer::WorldBounds bounds = ComputeWorldBounds(world, maximumScale, *meshPtr);
        const float weight = (std::max)(bounds.radius, 0.001f);
        weightedCenter = weightedCenter + bounds.center * weight;
        totalWeight += weight;
        hasBounds = true;
    }

    if (!hasBounds || totalWeight <= 0.0f) {
        return false;
    }

    outBounds.center = weightedCenter * (1.0f / totalWeight);
    outBounds.radius = 0.0f;
    // この Renderer が描く submesh だけを包む。モデル全体で取ると、ノードごとに子 GameObject へ分けた構成では過大な球になり画面外の部位のぶんまで視錐台に残るため、カリングの単位は「実際に描くもの」に揃える。
    for (size_t slot = 0; slot < smr.SubmeshCount(); ++slot) {
        const renderer::Mesh* meshPtr = smr.SubmeshMesh(slot);
        if (!meshPtr || meshPtr->boundsRadius <= 0.0f) {
            continue;
        }
        const renderer::WorldBounds bounds = ComputeWorldBounds(world, maximumScale, *meshPtr);
        const math::Vector3 delta = bounds.center - outBounds.center;
        outBounds.radius = (std::max)(outBounds.radius, delta.Length() + bounds.radius);
    }

    // 余白は submesh ごとではなく合成後の球へ 1 回だけ足す。ComputeWorldBounds へ渡して submesh 単位で足すと、合成時の「中心距離 + 半径」に padding が二重・三重で積み上がる。
    if (padding > 0.0f) {
        outBounds.radius += padding;
    }
    return true;
}

} // namespace

bool ComputeSkinnedWorldBounds(const GameObject& go,
                               const SkinnedMeshRenderer& smr,
                               renderer::WorldBounds& outBounds,
                               float padding)
{
    if (!smr.model) {
        return false;
    }
    const float windPadding = ComputeLeafWindBoundsPadding(go, smr.SubmeshCount());
    if (windPadding < 0.0f) {
        return false;
    }
    padding = (std::max)(padding, 0.0f) + windPadding;

    if (TryAnimatorSkinnedBounds(go, smr, padding, outBounds)) {
        return true;
    }
    return ComputeBindPoseBounds(go, smr, padding, outBounds);
}

ActiveWeather FindActiveWeather(Scene& scene)
{
    ActiveWeather result;
    const auto entities = scene.GetEntities<WeatherComponent>();
    if (entities.empty()) {
        return result;
    }
    // コールバックなしの走査で容量のみ保持し、Scene の所有順で最初の天候を選ぶ。
    thread_local std::vector<EntityID> candidates;
    candidates.assign(entities.begin(), entities.end());
    scene.SortEntitiesBySceneOrder(candidates);
    for (const auto entity : candidates) {
        auto* go = scene.GetGameObject(entity);
        if (!go || !go->activeInHierarchy()) {
            continue;
        }
        const auto* weather = go->GetComponent<WeatherComponent>();
        if (!weather || !weather->enabled) {
            continue;
        }
        result.wetness      = std::clamp(weather->wetness, 0.0f, 1.0f);
        result.darkening    = std::clamp(weather->darkening, 0.0f, 1.0f);
        result.puddleAmount = std::clamp(weather->puddleAmount, 0.0f, 1.0f);
        // シーンに 1 つ想定。環境風と同じ扱い
        break;
    }
    candidates.clear();
    return result;
}

bool IsEffectTextureSrgb(const std::string& texturePath)
{
    // 1x1 白フォールバックなど参照が無い場合。1.0 はどちらの空間でも 1.0 なので変換しない。
    if (texturePath.empty()) {
        return false;
    }

    // 毎フレーム呼ばれる経路 (Trail) があるため結果を持つ。.meta の更新時刻で無効化して、
    // エディターで再インポートしたときに古い判定が残らないようにする。
    struct CachedSrgb {
        std::filesystem::file_time_type metaWriteTime{};
        bool srgb = true;
        bool resolved = false;
    };
    static std::unordered_map<std::string, CachedSrgb> s_cache;

    const std::string resolved = asset::AssetManager::ResolveAssetPath(texturePath);
    std::string sourcePath;
    if (!asset::TexDescSerializer::ResolveSourcePath(resolved, sourcePath)) {
        return true;
    }
    const std::string metaPath = asset::MetaSidecarPath(sourcePath);
    std::error_code ec;
    const auto metaWriteTime = std::filesystem::last_write_time(metaPath, ec);

    CachedSrgb& cached = s_cache[texturePath];
    if (cached.resolved && cached.metaWriteTime == metaWriteTime) {
        return cached.srgb;
    }
    cached.resolved = true;
    cached.metaWriteTime = metaWriteTime;

    asset::TextureAsset described;
    const asset::TexDescSerializer serializer;
    if (!ec && serializer.Load(metaPath, described)) {
        cached.srgb = described.settings.srgb;
        return cached.srgb;
    }
    // サイドカーが無い素材はインポーターと同じ推定に従う (色テクスチャ = sRGB)。
    const auto slash = sourcePath.find_last_of("/\\");
    const std::string filename =
        slash == std::string::npos ? sourcePath : sourcePath.substr(slash + 1);
    cached.srgb = asset::DefaultSettingsForType(asset::GuessTextureType(filename)).srgb;
    return cached.srgb;
}

}
