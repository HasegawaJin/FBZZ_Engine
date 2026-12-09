/// @file    VelocityResources.cpp
/// @brief   VelocityResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/VelocityResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>

namespace fbzz::renderer {
void VelocityResources::CreateResources(ResourceManager& resources)
{
    // 速度パスに使う 3 種類のシェーダー (通常・インスタンシング・スキンド) を読み込む。アルファカットアウト用のシェーダーと定数バッファは、使うときに作る。
    velocityShader = resources.Shaders().Load("Assets/Shaders/Motion/Velocity.hlsl");
    // 束ねた物体の速度用の変種。@see Docs/design/gpu-instancing.md
    velocityInstancedShader = resources.Shaders().Load("Assets/Shaders/Motion/VelocityInstanced.hlsl");
    velocitySkinnedShader = resources.Shaders().Load("Assets/Shaders/Motion/VelocitySkinned.hlsl");
}

void VelocityResources::ReleaseResources(ResourceManager& resources)
{
    // 作った資源を手放す。描画システムの終了時やデバイス再作成の前に呼ばれる。
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    velocityShader = {};
    velocityInstancedShader = {};
    velocitySkinnedShader = {};
    velocityAlphaShader = {};
    ReleaseHandle(resources, velocityMaterialCB);
}

void VelocityResources::Bind(RenderPassHandles& handles) const
{
    // 描画パスが使う共有のハンドル表へ、速度用のシェーダーを渡す。
    handles.velocityShader = velocityShader;
    handles.velocityInstancedShader = velocityInstancedShader;
    handles.velocitySkinnedShader = velocitySkinnedShader;
}

} // namespace fbzz::renderer
