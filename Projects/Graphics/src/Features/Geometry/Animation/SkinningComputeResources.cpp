/// @file    SkinningComputeResources.cpp
/// @brief   SkinningComputeResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Animation/SkinningComputeResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>

namespace fbzz::renderer {
void SkinningComputeResources::CreateResources(ResourceManager& resources)
{
    // コンピュートスキニング。無効ならスキンド描画は従来の VS スキニング経路へ落ちる。
    skinningComputeCS = resources.Shaders().Load("Assets/Shaders/Pipeline/Skinning/SkinningCompute.cs.hlsl");
    // コンピュートスキニングの b0 (頂点数のみ)。16 バイト境界へ切り上げられる。
    skinningCB = resources.Buffers().CreateConstant(16);

    // スキンドメッシュに AnimatorComponent がない場合のアイデンティティボーンパレット
    struct BindPoseData {
        math::Matrix4 bones[RENDER_SKINNING_BONES];  ///< バインドポーズの骨行列。
    };
    BindPoseData bindPose{};
    for (auto& bone : bindPose.bones) {
        bone = math::Matrix4::Identity();
    }
    bindPoseSkinningCB = resources.Buffers().CreateConstant(sizeof(BindPoseData));
    resources.Update(bindPoseSkinningCB, &bindPose, sizeof(BindPoseData));
}

void SkinningComputeResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    skinningComputeCS = {};
    ReleaseHandle(resources, bindPoseSkinningCB);
    ReleaseHandle(resources, skinningCB);
}

void SkinningComputeResources::Bind(RenderPassHandles& handles) const
{
    handles.skinningComputeCS = skinningComputeCS;
    handles.bindPoseSkinningCB = bindPoseSkinningCB;
    handles.skinningCB = skinningCB;
}

} // namespace fbzz::renderer
