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
    // コンピュートスキニングに必要な GPU 資源 (シェーダーと定数バッファ) を作る。
    // 描画システムの初期化時に 1 回だけ呼ばれる。
    // コンピュートスキニング。無効ならスキンド描画は従来の VS スキニング経路へ落ちる。
    skinningComputeCS = resources.Shaders().Load("Assets/Shaders/Pipeline/Skinning/SkinningCompute.cs.hlsl");
    // コンピュートスキニングの b0 (頂点数のみ)。16 バイト境界へ切り上げられる。
    skinningCB = resources.Buffers().CreateConstant(16);

    // スキンドメッシュに AnimatorComponent がない場合のアイデンティティボーンパレット
    // 骨の動きを持たないスキンドメッシュ用に、全部の骨を単位行列 (何も動かさない変換) にしたパレットを作る。
    // これを渡せば、アニメーション無しでもスキニング用のシェーダーがそのまま動く。
    struct BindPoseData {
        math::Matrix4 bones[RENDER_SKINNING_BONES];  ///< バインドポーズの骨行列。
    };
    BindPoseData bindPose{};
    for (auto& bone : bindPose.bones) {
        bone = math::Matrix4::Identity();
    }
    // 内容は変わらないので、作った直後に 1 回だけ GPU へ書き込む。
    bindPoseSkinningCB = resources.Buffers().CreateConstant(sizeof(BindPoseData));
    resources.Update(bindPoseSkinningCB, &bindPose, sizeof(BindPoseData));
}

void SkinningComputeResources::ReleaseResources(ResourceManager& resources)
{
    // 作った GPU 資源をすべて手放す。描画システムの終了時やデバイス再作成の前に呼ばれる。
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    skinningComputeCS = {};
    ReleaseHandle(resources, bindPoseSkinningCB);
    ReleaseHandle(resources, skinningCB);
}

void SkinningComputeResources::Bind(RenderPassHandles& handles) const
{
    // 描画パスが使う共有のハンドル表へ、ここで持つ資源を渡す。各パスはこの表経由でスキニング用資源を参照する。
    handles.skinningComputeCS = skinningComputeCS;
    handles.bindPoseSkinningCB = bindPoseSkinningCB;
    handles.skinningCB = skinningCB;
}

} // namespace fbzz::renderer
