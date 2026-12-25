/// @file    DebugViewSettings.hpp
/// @brief   Scene View と Game View が重ねる診断表示のスイッチ。
/// @author  Hasegawa Jin
/// @date    2026-12-06

/// @note 診断表示の描画は Engine の Debug パスが担当し、Graphics は値を一切読まない。
/// @note そのため RenderSettings (Graphics) ではなく、パスを持つ Engine 側が設定の所有者になる。
/// @note Graphics が読む診断系の設定 (plan.viewMode / shadow.debugVisualizeCascades 等) は
/// @note       引き続き RenderSettings に置く。線の描画自体は Graphics の DebugDraw 契約が受け持つ。
/// @warning 値は POD のまま保つこと。ビューごとに値で渡すので、動的確保を持つ型は足さない。
#pragma once
#include <Engine/Rendering/ColliderDebugFilter.hpp>
#include <cstdint>
#include <type_traits>

namespace fbzz::scene {

/// @note NavMesh オーバーレイの描き方。showNavMesh が true のときだけ効く。
/// @note 1 枚に全部載せると cellSize が小さいシーンでポリゴン境界の線だけで画面が埋まる。
/// @note Recast Demo と同じく、何を確かめたいかで描くものを切り替える。
enum class NavMeshDrawMode : uint8_t {
    /// @note 歩行可能面を不透明寄りに塗り、外周のエッジだけを強調する。形と穴を読む既定値。
    Solid       = 0,
    /// @note 同じ塗りを薄くして地形を透かす。NavMesh と地面のズレを見るとき。
    Transparent = 1,
    /// @note areaType ごとに色を変える。NavMesh Modifier の塗り分けが効いているかを見るとき。
    Areas       = 2,
    /// @note 隣接ポリゴン間の Portal を描く。経路が繋がらない原因が接続かを見るとき。
    Portals     = 3,
    /// @note ベイクのセル判定 (歩行可 / 急斜面 / 段差 / 障害物 / 半径不足) をそのまま描く。
    /// @note 「なぜここに面が張られないか」を追うとき。ベイク時の格子が残っている場合のみ。
    Voxels      = 4,
};

/// @note 診断表示のスイッチ一式。既定値は旧 RenderSettings の同名フィールドと同じ。
struct DebugViewSettings {
    bool showColliders        = false; ///< 当たり判定を描くか。どの区分を描くかは colliderFilter で絞る。
    bool showWheelColliders   = false; ///< showColliders がオフのときも、車輪だけを描くか。
    bool showTerrainCollision = false; ///< showColliders がオフのときも、地形だけを描くか。
    ColliderDebugFilter colliderFilter; ///< showColliders で描く区分。モードなので Strip しない。
    bool showDecalBounds      = false;
    bool showNavMesh          = true;
    bool showNavSensors       = false;
    NavMeshDrawMode navMeshDrawMode = NavMeshDrawMode::Solid;
    /// @note NavMesh オーバーレイを描くカメラ距離 [m]。0 以下で無制限。
    /// @note 既定で切るのは、遠景の細かいポリゴンが画面を線で埋めて手前の穴が読めなくなるため。
    float navMeshDrawDistance = 120.0f;
    bool showSkeleton         = false;
    /// @note true なら選択中 (selection.selectedObjects) のスケルトンだけ描く。モードなので Strip しない。
    bool skeletonSelectedOnly = true;
    bool showGrid             = false;
    bool showLightRange       = false;
    /// @note エミッターの発生形状と初速。
    bool showVFXGizmos        = false;
    /// @note FlowField の範囲・減衰・流れの向き。
    bool showFlowFields       = false;
    /// @note 格子点で評価した実効流速の矢印。
    bool showFlowSamples      = false;
    /// @note VolumeComponent のトリガー形状と効果。
    bool showPhysicsVolumes   = false;
    /// @note 全 WaterComponent の水流・渦・浮力の届く深さ。選択に依らず出す。
    bool showWaterFlow        = false;
    /// @note 物理拘束。Play 中は World の実体、編集中は JointComponent の値から描く。
    bool showConstraints      = false;
    /// @note ラグドールの剛体・可動域・接触点。
    bool showRagdoll          = false;
    /// @note スクリプトの OnDrawGizmos / OnDrawGizmosSelected と debug.Draw* の要求。
    /// @note 既定 false。配布ビルドと Game View で出さないため、エディターが Scene View でだけ立てる。
    bool showScriptGizmos     = false;
    /// @note 選択中 RigidBody の速度 (1 秒後の到達点) と重心。
    bool showRigidBodies      = false;
    bool showContacts         = false; ///< 物理が最後に解決した接触点を描くか。物理の World を渡すビューだけに出る。
    /// @note IKSolver のチェーン・ターゲット・ポール。
    bool showIK               = false;
    /// @note SpringBone のチェーンとコライダー。
    bool showSpringBones      = false;
    /// @note SocketAttachment / TransformConstraint の追従先への線。
    bool showAttachments      = false;
    /// @note 選択中の VFXLine / VFXBeam / Trail / MeshTrail / LineRenderer の経路。
    bool showVFXPaths         = false;
    bool showTerrainBounds    = false;
    /// @note LODGroup の判定球 (size × 最大スケール)。色は現在の LOD 段。
    bool showLODBounds        = false;
    /// @note UI 要素の矩形・アンカー・ピボットを Canvas 上へ重ねる。
    bool showUIRects          = false;

    /// @brief 診断表示をすべて切る。Game View へ渡す設定を作るときに使う。
    /// @note Scene View で点けた表示をゲーム画面へ漏らさない。
    /// @note showUIRects だけは残す。当たり判定を試すクリックは Game View で行うため。
    /// @note navMeshDrawMode / navMeshDrawDistance / skeletonSelectedOnly / colliderFilter は描き方のモードなので変えない。
    /// @warning スイッチを足したら、ここと RenderSettingsTests (DebugViewSettings の項) にも足すこと。
    void StripForGameView()
    {
        showColliders        = false;
        showWheelColliders   = false;
        showTerrainCollision = false;
        showDecalBounds      = false;
        showNavMesh          = false;
        showNavSensors       = false;
        showSkeleton         = false;
        showGrid             = false;
        showLightRange       = false;
        showVFXGizmos        = false;
        showFlowFields       = false;
        showFlowSamples      = false;
        showPhysicsVolumes   = false;
        showWaterFlow        = false;
        showConstraints      = false;
        showRagdoll          = false;
        showScriptGizmos     = false;
        showRigidBodies      = false;
        showContacts         = false;
        showIK               = false;
        showSpringBones      = false;
        showAttachments      = false;
        showVFXPaths         = false;
        showTerrainBounds    = false;
        showLODBounds        = false;
    }

    /// @brief StripForGameView を掛けた複製を返す。Game View へ渡す値を 1 行で作る。
    [[nodiscard]] DebugViewSettings ForGameView() const
    {
        DebugViewSettings view = *this;
        view.StripForGameView();
        return view;
    }
};

static_assert(std::is_trivially_copyable_v<DebugViewSettings>,
              "DebugViewSettings is passed by value per view, so it must not own dynamic allocations");

} // namespace fbzz::scene
