/// @file    StencilShadowVolume.cpp
/// @brief   静的頂点形式の遮蔽物から、点光源の Z-fail ステンシルを作る。
/// @author  Hasegawa Jin
/// @date    2026-11-29
#include "StencilShadowVolume.hpp"
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <limits>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {
namespace {
/// 三角形 1 つの頂点数 (3)。
constexpr uint32_t TRIANGLE_VERTICES = 3;
/// 三角形 1 つから作る柱 (影ボリューム) を描く頂点数 (24)。影ボリューム (三角形を光と反対向きへ押し出した柱) を描くのに使う頂点数。
constexpr uint32_t PRISM_VERTICES = 24;

struct VolumeConstants {
    math::Matrix4 world; ///< 遮蔽物のローカル頂点からワールド座標への変換。
    math::Vector4 light; ///< xyz は点光源のワールド位置、w は照射半径 [m]。
    uint32_t stride; ///< 頂点バッファ内の 1 頂点の間隔 [byte]。
    uint32_t positionOffset; ///< 頂点先頭から位置までの距離 [byte]。
    uint32_t vertexCount; ///< このサブメッシュが読み取り可能な頂点数。
    uint32_t padding = 0; ///< 定数バッファの 16 バイト境界。
};
static_assert(sizeof(VolumeConstants) <= sizeof(PerObjectCB));

bool PrepareVolumeResources(ResourceManager& resources, ShadowResources& shadow)
{
    // ステンシル影ボリュームに使うシェーダーと PSO (描画設定の一式) が無ければ作る関数。作れたら true。
    // ステンシルは、画面の画素ごとに持つ小さな整数のバッファーで、影の内か外かを数えるのに使う。
    if (!resources.Get(shadow.stencilVolumeShader)) {
        shadow.stencilVolumeShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Shadow/StencilVolume.hlsl");
    }
    // 数える PSO。両面を描き (カリングなし)、深度は読み取りだけ、深度テストに失敗した所でステンシルを増減する (Z-fail 方式)。
    if (!resources.Get(shadow.stencilCountPso)) {
        shadow.stencilCountPso = resources.Pipelines().Create({
            .rasterizer = RasterizerMode::SOLID_NOCULL, .depth = DepthMode::DEPTH_READ,
            .stencil = StencilMode::COUNT_DEPTH_FAIL});
    }
    // 影をつける PSO。ステンシルが 0 でない画素だけを描く。深度は使わない。
    if (!resources.Get(shadow.stencilShadePso)) {
        shadow.stencilShadePso = resources.Pipelines().Create({
            .rasterizer = RasterizerMode::SOLID_NOCULL, .depth = DepthMode::DEPTH_OFF,
            .stencil = StencilMode::SHADE_NONZERO});
    }
    return resources.Get(shadow.stencilVolumeShader) && resources.Get(shadow.stencilCountPso)
        && resources.Get(shadow.stencilShadePso);
}

bool DrawCaster(const ViewCore& core, const RenderObject& object, const RenderMeshItem& item,
    const ShadowResources& shadow)
{
    const RenderLightingInput& lighting = core.PassInputs().Lighting();
    const auto& common = core.Owner<CommonRenderResources>();
    // 遮蔽物 (影を落とす物体) 1 つぶんの影ボリュームを描く関数。三角形ごとに柱を作る頂点を、GPU のシェーダーで生成して描く。描いたら true。
    // 不透明でない物体や、部分的に覆う材質は、影ボリュームを作れないので対象外。
    if (!item.visible || !item.slotVisible || !IsOpaqueBlend(item.material.capabilities.blend)
        || item.material.partialCoverage) {
        return false;
    }
    // 三角形の数。0 個、または頂点数が 32 ビットの上限を超える場合は描かない。
    const uint32_t triangles = item.Geometry().indexCount / TRIANGLE_VERTICES;
    if (triangles == 0 || triangles > (std::numeric_limits<uint32_t>::max)() / PRISM_VERTICES) {
        return false;
    }
    // 頂点とインデックスのバッファーが、シェーダーから直接読める状態 (バインドレス SRV) でなければ描けない。
    const auto* vertices = core.Resources().Get(item.Geometry().vertexBuffer);
    const auto* indices = core.Resources().Get(item.Geometry().indexBuffer);
    if (!vertices || !indices || vertices->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX
        || indices->GetBindlessSrvIndex() == INVALID_BINDLESS_INDEX) {
        return false;
    }

    // GPU へ元の三角形と現在姿勢を渡す。カメラの外にある物体も画面内へ影を落とす。
    const math::Vector4 light{lighting.stencilLight.x, lighting.stencilLight.y, lighting.stencilLight.z, lighting.stencilLightRange};
    const VolumeConstants constants{object.world, light, vertices->GetStride(),
        item.Geometry().vertexPositionOffset, item.Geometry().vertexCount};
    core.Resources().Update(common.objectCB, &constants, sizeof(constants));
    // 描画命令を組み立てる。頂点バッファーは使わず、頂点・インデックスのバッファーを生のバッファー (vsRawBuffers) としてシェーダーへ渡す。
    // 頂点数は 三角形数 x 24 で、シェーダーが番号から三角形と柱の頂点を割り出す。
    DrawCall draw;
    draw.shader = shadow.stencilVolumeShader;
    draw.pipelineState = shadow.stencilCountPso;
    draw.constantBuffers[cb::CAMERA] = common.frameCB;
    draw.constantBuffers[cb::OBJECT] = common.objectCB;
    draw.vsRawBuffers = {item.Geometry().vertexBuffer, item.Geometry().indexBuffer};
    draw.vertexCount = triangles * PRISM_VERTICES;
    core.Commands().Submit(draw, core.Resources());
    return true;
}
}

bool DrawStencilShadowVolumes(const ViewCore& core)
{
    const RenderLightingInput& lighting = core.PassInputs().Lighting();
    // 点光源のステンシル影ボリュームを描く関数。HDR バッファーのステンシルへ、影の内側の画素を数える。1 つでも描いたら true。
    const auto* target = core.Resources().Get(core.Res().Target(resname::HDR));
    if (!core.PassInputs().renderInputs || !target || !target->HasStencil()) {
        return false;
    }
    auto& shadow = core.Resources().Lifetime().AcquireOwnedSystem<ShadowResources>();
    if (!PrepareVolumeResources(core.Resources(), shadow)) {
        return false;
    }

    // 照射球と描画レイヤーで絞る。スキニングやインスタンス専用の頂点形式は対象外。
    const math::Vector3 light{lighting.stencilLight.x, lighting.stencilLight.y, lighting.stencilLight.z};
    bool submitted = false;
    const auto objects = core.PassInputs().renderInputs->Objects();
    // 全メッシュ項目を見て、影を落とす条件を満たし、光の届く範囲 (照射半径 + 境界球の半径) にあるものだけを描く。
    for (const auto& item : core.PassInputs().renderInputs->items) {
        if (item.Geometry().objectIndex >= objects.size()) {
            continue;
        }
        const auto& object = objects[item.Geometry().objectIndex];
        if (!object.castShadows || !object.colorEligible || object.skinned || !MatchesView(core.CullingMask(), object)) {
            continue;
        }
        const float reach = lighting.stencilLightRange + item.Geometry().boundsRadius;
        if (item.Geometry().boundsRadius > 0.0f && (item.Geometry().boundsCenter - light).LengthSq() > reach * reach) {
            continue;
        }
        if (DrawCaster(core, object, item, shadow)) {
            submitted = true;
        }
    }
    return submitted;
}
}
