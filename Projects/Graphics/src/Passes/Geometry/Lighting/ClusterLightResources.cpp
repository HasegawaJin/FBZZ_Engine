/// @file    ClusterLightResources.cpp
/// @brief   ClusterLightResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/Constants/ClusterLightConstantsCB.hpp>

namespace fbzz::renderer {
void ClusterLightResources::CreateResources(ResourceManager& resources)
{
    // クラスタライトカリング (Forward+ / Deferred+)。
    clusterCullCS = resources.Shaders().Load("Assets/Shaders/Pipeline/Clustered/ClusterLightCull.cs.hlsl");
    // clusterIndexBuffer は解像度非依存の固定長なので確保は初回の 1 回だけ。
    // CS が u2 へ書き PS が t30 から読むので RW。
    // punctualLightBuffer (CPU が書いて GPU が読むだけ) は 1 枚を共有せず、描くたびに借りる。
    // DX12 の読み取り専用 StructuredBuffer は Upload ヒープへの直 memcpy。1 枚だと
    // Scene View の Draw が Game View の書いた配列を読み、GPU がまだ読んでいる
    // 前フレームの配列も上書きする (ライトが増減したフレームにだけ幽霊が出る)。
    clusterIndexBuffer = resources.Buffers().CreateRWStructured(
        nullptr, kClusterCount * kClusterStride, static_cast<uint32_t>(sizeof(uint32_t)));
    clusterCB = resources.Buffers().CreateConstant(sizeof(ClusterConstantsCB));
    // 別視点から描くパス用に、供給モードだけ Linear へ落とした同内容の CB。
    clusterLinearCB = resources.Buffers().CreateConstant(sizeof(ClusterConstantsCB));
}

void ClusterLightResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    clusterCullCS = {};
    punctualLightPool.ReleaseAll(resources);
    ReleaseHandle(resources, clusterIndexBuffer);
    ReleaseHandle(resources, clusterCB);
    ReleaseHandle(resources, clusterLinearCB);
}

void ClusterLightResources::Bind(ResourceManager& resources, RenderPassHandles& handles)
{
    handles.clusterCullCS = clusterCullCS;
    handles.clusterIndexBuffer = clusterIndexBuffer;
    handles.clusterCB = clusterCB;
    handles.clusterLinearCB = clusterLinearCB;
    handles.punctualLightBuffer = punctualLightPool.Acquire(
        resources, kMaxPunctualLights, static_cast<uint32_t>(sizeof(PunctualLightGPU)));
}

} // namespace fbzz::renderer
