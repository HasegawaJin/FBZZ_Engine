/// @file    RenderSceneMaterialResolver.cpp
/// @brief   抽出中の材質能力、初期パラメーターと同期済みバインディングを共有する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneMaterialResolver.hpp"
#include "StandaloneShaders.hpp"

#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Engine/Rendering/Passes/GeometryRoute.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <string_view>
#include <utility>

namespace fbzz::scene {

namespace {

/// @brief 単体実行だけが所有する判定表。GPU リソースや材質原本は保持しない。
struct StandaloneShaderMetadata {
    uint64_t owner = 0; ///< 対象のリソース管理先。0 は無効。
    renderer::ResourceEpoch epoch{}; ///< GPU リソースの世代。
    uint64_t shaderVersion = 0; ///< シェーダー再読込の版。
    uint64_t databaseRevision = 0; ///< GUID とパスの対応表の版。
    int assetGeneration = -1; ///< アセット差し替えの世代。
    std::unordered_map<std::string, bool> capabilities; ///< 宣言から判定した GBuffer 互換性。
};

/// @note 単体実行の初期化・ビュー抽出・終了は同じスレッドで行う。別スレッドは通常の再照合に戻る。
thread_local StandaloneShaderMetadata standaloneMetadata;

bool ReadShaderMetadata(const std::string& path, uint64_t owner, renderer::ResourceEpoch epoch,
    uint64_t shaderVersion, int assetGeneration)
{
    auto& cache = standaloneMetadata;
    const bool reuse = owner != 0 && owner == cache.owner;
    if (reuse) {
        const uint64_t revision = asset::AssetDatabase::Revision();
        if (cache.epoch != epoch || cache.shaderVersion != shaderVersion
            || cache.assetGeneration != assetGeneration || cache.databaseRevision != revision) {
            cache.capabilities.clear();
            cache.epoch = epoch;
            cache.shaderVersion = shaderVersion;
            cache.assetGeneration = assetGeneration;
            cache.databaseRevision = revision;
        }
        if (const auto found = cache.capabilities.find(path); found != cache.capabilities.end()) {
            return found->second;
        }
    }

    FBZZ_PROFILE_SCOPE("RenderSceneExtractor::ShaderCapabilities");
    const bool supported = IsGBufferEquivalentShader(path);
    constexpr size_t MAX_CACHED_SHADERS = 512;
    if (reuse && cache.capabilities.size() < MAX_CACHED_SHADERS) {
        cache.capabilities.emplace(path, supported);
    }
    return supported;
}

} // namespace

void ReleaseStandaloneShaders(renderer::ResourceManager& resources)
{
    if (standaloneMetadata.owner == resources.GetInstanceId()) {
        standaloneMetadata = {};
    }
}

void render_extraction_detail::EnableStaticShaderMetadata(renderer::ResourceManager& resources)
{
    standaloneMetadata = {};
    standaloneMetadata.owner = resources.GetInstanceId();
}

} // namespace fbzz::scene

namespace fbzz::scene::render_extraction_detail {

RenderMaterialResolver::RenderMaterialResolver(renderer::ResourceManager* resources)
    : m_resources(resources), m_resourceOwner(resources ? resources->GetInstanceId() : 0),
      m_epoch(resources ? resources->Lifetime().CurrentEpoch() : renderer::ResourceEpoch{}),
      m_shaderVersion(resources ? resources->Shaders().Version() : 0),
      m_assetGeneration(asset::AssetManager::GetAssetGeneration()) {}

renderer::GeometryMaterialInput RenderMaterialResolver::ReadSlotCapabilities(const MaterialSlot& slot)
{
    const auto slotSnapshot = slot.ReadAuthoring();
    const auto snapshot = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
    return ExtractCapabilities(slotSnapshot->Data(), snapshot);
}

void RenderMaterialResolver::ApplySlotState(const MaterialSlot& slot, renderer::RenderMaterial& output, bool useLoadedShader)
{
    const auto slotSnapshot = slot.ReadAuthoring();
    const auto snapshot = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
    const auto& values = slotSnapshot->Data();
    const auto* material = snapshot ? &snapshot->Data() : nullptr;
    output.capabilities = ExtractCapabilities(values, snapshot, useLoadedShader ? slot.material.get() : nullptr);
    output.renderQueue = values.hasRenderQueueOverride ? values.renderQueueOverride
        : values.hasPresentationDefaults ? values.presentationRenderQueue
        : material ? material->renderQueue : renderer::RenderQueue::GEOMETRY;
    output.doubleSided = values.hasDoubleSidedOverride ? values.doubleSidedOverride
        : values.hasPresentationDefaults ? values.presentationDoubleSided
        : material && material->doubleSided;
    output.depthBias = material ? material->depthBias : 0;
    output.depthBiasSlope = material ? material->depthBiasSlope : 0.0f;
}

renderer::GeometryMaterialInput RenderMaterialResolver::ExtractCapabilities(const MaterialSlotAuthoring& slot,
    const asset::MaterialAsset::AuthoringSnapshotPtr& snapshot, const renderer::Material* loadedMaterial)
{
    const auto* material = snapshot ? &snapshot->Data() : nullptr;
    if (!material) {
        return ExtractGeometryMaterial(slot, nullptr, false);
    }
    const bool shaderSupportsGBuffer = [&] {
        // 描画に使うシェーダーがロード済みなら、同じリソースが公開した能力を使う。
        if (m_resources && loadedMaterial && !material->shaderPath.empty() && loadedMaterial->shaderPath == material->shaderPath
            && m_resources->Get(loadedMaterial->shader)) {
            return m_resources->Shaders().GetCapabilities(loadedMaterial->shader).SupportsGBuffer();
        }

        // 未ロードのシェーダーは宣言を確認し、再ロード後の古い判定を使わないようにする。
        RefreshCapabilitiesEpoch();
        auto found = m_shaderCapabilities.find(material->shaderPath);
        if (found == m_shaderCapabilities.end()) {
            const bool supported = ReadShaderMetadata(material->shaderPath, m_resourceOwner,
                m_epoch, m_shaderVersion, m_assetGeneration);
            found = m_shaderCapabilities.emplace(material->shaderPath, supported).first;
        }
        return found->second;
    }();

    // ローブを変更できる上書きがあれば、スロットの現在値を評価する。
    if (!slot.paramOverrides.empty() || slot.hasBlendModeOverride) {
        return ExtractGeometryMaterial(slot, material, shaderSupportsGBuffer);
    }

    using Snapshot = asset::MaterialAsset::AuthoringSnapshotPtr;
    struct CachedLobe {
        std::weak_ptr<Snapshot::element_type> source; ///< 判定元の材質原本。原本の所有期間は延長しない。
        bool advanced = false; ///< 材質原本の拡張ローブ有無。
    };
    constexpr size_t LOBE_CACHE_CAPACITY = 257;
    static thread_local std::array<CachedLobe, LOBE_CACHE_CAPACITY> lobes;
    auto& entry = lobes[std::hash<Snapshot>{}(snapshot) % lobes.size()];
    if (entry.source.owner_before(snapshot) || snapshot.owner_before(entry.source)) {
        const auto input = ExtractGeometryMaterial(slot, material, shaderSupportsGBuffer);
        entry = {snapshot, input.advancedLobe};
        return input;
    }
    return {.blend = material->blendMode, .gbufferEquivalentShader = shaderSupportsGBuffer, .advancedLobe = entry.advanced};
}

void RenderMaterialResolver::RefreshCapabilitiesEpoch()
{
    const auto owner = m_resources ? m_resources->GetInstanceId() : 0;
    const auto epoch = m_resources ? m_resources->Lifetime().CurrentEpoch() : renderer::ResourceEpoch{};
    const auto shader = m_resources ? m_resources->Shaders().Version() : 0;
    const auto assets = asset::AssetManager::GetAssetGeneration();
    if (m_resourceOwner == owner && m_epoch == epoch && m_shaderVersion == shader && m_assetGeneration == assets) {
        return;
    }
    m_resourceOwner = owner;
    m_epoch = epoch;
    m_shaderVersion = shader;
    m_assetGeneration = assets;
    m_shaderCapabilities.clear();
}

bool RenderMaterialResolver::IsCurrentDefaults(const std::shared_ptr<const MaterialDefaults>& defaults, const DefaultsKey& key)
{
    return defaults && defaults->prepared.source == key.source && defaults->prepared.resourceOwner == key.resourceOwner
        && defaults->prepared.resourceEpoch == key.resourceEpoch && defaults->prepared.shaderVersion == key.shaderVersion;
}

std::shared_ptr<RenderMaterialResolver::MaterialDefaults> RenderMaterialResolver::BuildDefaults(
    const DefaultsKey& key, renderer::ResourceManager& resources)
{
    // 既定値の構築: シェーダーを読み込み、定数バッファの既定値に材質アセットの値を重ねて、バイト列とコピー計画を作る。
    const auto& values = key.source->Data();
    auto candidate = std::make_shared<MaterialDefaults>();
    auto& prepared = candidate->prepared;
    prepared.source = key.source;
    prepared.shaderPath = values.shaderPath;
    prepared.resourceOwner = key.resourceOwner;
    prepared.resourceEpoch = key.resourceEpoch;
    prepared.shaderVersion = key.shaderVersion;
    prepared.shader = resources.Shaders().LoadForScene(values.shaderPath);
    const auto* shader = resources.Get(prepared.shader);
    if (!shader) {
        return nullptr;
    }
    {
        FBZZ_PROFILE_SCOPE("RenderSceneExtractor::MaterialDefaultsBuild");
        prepared.descriptor = shader->ShareDescriptor();
        if (!prepared.descriptor) {
            prepared.descriptor = std::make_shared<const renderer::ShaderDescriptor>(shader->GetDescriptor());
        }
        const auto vertex = resources.Shaders().GetCapabilities(prepared.shader).vertex;
        prepared.standardDescriptorVerified = vertex == renderer::ShaderVertexContract::STANDARD_SURFACE
            || vertex == renderer::ShaderVertexContract::STANDARD_SKINNED;
        prepared.bytes.assign(prepared.descriptor->cbufferSize, 0u);
        asset::InitDefaultMaterialParams(*prepared.descriptor, prepared.bytes);
        asset::ApplyMaterialAssetParams(values, *prepared.descriptor, prepared.bytes);
        if (prepared.standardDescriptorVerified) {
            candidate->copyPlan.emplace(*prepared.descriptor);
        }
    }
    candidate->hasTextureRequests = std::any_of(values.textures.begin(), values.textures.end(),
        [](const auto& entry) { return !entry.second.empty(); });
    return candidate;
}

const PreparedMaterialParams* RenderMaterialResolver::Prepare(MaterialComponent& component, size_t slotIndex,
    renderer::ResourceManager& resources, bool skinned)
{
    // 材質の取得と適格判定: 材質アセットを読み、シェーダーが無い・RenderPath が Auto でない・メッシュ種別が合わない材質は対象外にする。
    const auto& slot = component.SlotAt(slotIndex);
    const auto slotSnapshot = slot.ReadAuthoring();
    const auto handle = slot.GetMaterialAsset();
    const auto snapshot = asset::ReadMaterialAuthoring(handle);
    if (!snapshot) {
        return nullptr;
    }
    const auto& values = snapshot->Data();
    if (values.shaderPath.empty() || values.renderPath != asset::RenderPath::Auto
        || (skinned && values.meshType == asset::MeshType::Surface)
        || (!skinned && values.meshType == asset::MeshType::Skinned)) {
        return nullptr;
    }
    // 準備済みの再利用: 同じ原本・資源・シェーダー版で準備済みならそのまま返す。
    auto [found, inserted] = m_prepared.try_emplace(snapshot);
    auto& cached = found->second;
    const DefaultsKey key{ snapshot, resources.GetInstanceId(), resources.Lifetime().CurrentEpoch(), resources.Shaders().Version() };
    if (!inserted && IsCurrentDefaults(cached.defaults, key)) {
        return &cached.defaults->prepared;
    }

    // 原本と資源世代を識別する有界のキャッシュ。GPU の束縛と上書きは引き続き抽出ごとに解決する。
    // スレッド内の共有キャッシュ: 同じ原本の既定値を別の抽出でも使い回し、環境変数で無効にもできる。
    static const bool shareDefaults = [] {
        const char* mode = std::getenv("FBZZ_MATERIAL_DEFAULTS_CACHE");
        return !mode || std::string_view{mode} != "0";
    }();
    constexpr size_t SHARED_DEFAULTS_CAPACITY = 257;
    static thread_local std::array<std::shared_ptr<const MaterialDefaults>, SHARED_DEFAULTS_CAPACITY> defaultsCache;
    const auto index = std::hash<asset::MaterialAsset::AuthoringSnapshotPtr>{}(snapshot) % defaultsCache.size();
    std::shared_ptr<const MaterialDefaults> defaults = shareDefaults && IsCurrentDefaults(defaultsCache[index], key)
        ? defaultsCache[index] : nullptr;
    if (!defaults) {
        auto candidate = BuildDefaults(key, resources);
        if (!candidate) {
            return nullptr;
        }

        // 公開前の再検証: ロード中に資源や材質が変わっていれば、作った既定値を公開しない。
        // シェーダーロード中の再入編集で古くなったレイアウトは公開しない。
        if (key.resourceOwner != resources.GetInstanceId() || !key.resourceEpoch.IsCurrent(resources)
            || key.shaderVersion != resources.Shaders().Version() || asset::ReadMaterialAuthoring(handle) != snapshot
            || component.SlotAt(slotIndex).ReadAuthoring() != slotSnapshot || component.SlotAt(slotIndex).GetMaterialAsset() != handle) {
            return nullptr;
        }
        defaults = std::move(candidate);
        if (shareDefaults) {
            defaultsCache[index] = defaults;
        }
    }

    // キャッシュの更新: 既定値を保持し、旧い束縛と同期の結果を捨てる。
    cached.defaults = std::move(defaults);
    cached.packedVariants.clear();
    cached.synchronized.clear();
    return &cached.defaults->prepared;
}

bool RenderMaterialResolver::CopySynchronized(const MaterialSlot& slot, renderer::ResourceManager& resources, bool skinned,
    float screenPixels, renderer::RenderMaterial& output, TexturedDefaultSharing sharing) const
{
    const bool shareTexturedDefaults = sharing == TexturedDefaultSharing::Allow;
    if (!CanShareSynchronization(slot)) {
        return false;
    }
    const auto snapshot = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
    const auto found = m_prepared.find(snapshot);
    if (found == m_prepared.end() || !found->second.defaults
        || (found->second.defaults->hasTextureRequests && !shareTexturedDefaults)) {
        return false;
    }
    const uint32_t textureRequest = found->second.defaults->hasTextureRequests ? std::bit_cast<uint32_t>(screenPixels) : 0;
    for (const auto& entry : found->second.synchronized) {
        if (entry.skinned == skinned && entry.textureRequest == textureRequest
            && entry.shaderVersion == resources.Shaders().Version()
            && entry.resourceEpoch.IsCurrent(resources)) {
            output = entry.material;
            return true;
        }
    }
    return false;
}

void RenderMaterialResolver::RememberSynchronized(const MaterialSlot& slot, renderer::ResourceManager& resources, bool skinned,
    float screenPixels, const renderer::RenderMaterial& material, TexturedDefaultSharing sharing)
{
    const bool shareTexturedDefaults = sharing == TexturedDefaultSharing::Allow;
    if (!material.valid || !material.paramsBuffer.IsValid() || !CanShareSynchronization(slot)) {
        return;
    }
    const auto snapshot = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
    const auto found = m_prepared.find(snapshot);
    if (found == m_prepared.end() || !found->second.defaults || material.shader != found->second.defaults->prepared.shader
        || (found->second.defaults->hasTextureRequests && !shareTexturedDefaults)) {
        return;
    }
    auto& cached = found->second;
    // 上限を超える投影サイズは通常経路で処理し、キャッシュの都合で要求解像度を丸めない。
    constexpr size_t MAXIMUM_SYNCHRONIZED_VARIANTS = 32;
    if (cached.synchronized.size() >= MAXIMUM_SYNCHRONIZED_VARIANTS) {
        return;
    }
    cached.synchronized.push_back({material, resources.Shaders().Version(), resources.Lifetime().CurrentEpoch(),
        cached.defaults->hasTextureRequests ? std::bit_cast<uint32_t>(screenPixels) : 0, skinned});
}

bool RenderMaterialResolver::CopyPacked(const MaterialSlot& slot, const renderer::Material& source, renderer::RenderMaterial& output,
    const renderer::ResourceManager& resources, const GBufferCopyPlan*& copyPlan,
    const renderer::ShaderDescriptor*& layout)
{
    copyPlan = nullptr;
    layout = nullptr;
    const auto snapshot = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
    const auto found = m_prepared.find(snapshot);
    if (found == m_prepared.end()) {
        return false;
    }
    const auto shaderVersion = resources.Shaders().Version();
    for (const auto& packed : found->second.packedVariants) {
        if (packed.shaderVersion != shaderVersion || packed.shader != source.shader || packed.sourceBytes != source.paramData) {
            continue;
        }
        output.gbufferParams = packed.params;
        output.directGBufferParams = packed.direct;
        return true;
    }
    const auto& defaults = found->second.defaults;
    if (!defaults) {
        return false;
    }
    const auto& prepared = defaults->prepared;
    const auto vertex = output.shaderCapabilities.vertex;
    const bool matchingCopyPlan = defaults->copyPlan && prepared.descriptor && prepared.shader == source.shader;
    if (!matchingCopyPlan) {
        return false;
    }
    const bool currentShaderLayout = prepared.resourceOwner == resources.GetInstanceId()
        && prepared.resourceEpoch.IsCurrent(resources) && prepared.shaderVersion == shaderVersion;
    if (currentShaderLayout && (vertex == renderer::ShaderVertexContract::STANDARD_SURFACE
        || vertex == renderer::ShaderVertexContract::STANDARD_SKINNED)) {
        // ポインターはこの抽出のキャッシュを参照し、コールバックを挟まないレイアウト照合にだけ使う。
        copyPlan = &*defaults->copyPlan;
        layout = prepared.descriptor.get();
    }
    return false;
}

void RenderMaterialResolver::RememberPacked(const MaterialSlot& slot, const renderer::Material& source, const renderer::RenderMaterial& output,
    uint64_t shaderVersion)
{
    const auto snapshot = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
    const auto found = m_prepared.find(snapshot);
    if (found == m_prepared.end()) {
        return;
    }
    auto& variants = found->second.packedVariants;
    // 固有上書きが大量にあるassetは通常経路へ戻し、同値共有のための追加メモリをasset当たり32種類へ制限する。
    constexpr size_t MAXIMUM_PACKED_VARIANTS = 32;
    if (variants.size() >= MAXIMUM_PACKED_VARIANTS) {
        return;
    }
    variants.push_back({source.shader, shaderVersion, source.paramData, output.gbufferParams, output.directGBufferParams});
}

bool RenderMaterialResolver::CanShareSynchronization(const MaterialSlot& slot)
{
    const auto& values = slot.Authoring();
    return slot.runtimeTextureOverrides.empty() && values.paramOverrides.empty() && values.integerParamOverrides.empty() && values.textureOverrides.empty()
        && values.presentationParamDefaults.empty() && values.presentationTextureDefaults.empty()
        && !values.hasPresentationDefaults && !values.hasPresentationMaterialOverride
        && !values.hasBlendModeOverride && !values.hasDoubleSidedOverride && !values.hasRenderQueueOverride;
}

}
