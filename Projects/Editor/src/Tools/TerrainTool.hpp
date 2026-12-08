/// @file    TerrainTool.hpp
/// @brief   エディタ上でマウス操作により地形の高さ彫刻・層の塗布・坂・穴を編集するツール。モード切替と部品の所有を担う。
/// @author  Hasegawa Jin
/// @date    2026-05-31
/// @note ブラシの式は TerrainBrush.hpp のカーネルへ委ねる (AI バスと同じ実体)。ストロークと Undo は TerrainStrokeRecorder が持つ。
/// @note モードごとの処理は TerrainSculptMode / TerrainPaintMode / TerrainHoleMode、Terrain Authoring パネルの各節は
///       TerrainHeightMapSection / TerrainBiomeSection / TerrainMapsSection / TerrainFlowSection / TerrainRecipeSection /
///       TerrainScatterSection、配置ブラシは TerrainInstancePaint が持つ。TerrainTool はこれらを組み立て、共有状態 (TerrainToolState) を渡す。
/// @note 呼び出し順: ViewportPanel::OnRenderContent 末尾で Update()、パネル側で Draw*Content()。dirty フラグは Update() が立てる。
/// @see Docs/design/terrain-layers.md
#pragma once
#include "TerrainScatter.hpp"

#include "TerrainBrush.hpp"
#include "TerrainAuthoring.hpp"
#include "TerrainPaintLibrary.hpp"
#include "TerrainPaintMix.hpp"
#include "TerrainStrokeRecorder.hpp"
#include "TerrainToolState.hpp"
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/Geometry/Ray.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <imgui.h>

namespace fbzz::renderer { class IRenderer; }

namespace fbzz::editor {

class UndoStack;
struct EditorContext;
class TerrainSculptMode;
class TerrainPaintMode;
class TerrainHoleMode;
class TerrainHeightStampPaint;
class TerrainGrassSection;
class TerrainHeightMapSection;
class TerrainBiomeSection;
class TerrainMapsSection;
class TerrainFlowSection;
class TerrainRecipeSection;
class TerrainScatterSection;
class TerrainInstancePaint;

/// @brief Scene View 上の地形編集ツール。
class TerrainTool {
public:
    /// @brief ブラシモード。保存済み int 値を変えないため追加は末尾へ置く。
    using Mode = TerrainToolMode;

    /// @name カーネル型の別名
    /// @note 別型にして相互変換を書くと enum 追加時に片方が黙って既定値へ落ちる。別名なので保存済み int 値は変わらない。
    /// @{
    using SculptMode    = TerrainSculptOp;
    using FalloffType   = TerrainFalloff;
    using BrushSettings = TerrainBrush;
    /// @}

    /// @brief 各モードの部品を作る。
    TerrainTool();
    /// @brief 各モードの部品を解放する。
    ~TerrainTool();

    TerrainTool(const TerrainTool&) = delete;
    TerrainTool& operator=(const TerrainTool&) = delete; ///< コピー代入の禁止。

    /// @brief 毎フレームシーンビューで呼ぶ。マウス入力を処理して地形を編集する。
    /// @param[in] dt フレーム時間 [s]。ブラシ強度に乗算する (Ramp と Hole には掛けない)。
    /// @param[in] viewportMin ビューポートの左上スクリーン座標。
    /// @note Undo は context の現在シーンと部品の寿命を検証してから適用する。
    void Update(EditorContext&            context,
                const renderer::Camera&   camera,
                float                     dt,
                bool                      viewportHovered,
                const ImVec2&             viewportMin,
                const ImVec2&             viewportSize);

    /// @brief スタンドアローンのツールウィンドウを描く。
    /// @param[in,out] context Editor の共有コンテキスト。
    /// @pre ViewportPanel の ImGui::Begin スコープ内から呼ぶこと。
    void OnEditorGUI(EditorContext& context);

    /// @name ウィンドウを持たないタブ内容 (MapEditorPanel から呼ぶ)
    /// @{
    void DrawSculptContent();
    /// @note Paint の対象 (地面・草・配置物・高さスタンプ) の切替と、対象ごとの内容を描く。
    void DrawPaintContent(EditorContext& context);
    /// @brief Hole モードの内容を描く。
    /// @param[in,out] scene 穴を編集するシーン。
    void DrawHoleContent(scene::Scene& scene);
    /// @note 取り込み・層生成・散布は共通の明示選択先へ適用する。初回に有効な地形が一個だけなら自動選択する。
    void DrawAuthoringSection(EditorContext& context);
    /// @brief 半径・強さ・減衰などのブラシ設定を描く。高さスタンプの Paint では描かない。
    void DrawBrushSettings();
    /// @}

    /// @name アクセサ
    /// @{
    void          SetActive(bool a)       { m_state.active = a; }
    bool          IsActive()        const { return m_state.active; }
    void          SetMode(Mode m)         { m_state.mode = m; }
    Mode          GetMode()         const { return m_state.mode; }
    BrushSettings GetBrush()        const { return m_state.brush; }
    /// @brief ブラシの半径・強さ・減衰を設定する。
    /// @param[in] radius ブラシの半径 [m]。
    /// @param[in] strength ブラシの強さ。
    /// @param[in] falloff 減衰の種類。
    void          SetBrush(float radius, float strength, FalloffType falloff) {
        m_state.brush.radius = radius;
        m_state.brush.strength = strength;
        m_state.brush.falloff = falloff;
    }
    /// @return 現在のスカルプトのサブモード。
    SculptMode    GetSculptMode()   const;
    /// @note サブモードを選ぶと Ramp は解除される。
    void          SetSculptMode(SculptMode s);
    /// @return 現在の Paint の対象の層番号。
    uint32_t      GetPaintLayer()   const;
    /// @note 塗る対象は地面マテリアルへ切り替わる。
    void          SetPaintLayer(uint32_t layer);
    /// @return Sculpt ならサブモード名 (Ramp 含む)、Paint なら "Layer N"、Hole なら "Cut" / "Fill"。
    std::string   StatusLabel() const;
    /// @}

    /// @return 配置ブラシ (パレット・Paint Mix・Paint アセット画面・描画プレビュー)。配置物まわりの操作はここへ届ける。
    [[nodiscard]] TerrainInstancePaint& InstancePaint();

    /// @brief 配置済みの個体を選び、ツールを個体選択モードで有効にする。
    /// @param[in,out] context Editor の共有コンテキスト。
    /// @param[in] ownerId 個体を持つ所有者の ID。
    /// @param[in] id 所有者内の個体 ID。
    /// @note 描画シーンが変わっていれば、選択の前に進行中の操作を捨てる。
    /// @return 個体が有効に存在し選択できたら true。
    bool SelectPaintInstance(EditorContext& context, const std::string& ownerId, uint32_t id);

    /// @brief マウス位置からレイを飛ばして地形と交差判定する。
    /// @param[in] scene レイを飛ばすシーン。
    /// @param[in] camera レイの元になるカメラ。
    /// @param[in] viewportMin ビューポートの左上スクリーン座標。
    /// @param[in] viewportSize ビューポートの寸法。
    /// @param[out] outHitWorld ヒット位置のワールド座標。
    /// @param[out] outGO ヒットした地形の GameObject。
    /// @note Scene View のクリックピッキングからも地形選択に使うため public。穴のセルでは交差しない。
    /// @return ヒットしたら outHitWorld (ワールド座標) と outGO を設定して true。
    bool RaycastTerrain(scene::Scene&           scene,
                        const renderer::Camera& camera,
                        const ImVec2&           viewportMin,
                        const ImVec2&           viewportSize,
                        math::Vector3&          outHitWorld,
                        scene::GameObject*&     outGO) const;

private:
    /// @brief 描画シーンの世代が変わっていたら、進行中のストローク・プレビュー・選択を捨てる。
    /// @param[in,out] scene 対象のシーン。
    void SyncScene(scene::Scene& scene);

    /// @brief 対象の地形のコンボと寸法を描く。コンボで選んだ地形が全セクションの操作対象になる。
    /// @param[in,out] scene 対象のシーン。
    /// @return GUID から解決した選択先。削除・無効化した対象を別の地形へ自動で置き換えない。
    scene::GameObject* DrawTargetTerrain(scene::Scene& scene);

    /// @brief 対象の地形やシーンが変わったとき、各セクションの結果表示とプレビューを消す。
    void ClearAuthoringStatus();

    /// @brief ブラシ円をビューポートに ImGui DrawList で描く (スクリーン空間投影)。
    /// @param[in] viewportMin ビューポートの左上スクリーン座標。
    /// @param[in] viewportSize ビューポートの寸法。
    /// @param[in] camera 投影に使うカメラ。
    void DrawBrushPreview(const ImVec2&           viewportMin,
                          const ImVec2&           viewportSize,
                          const renderer::Camera& camera) const;

    TerrainToolState      m_state;  ///< 全部品が共有する操作状態。部品より先に初期化する。
    TerrainStrokeRecorder m_stroke; ///< ストロークで触れた地形の変更前と Undo 登録。

    std::unique_ptr<TerrainGrassSection>     m_grass;     ///< 草の設定と草の層のブラシ。
    std::unique_ptr<TerrainSculptMode>       m_sculpt;    ///< Sculpt / Ramp モード。
    std::unique_ptr<TerrainPaintMode>        m_paint;     ///< Paint モード (地面マテリアル層・草の層)。
    std::unique_ptr<TerrainHoleMode>         m_hole;      ///< Hole モード。
    std::unique_ptr<TerrainHeightStampPaint> m_stamp;     ///< 高さ画像のスタンプ。
    std::unique_ptr<TerrainHeightMapSection> m_heightMap; ///< Authoring: 高さ画像の取り込み・書き出し。
    std::unique_ptr<TerrainBiomeSection>     m_biome;     ///< Authoring: 標高・斜面による層の焼き込みとマスク。
    std::unique_ptr<TerrainMapsSection>      m_maps;      ///< Authoring: 形状・密度マップ。
    std::unique_ptr<TerrainFlowSection>      m_flow;      ///< Authoring: 流路と素材ルール。
    std::unique_ptr<TerrainRecipeSection>    m_recipe;    ///< Authoring: レシピの保存・読込。
    std::unique_ptr<TerrainScatterSection>   m_scatter;   ///< Authoring: 配置の焼き込みと配置ルール。
    std::unique_ptr<TerrainInstancePaint>    m_instances; ///< 配置ブラシと配置済み個体の編集。
};

} // namespace fbzz::editor
