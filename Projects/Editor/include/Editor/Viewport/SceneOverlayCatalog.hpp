/// @file    SceneOverlayCatalog.hpp
/// @brief   Scene View に重ねる表示の一覧。画面・メニュー・操作の登録簿が同じ一覧から作られる。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <span>
#include <string_view>

namespace fbzz::editor {
struct EditorContext;

/// @brief 一覧の見出し。並び順が画面とメニューの順になる。
enum class SceneOverlayGroup : uint8_t {
    GENERAL,    ///< 編集の目安と統計。
    COLLISION,  ///< 当たり判定の形と、その区分ごとの絞り込み。
    PHYSICS,    ///< 剛体・制約・物理の範囲。
    ANIMATION,  ///< 骨・IK・揺れ物。
    EFFECTS,    ///< パーティクル・流れ・水。
    NAVIGATION, ///< NavMesh と AI の感知範囲。
    RENDERING,  ///< 光源・影・LOD などの範囲。
    COUNT
};

/// @brief 重ねて出す表示 1 つ。
/// @note 値の置き場は EditorContext と ProjectSettings に分かれているため、参照を返す関数で隠す。
struct SceneOverlay {
    const char* key; ///< viewport.overlays.* の引数名。
    const char* operatorId; ///< 切り替える操作の ID。
    const char* label; ///< 画面とメニューの表示名。英語の原文。
    const char* operatorLabel; ///< 操作の表示名。英語の原文。
    const char* description; ///< 操作の説明。何を調べるときに使うかまで書く。
    const char* tooltip; ///< 画面でホバーしたときの説明。無ければ nullptr。
    SceneOverlayGroup group; ///< 見出し。
    bool standard; ///< 何も調べていないときに出しておくものなら true。
    const char* parentKey; ///< これが OFF なら意味を持たない、親の key。無ければ nullptr。
    bool& (*value)(EditorContext& ctx); ///< 今の値への参照を返す。
    const char* heading = nullptr; ///< 親の下で分ける小見出し。英語の原文。同じ小見出しの項目は続けて並べる。
    math::Vector4 color{0.0f, 0.0f, 0.0f, 0.0f}; ///< この区分を描く線の色。凡例として横に出す。w が 0 なら色を持たない。
    const char* coveredByKey = nullptr; ///< これが ON の間は、その表示に含まれるので意味を持たない key。無ければ nullptr。
};

/// @brief 用途ごとに、必要な表示だけをまとめて出す組み合わせ。
struct SceneOverlayPreset {
    const char* id; ///< 操作の引数に使う名前。
    const char* label; ///< 表示名。英語の原文。
    const char* tooltip; ///< 説明。英語の原文。
};

/// @brief 全ての表示を、見出しの順に並べて返す。
[[nodiscard]] std::span<const SceneOverlay> SceneOverlays();
/// @brief 見出しの表示名 (英語の原文) を返す。
/// @param[in] group 見出し。
[[nodiscard]] const char* SceneOverlayGroupLabel(SceneOverlayGroup group);
/// @brief 用途ごとの組み合わせを返す。
[[nodiscard]] std::span<const SceneOverlayPreset> SceneOverlayPresets();

/// @brief key の表示を返す。無ければ nullptr。
[[nodiscard]] const SceneOverlay* FindSceneOverlay(std::string_view key);

/// @brief 当たり判定の絞り込みで、隠している区分の数。0 なら全ての区分を出している。
/// @param[in] ctx 値を読む先。
[[nodiscard]] int CountHiddenColliderKinds(EditorContext& ctx);

/// @brief 普段は出さない表示のうち、今出ているものを数える。消し忘れに気付けるようにするための数。
/// @param[in] ctx 値を読む先。
[[nodiscard]] int CountExtraSceneOverlays(EditorContext& ctx);
/// @brief 組み合わせのとおりに、全ての表示を切り替える。
/// @param[in,out] ctx 値を書く先。
/// @param[in] presetId 組み合わせの名前。
/// @return 知らない名前なら false。その場合は何も変えない。
bool ApplySceneOverlayPreset(EditorContext& ctx, std::string_view presetId);
/// @brief 今の表示が、組み合わせのとおりか。
/// @param[in] ctx 値を読む先。
/// @param[in] presetId 組み合わせの名前。
[[nodiscard]] bool IsSceneOverlayPresetActive(EditorContext& ctx, std::string_view presetId);

} // namespace fbzz::editor
