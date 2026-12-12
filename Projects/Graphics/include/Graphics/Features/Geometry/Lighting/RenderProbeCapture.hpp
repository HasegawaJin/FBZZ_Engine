/// @file    RenderProbeCapture.hpp
/// @brief   反射プローブの捕捉とライトプローブのベイクを GPU 命令へ記録する関数。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/RenderData/RenderProbeInput.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
#include <span>

namespace fbzz::renderer {

class Camera;
struct AdvancedGraphicsCB;

/// @note 値入力と結果の型は Frame/RenderData/RenderProbeInput.hpp が持つ。ここは記録する実行側だけを宣言する。
/// @note どの関数も入力全体 (RenderViewInputs) を受け取らず、読む部品だけを受け取る。入力全体を持つ側は `GeometryDrawParts{PartReader{ctx}}`・`ViewCore{ctx}`・`ReadPart<ShadowSettings>(ctx)` で渡す。
/// @see Docs/design/graphics-library.md

/// @brief 反射プローブ 1 つぶんのキューブ 6 面を撮り、拡散用・鏡面用の IBL テクスチャへ畳み込む。
/// @param[in] parts 撮影する側のビューの描画の束 (記録・資源・シーン入力・照明の入力・時刻・照明の束縛を読む)。
/// @param[in] shadow 影の設定 (撮影用の影の定数を作る)。
/// @param[in] input 撮影位置・解像度・描画先・大気・周辺メッシュも撮るか。
/// @param[out] output 成功時に畳み込んだテクスチャ。所有は呼び出し側へ移る。
/// @return 捕捉専用の b4/b12 が無効、または畳み込みに失敗したら false。output は変更しない。
/// @note DynamicScene は現在の直射光と world-space cloud shadow を捕捉し、主カメラ依存の shadow/cookie/AO は unavailable とする。主ビューの shadow 定数は変更しない。
FBZZ_GRAPHICS_API bool CaptureReflectionProbe(const GeometryDrawParts& parts, const ShadowSettings& shadow,
    const RenderReflectionProbeInput& input, RenderReflectionProbeResult& output);
/// @brief 指定カメラの前方を通常 Z の 2D HDR ターゲットへ描く。主ビューの可視性は使わない。
/// @param[in] parts 撮影する側のビューの描画の束 (記録・資源・シーン入力・照明の束縛と面撮影の b8 を読む)。
/// @param[in] shadow 影の設定 (撮影用の影の定数を作る)。
/// @param[in] input 描画先、所有者、縦の解像度と大気定数。ターゲットは呼出側が所有する。
/// @param[in] camera ワールド空間の撮影位置・姿勢、画角（度）、クリップ距離（m）。
/// @param[in] excludedIndices このシーンの撮影から除く実体のインデックス。昇順。
/// @return 必須の描画資源が無い場合は false。
FBZZ_GRAPHICS_API bool CaptureSurfaceView(const GeometryDrawParts& parts, const ShadowSettings& shadow,
    const RenderReflectionProbeInput& input, const Camera& camera, std::span<const uint32_t> excludedIndices);
/// @brief 鏡などの面撮影で、材質が主ビューと同じ IBL・天候・Light Probe Volume で照らされるよう b8 を用意する。
/// @param[in] core 撮影するビューの共通部分 (資源と、撮影用 b8・BRDF 表の持ち主を読む)。
/// @param[in,out] environment 撮影するビューの環境の状態。IBL のキューブを読み、成功時は surfaceCaptureAdvancedCB に撮影用の定数バッファを書く。
///                            呼出側は撮影を終えたら surfaceCaptureAdvancedCB を空に戻す (キューブ撮影へ持ち越さない)。
/// @param[in] viewShading 主ビューがこのフレームに確定した b8。null なら何もせず、材質は IBL なしの環境光で照らされる。
/// @return 撮影用の b8 を設定した場合は true。共有の定数バッファが無いときも false。
/// @note 画面空間 AO と接触影は主カメラの画素に対応するため 0 にする。撮影時に IBL のキューブが揃っていなければ IBL も切る。
FBZZ_GRAPHICS_API bool PrepareSurfaceCaptureShading(const ViewCore& core, RenderEnvironmentState& environment,
    const AdvancedGraphicsCB* viewShading);

/// @brief ライトプローブ 1 つの 6 面を描き、球面調和へ射影して生の SH ボリュームへ書く。
/// @param[in] parts ベイクする側のビューの描画の束 (記録・資源・シーン入力・描画を許すレイヤー・IBL・照明の束縛を読む)。
/// @param[in] shadow 影の設定 (撮影用の影の定数を作る)。用意できなければ何もしない。
/// @param[in] input 焼くボリュームの格子・面の描画先・SH の出力先。
/// @param[in] index ボリューム内のプローブの通し番号 (x が最も速く変わる並び)。
/// @param[in] probeInput 多重反射のときに面の照明が読む前回の SH。無効なら読まない。
FBZZ_GRAPHICS_API void BakeLightProbe(const GeometryDrawParts& parts, const ShadowSettings& shadow,
    const RenderLightProbeInput& input, int index, ResourceHandle<TextureTag> probeInput);
/// @brief 生の SH ボリュームから、壁に埋まったプローブを周りの有効な値で埋めた描画用ボリュームを作る。
/// @param[in] core ビューの共通部分 (記録・資源と、膨張のシェーダーの持ち主を読む)。
/// @param[in] input 焼いているボリュームの格子と、生・描画用のボリューム。
/// @note 毎回全プローブを書き直すので、焼き途中でも描画用ボリュームは «その時点で焼けた値» を持つ。
FBZZ_GRAPHICS_API void DilateLightProbeVolume(const ViewCore& core, const RenderLightProbeInput& input);

}
