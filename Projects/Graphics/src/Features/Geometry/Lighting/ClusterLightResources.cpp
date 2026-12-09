/// @file    ClusterLightResources.cpp
/// @brief   ClusterLightResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/ClusterLightConstantsCB.hpp>

namespace fbzz::renderer {
void ClusterLightResources::CreateResources(ResourceManager& resources)
{
    // クラスタライトカリングに必要なシェーダーとバッファーを作る。初期化時に 1 回呼ばれる。
    // 「クラスタ」は視錐台を格子状に区切った小さな領域のこと。この CS がライトとクラスタの交差を調べる。
    // クラスタライトカリング (Forward+ / Deferred+)。
    clusterCullCS = resources.Shaders().Load("Assets/Shaders/Pipeline/Clustered/ClusterLightCull.cs.hlsl");
    // clusterIndexBuffer は解像度非依存の固定長なので確保は初回の 1 回だけ。
    // CS が u2 へ書き PS が t30 から読むので RW。
    // punctualLightBuffer (CPU が書いて GPU が読むだけ) は 1 枚を共有せず、描くたびに借りる。
    // DX12 の読み取り専用 StructuredBuffer は Upload ヒープへの直 memcpy。1 枚だと
    // Scene View の Draw が Game View の書いた配列を読み、GPU がまだ読んでいる
    // 前フレームの配列も上書きする (ライトが増減したフレームにだけ幽霊が出る)。
    // 各クラスタに影響するライト番号を並べる読み書き可能 (RW) の構造化バッファー。
    // サイズは クラスタ数 x 1 クラスタあたりの上限件数 で、要素は 4 バイト整数 (ライト番号)。
    clusterIndexBuffer = resources.Buffers().CreateRWStructured(
        nullptr, kClusterCount * kClusterStride, static_cast<uint32_t>(sizeof(uint32_t)));
    // クラスタの分割数やライト本数などをシェーダーへ渡す定数バッファー (b9)。
    clusterCB = resources.Buffers().CreateConstant(sizeof(ClusterConstantsCB));
    // 別視点から描くパス用に、供給モードだけ Linear へ落とした同内容の CB。
    clusterLinearCB = resources.Buffers().CreateConstant(sizeof(ClusterConstantsCB));
}

void ClusterLightResources::ReleaseResources(ResourceManager& resources)
{
    // 作ったバッファーを解放する。終了時やデバイス再作成時に呼ばれる。
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    clusterCullCS = {};
    punctualLightPool.ReleaseAll(resources);
    ReleaseHandle(resources, clusterIndexBuffer);
    ReleaseHandle(resources, clusterCB);
    ReleaseHandle(resources, clusterLinearCB);
}

void ClusterLightResources::Bind(ResourceManager& resources, RenderPassHandles& handles)
{
    // 描画パスが使うハンドルの置き場 (RenderPassHandles) へ、ここで持っているリソースを渡す。毎フレーム呼ばれる。
    handles.clusterCullCS = clusterCullCS;
    handles.clusterIndexBuffer = clusterIndexBuffer;
    handles.clusterCB = clusterCB;
    handles.clusterLinearCB = clusterLinearCB;
    // ライト配列用のバッファーはプールから 1 枚借りる (理由は CreateResources 内のコメント参照)。
    handles.punctualLightBuffer = punctualLightPool.Acquire(
        resources, kMaxPunctualLights, static_cast<uint32_t>(sizeof(PunctualLightGPU)));
}

} // namespace fbzz::renderer
