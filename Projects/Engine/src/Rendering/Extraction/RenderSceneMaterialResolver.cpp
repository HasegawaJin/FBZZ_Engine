/// @file    RenderSceneMaterialResolver.cpp
/// @brief   抽出中の材質能力、初期パラメーターと同期済みバインディングを共有する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneMaterialResolver.hpp"
#include "MaterialSlotCache.hpp"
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
#include <string_view>
#include <utility>

namespace fbzz::scene {

namespace {

/// @brief 単体実行だけが所有する判定表。GPU リソースや材質原本は保持しない。
struct StandaloneShaderMetadata {
    uint64_t owner = 0; ///< 対象のリソース管理先。0 は無効。
    asset::AssetCacheStamp stamp; ///< capabilities を作った時点の版。
    std::unordered_map<std::string, bool> capabilities; ///< 宣言から判定した GBuffer 互換性。
};

/// @note 単体実行の初期化・ビュー抽出・終了は同じスレッドで行う。別スレッドは通常の再照合に戻る。
thread_local StandaloneShaderMetadata standaloneMetadata;

bool ReadShaderMetadata(const std::string& path, const asset::AssetCacheStamp& stamp)
{
    auto& cache = standaloneMetadata;
    const bool reuse = cache.owner != 0 && cache.owner == stamp.shaders.resources.GetInstanceId();
    if (reuse) {
        if (cache.stamp.Advance(stamp)) {
            cache.capabilities.clear();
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

RenderMaterialResolver::RenderMaterialResolver(renderer::ResourceManager& resources)
    : m_resources(resources), m_capabilitiesStamp(asset::AssetCacheStamp::Current(resources)) {}

void RenderMaterialResolver::ApplySlotState(MaterialSlot& slot, renderer::RenderMaterial& output, bool useLoadedShader)
{
    auto& state = material_detail::CurrentSlotState(slot);
    output.capabilities.blend = state.blend;
    output.capabilities.advancedLobe = state.advancedLobe;
    // 材質が解決できていないものは、何で描かれるか分からないので GBuffer へ入れない。
    output.capabilities.gbufferEquivalentShader = state.asset && SupportsGBuffer(state, useLoadedShader ? slot.material.get() : nullptr);
    output.renderQueue = state.renderQueue;
    output.doubleSided = state.doubleSided;
    output.depthBias = state.depthBias;
    output.depthBiasSlope = state.depthBiasSlope;
}

bool RenderMaterialResolver::SupportsGBuffer(material_detail::SlotRenderState& state, const renderer::Material* loadedMaterial)
{
    // 能力は、シェーダーの読み直し・作り直し・返却のときだけ変わる。読んだシェーダーが生きている間は、前の答えを使う。
    if (state.shaderEpoch.IsCurrent(m_resources) && m_resources.IsLive(state.shader)) {
        return state.supportsGBuffer;
    }

    // 描画に使うシェーダーがロード済みなら、同じリソースが公開した能力を使う。
    const auto& shaderPath = state.asset->Data().shaderPath;
    const bool usesLoadedShader = loadedMaterial && !shaderPath.empty() && loadedMaterial->shaderPath == shaderPath
        && m_resources.IsLive(loadedMaterial->shader);
    const ShaderSupport support = usesLoadedShader
        ? ShaderSupport{ loadedMaterial->shader, m_resources.Shaders().GetCapabilities(loadedMaterial->shader).SupportsGBuffer() }
        : FindShaderSupport(shaderPath);
    state.shader = support.shader;
    state.shaderEpoch = renderer::ShaderEpoch::Current(m_resources);
    state.supportsGBuffer = support.supportsGBuffer;
    return support.supportsGBuffer;
}

const RenderMaterialResolver::ShaderSupport& RenderMaterialResolver::FindShaderSupport(const std::string& shaderPath)
{
    // 判定はシェーダーごとに 1 回だけ行う。再ロード後の古い判定は使わない。
    if (m_capabilitiesStamp.Advance(asset::AssetCacheStamp::Current(m_resources))) {
        m_shaderCapabilities.clear();
    }
    const auto found = m_shaderCapabilities.find(shaderPath);
    if (found != m_shaderCapabilities.end()) {
        return found->second;
    }

    // 材質アセットを共有するスロットは自分の材質を持たない。それでも読み込み済みなら能力は分かっている。
    ShaderSupport support;
    const auto loaded = m_resources.Shaders().Find(shaderPath);
    if (m_resources.IsLive(loaded)) {
        support = { loaded, m_resources.Shaders().GetCapabilities(loaded).SupportsGBuffer() };
    }
    else {
        // 未ロードのときだけ、宣言をファイルから確認する。
        support.supportsGBuffer = ReadShaderMetadata(shaderPath, m_capabilitiesStamp);
    }
    return m_shaderCapabilities.emplace(shaderPath, support).first->second;
}

bool RenderMaterialResolver::IsCurrentDefaults(const std::shared_ptr<const MaterialDefaults>& defaults, const DefaultsKey& key)
{
    return defaults && defaults->prepared.source == key.source && defaults->prepared.shaderEpoch == key.shaderEpoch;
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
    prepared.shaderEpoch = key.shaderEpoch;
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
    const DefaultsKey key{ snapshot, renderer::ShaderEpoch::Current(resources) };
    if (!inserted && IsCurrentDefaults(cached.defaults, key)) {
        return &cached.defaults->prepared;
    }

    // 原本と資源世代を識別する有界のキャッシュ。GPU の束縛と上書きは引き続き抽出ごとに解決する。
    // スレッド内の共有キャッシュ: 同じ原本の既定値を別の抽出でも使い回す。
    // 鍵は原本の番地。値が原本を所有するので、覚えている間に同じ番地が別の原本へ使い回されることはない。
    constexpr size_t SHARED_DEFAULTS_CAPACITY = 1024;
    static thread_local std::unordered_map<const void*, std::shared_ptr<const MaterialDefaults>> defaultsCache;
    const auto shared = defaultsCache.find(snapshot.get());
    std::shared_ptr<const MaterialDefaults> defaults = shared != defaultsCache.end() && IsCurrentDefaults(shared->second, key)
        ? shared->second : nullptr;
    if (!defaults) {
        auto candidate = BuildDefaults(key, resources);
        if (!candidate) {
            return nullptr;
        }

        // 公開前の再検証: ロード中に資源や材質が変わっていれば、作った既定値を公開しない。
        // シェーダーロード中の再入編集で古くなったレイアウトは公開しない。
        if (!key.shaderEpoch.IsCurrent(resources) || asset::ReadMaterialAuthoring(handle) != snapshot
            || component.SlotAt(slotIndex).ReadAuthoring() != slotSnapshot || component.SlotAt(slotIndex).GetMaterialAsset() != handle) {
            return nullptr;
        }
        defaults = std::move(candidate);

        // 材質を編集するたびに原本は増える。上限に達したら、もう誰も使っていない原本の分から捨てる。
        if (defaultsCache.size() >= SHARED_DEFAULTS_CAPACITY) {
            std::erase_if(defaultsCache, [](const auto& entry) { return entry.second->prepared.source.use_count() == 1; });
        }
        if (defaultsCache.size() >= SHARED_DEFAULTS_CAPACITY) {
            defaultsCache.clear();
        }
        defaultsCache[snapshot.get()] = defaults;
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
        if (entry.skinned == skinned && entry.textureRequest == textureRequest && entry.shaderEpoch.IsCurrent(resources)) {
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
    cached.synchronized.push_back({material, renderer::ShaderEpoch::Current(resources),
        cached.defaults->hasTextureRequests ? std::bit_cast<uint32_t>(screenPixels) : 0, skinned});
}

bool RenderMaterialResolver::CopyUnchanged(MaterialComponent& component, size_t slotIndex, renderer::ResourceManager& resources,
    bool skinned, float screenPixels, renderer::RenderMaterial& output)
{
    // 共有できる既定値は、続く同じ材質の物体へも渡す。登録先は Prepare が用意する。
    const bool shareable = CanShareSynchronization(component.SlotAt(slotIndex));
    if (shareable && !Prepare(component, slotIndex, resources, skinned)) {
        return false;
    }
    if (!CopyUnchangedSlotMaterial(component, slotIndex, resources, skinned, screenPixels, output)) {
        return false;
    }
    RememberSynchronized(component.SlotAt(slotIndex), resources, skinned, screenPixels, output, TexturedDefaultSharing::Allow);
    return true;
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
    if (prepared.shaderEpoch.IsCurrent(resources) && (vertex == renderer::ShaderVertexContract::STANDARD_SURFACE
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
