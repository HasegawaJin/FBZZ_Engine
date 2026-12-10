/// @file    FroxelFogPass.cpp
/// @brief   視錐台フロクセルへ霧を焼き、Z 方向へ積分する
/// @author  Hasegawa Jin
/// @date    2026-08-25

/// @note Inject → Integrate の 2 ディスパッチ。結果は `RenderViewResources::froxelIntegrated` に残り、
/// @note Composite が深度からスライスを引いて 1 回サンプルする。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "UnderwaterPassHelpers.hpp"
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>

namespace fbzz::renderer {

namespace {
/// @brief スライス内サンプル位置のディザ列。
/// @note 乱数でなく Halton 列にするのは、連続する数フレームが偏らずスライスを均等に埋める
/// @note ため。乱数だと同じ位置を続けて引いた瞬間に「板」が戻ってしまう。
float HaltonBase2(uint32_t index)
{
    // Halton 列 (基数 2) の index 番目の値 (0 以上 1 未満) を返す。値を使って、フロクセル内のサンプル位置をフレームごとにずらす。
    // 作り方: index + 1 を 2 進数で書き、桁を小数点の右へ反転して並べる (例: 1 -> 0.5、2 -> 0.25、3 -> 0.75)。
    // 乱数よりも値が偏らず均等に空間を埋めるので、数フレームの平均で滑らかな霧になる。
    float result = 0.0f;
    float f = 0.5f;
    for (uint32_t i = index + 1u; i > 0u; i >>= 1u) {
        if (i & 1u) {
            result += f;
        }
        f *= 0.5f;
    }
    return result;
}

// 霧を計算できる条件をまとめて判定する。
bool CanRunFroxelFog(const FroxelFogPass::Inputs& in)
{
    const auto& owner = in.froxelFogResources;
    const auto& view = in.view;
    return in.froxelFog.enabled
        // 光学水中では水媒体が視界を担当し、粒子を含め空気の霧を重ねない。
        && !UsesOpticalUnderwater(in.passInputs.Environment().underwater)
        && in.environment.froxelFogState != nullptr
        && owner.froxelInjectCS.IsValid() && owner.froxelIntegrateCS.IsValid()
        && view.froxelScatter.IsValid()  && view.froxelIntegrated.IsValid();
}

// 霧を計算できない場合の後始末。霧を切った状態 (gridZ = 0) を定数バッファへ書き、履歴を無効にする。
void DisableFroxelFog(const FroxelFogPass::Inputs& in)
{
    const auto& fogCB = in.froxelFogResources.froxelFogCB;
    if (fogCB.IsValid()) {
        // gridZ = 0 が「無効」の印
        const FroxelFogCB disabled{};
        // 定数を定数バッファ (CPU から GPU へ値を渡す領域) に書き込む。
        in.core.Resources().Update(fogCB, &disabled, sizeof(FroxelFogCB));
    }
    // 走らなかったフレームのぶん履歴が途切れる。次に有効化されたとき
    // 古いボリュームを混ぜないよう、ここで無効化しておく。
    if (auto* state = in.environment.froxelFogState) {
        state->grid[0] = state->grid[1] = state->grid[2] = 0u;
    }
}

// ビューごとの状態 (前フレームの行列・格子の大きさ・ジッター番号) を更新しながら、シェーダーへ渡す霧の定数を作る。
FroxelFogCB BuildFroxelFogConstants(const Camera& camera, const FroxelFogSettings& fog,
                                    FroxelFogViewState& state)
{
    // 格子の大きさ (画面 X・画面 Y・奥行き Z の分割数)。0 だと確保や割り算が壊れるので最小 1 にする。
    const uint32_t gridX = (std::max)(fog.gridX, 1u);
    const uint32_t gridY = (std::max)(fog.gridY, 1u);
    const uint32_t gridZ = (std::max)(fog.gridZ, 1u);

    // ジッター (サンプル位置の小さなずらし) の番号を 1 進める。& 31 で 0〜31 を繰り返す。
    state.jitterIndex = (state.jitterIndex + 1u) & 31u;

    // 画面とワールドを結ぶ行列 (射影 x ビュー)。履歴の引き直しと、画面位置からワールド位置への逆変換に使う。
    const math::Matrix4 viewProj =
        camera.GetProjectionMatrix() * camera.GetViewMatrix();

    // 前フレームの結果を使えるか。格子の大きさが前と同じ場合だけ使える。
    const bool historyValid =
        state.grid[0] == gridX && state.grid[1] == gridY && state.grid[2] == gridZ;

    // シェーダーへ渡す霧の定数を作る。逆行列は画面位置をワールド位置へ戻すため、前フレームの行列は履歴の位置を探すため。
    FroxelFogCB data{};
    data.invViewProj   = math::Matrix4::Inverse(viewProj);
    data.prevViewProj  = state.prevViewProjection;
    data.historyValid  = historyValid ? 1u : 0u;
    // 今フレームの寄与率。指数移動平均なので実効窓は約 1/α フレーム。ジッター周期と
    // 一致させるのは、スライス内ジッターが Halton 列を 32 個で一巡するため。窓が短い
    // と列を一巡ぶん平均できず平均値が列に沿って揺れ、光源近くは 1/d^2 の勾配が急
    // なのでそのまま明滅になる (以前の 1/8 は窓 8 フレームで周期の 1/4 だった)。窓を
    // 伸ばすぶん動くものは尾を引くが、霧は低周波でカメラ移動は FBZZ_FroxelHistoryUVW
    // の再投影が吸収するため周期側に合わせる。履歴が無いフレームは全部を今フレームで埋める。
    // 履歴との混ぜ具合 (数値が小さいほど履歴を重視して滑らかになる)。履歴が無いときは今フレームだけ使う。
    data.historyBlend  = historyValid ? (1.0f / 32.0f) : 1.0f;

    // 次のフレームのために、今回の行列と格子の大きさを保存する。
    state.prevViewProjection = viewProj;
    state.grid[0] = gridX;
    state.grid[1] = gridY;
    state.grid[2] = gridZ;
    // カメラ位置、霧を計算する手前と奥の距離。奥は手前の 2 倍以上を保証する (範囲が 0 に潰れないように)。
    data.cameraPos     = camera.m_position;
    data.nearDistance  = (std::max)(fog.nearDistance, 0.01f);
    data.farDistance   = (std::max)(fog.farDistance, data.nearDistance * 2.0f);
    // 霧の反射色 (albedo) と自発光の色。密度は負にならないよう下限 0。
    data.albedo        = { fog.albedo[0], fog.albedo[1], fog.albedo[2] };
    data.emissive      = { fog.emissive[0], fog.emissive[1], fog.emissive[2] };
    data.density       = (std::max)(fog.density, 0.0f);
    // g = ±1 は位相関数の分母が 0 に落ちる特異点。手前で止める。
    data.anisotropy    = std::clamp(fog.anisotropy, -0.95f, 0.95f);
    data.heightFalloff = (std::max)(fog.heightFalloff, 0.0f);
    data.heightStart   = fog.heightStart;
    // このフレームのジッター量 (Halton 列から取る)。
    data.jitter        = HaltonBase2(state.jitterIndex);
    data.gridX         = gridX;
    data.gridY         = gridY;
    data.gridZ         = gridZ;
    // 環境光による霧の明るさと、ライトの散乱の強さ。
    data.ambient       = (std::max)(fog.ambient, 0.0f);
    data.lightScattering = std::isfinite(fog.lightScattering)
        ? std::clamp(fog.lightScattering, 0.0f, 8.0f) : 1.0f;
    return data;
}

// 1 回目 (Inject): 格子の各ブロックについて、霧の密度とライトからの散乱光を計算し、froxelScatter (3D の UAV = GPU から書けるテクスチャ) に書く。
void DispatchFroxelInject(const FroxelFogPass::Inputs& in, PassResources& res, const FroxelFogCB& data)
{
    auto& resources = in.core.Resources();
    const auto& owner = in.froxelFogResources;
    const auto& view = in.view;
    // 設定: 定数バッファ (b)・読み取りテクスチャ (t)・書き込み先 (u) の番号は、シェーダー側の宣言と一致させる。
    renderer::ComputeCall inject;
    inject.shader              = owner.froxelInjectCS;
    // b0: view / cameraPos
    inject.constantBuffers[cb::CAMERA]  = in.common.frameCB;
    // b3: Directional (Legacy 時は点光源 / スポットも)
    inject.constantBuffers[cb::LIGHT]  = in.common.lightCB;
    // b4: カスケードシャドウ
    inject.constantBuffers[cb::SHADOW]  = in.shadowResources.shadowCB;
    // b12: Spot / Point の影と Cookie
    inject.constantBuffers[cb::PUNCTUAL_SHADOW] = in.shadowResources.punctualShadowCB;
    // b13
    inject.constantBuffers[cb::FROXEL_FOG] = owner.froxelFogCB;

    // ライトの供給元。束縛の規則は `BindForwardShadingResources` と同じにすること
    // (片方だけ変えると霧とサーフェスに映るライトの顔ぶれがずれる)。クラスタの Z
    // スライスはカメラ near 〜 clustered.maxDistance (既定 200m) を覆い、froxelFar
    // (既定 64m) がその外側まで伸びると奥のフロクセルは最終スライスへ丸められそこの
    // ライトを引くが、霧の最奥だけの話なので破綻はしない。
    // ライトの供給方法がクラスタ方式 (画面を小さな領域に分け、領域ごとに影響するライトを管理する方式) なら、そのライトの一覧と領域ごとの番号表も結び付ける。
    const auto clusterLightMode = in.passInputs.Lighting().clusterLightMode;
    if (clusterLightMode != ClusterLightMode::Legacy) {
        // b9: 供給モード / グリッド係数
        inject.constantBuffers[cb::CLUSTER] = in.clusterLightResources.clusterCB;
        // t29: 統合ライト配列
        inject.srvBuffers[srv::PUNCTUAL_LIGHTS]     = view.punctualLightBuffer;
        if (UsesClusterLightIndices(clusterLightMode))
            // t30: クラスタごとのライト番号
            inject.srvBuffers[srv::CLUSTER_INDICES] = in.clusterLightResources.clusterIndexBuffer;
    }
    // t8
    // 影のテクスチャ (カスケードシャドウ、点光源・スポットライトの影、ライトクッキー) を読み取り用に結び付ける。霧が影の中では暗くなるために必要。
    inject.srvInputs[srv::SHADOW]        = resources.RenderTargets().GetDepthTexture(res.Target(resname::SHADOW_MAP));
    // t28
    inject.srvInputs[srv::PUNCTUAL_SHADOW]       = resources.RenderTargets().GetDepthTexture(res.Target(resname::PUNCTUAL_SHADOW_MAP));
    // t31
    inject.srvInputs[srv::LIGHT_COOKIE]       = resources.RenderTargets().GetColorTexture(res.Target(resname::LIGHT_COOKIE_ATLAS), 0);
    // 履歴が使えるときだけ、前フレームの散乱結果を読み取り用に結び付ける。
    if (data.historyValid != 0u)
        // t20: 前フレームの散乱
        inject.srvInputs[srv::FROXEL_HISTORY]   = view.FroxelScatterHistory();
    // u0
    inject.uavOutputs[uav::FROXEL_SCATTER]       = view.FroxelScatter();
    // 格子全体を 8x8x1 のスレッドグループで覆う数 (Z は 1 ブロックずつ)。(n + 7) / 8 は切り上げ割り算。
    inject.dispatchX           = (data.gridX + 7) / 8;
    inject.dispatchY           = (data.gridY + 7) / 8;
    inject.dispatchZ           = data.gridZ;
    // Inject を GPU に実行させる。
    in.core.Commands().Dispatch(inject, resources);
}

// 2 回目 (Integrate): 各 XY 位置について、手前から奥へブロックを順にたどり、霧の見え方 (散乱光の合計と光の透過率) を足し合わせて froxelIntegrated へ書く。
void DispatchFroxelIntegrate(const FroxelFogPass::Inputs& in, const FroxelFogCB& data)
{
    const auto& owner = in.froxelFogResources;
    const auto& view = in.view;
    // Z 列ごとに直列積分するので dispatchZ は 1。
    renderer::ComputeCall integrate;
    integrate.shader              = owner.froxelIntegrateCS;
    integrate.constantBuffers[cb::FROXEL_FOG] = owner.froxelFogCB;
    // t20
    integrate.srvInputs[srv::FROXEL_SCATTER]       = view.FroxelScatter();
    // u1
    integrate.uavOutputs[uav::FROXEL_INTEGRATED]       = view.froxelIntegrated;
    integrate.dispatchX           = (data.gridX + 7) / 8;
    integrate.dispatchY           = (data.gridY + 7) / 8;
    integrate.dispatchZ           = 1;
    // Integrate を GPU に実行させる。
    in.core.Commands().Dispatch(integrate, in.core.Resources());
}

} // namespace

void FroxelFogPass::Run(PassResources& res, const Inputs& in, RenderPassOutputs&)
{
    // フロクセル霧 (ボリューメトリックフォグ) パスの本体。カメラの視錐台を 3D の格子 (フロクセル = 画面の XY と奥行き Z の小さなブロック) に分け、
    // 各ブロックの霧の濃さと光の当たり方を計算して、カメラ側から奥へ足し合わせる。
    // 画面にどう効くか: 霧の中を光が通って見える (光の筋、遠くほど濃くかすむ空気) 立体的な霧になる。
    // 読むもの: カメラ・ライト・影 (カスケードシャドウ、点光源・スポットの影、ライトクッキー) の各テクスチャ、前フレームの霧の結果 (履歴)。
    // 書くもの: froxelScatter (各ブロックの散乱光) と froxelIntegrated (奥へ積分した結果)。Composite が深度から該当の奥行きを引いて使う。
    // 呼ばれる時期: シャドウマップが出来たあと、Composite より前。
    // 2 回の Compute Shader: (1) Inject: 各ブロックに霧の密度と光を書き込む、(2) Integrate: 奥行き方向へ足し合わせる。
    const auto& fogCB = in.froxelFogResources.froxelFogCB;

    // 走れない条件では霧を切った状態を b13 へ明示的に書いてから帰る。定数バッファの
    // 束縛はドローをまたいで残るため、何も書かず帰ると Composite が前フレームの b13
    // (gridZ != 0) を読んだまま未束縛の t23 をサンプルし、透過率 0 で画面全体が真っ黒
    // になる (3D コンピュートテクスチャ未対応バックエンドも同じ経路)。froxelFogState
    // が無いフレームもここを通す必要があるため、null 判定は早期 return でなく canRun に畳む。
    if (!CanRunFroxelFog(in)) {
        DisableFroxelFog(in);
        return;
    }
    if (!fogCB.IsValid()) {
        return;
    }

    // ここから霧を計算する。ビューごとの状態 (前フレームの行列・格子の大きさ・ジッター番号) を取り出す。
    // 履歴の引き直しに使う前フレームの行列とグリッド寸法。グリッドが変わった/霧を
    // 切って入れ直したフレームは前の中身が今のグリッドと対応しないため履歴を捨てる
    // (寸法を 0 にするのが無効の印)。static で持てないのはフロクセルのグリッドが
    // カメラの視錐台に貼り付いているため。SceneView と GameView が 1 組を共有すると
    // 相手のカメラ行列で履歴を引き直し、相手が今フレーム書いたボリュームを前フレーム
    // として読み、霧が視界の中でとぎれとぎれに明滅する。状態はビューが持つ。
    auto& state = *in.environment.froxelFogState;

    const FroxelFogCB data = BuildFroxelFogConstants(in.core.GetCamera(), in.froxelFog, state);
    in.core.Resources().Update(fogCB, &data, sizeof(FroxelFogCB));

    DispatchFroxelInject(in, res, data);
    DispatchFroxelIntegrate(in, data);
}


void FroxelFogPass::Setup(PassBuilder& builder) const
{
    // レンダーグラフ (パスの読み書きから実行順を決める仕組み) への申告: 影テクスチャとライトクッキーのアトラスを読む。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);
}

FBZZ_DEFINE_PASS_WITH(FroxelFogPass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
