/// @file    TerrainToolState.hpp
/// @brief   TerrainTool とモード・セクションの部品が共有する操作状態と、ブラシ 1 回分の入力。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 部品 (Sculpt / Paint / Hole / 各セクション) は互いの状態を直接持たず、ここに置いた共有状態だけを参照する。
/// @note ブラシの式は TerrainBrush.hpp のカーネルへ委ねる。ここはキー入力によるブラシ寸法の調整だけを持つ。
#pragma once
#include "TerrainBrush.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstdint>
#include <string>

namespace fbzz::editor {

class TerrainStrokeRecorder;

/// @brief ブラシモード。保存済み int 値を変えないため追加は末尾へ置く。
enum class TerrainToolMode {
    Sculpt, ///< 高さ彫刻 (Ramp もここに含む)。
    Paint,
    Hole,
};

/// @brief Paint モードが塗る対象。
enum class TerrainPaintTarget {
    Materials, ///< 地面マテリアルの層。
    Grass,     ///< Fiber の草の層。
    Instances, ///< 木・岩などの配置物。
    HeightMap, ///< 高さ画像のスタンプ。
};

/// @brief [ / ] キーによるブラシ・スタンプの寸法変更の入力。呼び出し側は指定初期化子で渡す。
struct TerrainStepKeys {
    bool decrease = false; ///< [ が押されたか。
    bool increase = false; ///< ] が押されたか。
    bool shift = false;    ///< Shift が押されているか。
};

/// @brief 部品が共有する、有効状態・モード・ブラシ・カーソルの当たり・操作対象の地形。
struct TerrainToolState {
    bool               active = false;                              ///< ツールが有効か。無効なら入力を処理しない。
    TerrainToolMode    mode = TerrainToolMode::Sculpt;              ///< 現在のブラシモード。
    TerrainBrush       brush;                                       ///< 全モードで共有するブラシ寸法と設定。
    TerrainPaintTarget paintTarget = TerrainPaintTarget::Instances; ///< Paint モードが塗る対象。

    bool               isHovering = false;    ///< カーソルが有効な地形に当たっているか。
    math::Vector3      hitPoint;              ///< 当たった点のワールド座標。
    scene::GameObject* hitTerrain = nullptr;  ///< 当たった地形 GO の非所有参照。当たらなければ null。

    std::string        targetTerrainId;                  ///< パネルで選んだ地形の GUID。空なら未選択。
    std::uint64_t      targetSceneGeneration = 0;        ///< targetTerrainId を選んだ描画シーンの世代。

    /// @return 現在のモードで許すブラシ半径の上限 [m]。Paint は配置ブラシの上限、他は 50 m。
    [[nodiscard]] float BrushRadiusLimit() const;

    /// @return Paint モードで配置物 (Objects) を塗っているか。
    [[nodiscard]] bool IsInstancePaint() const;

    /// @return Paint モードで高さ画像のスタンプを使っているか。
    [[nodiscard]] bool IsHeightStampPaint() const;

    /// @return Paint モードで草の層を塗っているか。
    [[nodiscard]] bool IsGrassPaint() const;

    /// @brief [ / ] キーでブラシ寸法を変える。Shift なしは半径、ありは強度。
    /// @param[in] keys [ / ] / Shift の押下状態。
    /// @note 先に半径をモードの上限へ丸める。刻み幅は両キーとも同じ半径から計算する。
    void StepBrushByKeys(const TerrainStepKeys& keys);
};

/// @brief 1 回のブラシ適用 (dab) に必要な入力。ストロークの記録先も含める。
struct TerrainDabInput {
    scene::Scene&            scene;       ///< 編集中のシーン。ブラシ範囲に重なる全地形を列挙する。
    scene::GameObject&       hitObject;   ///< カーソルが当たった地形の GO。変更前の記録に使う。
    scene::TerrainComponent& hitTerrain;  ///< カーソルが当たった地形の部品。
    const math::Vector3&     hitWorld;    ///< 当たった点のワールド座標。
    const math::Vector3&     hitLocal;    ///< 当たった点を hitTerrain のローカル座標へ変換した値。
    const TerrainBrush&      brush;       ///< 適用するブラシ。
    float                    dt;          ///< フレーム時間 [s]。
    bool                     ctrlHeld;    ///< Ctrl が押されているか。モードごとの一時反転に使う。
    TerrainStrokeRecorder&   stroke;      ///< 触れた地形の変更前を記録するストローク。
};

} // namespace fbzz::editor
