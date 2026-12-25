/// @file    ProfilerGroups.hpp
/// @brief   Profiler の大分類の中を、もう一段細かく分ける対応表。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Profiler/ProfilerCategories.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace fbzz::editor::detail {

/// @brief 大分類の中の区分。並び順が画面の順になる。
enum class ProfilerGroupId : uint8_t {
    RENDER_PREPARE,     ///< シーンから描画データを作る処理。
    RENDER_CULLING,     ///< 見えない物を外す処理。
    RENDER_SHADOWS,     ///< 影。
    RENDER_OPAQUE,      ///< 不透明な物。
    RENDER_LIGHTING,    ///< 照明・遮蔽・反射。
    RENDER_TRANSPARENT, ///< 半透明・水・エフェクト。
    RENDER_RAY_TRACING, ///< レイトレーシング。
    RENDER_POST,        ///< 画面全体にかける効果。
    RENDER_OVERLAY,     ///< UI と、重ねる補助表示。
    RENDER_GRAPH,       ///< パスの計画と実行の段取り。
    RENDER_SUBMIT,      ///< GPU へ命令を渡す処理。
    PHYSICS_STEP,       ///< 衝突の検出と解決。
    PHYSICS_SYNC,       ///< シーンと物理のデータの受け渡し。
    PHYSICS_RAGDOLL,    ///< ラグドール。
    PHYSICS_CLOTH,      ///< 布。
    PHYSICS_TERRAIN,    ///< 地形の表面を調べる処理。
    SCRIPT_UPDATE,      ///< Update。
    SCRIPT_FIXED,       ///< FixedUpdate。
    SCRIPT_LATE,        ///< LateUpdate。
    SCRIPT_TRANSFER,    ///< C# とエンジンの間のデータの受け渡し。
    ANIMATION_POSE,     ///< 骨の姿勢の計算。
    ANIMATION_CORRECT,  ///< IK・制約・揺れ物。
    ANIMATION_DIRECT,   ///< カメラ・シーケンス・スプライン。
    EFFECT_PARTICLES,   ///< パーティクルと線の効果。
    EFFECT_WATER,       ///< 水と、水への干渉。
    EFFECT_ENVIRONMENT, ///< 天候・風・光のゆらぎ。
    AI_NAVIGATION,      ///< 経路と NavMesh。
    AI_DECISION,        ///< 感知と行動の選択。
    SCENE_TRANSFORM,    ///< 位置と向きを子へ伝える処理。
    SCENE_LIFECYCLE,    ///< 物の生成・破棄とシーンの切り替え。
    ASSET_STREAMING,    ///< 読み込みの続き。
    ASSET_RELOAD,       ///< 変更したファイルの反映。
    ASSET_SCENE_COPY,   ///< シーンとプレハブの複製・保存。
    EDITOR_PANELS,      ///< パネルの描画。
    EDITOR_INSPECTOR,   ///< Inspector。
    EDITOR_ASSETS,      ///< アセットブラウザー。
    EDITOR_VIEWPORT,    ///< Scene View の操作。
    EDITOR_AUTHORING,   ///< 地形やワールドの編集。
    WAIT_GPU,           ///< GPU か、命令を送る側の完了待ち。
    WAIT_WORKERS,       ///< 並列に動かした処理の合流待ち。
    COUNT
};

inline constexpr size_t PROFILER_GROUP_COUNT = static_cast<size_t>(ProfilerGroupId::COUNT); ///< 区分の数。

/// @brief 区分の表示情報。
struct ProfilerGroup {
    ProfilerGroupId id = ProfilerGroupId::COUNT; ///< 区分。
    ProfilerCategoryId category = ProfilerCategoryId::OTHERS; ///< 属する大分類。
    const char* name = ""; ///< 表示名。英語の原文。
    uint32_t color = 0; ///< 表示色。0xAABBGGRR 形式の ImGui 色。描画の区分だけが持ち、ほかは 0 で大分類の色を使う。
};

/// @brief 全ての区分を ProfilerGroupId の順に返す。
[[nodiscard]] std::span<const ProfilerGroup> ProfilerGroups();
/// @brief 計測区間が、大分類の中のどの区分かを決める。
/// @param[in] name 区間名。
/// @param[in] category ClassifyProfilerScope が決めた大分類。
/// @return 対応する区分。その大分類に区分が無い、または対応表に無ければ空。
[[nodiscard]] std::optional<ProfilerGroupId> ClassifyProfilerGroup(std::string_view name, ProfilerCategoryId category);
/// @brief 描画パスの名前から、描画の区分を決める。CPU の記録時間と GPU 時間で同じ区分になる。
/// @param[in] pass 描画パスの名前。
/// @return 対応する区分。対応表に無ければ空。
[[nodiscard]] std::optional<ProfilerGroupId> ClassifyRenderPass(std::string_view pass);

} // namespace fbzz::editor::detail
