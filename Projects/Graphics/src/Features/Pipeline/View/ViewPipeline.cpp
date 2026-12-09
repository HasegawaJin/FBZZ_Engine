/// @file    ViewPipeline.cpp
/// @brief   ビューの資源宣言と描画・ポスト処理パスの構成。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
#include <Graphics/Features/Pipeline/PipelineRequestSubmission.hpp>
#include <Graphics/Features/Geometry/Effects/DecalDepthCopyPass.hpp>
#include <Graphics/Features/Geometry/Effects/DecalPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Features/Geometry/ObjectMaskPass.hpp>
#include <Graphics/Features/Geometry/VelocityPass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumResources.hpp>
#include <Graphics/Features/Geometry/Effects/MeshTrailRenderPass.hpp>
#include <Graphics/Features/Geometry/Effects/TrailRenderPass.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderPassInjectionPoint.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Logger/Logger.hpp>
#include "../../PostProcess/PostProcessGraphPasses.hpp"
#include "../../../RHI/Resources/Buffers/BufferStateReadScope.hpp"
#include "TaaDepthWitness.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string_view>
#include <utility>

namespace fbzz::renderer {
namespace {

void AppendTaaFloat(std::vector<uint64_t>& witness, float value)
{
    // float のビット列を、そのまま 32 ビットの整数として「証明の列」(witness) の末尾へ追加する。値が少しでも違えば、列も違う値になる。
    witness.push_back(std::bit_cast<uint32_t>(value));
}

template<typename Tag>
void AppendTaaHandle(std::vector<uint64_t>& witness, ResourceHandle<Tag> handle)
{
    // 資源のハンドル (世代と番号) を 1 つの 64 ビット値にして、証明の列へ追加する。別の資源に差し替わったことを検出するために使う。
    witness.push_back((static_cast<uint64_t>(handle.gen) << 32u) | handle.id);
}

bool AppendTaaWorld(std::vector<uint64_t>& witness, const math::Matrix4& matrix)
{
    // ワールド行列の 16 個の値を、証明の列へ追加する。NaN や無限大の値があれば false (証明できない)。
    for (const auto& row : matrix.m) {
        for (const float value : row) {
            if (!std::isfinite(value)) {
                return false;
            }
            AppendTaaFloat(witness, value);
        }
    }
    return true;
}

/// @note 葉の風を使わない標準頂点だけを静止扱いし、alpha clip は全定数と実テクスチャ内容版まで比較する。
/// @see Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl GBufferVS / PSMain; Assets/Shaders/Material/Surface/PBR.hlsl VSMain / PSMain.
bool AppendTaaDepthMaterial(std::vector<uint64_t>& witness, const RenderMaterial& material,
    ResourceManager& resources)
{
    // 材質が深度に与える影響を、証明の列へ追加する。この列が前フレームと同じなら、深度も同じとみなせる。
    // 風で揺れる葉は時間で位置が変わるので静止とは言えず、false を返す。アルファの切り抜きは全定数とテクスチャの内容の版まで記録する。
    const auto& contract = material.shaderCapabilities;
    const bool standardOpaque = contract.vertex == ShaderVertexContract::STANDARD_SURFACE
        && contract.HasOpaqueOutput();
    const bool standardClip = contract.vertex == ShaderVertexContract::STANDARD_SURFACE
        && contract.SupportsGBuffer() && material.capabilities.gbufferEquivalentShader;
    if (!material.valid || (!standardOpaque && !standardClip)) {
        return false;
    }
    // 材質の GBuffer 用パラメーターから、葉の風の強さを読み出す。0 でなければ、深度が時間で変わるので、静止の証明には使えない。
    float leafWindStrength;
    std::memcpy(&leafWindStrength, material.gbufferParams.data()+68, sizeof(leafWindStrength));
    // 同じ材質値でも風は時刻で位置を変えるため、静止した深度履歴の証明には使えない。
    /// @see Assets/Shaders/Rendering/LeafWind.hlsli FbzzLeafWind sampleTime.
    if (!std::isfinite(leafWindStrength) || leafWindStrength!=0.0f) {
        return false;
    }
    // シェーダー・材質の種類・ブレンド・レンダーキュー・深度バイアス・材質の定数を証明の列へ追加する。
    AppendTaaHandle(witness, material.shader);
    witness.push_back(static_cast<uint64_t>(contract.vertex));
    witness.push_back(static_cast<uint64_t>(contract.surface));
    witness.push_back(static_cast<uint64_t>(contract.opacity));
    witness.push_back(static_cast<uint64_t>(contract.variants));
    witness.push_back(static_cast<uint64_t>(contract.preview));
    witness.push_back(static_cast<uint64_t>(material.capabilities.blend));
    witness.push_back(material.capabilities.gbufferEquivalentShader);
    witness.push_back(material.capabilities.advancedLobe);
    witness.push_back(material.doubleSided);
    witness.push_back(static_cast<uint32_t>(material.renderQueue));
    witness.push_back(static_cast<uint32_t>(material.depthBias));
    AppendTaaFloat(witness, material.depthBiasSlope);
    const auto parameters = std::bit_cast<std::array<uint64_t, 12>>(material.gbufferParams);
    witness.insert(witness.end(), parameters.begin(), parameters.end());
    // 基準色・UV・テクスチャのマスクは gbufferParams に含まれる。切り抜きのしきい値だけは拡張の抽出で変わるので別に積む。
    AppendTaaFloat(witness, material.alphaCutoff);
    // 材質のテクスチャは、ハンドルと内容の版 (中身が変わるたびに増える番号) を記録する。版が 0 のものは、内容が確定していないので証明できない。
    for (const auto handle : material.textures) {
        AppendTaaHandle(witness, handle);
        if (!handle.IsValid()) {
            witness.push_back(0u);
            continue;
        }
        const auto* texture = resources.Get(handle);
        if (!texture) {
            return false;
        }
        const auto version = texture->GetContentVersion();
        if (version == 0) {
            return false;
        }
        witness.push_back(version);
    }
    return true;
}

}
namespace taa_depth_detail {
namespace {

/// @brief 動的に作られる形状 (地形・水・繊維・インスタンス) や追加のパス (カスタム・パーティクル・トレイル・デカール) があるか。あれば深度の再利用を証明できない。
bool HasUnprovableContent(const auto& view)
{
    const bool hasProceduralGeometry = !view.terrains.empty() || !view.water.empty() || !view.fibers.empty()
        || !view.instances.empty();
    const bool hasAdditionalPasses = !view.customPost.empty() || !view.particles.empty()
        || !view.trails.empty() || !view.meshTrails.empty() || !view.decals.empty();
    return hasProceduralGeometry || hasAdditionalPasses;
}

/// @brief オブジェクト 1 つぶんを証明の列へ記録する。スキニングや、アイテムの範囲が不正なら記録できず false。
bool AppendDepthObject(std::vector<uint64_t>& witness, const RenderObject& object, const RenderInputs& input)
{
    if (object.skinned || object.firstItem > input.items.size()
        || object.itemCount > input.items.size() - object.firstItem) {
        return false;
    }
    witness.push_back(object.sourceIndex);
    witness.push_back(object.sourceGeneration);
    witness.push_back(object.firstItem);
    witness.push_back(object.itemCount);
    witness.push_back(object.layer);
    witness.push_back(object.lodVisible);
    witness.push_back(object.colorEligible);
    witness.push_back(object.castShadows);
    AppendTaaFloat(witness, object.lodDither);
    AppendTaaFloat(witness, object.boundsCenter.x);
    AppendTaaFloat(witness, object.boundsCenter.y);
    AppendTaaFloat(witness, object.boundsCenter.z);
    AppendTaaFloat(witness, object.boundsRadius);
    AppendTaaFloat(witness, object.leafWindBoundsPadding);
    if (!std::isfinite(object.leafWindBoundsPadding) || object.leafWindBoundsPadding!=0.0f) {
        return false;
    }
    AppendTaaFloat(witness, object.sortPosition.x);
    AppendTaaFloat(witness, object.sortPosition.y);
    AppendTaaFloat(witness, object.sortPosition.z);
    if (!AppendTaaWorld(witness, object.world)) {
        return false;
    }
    return true;
}

/// @brief アイテム 1 つぶん (1 メッシュの 1 材質) を証明の列へ記録する。半透明は深度に影響しないので、ブレンドの種類だけを記録して飛ばす。
bool AppendDepthItem(std::vector<uint64_t>& witness, const auto& item, size_t objectCount, ResourceManager& resources,
    buffer_state_detail::BufferStateReadScope& readScope)
{
    if (item.Geometry().objectIndex >= objectCount) {
        return false;
    }
    witness.push_back(item.Geometry().objectIndex);
    witness.push_back(item.Geometry().materialSlot);
    witness.push_back(item.Geometry().sourceSubmesh);
    witness.push_back(item.visible);
    witness.push_back(item.slotVisible);
    witness.push_back(static_cast<uint64_t>(item.material.capabilities.blend));
    const bool transparent = !IsOpaqueBlend(item.material.capabilities.blend);
    if (transparent) {
        return true;
    }
    if (item.Geometry().deformedVertexBuffer.IsValid() || item.Geometry().preparedSkinning) {
        return false;
    }
    AppendTaaHandle(witness, item.Geometry().vertexBuffer);
    AppendTaaHandle(witness, item.Geometry().indexBuffer);
    witness.push_back(item.Geometry().vertexCount);
    witness.push_back(item.Geometry().indexCount);
    witness.push_back(item.Geometry().vertexStride);
    witness.push_back(item.Geometry().vertexPositionOffset);
    witness.push_back(item.Geometry().reliableOccluder);
    AppendTaaFloat(witness, item.Geometry().boundsCenter.x);
    AppendTaaFloat(witness, item.Geometry().boundsCenter.y);
    AppendTaaFloat(witness, item.Geometry().boundsCenter.z);
    AppendTaaFloat(witness, item.Geometry().boundsRadius);
    AppendTaaFloat(witness, item.Geometry().occluderRadius);
    // 頂点とインデックスのバッファが GPU から書かれない (CPU が書いた静的な) ものか、内容の版が確定しているかを確かめて記録する。
    const std::array<ResourceHandle<BufferTag>, 2> handles{item.Geometry().vertexBuffer, item.Geometry().indexBuffer};
    std::array<BufferResourceState, 2> states{};
    for (const auto handle : handles) {
        BufferResourceMetadata metadata;
        if (!resources.Buffers().GetMetadata(handle, metadata) || metadata.gpuWritable) {
            return false;
        }
    }
    // 一度の CPU drain 境界だけを再利用し、借用 IBuffer::Update を含む実版は各入力から読み直す。
    readScope.Read(handles, states);
    for (const auto& state : states) {
        if (!state.live || state.contentVersion == 0 || state.bindlessUavIndex != UINT32_MAX) {
            return false;
        }
        witness.push_back(state.sizeBytes);
        witness.push_back(state.stride);
        witness.push_back(state.contentVersion);
    }
    if (!AppendTaaDepthMaterial(witness, item.material, resources)) {
        return false;
    }
    return true;
}

} // namespace

/// @note 不透明深度の入力だけを証明する。透明色の静止や新しい多層履歴の保証は含めない。
/// @see Docs/design/shader-capabilities.md
bool BuildDepthWitness(const RenderViewInputs& context, std::vector<uint64_t>& witness)
{
    // 「このビューの不透明な深度が、前フレームと同じである」ことを証明するための列 (witness) を作る。
    // 列が前フレームと完全に一致し、カメラも動いていなければ、TAA は画面が静止していると判断して、履歴をより強く使える。
    // 動的に作られる形状 (地形・水・繊維・インスタンス)、追加のパス (カスタム・パーティクル・トレイル・デカール)、スキニングがあると、証明できないので false を返す。
    // 列に入れるもの: 資源の世代、描画設定 (カリング・距離・サイズ)、全オブジェクトの位置・LOD・可視性、全アイテムのバッファの版と材質。
    witness.clear();
    // 描画入力 (シーンのスナップショット) が無い、またはまだ確定していないなら証明できない。
    const auto input = context.renderInputs;
    if (!input || input->sceneGeneration == 0 || input->snapshotSerial == 0) {
        return false;
    }

    // 通常のメッシュと別の手順で作られる形状や、追加のパスがあれば、深度を再利用できると証明できない。
    if (HasUnprovableContent(input->View())) {
        return false;
    }

    // 描画結果に影響する世代 (資源・シェーダー・シーン) と、ビューの設定を、列へ記録する。
    // 描画結果に影響する管理世代とビュー設定を履歴の照合キーへ記録する。
    auto& resources = context.resources;
    const auto owner = resources.GetInstanceId();
    const ResourceEpoch epoch = resources.Lifetime().CurrentEpoch();
    const auto shaders = resources.Shaders().Version();
    witness.push_back(owner);
    witness.push_back(epoch.GetGeneration());
    witness.push_back(shaders);
    witness.push_back(input->sceneGeneration);
    witness.push_back(context.cullingMask);
    witness.push_back(context.width);
    witness.push_back(context.height);
    witness.push_back(static_cast<uint64_t>(context.settings.viewMode));
    witness.push_back(static_cast<uint64_t>(context.settings.geometryDrawMode));
    witness.push_back(context.settings.gpuInstancing);
    witness.push_back(context.frustumCullingEnabled);
    witness.push_back(context.occlusionCullingEnabled);
    witness.push_back(context.cullDistanceSpherical);
    witness.push_back(context.hasLayerCullDistances);
    AppendTaaFloat(witness, context.cullingBoundsPadding);
    AppendTaaFloat(witness, context.cullMaxDistance);
    AppendTaaFloat(witness, context.smallObjectScreenHeight);
    for (const float distance : context.cullLayerDistances) {
        AppendTaaFloat(witness, distance);
    }
    // 全オブジェクトを記録する。スキニング (骨による変形) や、アイテムの範囲が不正なオブジェクトがあれば証明できない。
    const auto objects = input->Objects();
    witness.push_back(objects.size());
    witness.push_back(input->items.size());
    for (const auto& object : objects) {
        if (!AppendDepthObject(witness, object, *input)) {
            return false;
        }
    }
    // 全アイテム (描画する 1 メッシュの 1 材質ぶん) を記録する。半透明は深度に影響しないので、ブレンドの種類だけを記録して飛ばす。
    buffer_state_detail::BufferStateReadScope readScope(resources, context.commands);
    for (const auto& item : input->items) {
        if (!AppendDepthItem(witness, item, objects.size(), resources, readScope)) {
            return false;
        }
    }
    // 記録している間に入力や世代が変わっていないかを最後に確かめる。
    return input == context.renderInputs && owner == resources.GetInstanceId()
        && epoch.IsCurrent(resources) && shaders == resources.Shaders().Version();
}

}
namespace {

constexpr std::array<std::string_view, 2> CUSTOM_POST_TARGETS{"CustomPostProcess0", "CustomPostProcess1"};

bool HasDisabledPassOverride(const RenderSettings& settings, std::string_view name)
{
    // 設定で、その名前のパスが無効にされているかを調べる。
    return std::any_of(settings.passOverrides.begin(), settings.passOverrides.end(),
        [&](const RenderPassOverride& entry) { return entry.name == name && !entry.enabled; });
}

void DeclareViewTarget(RenderPipeline& pipeline, ResourceManager& resources, std::string_view name,
    ResourceHandle<RenderTargetTag> handle, RenderGraphResourceDesc desc = {})
{
    // ビューが持つ描画先を、名前をつけてレンダーグラフ (パスの依存から実行順を決める仕組み) へ申告する。
    // 幅・高さ・色の枚数・深度の有無は、実際の資源から読み取る。資源がまだ無ければ、他の資源と領域を共有しない設定にする。
    // 実体を読み、解像度や MRT の面数を登録側で再計算しない。
    desc.kind = RenderGraphResourceKind::RenderTarget;
    if (const auto* target = resources.Get(handle)) {
        desc.width = target->GetWidth();
        desc.height = target->GetHeight();
        desc.colorCount = target->GetColorCount();
        desc.withDepth = resources.RenderTargets().GetDepthTexture(handle).IsValid();
    } else {
        desc.allowAliasing = false;
    }
    pipeline.DeclareTarget(name, handle, desc);
}

void DeclareViewComputeTexture(RenderPipeline& pipeline, ResourceManager& resources, std::string_view name,
    ResourceHandle<TextureTag> handle)
{
    // Compute 用のテクスチャ (UAV で書けるテクスチャ) を、名前をつけてレンダーグラフへ申告する。形式は RGBA16F。まだ作られていなくても、名前は先に登録する。
    // CreateComputeTexture で生成する 2D UAV は RGBA16F。未確保でも論理名は残す。
    RenderGraphResourceDesc desc{.kind = RenderGraphResourceKind::Texture, .format = Format::RGBA16F};
    if (const auto* texture = resources.Get(handle)) {
        desc.width = texture->GetWidth();
        desc.height = texture->GetHeight();
    } else {
        desc.allowAliasing = false;
    }
    pipeline.DeclareTexture(name, handle, desc);
}

void DeclareGpuOcclusionResources(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view)
{
    // GPU オクルージョンカリング (隠れて見えない物を GPU で除く処理) に必要な資源を申告する。
    // 遮蔽用の深度、Hi-Z (階層的な深度) のバッファ、間接描画の引数のバッファの 3 つ。パスが無効、または対応していないビューでは、申告しない。
    const auto& settings = context.settings;
    const bool occlusionPassesEnabled = !HasDisabledPassOverride(settings, DEPTH_PREPASS)
        && !HasDisabledPassOverride(settings, BUILD_OCCLUSION_HIZ)
        && !HasDisabledPassOverride(settings, CULL_OCCLUDED_MESHES);
    if (!occlusionPassesEnabled || !SupportsViewGpuOcclusion(context)) {
        return;
    }
    auto& resources = context.resources;
    view.occluderDepth.Ensure(resources, view.width, view.height, CameraDepthTargetDesc(0));
    if (!view.occluderDepth.IsValid()) {
        return;
    }

    DeclareViewTarget(pipeline, resources, OCCLUDER_DEPTH, view.occluderDepth.Handle());
    RenderGraphResourceDesc buffer{.stride = sizeof(float), .allowAliasing = false};
    pipeline.DeclareStructuredBuffer(OCCLUSION_HIZ, {}, buffer);
    buffer.stride = OCCLUSION_DRAW_ARGUMENT_STRIDE;
    pipeline.DeclareStructuredBuffer(OCCLUSION_DRAW_ARGUMENTS, {}, buffer);
}

bool DeclareTaaPhaseHistory(RenderPipeline& pipeline, const RenderViewInputs& context)
{
    // TAA の位相履歴 (数フレームぶんの履歴テクスチャ) を、外部の資源として申告する。履歴は前フレームから引き継ぐので、グラフが一時的に確保する資源とは共有しない。
    // 位相履歴が使えない (TAA が無効、または資源が足りない) ときは false を返す。
    auto& resources = context.resources;
    const auto& handles = context.handles;
    if (!context.settings.IsTaaActive() || !resources.Get(handles.taaCycleCB)) {
        return false;
    }
    if (!std::all_of(std::begin(handles.taaRawHistory), std::end(handles.taaRawHistory),
            [&](auto target) { return resources.Get(target) != nullptr; })) {
        return false;
    }

    // 履歴は前フレームから供給され、グラフの一時資源と共有しない。
    for (uint32_t phase = 0; phase < std::size(handles.taaRawHistory); ++phase) {
        DeclareViewTarget(pipeline, resources, TaaRawHistoryName(phase), handles.taaRawHistory[phase],
            {.external = true, .transient = false});
    }
    return true;
}

bool DeclareRasterViewResources(RenderPipeline& pipeline, const RenderViewInputs& context,
    RenderViewResources& view, bool screenSpaceReady, bool upscaleActive)
{
    // Raster (通常のラスタライズ描画) のビューで使う資源を、すべてレンダーグラフへ申告する。出力先・影・HDR・LDR・マスク・速度・ブルーム・SSR・体積光・水・GBuffer・AO など。
    // 申告された資源の読み書きの関係から、グラフがパスの実行順を決める。
    // 戻り値は、TAA の位相履歴を申告したかどうか。
    auto& resources = context.resources;
    // 影の描画先は ShadowResources が持つ。持ち主がまだ無ければ空のハンドルとして申告する。
    // 影の描画先は ShadowResources が持つ。持ち主がまだ無ければ、空のハンドルで申告する。
    const auto* shadowResources = resources.Lifetime().TryGetOwnedSystem<ShadowResources>();
    const auto shadowTarget = [&](SizedRenderTarget ShadowResources::* member) {
        return shadowResources ? (shadowResources->*member).Handle() : ResourceHandle<RenderTargetTag>{};
    };
    // バックバッファを描画先にする場合はハンドルが無いので、出力ビューの寸法で申告する。
    // 最終出力、影 (シャドウマップ・静的な影・点光源・ライトクッキー) の描画先を申告する。
    DeclareViewTarget(pipeline, resources, resname::OUTPUT, context.outputRT,
        {.width = context.outputWidth, .height = context.outputHeight, .withDepth = true, .external = true, .transient = false});
    DeclareViewTarget(pipeline, resources, resname::SHADOW_MAP, shadowTarget(&ShadowResources::shadowMapRT), {.transient = false});
    if (context.staticShadowCache.atlas.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::STATIC_SHADOW_MAP, context.staticShadowCache.atlas, {.transient = false});
    }
    DeclareViewTarget(pipeline, resources, resname::PUNCTUAL_SHADOW_MAP, shadowTarget(&ShadowResources::punctualShadowRT), {.transient = false});
    if (context.staticPunctualShadowCache.atlas.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::STATIC_PUNCTUAL_SHADOW_MAP, context.staticPunctualShadowCache.atlas, {.transient = false});
    }
    DeclareViewTarget(pipeline, resources, resname::LIGHT_COOKIE_ATLAS, shadowTarget(&ShadowResources::lightCookieRT), {.transient = false});

    // ビュー固有の描画先 (HDR・遮蔽深度・LDR・選択マスク・輪郭・物体マスク・速度・カスタム効果の中間) を申告する。
    DeclareViewTarget(pipeline, resources, resname::HDR, view.hdr);
    DeclareGpuOcclusionResources(pipeline, context, view);
    DeclareViewTarget(pipeline, resources, resname::LDR, view.ldr);
    DeclareViewTarget(pipeline, resources, resname::SELECTION_MASK, view.selectionMask);
    DeclareViewTarget(pipeline, resources, resname::OUTLINE, view.outline);
    DeclareViewTarget(pipeline, resources, resname::OBJECT_MASK, view.objectMask);
    DeclareViewTarget(pipeline, resources, resname::VELOCITY, view.velocity);
    for (size_t slot = 0; slot < CUSTOM_POST_TARGETS.size(); ++slot) {
        DeclareViewTarget(pipeline, resources, CUSTOM_POST_TARGETS[slot], view.customPostProcess[slot]);
    }
    const bool phaseHistoryRegistered = DeclareTaaPhaseHistory(pipeline, context);
    if (upscaleActive) {
        DeclareViewTarget(pipeline, resources, resname::UPSCALE_SRC, view.upscaleSrc);
    }

    // Compute 用のテクスチャ (ブルーム・SSR・モーションブラー・体積光) を申告する。
    DeclareViewComputeTexture(pipeline, resources, resname::BLOOM, view.bloomFull);
    DeclareViewComputeTexture(pipeline, resources, resname::SSR_RESULT, view.ssrResult);
    DeclareViewComputeTexture(pipeline, resources, resname::MOTION_BLUR_RESULT, view.motionBlurResult);
    DeclareViewComputeTexture(pipeline, resources, resname::VOLUMETRIC_RESULT, view.volumetricResult);
    DeclareViewComputeTexture(pipeline, resources, resname::VOLUMETRIC_RAW, view.volumetricRaw);

    // 水の媒質と界面の資源は、使う予定のときだけ申告する。
    if (context.waterMediumPlanned && view.waterMediumAtlasRT.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::WATER_MEDIUM_ATLAS, view.waterMediumAtlasRT, {.format = Format::RGBA32F});
    }
    if (context.waterInterfacePlanned && view.waterInterfaceRT.IsValid()) {
        DeclareViewTarget(pipeline, resources, resname::WATER_INTERFACE, view.waterInterfaceRT, {.format = Format::RGBA32F});
    }
    // Forward でも画面空間効果のプリパスが GBuffer に書く。
    if (screenSpaceReady) {
        DeclareViewTarget(pipeline, resources, resname::GBUFFER, view.gbuffer, {.transient = false});
    }
    DeclareViewComputeTexture(pipeline, resources, resname::LENS_FLARE_SOURCE, view.bloomHalf);
    if (context.ssaoEnabled) {
        DeclareViewComputeTexture(pipeline, resources, resname::SSAO, view.ssaoBlur);
    }
    if (screenSpaceReady && context.settings.IsGtaoActive()) {
        DeclareViewComputeTexture(pipeline, resources, resname::GTAO_RESULT, view.gtaoBlur);
    }
    if (screenSpaceReady && context.settings.contactShadow.enabled) {
        DeclareViewComputeTexture(pipeline, resources, resname::CONTACT_SHADOW_RESULT, view.contactShadowResult);
    }
    // グラフの最終出力は OUTPUT。ここへ繋がらないパスは、実行されない (カリングされる)。
    pipeline.SetOutputs({resname::OUTPUT});
    return phaseHistoryRegistered;
}

/// @brief カスタム効果 1 つぶんのパスの、名前・入出力・追加で読む資源の指定。
struct CustomColorPassSpec {
    std::string_view name; ///< パス名。
    std::string_view input; ///< 読む色の資源名。
    std::string_view output; ///< 書く色の資源名。
    bool readsObjectMask = false; ///< 物体マスクを読むか。
    bool readsVelocity = false; ///< 速度の更新済み印を読むか。
    bool chainsPostProcessInput = false; ///< LDR の鎖 (後段の入力) に繋ぐか。
};

template<typename Execute>
void AddCustomColorPass(RenderPipeline& pipeline, const CustomColorPassSpec& spec, Execute&& execute)
{
    const auto [name, input, output, readsObjectMask, readsVelocity, chainsPostProcessInput] = spec;
    // カスタム効果 1 つぶんのパス (生のパス) を、読む資源と書く資源を指定して登録する。
    // 物体マスクや速度を読む効果は、それらの生成が済んだあとに実行されるよう、読む資源として申告する。
    using Usage = RenderResourceUsage;
    std::vector<RenderResourceAccess> accesses;
    accesses.reserve(4u);
    accesses.push_back({std::string(input), Usage::Read});
    if (readsObjectMask) {
        accesses.push_back({std::string(resname::OBJECT_MASK), Usage::Read});
    }
    if (readsVelocity) {
        // 速度の生成より後に走る段だけが、更新済みかどうかを読める。
        accesses.push_back({BlackboardResourceName(bbkey::VELOCITY_WRITTEN.name), Usage::Read,
            RenderResourceAccessPurpose::OPTIONAL_READ});
    }
    if (chainsPostProcessInput) {
        // LDR の効果は、直前の結果を読んで、自分の結果を後段へ公開する。登録順に並ぶので、LDR の鎖と同じ順序になる。
        accesses.push_back({BlackboardResourceName(bbkey::POST_PROCESS_INPUT.name), Usage::ReadWrite});
        accesses.push_back({BlackboardResourceName(bbkey::FXAA_INPUT.name), Usage::Write});
    }
    accesses.push_back({std::string(output), Usage::Write});
    pipeline.AddRawPass(name, std::move(accesses), std::forward<Execute>(execute));
}

void AddCustomHdrPasses(RenderPipeline& pipeline, const RenderViewInputs& context, std::string_view prefix,
    const std::vector<uint32_t>& indices)
{
    // HDR (トーンマップ前) のカスタム効果を、設定の順にパスとして登録する。物体マスクを使う効果は、マスクの生成の後に実行される。
    // オブジェクトマスクを使う段は、マスクの生成が終わってから HDR の効果を描く。
    for (size_t position = 0; position < indices.size(); ++position) {
        const auto name = std::string(prefix) + std::to_string(position);
        AddCustomColorPass(pipeline, {name, resname::HDR, resname::HDR, context.objectMaskEnabled},
            [&context, effectIndex = indices[position]] { ExecuteCustomHdrPass(context, effectIndex); });
    }
}

struct CustomLdrEffect {
    std::string name; ///< 無効にした効果があっても変わらないパス上書き用の名前。
    uint32_t index; ///< ビューのカスタム効果リストと描画入力に共通する添字。
};

std::vector<CustomLdrEffect> CollectCustomLdrEffects(const RenderViewInputs& context,
    const RenderViewResources& view, const std::vector<uint32_t>& indices)
{
    // LDR (トーンマップ後) のカスタム効果のうち、パスの上書きで無効にされていないものを集める。中間の描画先が用意できていなければ、空を返す。
    if (!view.customPostProcess[0].IsValid() || !view.customPostProcess[1].IsValid()) {
        return {};
    }

    std::vector<CustomLdrEffect> effects;
    effects.reserve(indices.size());
    for (size_t position = 0; position < indices.size(); ++position) {
        std::string name = "CustomPostProcess" + std::to_string(position);
        if (context.settings.IsPassEnabled(name)) {
            effects.push_back({std::move(name), indices[position]});
        }
    }
    return effects;
}

std::string_view AddCustomLdrPasses(RenderPipeline& pipeline, const RenderViewInputs& context,
    const std::vector<CustomLdrEffect>& effects, std::string_view current, std::string_view output, bool hasNextEffect)
{
    // LDR のカスタム効果を、設定の順にパスとして登録する。中間の 2 枚の描画先を交互に使い、最後の効果だけ、チェーンの出力へ直接書く。
    // 戻り値は、最後の効果の出力の名前 (次のパスの入力になる)。
    // 残った効果だけで中間ターゲットを交互に使う。末尾の効果はチェーン終端へ直接描く。
    constexpr uint32_t OUTPUT_SLOT = static_cast<uint32_t>(CUSTOM_POST_TARGETS.size());
    for (size_t position = 0; position < effects.size(); ++position) {
        const auto& effect = effects[position];
        const bool writesOutput = position + 1u == effects.size() && !hasNextEffect;
        const auto outputSlot = writesOutput ? OUTPUT_SLOT : static_cast<uint32_t>(position % CUSTOM_POST_TARGETS.size());
        const auto next = writesOutput ? output : CUSTOM_POST_TARGETS[outputSlot];
        AddCustomColorPass(pipeline, {effect.name, current, next, context.objectMaskEnabled, true, true},
            [&context, effectIndex = effect.index, outputSlot] {
                ExecuteCustomPostProcessPass(context, effectIndex, outputSlot);
            });
        current = next;
    }
    return current;
}

/// @brief カスタムポストプロセスの PSO を、グラフの実行前に作らせる。
/// @note 各効果は lambda で登録される生のパスで IRenderPass::RequestPipelines を持たないので、準備段階のここで送る。
/// @note 描画先はビューが持つハンドルで決まり、グラフの実行前に分かる。
void RequestCustomPipelines(const RenderViewInputs& context, const RenderViewResources& view, const ViewPipelineOptions& options)
{
    // カスタム効果の PSO を、グラフの実行前に作らせる。各効果は生のパスで、PSO を要求する関数を持たないので、ここでまとめて要求する。
    std::vector<uint32_t> hdrEffects = options.customAfterOpaqueIndices;
    hdrEffects.insert(hdrEffects.end(), options.customSceneHdrIndices.begin(), options.customSceneHdrIndices.end());
    if (hdrEffects.empty() && options.customPostProcessIndices.empty()) {
        return;
    }
    PipelineRequestSink requests;
    RequestCustomPostProcessPipelines(requests, context, view.hdr, hdrEffects, options.customPostProcessIndices);
    SubmitPipelineRequests(context.commands, context.resources, requests);
}

/// @brief AddPostProcessPasses が、ポストプロセスの連なりの出力先と TAA の履歴の状態を受け取るための束。
struct PostProcessChainTarget {
    std::string_view output; ///< ポストプロセスの最終出力の資源名。
    bool phaseHistoryRegistered = false; ///< TAA の位相履歴の資源を、すでに登録したか。
};

void AddPostProcessPasses(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions,
    const PostProcessChainTarget& chain)
{
    const std::string_view output = chain.output;
    const bool phaseHistoryRegistered = chain.phaseHistoryRegistered;
    // ポストプロセスのパスを、実行順に登録する。
    // 順序: 速度 -> モーションブラー -> レンズフレア -> ブルーム -> 合成 (Composite) -> TAA -> カスタム効果 (LDR) -> 選択の輪郭 -> FXAA またはコピー。
    // 合成の出力を LDR の中継先にするか、最終出力にするかは、TAA・カスタム効果・輪郭・FXAA のどれが有効かで決まる。
    const auto& settings = context.settings;
    const bool taaEnabled = settings.IsTaaActive();
    const bool motionBlurEnabled = settings.motionBlur.enabled;
    // 速度 (画素ごとの動き) は、モーションブラーか TAA が使うときだけ作る。
    const bool velocityNeeded = view.velocity.IsValid() && settings.IsPassEnabled("Velocity")
        && (motionBlurEnabled || taaEnabled);
    if (velocityNeeded) {
        pipeline.AddPass<VelocityPass>();
    }
    if (motionBlurEnabled) {
        pipeline.AddPass<MotionBlurPass>(velocityNeeded);
    }
    // レンズフレアを足した HDR から、ブルームを作る (フレアも光ってにじむように、この順にしている)。
    // レンズフレアを足した HDR から Bloom を生成する。
    pipeline.AddPass<LensFlarePass>();
    pipeline.AddPass<BloomPass>();

    // 上書きで外れたパスを除いてから Composite の出力と中継先を決める。
    // 後段のどれが有効かを調べ、合成の出力先 (LDR の中継か、最終出力か) を決める。
    const auto customEffects = CollectCustomLdrEffects(context, view, options.customPostProcessIndices);
    const bool fxaaEnabled = settings.postProcess.fxaaEnabled && settings.IsPassEnabled("FXAA");
    const bool outlineEnabled = context.selectionOutlineEnabled && extensions.selectionOutline
        && settings.IsPassEnabled("SelectionOutline");
    const bool needsLdr = taaEnabled || !customEffects.empty() || outlineEnabled || fxaaEnabled;
    std::string_view current = needsLdr ? resname::LDR : output;
    pipeline.AddPass<CompositePass>(current);

    if (taaEnabled) {
        pipeline.AddPass<TaaPass>(view, velocityNeeded, phaseHistoryRegistered);
    }
    current = AddCustomLdrPasses(pipeline, context, customEffects, current, output, outlineEnabled || fxaaEnabled);
    // 選択された物の輪郭 (アウトライン) は、FXAA の有無で出力先が変わる。
    if (outlineEnabled) {
        const std::string_view outlineOutput = fxaaEnabled ? resname::OUTLINE : output;
        // 輪郭は直前の結果を読み (FXAA の入力へ書く)、チェーンの鎖の一員として登録順に並ぶ。
        pipeline.AddRawPass("SelectionOutline", std::vector<RenderResourceAccess>{
                {std::string(current), RenderResourceUsage::Read},
                {std::string(resname::SELECTION_MASK), RenderResourceUsage::Read},
                {std::string(resname::HDR), RenderResourceUsage::Read},
                {BlackboardResourceName(bbkey::POST_PROCESS_INPUT.name), RenderResourceUsage::Read,
                    RenderResourceAccessPurpose::OPTIONAL_READ},
                {BlackboardResourceName(bbkey::FXAA_INPUT.name), RenderResourceUsage::Write},
                {std::string(outlineOutput), RenderResourceUsage::Write}},
            extensions.selectionOutline);
        current = outlineOutput;
    }

    // TAA が最後なら、履歴に残した最新 LDR を等倍で終端へ届ける。
    if (fxaaEnabled) {
        pipeline.AddPass<PostProcessOutputPass>(current, output, PostProcessOutputPass::Filter::FXAA);
    } else if (current != output) {
        pipeline.AddPass<PostProcessOutputPass>(current, output, PostProcessOutputPass::Filter::COPY);
    }
}

void ResetPerBuildPassFlags(RenderViewInputs& context, const RenderExtensionList& renderExtensions)
{
    // ビューを組み立てるたびに初期化する印 (SSR や外部反射を使う予定か) をリセットし、各拡張の組み立て開始の処理を呼ぶ。
    context.ssrPassPlanned = false;
    context.externalReflectionResolvePlanned = false;
    for (const auto& extension : renderExtensions) {
        extension->BeginViewBuild(context);
    }
}

void ClearWaterMediumInputs(RenderViewInputs& context)
{
    // 水の媒質 (水中の光の通り方を表す資源) の使用予定と、関連するハンドルを空に戻す。
    auto& handles = context.handles;
    context.waterMediumPlanned = false;
    context.waterInterfacePlanned = false;
    handles.waterMediumTable = {};
    handles.waterMediumBodyCount = 0;
    handles.waterMediumTileResolution = 0;
    handles.waterMediumBodies.clear();
}

void ResetWaterAndTaaState(RenderViewInputs& context, RenderViewResources& view)
{
    // 水の状態を初期化する。TAA が無効なビューでは、TAA の履歴と深度の記録も捨てる (古い履歴を次回に使わないため)。
    ClearWaterMediumInputs(context);
    context.waterMediumQualityLimited = false;
    context.handles.waterMediumAtlasRT = &view.waterMediumAtlasRT;
    context.handles.waterInterfaceRT = &view.waterInterfaceRT;
    context.handles.waterMediumDisabledOwnerKeys.clear();
    context.handles.waterMediumQualityLimitedOwnerKeys.clear();

    if (context.settings.IsTaaActive()) {
        return;
    }
    view.taa.Invalidate();
    view.taa.previousDepthInputs.clear();
    view.taa.currentDepthInputs.clear();
}

/// @brief 拡張の準備を行い、通常経路の描画計画を解決し、拡張の計画値を決める。
/// @param[in,out] context 当該ビューの描画文脈。
/// @param[in,out] view 当該ビューの資源。
/// @param[in,out] shared ビューをまたいで共有する資源。
/// @param[in] renderExtensions 登録された拡張の一覧。
void PrepareViewPlan(RenderViewInputs& context, RenderViewResources& view, CommonRenderResources& shared,
    const RenderExtensionList& renderExtensions)
{
    // 拡張にビューの準備をさせ、通常の描画計画を解決し、その結果を拡張へ渡して、拡張固有の計画を決めさせる。
    const auto scope = profiler::Profiler::BeginScope(
        profiler::ProfilerMarker("RenderSystem::ViewExtensionPreparation", "Rendering"));
    for (const auto& extension : renderExtensions) {
        extension->PrepareView(context, view, shared);
    }
    const auto& settings = context.settings;
    const auto& plan = PrepareViewRenderPlan(context.resources, context.info, settings, view, {shared, context.handles}, {context.experimentalFeaturesEnabled, renderExtensions});
    profiler::Profiler::EndScope(scope);
    for (const auto& extension : renderExtensions) {
        extension->PlanView(context, view, plan);
    }
}

void ApplyWaterPassOverrides(RenderViewInputs& context)
{
    // 設定でパスが無効にされたときの水の扱いを反映する。水界面のパスが無効なら使わない予定にする。
    // 水の媒質アトラスのパスが無効なら、無効になった水域の持ち主の印を後続パスへ伝えたうえで、媒質の入力を空にする。
    const auto& settings = context.settings;
    if (HasDisabledPassOverride(settings, "WaterInterface")) {
        context.waterInterfacePlanned = false;
    }
    if (!HasDisabledPassOverride(settings, "WaterMediumAtlas")) {
        return;
    }

    // アトラスを止めたビューでも、無効になった水域を後続パスに伝える。
    if (context.renderInputs) {
        const auto& water = context.renderInputs->View().water;
        auto& disabledOwners = context.handles.waterMediumDisabledOwnerKeys;
        for (const auto& body : context.handles.waterMediumBodies) {
            if (body.waterInputIndex >= water.size()) {
                continue;
            }
            const uint64_t owner = water[body.waterInputIndex].medium.stableOwnerKey;
            if (std::find(disabledOwners.begin(), disabledOwners.end(), owner) == disabledOwners.end()) {
                disabledOwners.push_back(owner);
            }
        }
    }
    ClearWaterMediumInputs(context);
}

bool IsSsrPlanned(const RenderViewInputs& context, const RenderViewResources& view, const OpaqueRenderPlan& opaquePlan)
{
    // SSR (画面空間の反射) をこのビューで使うかを判定する。
    // 必要な資源と、書き手のパス (GBuffer や HDR を作るパス) と、反射を読むパスが全部有効な場合だけ true。永続する資源が残っていても、今フレームの書き手がいなければ使わない。
    const auto& settings = context.settings;
    if (!settings.ssr.enabled || !opaquePlan.HasScreenSpaceInputs() || !settings.IsPassEnabled("SSR")) {
        return false;
    }

    // 永続 GBuffer や HDR が生きていても、今フレームの書き手が無ければ SSR は使わない。
    const bool writesScreenSpaceInputs = opaquePlan.UsesDeferredLighting()
        ? settings.IsPassEnabled("DeferredGBuffer") && settings.IsPassEnabled("DeferredDepthCopy")
            && settings.IsPassEnabled("DeferredLighting")
        : settings.IsPassEnabled("DepthNormalPrepass") && settings.IsPassEnabled("ForwardOpaque");
    if (!writesScreenSpaceInputs) {
        return false;
    }

    const auto& handles = context.handles;
    auto& resources = context.resources;
    const bool readsReflection = context.externalReflectionResolvePlanned
        ? settings.IsPassEnabled("ReflectionSourceLighting")
        : settings.IsPassEnabled("SSRResolve") && resources.Get(handles.ssrResolveShader) && resources.Get(handles.causticsPSO);
    return readsReflection && resources.Get(handles.ssrShader)
        && resources.Get(view.ssrResult) && resources.Get(view.gbuffer) && resources.Get(view.hdr);
}

void AddTransparentPasses(RenderPipeline& pipeline, const RenderViewInputs& context, RenderViewResources& view,
    const OpaqueRenderPlan& opaquePlan)
{
    // 半透明物と、その後に重ねる効果のパスを登録する。順序: 半透明 -> 水の合成 -> デカール (地面や壁に貼る絵) -> トレイル (軌跡) -> フロクセル霧 -> パーティクル -> パーティクルの可視化と TAA の反応マスク。
    // デカールには、不透明と水面を合成した後の深度を渡す。
    BuildGeometryTransparency(pipeline, opaquePlan);
    BuildWaterComposition(pipeline);

    // デカールには不透明と水面の合成後の深度を渡す。
    DeclareViewTarget(pipeline, context.resources, resname::DECAL_DEPTH, view.decalDepth);
    pipeline.AddPass<DecalDepthCopyPass>();
    pipeline.AddPass<DecalPass>();

    pipeline.AddPass<MeshTrailRenderPass>();
    pipeline.AddPass<TrailRenderPass>();

    // 粒子は同じフレームの霧を読み、直後の可視化と TAA 反応マスクが粒子の描画記録を使う。
    pipeline.AddPass<FroxelFogPass>();
    pipeline.AddPass<ParticlePass>();
    pipeline.AddPass<ParticleOverdrawPass>();
    pipeline.AddPass<ParticleReactivePass>();
}

void AddSceneHdrPasses(RenderPipeline& pipeline, const RenderViewInputs& context,
    const std::vector<uint32_t>& customEffects, const ViewPipelineExtensions& extensions)
{
    // HDR の最後の段のパスを登録する。選択のマスク、シーン HDR 段のカスタム効果、自動露出 (測光)、深度の診断表示の順。
    // 診断線やレンズフレアは測光より後に足すので、Scene View の明るさに影響しない。
    if (extensions.selectionMask) {
        extensions.selectionMask();
    }

    // 全ジオメトリを描き終えた HDR にユーザー効果を重ねてから測光する。
    // 診断線とレンズフレアは測光より後に合成し、Scene View の露出へ影響させない。
    AddCustomHdrPasses(pipeline, context, "CustomSceneHDR", customEffects);
    pipeline.AddPass<AutoExposurePass>();
    if (extensions.depthDebug) {
        extensions.depthDebug();
    }
}

void AddPresentationPasses(RenderPipeline& pipeline, RenderViewInputs& context, RenderViewResources& view,
    CommonRenderResources& shared, const ViewPipelineExtensions& extensions, std::string_view source)
{
    // 画面に出すための最後の段を登録する。診断線・デバッグ表示、必要ならアップスケール (内部解像度から出力の大きさへ拡大) 、最後に UI を重ねる。
    // UI は、拡大して実際の出力の大きさに戻したあとに重ねる。
    // 深度を使わない診断線はトーンマップ後の内部解像度へ描く。
    for (const auto& extension : extensions.renderExtensions) {
        extension->AddPresentationDiagnostics(pipeline, context, view, shared, source);
    }
    if (extensions.overlayDebug) {
        extensions.overlayDebug(source.data()); // overlayDebug は const char* を受ける。source は resname の定数 (リテラル、NUL 終端) か Output 系の名前
    }

    // 内部解像度から出力の実寸へ戻したあとに UI を重ねる。
    if (source == resname::UPSCALE_SRC) {
        pipeline.AddPass<UpscalePass>();
    }
    if (extensions.ui) {
        extensions.ui();
    }
}

} // namespace

/// @pre effects はビュー設定の所有するコピーで、シェーダー読込中のコールバックでも生存する。
void PrepareCustomPostProcessing(ResourceManager& resources,
    const std::vector<CustomPostProcessSettings>& effects,
    RenderPassHandles& passHandles, ViewPipelineOptions& options, CustomPostProcessLogState& log)
{
    // カスタムポストプロセス (利用者が書いたシェーダーによる効果) の準備。有効な効果のシェーダーを読み込み、段 (不透明の直後・シーン HDR・ポストプロセス) ごとに、効果の番号を振り分ける。
    // 数が前回から変わったときだけ、ログを出す。
    const profiler::ProfileScope profile(profiler::ProfilerMarker("RenderSystem::CustomPostProcessSetup", "Rendering"));
    passHandles.customPostProcessShaders.resize(effects.size());
    // 同じ段の効果は RenderGraph の登録順に実行されるため、設定内の順番を保つ。
    options.customPostProcessIndices.reserve(effects.size());
    // 無効な効果と、シェーダーも材質も無い効果は飛ばす。それ以外を、段ごとの一覧へ入れる。
    for (uint32_t i = 0; i < static_cast<uint32_t>(effects.size()); ++i) {
        const auto& custom = effects[i];
        if (!custom.enabled) {
            continue;
        }
        // 材質経由のシェーダーとテクスチャは、パスの実行時に解決する。
        if (!custom.shaderPath.empty()) {
            passHandles.customPostProcessShaders[i] = resources.Shaders().Load(custom.shaderPath);
        }
        if (!passHandles.customPostProcessShaders[i].IsValid() && custom.materialPath.empty()) {
            continue;
        }
        switch (custom.stage) {
        case CustomPassStage::AfterOpaque:
            options.customAfterOpaqueIndices.push_back(i);
            break;
        case CustomPassStage::SceneHDR:
            options.customSceneHdrIndices.push_back(i);
            break;
        case CustomPassStage::PostProcess:
            options.customPostProcessIndices.push_back(i);
            break;
        }
    }
    // マスクの読み取りパスがない場合、RenderGraph はマスク生成を省く。
    if (options.customAfterOpaqueIndices.size() != log.afterOpaque
        || options.customSceneHdrIndices.size() != log.sceneHdr
        || options.customPostProcessIndices.size() != log.postProcess) {
        log.afterOpaque = options.customAfterOpaqueIndices.size();
        log.sceneHdr    = options.customSceneHdrIndices.size();
        log.postProcess = options.customPostProcessIndices.size();
        std::string names;
        for (const auto& custom : effects) {
            names += custom.name;
            names += custom.enabled ? "(on) " : "(off) ";
        }
        FBZZ_LOG_INFO("CustomPass: afterOpaque=%zu sceneHdr=%zu postProcess=%zu / %s",
                      log.afterOpaque, log.sceneHdr, log.postProcess,
                      names.empty() ? "(no effects)" : names.c_str());
    }
}

GpuProfilerViewMetadata PrepareViewGpuProfiling(RenderViewInputs& context, IGpuProfiler& profiler,
    RenderViewResources& view, uint32_t viewKey, uint64_t sceneGeneration)
{
    // このビューの GPU 計測 (パスごとの GPU 時間) の準備をする。計測の呼び出し先 (フック) を設定し、どのフレーム・ビュー・シーン・出力のものかを示す情報 (メタデータ) を返す。
    // メタデータがあるので、数フレーム遅れて届く計測値を、正しいビューに結び付けられる。
    FBZZ_PROFILE_SCOPE("RenderSystem::GpuProfilerSetup");
    profiler.GpuProfCollect();
    // 同じ区間のフックを、このビューのパイプラインと、入れ子のパイプラインを持つ処理 (context.gpuScopes) の両方へ渡す。
    view.pipeline.SetGpuProfilerHooks(
        [&profiler](std::string_view name) { profiler.GpuProfBeginPass(name.data()); },
        [&profiler](std::string_view name) { profiler.GpuProfEndPass(name.data()); });
    context.gpuScopes.begin = [&profiler](std::string_view name) { profiler.GpuProfBeginPass(name.data()); };
    context.gpuScopes.end = [&profiler](std::string_view name) { profiler.GpuProfEndPass(name.data()); };

    GpuProfilerViewMetadata metadata;
    metadata.applicationFrameSerial = context.resources.Lifetime().FrameStamp();
    metadata.viewId = viewKey;
    metadata.sceneGeneration = sceneGeneration;
    metadata.resourceEpoch = context.resources.Lifetime().CurrentEpoch().GetGeneration(); // 診断表示用の値。照合には使わない。
    metadata.outputId = context.outputRT.id;
    metadata.outputGeneration = context.outputRT.gen;
    metadata.width = view.width;
    metadata.height = view.height;
    return metadata;
}

void FinishViewPassCapture(const IGpuProfiler& profiler, const RenderViewResources& view, RenderPassCapture* capture)
{
    // パスごとの描画結果の保存 (キャプチャ) を終える。保存が要求されていないときは何もしない。
    if (!capture) {
        return;
    }
    FBZZ_PROFILE_SCOPE("RenderSystem::CaptureFinish");
    capture->Finish(view.pipeline.LastReport(), profiler.GpuProfGetSnapshot(), view.pipeline.LastGpuProfilerView());
}

void BuildViewPipeline(RenderPipeline& pipeline, RenderViewInputs& passCtx,
    RenderViewResources& viewTargets, CommonRenderResources& shared,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions)
{
    // 1 ビューの描画パイプライン (パスの並び) を組み立てる。ビューの描画の中心。
    // 流れ: 拡張の準備と描画計画の解決 -> 資源の申告 -> IBL の準備 -> ジオメトリの準備・描画 -> 拡張のパス -> オブジェクトマスク -> 不透明の直後のカスタム効果
    //       -> 半透明と水・デカール・パーティクル -> シーン HDR 段 -> ポストプロセス -> 最後の表示用の段。
    // 呼ばれる時期: ビューを描く前、毎フレーム。
    const profiler::ProfileScope buildPipelineScope(
        profiler::ProfilerMarker("RenderSystem::BuildPipeline", "Rendering"));
    // 前フレームのパスの並びを空にし、このフレーム用の準備を始める。
    pipeline.BeginBuild();
    ResetPerBuildPassFlags(passCtx, extensions.renderExtensions);
    // 描画計画が無効なら、何も組み立てずに終了する。
    if (!viewTargets.renderPlan.IsValid()) {
        FBZZ_LOG_ERROR("ViewPipeline: the render plan cannot be executed.");
        return;
    }
    ResetWaterAndTaaState(passCtx, viewTargets);
    PrepareViewPlan(passCtx, viewTargets, shared, extensions.renderExtensions);
    const auto& plan = viewTargets.renderPlan;
    if (!plan.IsValid()) {
        return;
    }
    for (const auto& extension : extensions.renderExtensions) {
        // 拡張が、ビュー全体を自分で組み立てる方式 (レイトレーシングなど) を引き受けたら、通常の組み立てをここで終える。
        if (extension->BuildWholeView(pipeline, passCtx, viewTargets, shared, extensions)) {
            return;
        }
    }
    PrepareWaterMediumResources(passCtx, viewTargets);
    ApplyWaterPassOverrides(passCtx);
    const auto& opaquePlan = plan.rasterPlan;
    passCtx.ssrPassPlanned = IsSsrPlanned(passCtx, viewTargets, opaquePlan);
    const auto& rs = passCtx.settings;
    // エディターが編集した «このパスは載せない / これを待つ» をこのフレームへ効かせる。
    // エディターで設定された「このパスは載せない」「これを待つ」を、今フレームに反映する。
    pipeline.SetPassOverrides(rs.passOverrides);
    pipeline.SetSchedulePolicy(rs.schedulePolicy);
    const bool upscaleActive = viewTargets.needsUpscale && viewTargets.upscaleSrc.IsValid();
    const bool taaPhaseHistoryRegistered =
        DeclareRasterViewResources(pipeline, passCtx, viewTargets, opaquePlan.HasScreenSpaceInputs(), upscaleActive);

    // IBL BRDF LUT 焼き付け。512x512 の積分テーブルはシーンにも設定にも依存しない定数なので、
    // 毎フレーム呼ぶが実処理は世代追跡で初回のみ走る。
    // 環境光の反射に使う、BRDF の積分表 (LUT) を作るパス。内容はシーンにも設定にも依存しないので、実際の計算は最初の 1 回だけで、あとは何もしない。
    pipeline.AddPass<IBLBrdfBakePass>();

    if (extensions.begin) {
        extensions.begin();
    }

    // ジオメトリの準備 (影・クラスターなど) と、不透明物の描画パスを登録する。ディファードでは、GBuffer を書いた後に拡張のパスを差し込む。
    BuildGeometryPreparation(pipeline, plan.clusteredLighting);
    BuildGeometryPipeline(pipeline, opaquePlan, [&]() {
        for (const auto& extension : extensions.renderExtensions) {
            extension->AddAfterGBufferPasses(pipeline, passCtx, viewTargets, shared);
        }
    }, passCtx.IsScreenFirstReflectionPlanned());

    if (extensions.setup) {
        extensions.setup();
    }

    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::AfterOpaque);
    }

    // オブジェクトマスク。描くのはジオメトリなので不透明が出揃ったここで済ませる。
    // 半透明より前でよい: マスクの中身は «不透明の形と、その時点の深度» で決まり、
    // 深度を書かない半透明を待っても結果は変わらない。ここより後ろへ置くと、
    // AfterOpaque 段のカスタムパスがマスクを読めなくなる (順序が閉じない)。
    // 物体マスクを作る。描くのは形なので、不透明が出そろったここで行う。
    pipeline.AddPass<ObjectMaskPass>();

    // AfterOpaque 段のユーザーシェーダー
    // 背景だけが描かれていて、デカール・トレイル・パーティクル・半透明はまだ乗っていない。
    // 画面を歪める効果をこの後 (SceneHDR) に置くと、既に描かれたパーティクルごと曲がって
    // «エフェクトだけ別の場所に居る» 絵になる。
    // 不透明の直後の段のカスタム効果。デカールやパーティクルより前に置くことで、画面を歪める効果が、あとで描くエフェクトまで曲げてしまうのを防ぐ。
    AddCustomHdrPasses(pipeline, passCtx, "CustomAfterOpaque", options.customAfterOpaqueIndices);

    // 半透明・水・デカール・パーティクルなどを登録する。
    AddTransparentPasses(pipeline, passCtx, viewTargets, opaquePlan);

    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::AfterTransparent);
    }
    AddSceneHdrPasses(pipeline, passCtx, options.customSceneHdrIndices, extensions);

    if (extensions.userPasses) {
        extensions.userPasses(UserRenderPassInjectionPoint::BeforePostProcess);
    }
    // アップスケールが必要なら、ポストプロセスの出力は内部解像度の中継先に書き、あとで拡大する。
    const std::string_view chainOutRes = upscaleActive ? resname::UPSCALE_SRC : resname::OUTPUT;
    AddPostProcessPasses(pipeline, passCtx, viewTargets, options, extensions, {chainOutRes, taaPhaseHistoryRegistered});

    RequestCustomPipelines(passCtx, viewTargets, options);

    AddPresentationPasses(pipeline, passCtx, viewTargets, shared, extensions, chainOutRes);
}
}
