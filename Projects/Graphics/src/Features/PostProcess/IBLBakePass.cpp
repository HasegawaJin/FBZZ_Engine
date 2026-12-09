/// @file    IBLBakePass.cpp
/// @brief   BRDF 積分 LUT をスタートアップ時に一度だけ Compute Shader で焼く。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note LUT は NdotV × roughness の全組み合わせで積分した定数テーブルで、シーンや設定が
/// @note 変わっても値は変わらない。毎フレーム計算するのは無駄なため初回フレームのみ実行し
/// @note 以降はスキップする。
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>

namespace fbzz::renderer {

void ExecuteIBLBakeBrdfLutPass(const RenderViewInputs& ctx)
{
    // 環境光 (IBL: 空からの間接照明) の BRDF 積分 LUT (ルックアップテーブル) を、Compute Shader で 1 回だけ焼く。
    // 画面にはこのパス自体は映らないが、PBR や反射の環境光の計算が、ここで作った表を読んで鏡面反射の強さを求める。
    // 読むバッファ: なし (シェーダー内で計算する)。書くバッファ: iblBrdfLut (512x512 の UAV)。
    // 呼ばれる時期: IBLBrdfBakePass::Execute から、フレームの描画グラフ実行中に毎フレーム呼ばれるが、焼き済みなら即 return する。
    // コマンド記録先 (r)・リソース管理 (resources)・パスで共有するハンドル群 (h) を、短い名前で取り出す。
    auto& r         = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    // シェーダーか出力テクスチャがまだ作られていなければ何もしない。無効なハンドルで Dispatch すると失敗するため。
    if (!h.iblBrdfBakeShader.IsValid() || !h.iblBrdfLut.IsValid()) {
        return;
    }

    // すでに焼いたかどうかを、SkyResources が覚えている「焼いた先のテクスチャ」と比べて判定する。
    // 同じ LUT リソースに焼き済みの場合だけスキップする。bool だけだとデバイス
    // リセット後に再生成された未初期化テクスチャも焼き済み扱いになってしまう。
    auto& bakedTarget = resources.Lifetime().AcquireOwnedSystem<SkyResources>().bakedBrdfTarget;
    if (bakedTarget == h.iblBrdfLut) {
        return;
    }

    // ComputeCall は「どのシェーダーを、どのバッファに対し、何グループ起動するか」をまとめた命令。ここで 1 回分を組み立てる。
    // 512x512 の BRDF LUT を 8x8 スレッドグループで Dispatch。
    // UAV_BRDF_LUT (u0) の RG に scale/bias を書き込む (B は 0、A は 1 で埋める。BRDFIntegration.cs.hlsl で確認)。
    renderer::ComputeCall bakeCS;
    bakeCS.shader       = h.iblBrdfBakeShader;
    // u0: UAV_BRDF_LUT (起動時 1 回のみ。UAV_OUTPUT スロットを時分割で再利用)
    bakeCS.uavOutputs[uav::BRDF_LUT] = h.iblBrdfLut;
    // 64 グループ × 64 グループ = 512×512 スレッド
    bakeCS.dispatchX    = (512 + 7) / 8;
    bakeCS.dispatchY    = (512 + 7) / 8;
    bakeCS.dispatchZ    = 1;
    // GPU へ Dispatch (Compute Shader の起動) を依頼する。成功した時だけ焼き済みと記録し、失敗したら次フレームでやり直す。
    if (r.TryDispatch(bakeCS, resources)) {
        bakedTarget = h.iblBrdfLut;
    }
}


void IBLBrdfBakePass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // 描画グラフ (パスの実行順を管理する仕組み) から呼ばれる入口。実処理は ExecuteIBLBakeBrdfLutPass に任せる。
    // このパスは外部のテクスチャに書くため、グラフ上は出力なしに見える。ヘッダーの AllowCulling が false なのはそのため。
    ExecuteIBLBakeBrdfLutPass(ctx);
}
} // namespace fbzz::renderer
