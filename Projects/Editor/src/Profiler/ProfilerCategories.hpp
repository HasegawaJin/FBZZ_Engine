/// @file    ProfilerCategories.hpp
/// @brief   計測区間の名前から、Profiler の表示カテゴリを決める対応表。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace fbzz::editor::detail {

/// @brief CPU 時間の内訳に使う大分類。並び順が内訳の帯と凡例の順になる。
enum class ProfilerCategoryId : uint8_t {
    RENDERING, ///< 描画の準備と命令の記録。
    PHYSICS,   ///< 剛体・布・ラグドール。
    SCRIPTS,   ///< C# スクリプトと、その受け渡し。
    ANIMATION, ///< アニメーション・IK・カメラ・シーケンス。
    EFFECTS,   ///< パーティクル・天候・水面との干渉。
    AI,        ///< ナビゲーションとビヘイビアツリー。
    UI,        ///< ゲーム画面の UI。
    AUDIO,     ///< 音声。
    SCENE,     ///< シーンの更新と Transform の伝播。
    ASSETS,    ///< アセットの読み込み・保存・ホットリロード。
    INPUT,     ///< 入力とウィンドウメッセージ。
    EDITOR,    ///< エディターのパネルと編集ツール。
    WAITING,   ///< 別スレッドや GPU の完了待ち。CPU の処理ではない。
    OTHERS,    ///< 対応表に無い区間。
    COUNT
};

inline constexpr size_t PROFILER_CATEGORY_COUNT = static_cast<size_t>(ProfilerCategoryId::COUNT); ///< カテゴリの数。

/// @brief 計測区間に付ける分類の表示情報。
/// @note name は対応表が持つ静的文字列。呼出元が独自の分類を渡す場合は、使い終わるまで文字列を保持する。
struct ProfilerCategory {
    const char* name = "Others"; ///< カテゴリ名。
    uint32_t color = 0; ///< 表示色。0xAABBGGRR 形式の ImGui 色。
    ProfilerCategoryId id = ProfilerCategoryId::OTHERS; ///< 内訳の集計に使う分類。
};

/// @brief 全カテゴリを ProfilerCategoryId の順に返す。
[[nodiscard]] std::span<const ProfilerCategory> ProfilerCategories();
/// @brief ID に対応するカテゴリの表示情報を返す。
/// @param[in] id カテゴリ。COUNT は OTHERS として扱う。
[[nodiscard]] const ProfilerCategory& ProfilerCategoryInfo(ProfilerCategoryId id);
/// @brief 計測区間の名前と、計測側が付けた分類名からカテゴリを決める。
/// @param[in] name 区間名。`所有者::処理` や `所有者.段階` の形なら所有者で判定する。
/// @param[in] recordedCategory 計測側の分類名。名前で決まらないときだけ使う。
/// @return 対応するカテゴリ。どちらでも決まらなければ OTHERS。
/// @note 部分一致にはしない。`Terrain` を含むだけの編集ツールや、`Renderer` を含む待機を描画と数えないため。
[[nodiscard]] const ProfilerCategory& ClassifyProfilerScope(std::string_view name, std::string_view recordedCategory);

} // namespace fbzz::editor::detail
