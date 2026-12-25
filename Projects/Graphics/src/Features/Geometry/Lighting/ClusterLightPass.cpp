/// @file    ClusterLightPass.cpp
/// @brief   クラスタライトカリング (Forward+ / Deferred+) の実行パス。
/// @author  Hasegawa Jin
/// @date    2026-08-16

/// @note 視錐台を 32x18x24 のクラスタへ分割し、各クラスタへ影響するライトの番号を 1 回のディスパッチで集める。以降のライティングはそのピクセルが属するクラスタのライトだけを評価すればよい。
/// @note DX12 の Dispatch はディスクリプタコピーをキャッシュせず呼ぶたびに 40 回のコピーが走るため、クラスタ分割は画面全体で 1 度決まれば十分なこの性質を利用し Shadow より前に 1 回だけ実行する。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightCullPass.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include "ClusterLightCulling.hpp"
#include <cmath>

namespace fbzz::renderer {

ClusterConstantsCB MakeClusterGridConstants(uint32_t width, uint32_t height, float nearZ, float farZ)
{
    // 奥行き (Z) の分け方は、カメラからの距離の対数に比例する (手前を細かく、奥を粗く)。
    // log(viewZ) を線形変換し、nearZ を 0、farZ を GridZ (奥行きの分割数) へ写す係数を求める。
    const float logRatio = std::log(farZ / nearZ);
    ClusterConstantsCB constants{};
    constants.clusterTilePx[0] = static_cast<float>(width) / static_cast<float>(kClusterGridX);
    constants.clusterTilePx[1] = static_cast<float>(height) / static_cast<float>(kClusterGridY);
    constants.clusterSliceScale = static_cast<float>(kClusterGridZ) / logRatio;
    constants.clusterSliceBias = -static_cast<float>(kClusterGridZ) * std::log(nearZ) / logRatio;
    return constants;
}

bool CanCullClusterLights(const ClusterLightResources& cluster, const ClusterLightCullView& view)
{
    return cluster.clusterCullCS.IsValid() && cluster.clusterIndexBuffer.IsValid()
        && view.clusterCB.IsValid() && view.lights.IsValid();
}

void RecordClusterLightCull(const ViewCore& core, const ClusterLightResources& cluster, const ClusterLightCullView& view)
{
    // 1 回分のコンピュートシェーダー呼び出し (ComputeCall) を組み立てる。
    // ComputeCall は「どのシェーダーに、どの定数・バッファーを、どのスロットへ渡すか」をまとめた入れ物。
    ComputeCall call;
    // 実行するコンピュートシェーダー (ライトとクラスタの交差判定を行うプログラム)。
    call.shader = cluster.clusterCullCS;
    // b0: view / projection (クラスタ AABB の逆投影に使う)
    call.constantBuffers[cb::CAMERA] = view.cameraCB;
    // b9: グリッド係数 / ライト本数
    call.constantBuffers[cb::CLUSTER] = view.clusterCB;
    // t14: `StructuredBuffer<PunctualLight>`
    call.srvBuffers[srv::CLUSTER_LIGHTS_CS] = view.lights;
    // u2 : `RWStructuredBuffer<uint>`
    call.uavBuffers[StructuredUavIndex(uav::CLUSTER_LIGHTS)] = cluster.clusterIndexBuffer;

    // スレッドグループ (GPU が一緒に動かすスレッドの束) 1 つあたり 64 スレッド。
    // 全クラスタ数を 64 で割って切り上げ、必要なグループ数を求める。切り上げるのは端数のクラスタも漏らさず処理するため。
    // クラスタは 1 次元に並べて扱うので Y と Z は 1。
    // 1 スレッド = 1 クラスタ。ClusterLightCull.cs.hlsl の numthreads と一致させること。
    constexpr uint32_t GROUP_SIZE = 64;
    call.dispatchX = (kClusterCount + GROUP_SIZE - 1) / GROUP_SIZE;
    call.dispatchY = 1;
    call.dispatchZ = 1;

    // コマンドリストへディスパッチ (コンピュートシェーダーの起動命令) を積む。実際の実行は GPU がコマンドリストを処理するときに行われる。
    core.Commands().Dispatch(call, core.Resources());
}

void ClusterLightCullPass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // クラスタライトカリングを GPU で実行するパス。
    // 描画の流れでは Shadow パスより前、ライティングを行うパスより前に 1 フレーム 1 回呼ばれる。
    // 視錐台を小さな箱 (クラスタ) に分け、各箱に届くライトの番号を clusterIndexBuffer へ書き込む。
    const auto& cluster = in.cluster;

    // 早期リターンその 1: このモードではクラスタ用の結果を使わないので、計算そのものを省く。
    // Clustered モード以外 (Legacy / Linear) ではリストを作る必要がない。Linear (全ライト線形評価の検証モード) もクラスタリストを引かないため対象外。
    if (!UsesClusterLightIndices(in.passInputs.Lighting().clusterLightMode)) {
        return;
    }
    // 早期リターンその 2: 必要なシェーダー・バッファーのどれかが未作成なら、ディスパッチできないので何もしない。
    const ClusterLightCullView view{in.common.frameCB, cluster.clusterCB, in.view.punctualLightBuffer};
    if (!CanCullClusterLights(cluster, view)) {
        return;
    }

    // ここでカメラ用の定数バッファー (b0) をこのビューの値で更新する。
    // b0 はこのビューのカメラで書いてから使う。このパスは Shadow より前に走るため、b0 には前フレームの ShadowPass の光源行列や別ビューのカメラなど直前に書かれた値が残っている。
    // その行列でクラスタ AABB を切るとライトが別視点の画面位置に割り当てられ端のタイルにしか届かない (SceneView と GameView を同時に出すと必ず起きる)。b0 の中身は ForwardPasses が後で同じ値に書き直す。
    const PerFrameCB frameData = MakeCameraFrameCB(in.core.GetCamera(), in.layout.taaJitterNdcX, in.layout.taaJitterNdcY);
    in.core.Resources().Update(in.common.frameCB, &frameData, sizeof(PerFrameCB));

    RecordClusterLightCull(in.core, cluster, view);
}

FBZZ_DEFINE_PASS_WITH(ClusterLightCullPass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
