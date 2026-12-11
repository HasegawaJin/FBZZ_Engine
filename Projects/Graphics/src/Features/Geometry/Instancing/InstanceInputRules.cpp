/// @file    InstanceInputRules.cpp
/// @brief   配置物の描画入力が、描画・GPU カリング・Hi-Z 遮蔽判定の前提を満たすかを調べる規則の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceInputRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstanceResidentSet.hpp"
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fbzz::renderer::instancing {
bool HasValidInput(uint32_t cullingMask,const RenderInstanceInput& input)
{
    // 配置物の入力が、描画できる条件を満たすかを調べる関数。LOD 数が 1 から 4、レイヤーが 0 から 31 でビューに含まれる、部品数が 1 から 64、配置数が 1048576 以下、各 LOD に部品が 1 つ以上ある、ことを調べる。
    if (!input.data) {
        return false;
    }

    // LOD 番号は固定長の GPU 配列に、レイヤー番号はビューのビットマスクに収まる必要がある。
    const bool validLodCount = input.lodCount > 0 && input.lodCount <= 4;
    if (!validLodCount) {
        return false;
    }
    if (input.layer >= 32) {
        return false;
    }
    if ((cullingMask & (1u << input.layer)) == 0) {
        return false;
    }

    const bool validPartCount = !input.parts.empty() && input.parts.size() <= 64;
    if (!validPartCount) {
        return false;
    }
    if (input.data->placements.size() > 1048576) {
        return false;
    }

    // 各 LOD に描画部品が存在することを確認してからカリングと描画を組み立てる。
    uint32_t lodMask = 0;
    for (const auto& part : input.parts) {
        if (part.lod>=input.lodCount) {
            return false;
        }
        lodMask |= 1u << part.lod;
    }
    return lodMask == (1u << input.lodCount) - 1u;
}
bool HasHiZMaterials(const RenderInstanceInput& input)
{
    // Hi-Z (深度の階層) による遮蔽判定を使ってよい材質かを調べる関数。不透明の部品が 1 つ以上あり、標準の材質で、深度バイアスや葉の揺れの値が正しい (有限の) ことが条件。
    bool hasOpaque=false;
    for (const auto& part : input.parts) {
        const auto& material=part.mesh.material;
        if (!material.shaderCapabilities.SupportsGBuffer()) {
            return false;
        }
        if (!IsOpaqueBlend(material.capabilities.blend)) {
            continue;
        }
        // 深度バイアスのある材質は、境界から求めた位置より手前に描かれることがあり、Hi-Z での判定が誤るので使わない。
        if (material.depthBias!=0 || material.depthBiasSlope!=0.0f || !std::isfinite(LeafWindStrength(material))) {
            return false;
        }
        hasOpaque=true;
    }
    return hasOpaque;
}
bool IsTerrainHiZCandidate(const RenderInstanceInput& input)
{
    // 地形の Hi-Z を使って遮蔽判定できる配置物かを調べる。選択だけの入力ではなく、配置数が GPU 判定の下限以上で、材質が条件を満たすもの。
    return !input.selectionOnly && input.data->placements.size()>=MIN_GPU_PLACEMENTS && HasHiZMaterials(input);
}
bool SupportsTerrainHiZMode(const ViewVisibility& visibility)
{
    // 現在の設定が、地形 Hi-Z による遮蔽判定に対応するかを調べる。遮蔽カリングと GPU インスタンシング、GPU 一括カリングが有効で、ワイヤーフレームでなく、GPU が間接描画に対応し、描画モードが GPU 間接かメッシュシェーダーのときだけ true。
    const GeometrySettings& geometry=visibility.geometry;
    const auto mode=geometry.drawMode;
    return visibility.culling.occlusionCullingEnabled && geometry.bulkInstanceGpuCulling && geometry.gpuInstancing
        && !visibility.plan.IsWireframe() && visibility.core.Info().SupportsIndirectDraw()
        && (mode==GeometryDrawMode::GPU_INDIRECT || mode==GeometryDrawMode::MESH_SHADER);
}

bool HasShadowHiZBounds(const RenderInstanceInput& input)
{
    // 影の Hi-Z による判定に使ってよいかを調べる。
    // ラスタライズの深度バイアスで、影を落とす物体が、投影した境界より手前に出ることがあるので、バイアスのある材質は使わない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-output-merger-stage-depth-bias Depth Bias.
    return std::all_of(input.parts.begin(),input.parts.end(),[](const auto& part) {
        const auto& material=part.mesh.material;
        return material.shaderCapabilities.SupportsGBuffer() && material.depthBias==0
            && material.depthBiasSlope==0.0f && std::isfinite(LeafWindStrength(material));
    });
}

} // namespace fbzz::renderer::instancing
