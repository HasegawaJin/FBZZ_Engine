/// @file    TaaDepthWitness.cpp
/// @brief   TAA が前フレームの深度を再利用してよいかを証明する、シーン・材質・変換の証拠 (witness) の列を作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Frame/Capture/RenderPassCapture.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/Features/Pipeline/Geometry/GeometryPipeline.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Features/Pipeline/View/ViewPreparation.hpp>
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
    witness.push_back(static_cast<uint64_t>(context.settings.plan.viewMode));
    witness.push_back(static_cast<uint64_t>(context.settings.geometry.drawMode));
    witness.push_back(context.settings.geometry.gpuInstancing);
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

} // namespace fbzz::renderer
