/// @file    ClothPinBrush.hpp
/// @brief   布の固定点ブラシのストローク状態とビューポート入口。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#pragma once
#include <array>
#include <string>
#include <vector>
#include <cstdint>
struct ImVec2;
namespace fbzz::scene { class Scene; }
namespace fbzz::editor {
struct EditorContext;
/// @note ドラッグ中は候補だけ保持し、離したとき Operator に一括適用する。中断時にシーンを戻す必要がない。
struct ClothPinBrush {
    float radius = 24.0f; ///< ブラシ半径 [px]。
    float lastX = 0.0f; ///< 前回のブラシ位置の X (スクリーン座標)。
    float lastY = 0.0f; ///< 前回のブラシ位置の Y (スクリーン座標)。
    bool dragging = false; ///< ストローク中なら true。
    bool remove = false; ///< true なら固定を外す側のストローク。
    bool beforeOverride = false; ///< ストローク前の距離上書きの有無。Undo の元値。
    bool distanceMode = false; ///< 距離を指定するモードなら true。
    bool anchorMode = false; ///< アンカーを指定するモードなら true。
    bool strokeDistanceMode = false; ///< 現在のストロークが距離を指定するモードなら true。
    bool beforeUseSkinning = false; ///< ストローク前のスキニング使用の有無。Undo の元値。
    float distance = 0.1f; ///< 距離モードで設定する距離。
    float strokeDistance = 0.1f; ///< 現在のストロークで設定する距離。
    float beforeDefaultDistance = 0.1f; ///< ストローク前の既定距離。Undo の元値。
    std::vector<int> beforeDistanceParticles; ///< ストローク前に距離を持っていた質点の ID。Undo の元値。
    std::vector<float> beforeDistances; ///< beforeDistanceParticles に対応する距離。Undo の元値。
    int lastFrame = -1; ///< 最後に処理したアプリケーションフレーム番号。
    scene::Scene* scene = nullptr; ///< 編集対象のシーン。借用。
    std::string target; ///< 編集対象を識別する文字列。
    std::string assetPath; ///< 編集対象のアセットパス。
    uint64_t revision = 0; ///< ストローク開始時のアセットの版。
    std::array<float, 9> shape{}; ///< 編集対象の形状を表す 9 要素の値。
    std::vector<int> beforePins; ///< ストローク前の固定質点の ID。Undo の元値。
    std::vector<bool> touched; ///< ストロークで触れた質点の印。
};
/// @note 画面座標の円で奥の質点も選ぶ。候補は物理質点 ID なので UV seam も一度だけ編集する。
/// @see Docs/design/cloth.md 固定点ブラシ。
/// @return 同frameに固定点HUDがmouseを取得した場合true。
bool DrawClothPinBrush(EditorContext& ctx, ClothPinBrush& brush, const ImVec2& min, const ImVec2& size, bool hovered, bool editable);
}
