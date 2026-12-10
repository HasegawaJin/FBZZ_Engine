/// @file    DecalResources.cpp
/// @brief   DecalResources の作成・解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Effects/DecalResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Constants/DecalConstantsCB.hpp>
#include <Graphics/RHI/State/RenderState.hpp>

namespace fbzz::renderer {
void DecalResources::CreateResources(ResourceManager& resources)
{
    // デカールに使うシェーダー・定数バッファー・PSO を作る。初期化時に呼ばれる。
    decalShader = resources.Shaders().Load("Assets/Shaders/Material/Decal/Decal.hlsl");
    decalMaskShader = resources.Shaders().Load("Assets/Shaders/Material/Decal/DecalMask.hlsl");
    decalMaskSkinnedShader = resources.Shaders().Load("Assets/Shaders/Material/Decal/DecalMaskSkinned.hlsl");
    decalCB = resources.Buffers().CreateConstant(sizeof(DecalCB));
    decalMaterialCB = resources.Buffers().CreateConstant(sizeof(DecalMaterialCB));
    decalReceiverCB = resources.Buffers().CreateConstant(sizeof(DecalReceiverCB));
    // デカールの PSO。深度テストは使わず (深度は自分で読んで復元する)、アルファブレンドで下の色と混ぜる。
    decalPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID, renderer::BlendMode::ALPHA_BLEND, renderer::DepthMode::DEPTH_OFF});
    // マスク用の PSO。ブレンドせずに上書きする不透明の設定で、値を正確にそのまま書くため。
    decalMaskPso = resources.Pipelines().Create({renderer::RasterizerMode::SOLID, renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_OFF});
}

void DecalResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    decalShader = {};
    decalMaskShader = {};
    decalMaskSkinnedShader = {};
    ReleaseHandle(resources, decalPSO, decalMaskPso, decalCB, decalMaterialCB, decalReceiverCB);
}

} // namespace fbzz::renderer
