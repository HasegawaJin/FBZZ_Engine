/// @file    MaterialSlotSync.cpp
/// @brief   材質スロットの設定を、描画に使う GPU 材質へ同期する。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#include "MaterialSlotSync.hpp"
#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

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
    // 矩形はピクセル単位なので元画像の寸法で換算する。最大辺や品質段で縮小して常駐していても GPU 実体の寸法は使わない。
    asset::StreamedTextureResolver& resolver = asset::StreamedTextureResolver::Engine();
    uint32_t sourceWidth = 0;
    uint32_t sourceHeight = 0;
    if (const asset::TextureAsset* textureAsset = resolver.ResolveAsset(resources, texturePath)) {
        sourceWidth = textureAsset->sourceWidth;
        sourceHeight = textureAsset->sourceHeight;
        if ((sourceWidth == 0 || sourceHeight == 0) && resources.Get(textureAsset->gpuHandle)) {
            sourceWidth = resources.Get(textureAsset->gpuHandle)->GetSourceWidth();
            sourceHeight = resources.Get(textureAsset->gpuHandle)->GetSourceHeight();
        }
    } else if (resolver.GetMissPolicy() == asset::StreamedTextureResolver::MissPolicy::Synchronous) {
        const std::string absoluteTexturePath = asset::AssetManager::ResolveAssetPath(texturePath);
        if (const renderer::ITexture* texture = resources.Get(resources.Textures().Load(absoluteTexturePath))) {
            sourceWidth = texture->GetSourceWidth();
            sourceHeight = texture->GetSourceHeight();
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

/// @brief 描画できない材質の代わりに使うシェーダーのパス。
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

} // namespace

namespace material_detail {

/// @note ストリーミング前に作る不変データには Sprite の UV、テクスチャの常駐状態・マスク・バインドレス番号、GPU バッファを含めない。
struct EffectiveMaterialTemplate {
    MaterialSlot::AuthoringSnapshotPtr slot;
    asset::MaterialAsset::AuthoringSnapshotPtr asset;
    asset::AssetHandle<asset::MaterialAsset> assetHandle;
    renderer::ShaderEpoch shaderEpoch; ///< 作成時の資源の世代とシェーダーの版。
    renderer::ResourceHandle<renderer::ShaderTag> shader;
    std::shared_ptr<const renderer::ShaderDescriptor> descriptor;
    std::vector<uint8_t> bytes;
    std::array<std::string, asset::kMaterialTextureSlotNames.size()> texturePaths;
    std::array<std::size_t, asset::kMaterialTextureSlotNames.size()> textureHashes{}; ///< texturePaths のハッシュ (TextureReferenceKey::hash)。
    bool albedoIsSprite = false; ///< albedo が、画像の一部 (Sprite) を指す参照か。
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
    renderer::ShaderVertexContract vertex;                          ///< シェーダーの頂点契約。
    bool skinned;                                                   ///< スキンメッシュ用か。
};

bool EffectiveMaterialWitnessMatches(const material_detail::EffectiveMaterialTemplate& value,
    const EffectiveMaterialWitness& witness, renderer::ResourceManager& resources)
{
    return value.slot == witness.slot && value.asset == witness.material && value.assetHandle == witness.handle
        && value.shaderEpoch.IsCurrent(resources) && value.shader == witness.shader
        && value.vertex == witness.vertex && value.skinned == witness.skinned
        && value.descriptor && MaterialShaderLayoutEqual(*value.descriptor, witness.descriptor);
}

bool EffectiveMaterialInputsCurrent(const MaterialComponent& component, size_t slotIndex,
    const material_detail::EffectiveMaterialTemplate& value, const renderer::ResourceManager& resources)
{
    const auto& currentSlot = component.SlotAt(slotIndex);
    const auto current = currentSlot.ReadAuthoring();
    // 同じ所有者が編集されても今回のスナップショットは変わらず、公開時にだけ現在の版との一致を求める。
    return current && current->OwnerToken() == value.slot->OwnerToken()
        && value.shaderEpoch.IsCurrent(resources) && resources.Shaders().GetCapabilities(value.shader).vertex == value.vertex;
}

bool EffectiveMaterialLayoutCurrent(const material_detail::EffectiveMaterialTemplate& value,
    renderer::ResourceManager& resources)
{
    const auto* shader = resources.Get(value.shader);
    const bool matches = shader && value.descriptor && MaterialShaderLayoutEqual(*value.descriptor, shader->GetDescriptor());
    return matches && value.shaderEpoch.IsCurrent(resources);
}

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
    const renderer::ShaderEpoch& epoch, const std::string& shaderPath)
{
    return prepared && prepared->source == source
        && prepared->shaderEpoch == epoch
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
        m_epoch = renderer::ShaderEpoch::Current(m_resources);
        const bool preparationCandidate = IsPreparationCandidate(prepared, m_assetSnapshot, m_epoch, assetData.shaderPath);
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
        return !m_epoch.IsCurrent(m_resources)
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
        derived.shaderEpoch = m_epoch;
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
            derived.textureHashes[i] = asset::TextureReferenceKey(derived.texturePaths[i]).hash;
        }
        std::string texturePath;
        std::string spriteToken;
        derived.albedoIsSprite = asset::ParseSpriteReference(derived.texturePaths[0], texturePath, spriteToken);
        return std::make_shared<const material_detail::EffectiveMaterialTemplate>(std::move(derived));
    }

    /// @brief 有効な材質のテンプレート: 前回のものが今の入力と一致すれば再利用し、そうでなければ組み直す。
    SyncStep BuildTemplate()
    {
        m_previous = material_detail::EffectiveMaterialCache::Read(Slot(), m_skinned);
        const EffectiveMaterialWitness witness{ m_slotSnapshot, m_assetSnapshot, m_handle, m_shaderHandle, *m_descriptor, m_vertex, m_skinned };
        if (m_previous && EffectiveMaterialWitnessMatches(*m_previous, witness, m_resources)) {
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
        if (m_effective->albedoIsSprite) {
            ApplyAlbedoSpriteUv(m_effective->texturePaths[0], *m_effective->descriptor, m_resources, viewBytes);
            if (!InputsCurrent()) {
                return SyncStep::Retry();
            }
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
            const asset::TextureReferenceKey reference(m_effective->texturePaths[i], m_effective->textureHashes[i]);
            m_viewTextures[i] = resolver.ResolveGpu(m_resources, reference, texturePixels);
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
        if (runtimeTextures.empty()) {
            return;
        }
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
        material->textures.assign(m_viewTextures.begin(), m_viewTextures.end());
        if (!LayoutCurrent()) {
            return SyncStep::Retry();
        }
        // ほとんどの材質は前のフレームと同じ中身になる。同じなら GPU へは送り直さない。
        material->UploadIfChanged(m_resources, *m_effective->descriptor, viewBytes);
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
        if (Slot().ReadAuthoring() == m_slotSnapshot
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
    renderer::ShaderEpoch m_epoch;                               ///< 試行開始時の資源の世代とシェーダーの版。
    bool m_preparationMatches = false;                           ///< 準備済みの既定値が今回のシェーダーと一致するか。
    renderer::ResourceHandle<renderer::ShaderTag> m_shaderHandle; ///< 解決したシェーダー。
    renderer::ShaderVertexContract m_vertex{};                   ///< シェーダーの頂点契約。
    std::shared_ptr<const renderer::ShaderDescriptor> m_descriptor; ///< シェーダーの記述子。
    std::shared_ptr<const material_detail::EffectiveMaterialTemplate> m_previous;  ///< スロットが保持していた前回のテンプレート。
    std::shared_ptr<const material_detail::EffectiveMaterialTemplate> m_effective; ///< 今回使うテンプレート。
    std::optional<OwnedMaterialParameterSnapshot> m_viewParameters; ///< パラメーターの所有する写し。
    std::array<renderer::ResourceHandle<renderer::TextureTag>, asset::kMaterialTextureSlotNames.size()> m_viewTextures{}; ///< 解決したテクスチャ。
};

} // namespace

renderer::Material* SyncMaterialSlotPrepared(MaterialComponent& mc, size_t slotIndex,
    renderer::ResourceManager& resources, bool preferSkinnedFallback, float screenPixels,
    const PreparedMaterialParams* prepared)
{
    return MaterialSlotSynchronizer(mc, slotIndex, resources, preferSkinnedFallback, screenPixels, prepared).Run();
}

} // namespace fbzz::scene
