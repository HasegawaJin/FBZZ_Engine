/// @file    DisplaySettings.hpp
/// @brief   ユーザーが Option 画面から変える表示の設定 (明るさ・描画解像度・発光の強さ)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 3 項目とも実行時だけの値で、アセットも ProjectSettings も保存しない。そのため項目一覧は持たない。
#pragma once

namespace fbzz::renderer {

/// @brief ユーザー設定レイヤー。Volume が丸ごと差し替える postProcess とは別に持ち、プレイヤーの設定が Volume に消されないようにする。
struct DisplaySettings {
    /// @note ユーザー設定レイヤー (Option 画面の「明るさ」)。Composite が画面フェードの
    /// @note 直前に 1 度だけ掛ける。1.0 で無加工、0.5〜2.0 を想定。
    /// @note postProcess の中には置かない ─ ApplyVolumeSettings が丸ごと差し替えるので、
    /// @note PostProcessVolume へ入った瞬間にプレイヤーの設定が消える。
    /// @note exposure も兼用しない (あちらはプロファイルが自由に上書きしてよい絵作りの値)。
    float brightness = 1.0f;

    /// @note 描画スケール (Option 画面の「描画解像度」)。内部の描画解像度だけを倍率で変え、
    /// @note 出力先 (ウィンドウ / ビューポート RT) は元の寸法のまま保つ。
    /// @note GPU コストは面積比で効くので 0.7 でおよそ半分になる。1.0 で等倍。
    /// @note UI は全ポストプロセスの後に出力先へ直接描くので、この倍率の影響を受けない。
    /// @note 値が変わると中間 RT を作り直す。UI 側は離散値か「離した時だけ反映」にすること。
    float renderScale = 1.0f;

    /// @note 発光の強さ (Option 画面の「発光の強さ」)。bloom.intensity へ掛ける倍率。
    /// @note 直接動かさないのは brightness と同じ理由 (ApplyVolumeSettings が丸ごと差し替える)。
    float bloomScale = 1.0f;
};

} // namespace fbzz::renderer
