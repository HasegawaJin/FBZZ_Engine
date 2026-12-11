/// @file    TaaDepthWitness.hpp
/// @brief   TAA の静止深度を保証できる入力だけを比較用の値列へ抽出する内部契約。
/// @author  Hasegawa Jin
/// @date    2026-11-06
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {
namespace taa_depth_detail {
/// @brief 深度の証明 (witness) が読む部品。const 参照だけの構造体で、RenderPassWith の Inputs と同じ書き方 (MakeParts で入力から詰められる)。
struct DepthWitnessInputs {
    const ViewCore& core; ///< 資源の世代・コマンド記録 (バッファの状態の読み取り)・レイヤーマスク。
    const RenderPassInputs& passInputs; ///< このフレームのシーンの入力 (renderInputs)。
    const RenderViewLayout& layout; ///< ビューの内部解像度。
    const RenderCullingState& culling; ///< カリング設定 (視錐台・遮蔽・距離・極小物)。
    const RenderPlanSettings& plan; ///< 表示モード。
    const GeometrySettings& geometry; ///< 描画方式とインスタンス化。
};

/// @return 静止した不透明深度を証明できるとき true。false のとき witness は使用しない。
/// @note Scene・資源の借用は呼出中に限り、履歴には値だけを残す。
FBZZ_GRAPHICS_API bool BuildDepthWitness(const DepthWitnessInputs& in, std::vector<uint64_t>& witness);
}
}
