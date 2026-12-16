/// @file    InstanceRenderPasses.cpp
/// @brief   配置物 (樹木・ディテール) を G-buffer・Forward・影・選択・速度・撮影の各パスで描く公開入口と、Hi-Z 候補の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include "InstanceInputRules.hpp"
#include "InstancePassExecutor.hpp"
#include "InstancePassPlan.hpp"
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>

namespace fbzz::renderer {
bool HasTerrainHiZInstanceCandidates(const ViewVisibility& visibility)
{
    // 地形の Hi-Z による遮蔽判定を使える配置物が、1 つでもあるかを調べる。
    const auto& scene = visibility.core.PassInputs().renderInputs;
    if (!scene || !instancing::SupportsTerrainHiZMode(visibility)) {
        return false;
    }
    return std::any_of(scene->View().instances.begin(),scene->View().instances.end(),[&](const auto& input) {
        return instancing::HasValidInput(visibility.core.CullingMask(),input) && instancing::IsTerrainHiZCandidate(input);
    });
}
void ExecuteInstanceGBuffer(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // 配置物を G-buffer (Deferred 描画で、色・法線などを貯めるテクスチャ群) へ描く。実際の処理は InstancePassExecutor に任せ、パスの種類と、描く入力の選び方を渡す。
    instancing::InstancePassExecutor(parts, out, {.pass = instancing::InstancePass::GBUFFER, .acceptInput = instancing::InstancePassPlan::All}).Run();
}
void ExecuteInstanceForward(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // 配置物を Forward (描きながらライティングまで行う方式) で HDR バッファーへ描く。
    instancing::InstancePassExecutor(parts, out, {.pass = instancing::InstancePass::FORWARD, .acceptInput = instancing::InstancePassPlan::Forward}).Run();
}
void ExecuteInstanceGBuffer(const GeometryDrawParts& parts, RenderPassOutputs& out,const GpuHiZ& hierarchy)
{
    // 上と同じだが、Hi-Z (深度の階層) を渡して、隠れた配置を GPU のカリングで除けるようにした版。
    instancing::InstancePassExecutor(parts, out, {.pass = instancing::InstancePass::GBUFFER, .acceptInput = instancing::InstancePassPlan::All, .hierarchy = &hierarchy}).Run();
}
void ExecuteInstanceForward(const GeometryDrawParts& parts, RenderPassOutputs& out,const GpuHiZ& hierarchy)
{
    // 配置物を Forward で描く。Hi-Z を渡して、GPU のカリングで隠れた配置を除けるようにした版。
    instancing::InstancePassExecutor(parts, out, {.pass = instancing::InstancePass::FORWARD, .acceptInput = instancing::InstancePassPlan::Forward, .hierarchy = &hierarchy}).Run();
}
void ExecuteInstanceSelection(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // エディターで選択中の配置物を描く (選択の輪郭などに使う)。
    instancing::InstancePassExecutor(parts, out, {.pass = instancing::InstancePass::SELECTION, .acceptInput = instancing::InstancePassPlan::Selected}).Run();
}
void ExecuteInstanceVelocity(const GeometryDrawParts& parts, RenderPassOutputs& out)
{
    // 速度 (モーションベクター: 1 フレームでの画面上の動き) を描く。TAA やモーションブラーが使う。
    instancing::InstancePassExecutor(parts, out, {.pass = instancing::InstancePass::VELOCITY, .acceptInput = instancing::InstancePassPlan::All}).Run();
}
void ExecuteInstanceCapture(const ViewCore& core,const Camera& camera,uint32_t resolution,uint32_t excludedIndex,
                            uint32_t excludedGeneration, std::span<const uint32_t> excludedIndices)
{
    // キューブマップなどの撮影のために、指定カメラの視点で配置物を描く。撮影用に、画面の大きさを撮影の解像度に合わせた入れ子のビュー (撮影の入力) を作る。撮影したプローブ自身の配置物 (excludedOwner) などは除く。
    // 鏡などの面撮影では、その b8 も引き継ぐ。引き継がないと、主ビューの b8 (IBL あり) のまま IBL のキューブだけが外れ、
    // 木などの配置物の環境光が 0 になって、鏡の中で真っ黒に写る。キューブ撮影の b8 は空なので、従来どおり IBL を使わない。
    CaptureView capture = core.Capture(camera, {.inheritTargets = true, .inheritSurfaceCaptureCB = true});
    capture.SetExtent(static_cast<uint32_t>(std::max(1.0f, std::round(camera.m_aspect * static_cast<float>(resolution)))), resolution);
    const auto owner = (static_cast<uint64_t>(excludedGeneration) << 32) | excludedIndex;
    // 撮影の統計は本描画の統計へ足さないので、撮影ごとの使い捨ての出力へ書く。
    RenderPassOutputs discardedOutputs;
    instancing::InstancePassExecutor(GeometryDrawParts{capture}, discardedOutputs, {.pass = instancing::InstancePass::CAPTURE, .acceptInput = instancing::InstancePassPlan::OutsideCaptureOwner,
                      .excludedOwner = owner, .excludedIndices = excludedIndices}).Run();
}
void SubmitInstanceShadows(const GeometryDrawParts& parts, RenderPassOutputs& out,const math::Frustum& frustum,ResourceHandle<ConstantBufferTag> frame)
{
    // 配置物の影を描く。影のビューの視錐台とカメラ定数を渡す。
    instancing::InstancePassExecutor(parts, out, instancing::InstancePassPlan::Shadow(frustum, frame)).Run();
}
} // namespace fbzz::renderer
