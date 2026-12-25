/// @file    StaticInstanceShadow.hpp
/// @brief   方向光の静的深度に含める小規模な配置群の選択と描画。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include "ShadowCasterKeys.hpp"
#include "../Instancing/InstanceCpuSelector.hpp"
#include "../Instancing/InstanceInputRules.hpp"
#include "../Instancing/InstanceLodRules.hpp"
#include "../Instancing/InstanceMaterialRules.hpp"
#include "../Instancing/InstancePassPlan.hpp"
#include "../Instancing/InstanceSetSubmitter.hpp"
#include "../Instancing/InstanceVisibility.hpp"
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <algorithm>
#include <bit>
#include <vector>

namespace fbzz::renderer::shadow_detail {

/// GPU で個体を選ぶ大規模な配置群は、可視結果を CPU に読み戻さず通常経路で描く。
inline bool CanCacheInstanceGroup(const RenderInstanceInput& input, uint32_t mask)
{
    if (!input.castShadows || input.selectionOnly || input.vegetationBudget.enabled
        || !instancing::HasValidInput(mask, input) || input.data->placements.size() >= instancing::MIN_GPU_PLACEMENTS) {
        return false;
    }
    // 風で頂点が動くものや変形する形状は、同じ行列でも深度が変わる。
    return std::all_of(input.parts.begin(), input.parts.end(), [](const auto& part) {
        const auto& material = part.mesh.material;
        const auto& geometry = part.mesh.Geometry();
        return material.valid && IsOpaqueBlend(material.capabilities.blend)
            && instancing::LeafWindStrength(material) == 0.0f
            && !geometry.deformedVertexBuffer.IsValid()
            && geometry.vertexBuffer.IsValid() && geometry.indexBuffer.IsValid() && geometry.indexCount != 0;
    });
}

/// @brief AlphaShadow.hlsl が画素の破棄に使う定数とアルベドの実体を照合する。
inline bool AppendShadowOpacity(uint64_t& key, ResourceManager& resources, const RenderMaterial& material)
{
    const bool masked = instancing::UsesAlphaShadow(material);
    AppendContentHash(key, masked);
    if (!masked) {
        return true;
    }
    // Constants.hlsli の albedo.a、uvTiling、uvOffset、alphaCutoff、textureMask。
    const auto words = std::bit_cast<std::array<uint32_t, 24>>(material.gbufferParams);
    for (const auto index : {3, 12, 13, 14, 15, 16, 20}) {
        AppendContentHash(key, words[index]);
    }
    if ((words[20] & 1u) == 0) {
        return true;
    }
    const auto albedo = material.textures[0];
    const auto* texture = resources.Get(albedo);
    const auto version = texture ? texture->GetContentVersion() : 0;
    if (!version) {
        return false;
    }
    AppendContentHash(key, albedo.owner);
    AppendContentHash(key, albedo.id);
    AppendContentHash(key, albedo.gen);
    AppendContentHash(key, version);
    return true;
}

/// @brief 実際に選ばれた LOD・配置行列・深度設定と参照バッファを照合する。
inline bool AppendPlacementKey(uint64_t& key, ResourceManager& resources, const RenderInstanceInput& input,
    const instancing::InstanceSource& source, const instancing::InstanceCpuSelector::VisibleInstances& visible,
    std::vector<ResourceHandle<BufferTag>>& buffers)
{
    AppendContentHash(key, input.identity[0]);
    AppendContentHash(key, input.identity[1]);
    for (uint32_t lod = 0; lod < input.lodCount; ++lod) {
        if (visible[lod].empty()) {
            continue;
        }
        AppendContentHash(key, lod);
        AppendContentHash(key, visible[lod].size());
        for (const auto instance : visible[lod]) {
            AppendMatrixContentHash(key, source.rows[instancing::VisibleInstanceSlot(instance)].world);
        }
        for (const auto& part : input.parts) {
            if (part.lod != lod) {
                continue;
            }
            if (!AppendShadowOpacity(key, resources, part.mesh.material)) {
                return false;
            }
            const auto& geometry = part.mesh.Geometry();
            for (const auto handle : {geometry.vertexBuffer, geometry.indexBuffer}) {
                buffers.push_back(handle);
                AppendContentHash(key, handle.owner);
                AppendContentHash(key, handle.id);
                AppendContentHash(key, handle.gen);
            }
            AppendContentHash(key, geometry.indexCount);
            AppendContentHash(key, geometry.vertexCount);
            AppendContentHash(key, part.mesh.material.doubleSided);
            AppendContentHash(key, static_cast<uint32_t>(part.mesh.material.depthBias));
            AppendContentHash(key, std::bit_cast<uint32_t>(part.mesh.material.depthBiasSlope));
        }
    }
    return true;
}

/// @brief CPU 選択の結果を署名に加える。版を確認できない配置は通常の影に戻す。
inline void CollectStaticPlacements(const ViewVisibility& visibility, RenderPassOutputs& out,
    const ShadowCascade& cascade, uint64_t& key, std::vector<uint32_t>& indices)
{
    const auto& core = visibility.core;
    const auto& scene = core.PassInputs().renderInputs;
    if (!scene || scene->View().instances.empty()) {
        return;
    }
    auto& resources = core.Resources();
    auto& cache = instancing::InstanceResources::Acquire(resources);
    const auto& inputs = scene->View().instances;
    std::vector<ResourceHandle<BufferTag>> buffers;
    uint64_t signature = CONTENT_HASH_OFFSET;
    for (uint32_t index = 0; index < inputs.size(); ++index) {
        const auto& input = inputs[index];
        if (!CanCacheInstanceGroup(input, core.CullingMask())) {
            continue;
        }
        // 同じ識別子が同フレーム内で別の形状を指すとき、記録済みの配置を上書きしない。
        auto* source = cache.PrepareSource(resources, out, input, [](const auto&) { return false; });
        if (!source || !source->finiteBounds || !source->activeCount || source->moved) {
            continue;
        }
        // LOD が切り替わるたびにタイル全体が無効になる。道路沿いに広く分散した
        // 多数の配置は動的に描き、まとまりの良い配置群と単独の建物を優先する。
        constexpr size_t MAX_SCATTERED_PLACEMENTS = 16;
        const float tileWidth = cascade.texelWorldSize * static_cast<float>(cascade.viewportSize);
        if (input.lodCount > 1 && input.data->placements.size() > MAX_SCATTERED_PLACEMENTS && tileWidth > 0.0f
            && (source->boundsMax - source->boundsMin).Length() > tileWidth) {
            continue;
        }
        const auto view = instancing::MakeInstanceView(visibility, input, cascade.frustum, true);
        if (instancing::SourceVisibility(*source, view, cascade.frustum) != VisibilityResult::VISIBLE) {
            continue;
        }
        const auto visible = instancing::InstanceCpuSelector(out, {input, *source, view, cascade.frustum, nullptr, false}).Select();
        if (std::all_of(visible.begin(), visible.end(), [](const auto& group) { return group.empty(); })) {
            continue;
        }
        const size_t begin = buffers.size();
        uint64_t candidateKey = signature;
        if (!AppendPlacementKey(candidateKey, resources, input, *source, visible, buffers)) {
            buffers.resize(begin);
            continue;
        }
        signature = candidateKey;
        indices.push_back(index);
    }
    if (indices.empty()) {
        return;
    }
    // 内容の版はまとめて取得し、頂点・インデックスの差し替えも検出する。CPU から書くメッシュだけなら、描画スレッドを待たない。
    std::vector<uint64_t> versions(buffers.size());
    resources.Buffers().GetContentVersions(buffers, versions);
    for (const auto version : versions) {
        if (version == 0) {
            indices.clear();
            return;
        }
        AppendContentHash(signature, version);
    }
    AppendContentHash(key, signature);
}

/// @brief 署名が変わったタイルの配置を、通常の影と同じ選択規則で描く。
inline void DrawStaticPlacements(const GeometryDrawParts& parts, RenderPassOutputs& out,
    const ShadowCascade& cascade, std::span<const uint32_t> indices)
{
    if (indices.empty()) {
        return;
    }
    const auto& core = parts.visibility.core;
    auto& cache = instancing::InstanceResources::Acquire(core.Resources());
    const auto plan = instancing::InstancePassPlan::Shadow(cascade.frustum, core.Owner<CommonRenderResources>().frameCB);
    const instancing::InstanceSetSubmitter submitter(parts, out, cache, plan, cascade.frustum, false);
    const auto& inputs = core.PassInputs().renderInputs->View().instances;
    for (const auto index : indices) {
        const auto& input = inputs[index];
        auto& source = cache.sources.at(input.identity);
        const auto view = instancing::MakeInstanceView(parts.visibility, input, cascade.frustum, true);
        submitter.Submit(input, source, view, nullptr, nullptr);
    }
}

} // namespace fbzz::renderer::shadow_detail
