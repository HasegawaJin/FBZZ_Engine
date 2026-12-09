/// @file    ClusterLightPass.cpp
/// @brief   クラスタライトカリング (Forward+ / Deferred+) の実行パス。
/// @author  Hasegawa Jin
/// @date    2026-08-16

/// @note 視錐台を 32x18x24 のクラスタへ分割し、各クラスタへ影響するライトの番号を 1 回のディスパッチで集める。以降のライティングはそのピクセルが属するクラスタのライトだけを評価すればよい。
/// @note DX12 の Dispatch はディスクリプタコピーをキャッシュせず呼ぶたびに 40 回のコピーが走るため、クラスタ分割は画面全体で 1 度決まれば十分なこの性質を利用し Shadow より前に 1 回だけ実行する。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightCullPass.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>

namespace fbzz::renderer {

void ExecuteClusterLightCullPass(const RenderViewInputs& ctx)
{
    // クラスタライトカリングを GPU で実行する関数。
    // 描画の流れでは Shadow パスより前、ライティングを行うパスより前に 1 フレーム 1 回呼ばれる。
    // 視錐台を小さな箱 (クラスタ) に分け、各箱に届くライトの番号を clusterIndexBuffer へ書き込む。
    // リソースマネージャーとパスハンドル (GPU リソースの参照番号の束) を短い名前で受ける。
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    // 早期リターンその 1: このモードではクラスタ用の結果を使わないので、計算そのものを省く。
    // Clustered モード以外 (Legacy / Linear) ではリストを作る必要がない。Linear (全ライト線形評価の検証モード) もクラスタリストを引かないため対象外。
    if (!UsesClusterLightIndices(ctx.Lighting().clusterLightMode)) {
        return;
    }
    // 早期リターンその 2: 必要なシェーダー・バッファーのどれかが未作成なら、ディスパッチできないので何もしない。
    if (!h.clusterCullCS.IsValid()
        || !h.punctualLightBuffer.IsValid()
        || !h.clusterIndexBuffer.IsValid()
        || !h.clusterCB.IsValid()) {
        return;
    }

    // ここでカメラ用の定数バッファー (b0) をこのビューの値で更新する。
    // b0 はこのビューのカメラで書いてから使う。このパスは Shadow より前に走るため、b0 には前フレームの ShadowPass の光源行列や別ビューのカメラなど直前に書かれた値が残っている。
    // その行列でクラスタ AABB を切るとライトが別視点の画面位置に割り当てられ端のタイルにしか届かない (SceneView と GameView を同時に出すと必ず起きる)。b0 の中身は ForwardPasses が後で同じ値に書き直す。
    const PerFrameCB frameData = MakeCameraFrameCB(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    resources.Update(h.frameCB, &frameData, sizeof(PerFrameCB));

    // ここから 1 回分のコンピュートシェーダー呼び出し (ComputeCall) を組み立てる。
    // ComputeCall は「どのシェーダーに、どの定数・バッファーを、どのスロットへ渡すか」をまとめた入れ物。
    renderer::ComputeCall cc;
    // 実行するコンピュートシェーダー (ライトとクラスタの交差判定を行うプログラム)。
    cc.shader             = h.clusterCullCS;
    // b0: view / projection (クラスタ AABB の逆投影に使う)
    cc.constantBuffers[cb::CAMERA] = h.frameCB;
    // b9: グリッド係数 / ライト本数
    cc.constantBuffers[cb::CLUSTER] = h.clusterCB;
    // t14: `StructuredBuffer<PunctualLight>`
    cc.srvBuffers[srv::CLUSTER_LIGHTS_CS]     = h.punctualLightBuffer;
    // u2 : `RWStructuredBuffer<uint>`
    cc.uavBuffers[StructuredUavIndex(uav::CLUSTER_LIGHTS)]      = h.clusterIndexBuffer;

    // スレッドグループ (GPU が一緒に動かすスレッドの束) 1 つあたり 64 スレッド。
    // 全クラスタ数を 64 で割って切り上げ、必要なグループ数を求める。切り上げるのは端数のクラスタも漏らさず処理するため。
    // クラスタは 1 次元に並べて扱うので Y と Z は 1。
    // 1 スレッド = 1 クラスタ。ClusterLightCull.cs.hlsl の numthreads と一致させること。
    constexpr uint32_t kGroupSize = 64;
    cc.dispatchX = (kClusterCount + kGroupSize - 1) / kGroupSize;
    cc.dispatchY = 1;
    cc.dispatchZ = 1;

    // コマンドリストへディスパッチ (コンピュートシェーダーの起動命令) を積む。実際の実行は GPU がコマンドリストを処理するときに行われる。
    ctx.commands.Dispatch(cc, resources);
}


void ClusterLightCullPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // パス登録用の入口。PassResources は使わず、実処理を ExecuteClusterLightCullPass へ渡すだけ。
    ExecuteClusterLightCullPass(ctx);
}
} // namespace fbzz::renderer
