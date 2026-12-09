/// @file    FroxelFogResources.cpp
/// @brief   FroxelFogResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/FroxelFogConstantsCB.hpp>

namespace fbzz::renderer {
void FroxelFogResources::CreateResources(ResourceManager& resources)
{
    // フロクセル霧 (カメラの視錐台を 3D の小さなブロック「フロクセル」に分けて霧の濃さを計算する方式) で使う資源を作る。
    // ここで作るのはシェーダーと定数バッファだけで、3D テクスチャ本体はビューごとに別の場所で確保する。
    // 呼ばれる時期: レンダラーの初期化時に 1 回。
    // フロクセル霧の CS。ボリューム本体はビュー単位なので、下の per-view ブロックで確保する。
    // 注入 (Inject) シェーダー: 各フロクセルに霧の密度と光の入射量を書き込む Compute Shader (GPU で汎用計算をするプログラム)。
    froxelInjectCS = resources.Shaders().Load("Assets/Shaders/PostProcess/Cloud/FroxelInject.cs.hlsl");
    // 積分 (Integrate) シェーダー: カメラの手前から奥へフロクセルを順にたどり、霧の見え方 (散乱と透過) を足し合わせる Compute Shader。
    froxelIntegrateCS = resources.Shaders().Load("Assets/Shaders/PostProcess/Cloud/FroxelIntegrate.cs.hlsl");
    // 定数バッファ: 霧の設定値 (密度・色など) を CPU から GPU へ渡すための小さなメモリ領域。
    froxelFogCB = resources.Buffers().CreateConstant(sizeof(FroxelFogCB));
}

void FroxelFogResources::ReleaseResources(ResourceManager& resources)
{
    // CreateResources で作った資源を解放する。
    // 呼ばれる時期: レンダラーの終了時、またはデバイスを作り直すとき。
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    froxelInjectCS = {};
    froxelIntegrateCS = {};
    ReleaseHandle(resources, froxelFogCB);
}

void FroxelFogResources::Bind(RenderPassHandles& handles) const
{
    // 描画パスが使うハンドル (資源への参照番号) の共有表に、このクラスが持つ資源を登録する。
    // パスは所有者を知らなくても、表を見るだけでシェーダーやバッファを取り出せる。
    // 呼ばれる時期: 各フレームの描画パスを組み立てる前。
    handles.froxelInjectCS = froxelInjectCS;
    handles.froxelIntegrateCS = froxelIntegrateCS;
    handles.froxelFogCB = froxelFogCB;
}

} // namespace fbzz::renderer
