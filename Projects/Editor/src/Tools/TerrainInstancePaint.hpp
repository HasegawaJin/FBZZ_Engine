/// @file    TerrainInstancePaint.hpp
/// @brief   木・岩・草などの配置物を塗る配置ブラシ (Paint モードの "Objects" 対象)。パレット・保存済み Mix・ライブプレビュー・範囲指定を持つ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ブラシで置く / 消す処理は terrain.paint_instances オペレーターへ渡す。置いた個体の選択・移動・調整は TerrainInstanceEditor が持つ。
/// @note 描画中のプレビューは PreviewInputs() で EditorApp の描画へ渡す。
/// @see Docs/design/terrain-scatter.md
#pragma once
#include "TerrainPaintLibrary.hpp"
#include "TerrainPaintMix.hpp"
#include "TerrainScatter.hpp"
#include "TerrainScatterSection.hpp"
#include "TerrainToolState.hpp"
#include "TerrainToolWidgets.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <imgui.h>

namespace fbzz::editor {

struct EditorContext;
class TerrainInstanceEditor;

/// @brief 配置ブラシ。パレットの素材を重み付きで混ぜ、ドラッグ・範囲指定で地形へ置く / 消す。
class TerrainInstancePaint {
public:
    /// @param[in] state 部品が共有する操作状態。このクラスより長く生きること。
    /// @param[in] scatter 配置ルールと結果表示の共有設定。このクラスより長く生きること。
    TerrainInstancePaint(TerrainToolState& state, TerrainScatterSection& scatter);
    /// @brief 内部の部品を解放する。
    ~TerrainInstancePaint();

    TerrainInstancePaint(const TerrainInstancePaint&) = delete;
    TerrainInstancePaint& operator=(const TerrainInstancePaint&) = delete; ///< コピー代入の禁止。

    /// @return 置いた個体の選択・移動・調整を行う部品。
    [[nodiscard]] TerrainInstanceEditor& Editor();

    /// @brief パレットを差し替え、配置ブラシを有効にする。重みは同じ素材 (GUID) のものを引き継ぐ。
    /// @param[in] sources パレットに入れる素材の参照。
    /// @param[in] focusWindow true なら次のフレームで Terrain Tool ウィンドウを前面へ出す。
    /// @note ツールを有効にし、Paint モード・Objects 対象へ切り替える。
    void SetPalette(std::vector<std::string> sources, bool focusWindow);

    /// @brief Paint アセットの新規作成画面を開き、配置ブラシを有効にする。
    /// @param[in] directory 作成先のフォルダー。
    void OpenAssetCreation(const std::string& directory);

    /// @brief Paint アセットのインスペクターを描く。
    /// @param[in,out] context Editor の共有コンテキスト。
    /// @param[in] path 表示する Paint アセットのパス。
    void DrawAssetInspector(EditorContext& context, const std::string& path);

    /// @return 配置前のプレビューを描くための入力。ブラシが無効・対象外・シーン世代が違うときは空。
    [[nodiscard]] std::span<const scene::RenderInstancePreview> PreviewInputs(const scene::Scene& scene) const;

    /// @brief 現在のパレット・配置ルール・ブラシ半径を Paint Mix として取り出す。
    /// @param[in] name Mix の名前。
    [[nodiscard]] TerrainPaintMix CaptureMix(const std::string& name) const;

    /// @brief Paint Mix をパレット・配置ルール・ブラシ半径へ反映し、配置ブラシを有効にする。
    /// @param[in] mix 反映する Paint Mix。
    void ApplyMix(const TerrainPaintMix& mix);

    /// @brief 配置ブラシのパネル (パレット・Mix・配置の境界・調整) を描く。
    /// @param[in] terrain 対象の地形 GO。null ならドラッグの案内を "Choose a terrain" にする。
    void DrawContent(EditorContext& context, scene::GameObject* terrain);

    /// @brief 配置ブラシの 1 フレーム分の入力処理。ドラッグ・範囲指定・ライブプレビュー・診断の描画を行う。
    /// @param[in] pressed このフレームで左ボタンが押されたか。
    /// @param[in] held 左ボタンが押され続けているか。
    /// @param[in] hovered ビューポートにカーソルがあるか。
    /// @return ブラシ円を描くべきか。範囲指定中、またはパレットが空・対象外の地形上なら false。
    bool UpdateBrush(EditorContext& context, const renderer::Camera& camera, const ImVec2& origin, const ImVec2& size,
                     bool pressed, bool held, bool hovered);

    /// @brief 配置ブラシを使わない状態になったとき、ドラッグ中の点とプレビュー対象を捨てる。
    void Deactivate();

    /// @brief 範囲指定の頂点を捨てる。操作対象の地形を切り替えたときに使う。
    void ClearArea() { m_paintArea.clear(); }

    /// @brief シーンが変わったときに進行中の操作 (ドラッグ・範囲・選択) を捨てる。
    void ResetForScene();

    /// @return 個体の選択モード (Select object) か。
    [[nodiscard]] bool IsSelecting() const { return m_instanceMode == 1; }

    /// @return ドラッグで通った点が残っているか。
    [[nodiscard]] bool HasStroke() const { return !m_scatterStroke.empty(); }

    /// @return ライブプレビューが有効で、プレビュー対象の地形があるか。
    [[nodiscard]] bool HasLivePreview() const { return m_showPaintPreview && !m_paintPreviewTerrainId.empty(); }

    /// @param[in] ctrlHeld Ctrl が押されているか。ドラッグ中でなければ Add / Erase を一時的に反転する。
    /// @return カーソル位置に重ねるブラシ円の描画指定。Add は緑、Erase は赤で、半径は地形のスケール適用後の距離。
    [[nodiscard]] TerrainBrushRing MakeBrushRing(bool ctrlHeld) const;

    /// @return ウィンドウの前面化が要求されていたか。呼ぶと要求を消す。
    [[nodiscard]] bool ConsumeFocusRequest();

private:
    friend class TerrainInstanceEditor; // 置いた個体の編集はパレット・プレビュー・範囲を共有する。

    /// @brief パレットの 1 素材。
    struct PaintSource {
        std::string reference;   ///< 素材 (.terrainpaint / .meshinstances) の参照。
        float weight = 100.0f;   ///< 混ぜる重み。
    };

    /// @brief Paint / Select object / Outline area の操作モードを切り替え、モードごとの内容を描く。
    /// @param[in,out] context エディターコンテキスト。
    void DrawWorkspace(EditorContext& context);
    /// @brief ドラッグで通った点を集める。操作対象の地形が無効になったら点を捨てる。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] pressed このフレームで左ボタンが押されたか。
    /// @param[in] held 左ボタンが押され続けているか。
    void UpdateStroke(EditorContext& context, bool pressed, bool held);
    /// @brief カーソル下の地形を決め、配置前のプレビューを更新する。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] viewportHovered ビューポートにカーソルがあるか。
    void UpdatePreview(EditorContext& context, bool viewportHovered);
    /// @brief 範囲指定の頂点を追加・削除し、Enter で範囲内へ配置する。Backspace で最後の頂点、Escape で全頂点を消す。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] camera 範囲の描画に使うカメラ。
    /// @param[in] origin ビューポートの左上スクリーン座標。
    /// @param[in] size ビューポートの大きさ [画素]。
    /// @param[in] pressed このフレームで左ボタンが押されたか。
    /// @param[in] hovered ビューポートにカーソルがあるか。
    void UpdateArea(EditorContext& context, const renderer::Camera& camera, const ImVec2& origin, const ImVec2& size,
                    bool pressed, bool hovered);
    /// @brief 配置を却下した位置へ、理由ごとの色で × 印を重ねる。
    /// @param[in] camera 投影に使うカメラ。
    /// @param[in] origin ビューポートの左上スクリーン座標。
    /// @param[in] size ビューポートの大きさ [画素]。
    void DrawDiagnostics(const renderer::Camera& camera, const ImVec2& origin, const ImVec2& size) const;
    /// @brief 配置を却下した理由ごとの件数を、理由の色で並べる。
    void DrawDiagnosticSummary() const;

    /// @brief ブラシ・範囲の点から terrain.paint_instances の引数を作る。
    /// @param[in] centers ブラシの中心 (ワールド座標) の列。範囲指定なら多角形の頂点。
    /// @param[in] radius ブラシ半径 [m]。
    /// @param[in] erase true なら消す。
    [[nodiscard]] OpArgs StrokeArguments(const std::string& terrainId, std::span<const math::Vector3> centers,
                                         float radius, bool erase) const;

    TerrainToolState&      m_state;    ///< 共有状態 (ブラシ・当たり・選択中の地形)。
    TerrainScatterSection& m_scatter;  ///< 配置ルールと結果表示。
    std::unique_ptr<TerrainInstanceEditor> m_editor; ///< 置いた個体の選択・移動・調整。

    TerrainPaintLibrary     m_paintLibrary;                ///< 素材ブラウザー・サムネイル・作成画面。
    std::vector<PaintSource> m_paintPalette;               ///< 配置する素材と重み。
    bool                    m_focusPaintPalette = false;   ///< 次のフレームでウィンドウを前面へ出すか。
    bool                    m_showPaintPreview = true;     ///< 配置前のライブプレビューを出すか。
    double                  m_nextPaintPreviewTime = 0.0;  ///< 次にプレビューを作り直す時刻 [s]。占有格子の照会を毎フレーム繰り返さないための間引き。
    std::size_t             m_paintPreviewTotal = 0;       ///< プレビューの配置数の総数。表示は上限までに絞られる。
    std::vector<TerrainPaintPreviewPoint> m_paintPreview;  ///< プレビューの配置点。
    std::vector<scene::RenderInstancePreview> m_paintPreviewInputs; ///< 配置を確定する前に描画できるよう、プレビューの配置を描画用にまとめたもの。
    std::uint64_t           m_paintPreviewGeneration = 0;  ///< プレビューを作った描画シーンの世代。シーンを切り替えた後の描画と区別する。
    bool                    m_paintAvoidWater = true;      ///< 水の中を避けるか。
    bool                    m_paintAvoidPaths = true;      ///< 道を避けるか。
    int                     m_paintExcludedLayer = -1;     ///< 避ける地面の層 (旧設定)。素材の指定へ移し替えて -1 に戻す。
    float                   m_paintMinimumDistance = 0.5f; ///< 配置同士の最小の間隔 [m]。
    std::string             m_paintMixName = "New Mix";    ///< 保存する Mix の名前。
    std::string             m_paintMixPath;                ///< 直近に保存・読込した Mix のパス。
    std::vector<std::string> m_paintExcludedMaterials;     ///< 避ける地面素材の参照。
    float                   m_paintFeather = 0.2f;         ///< 範囲の縁をぼかす割合 [0, 1]。
    bool                    m_paintShowDiagnostics = true; ///< 置けなかった理由をビューポートへ描くか。
    TerrainPaintDiagnostics m_paintDiagnostics;            ///< プレビューが返した、置けなかった理由の内訳。
    int                     m_instanceMode = 0;            ///< 0: ブラシ、1: 個体の選択、2: 範囲の指定。
    std::vector<math::Vector3> m_paintArea;                ///< 範囲指定の頂点 (ワールド座標)。
    std::string             m_paintPreviewError;           ///< プレビュー生成のエラー。空なら正常。
    std::string             m_paintPreviewTerrainId;       ///< プレビューを出している地形の GUID。空ならプレビューなし。
    math::Vector3           m_paintPreviewCenter;          ///< プレビューの中心 (ワールド座標)。
    bool                    m_scatterErase = false;        ///< true なら消すブラシ。
    bool                    m_scatterStrokeErase = false;  ///< 進行中のドラッグが消す操作か。ドラッグ開始時に決める。
    bool                    m_scatterStrokeContinuous = false; ///< 直前のフレームも地形の上で、点を補間でつなげるか。
    float                   m_scatterStrokeRadius = 0.0f;  ///< 進行中のドラッグのブラシ半径 [m]。
    std::uint64_t           m_scatterTerrainLifetime = 0;  ///< ドラッグの開始時に記録し、途中で地形が付け直されたら古いストロークの適用を止める。
    std::string             m_scatterStrokeTerrainId;      ///< 進行中のドラッグの対象の地形の GUID。
    std::vector<math::Vector3> m_scatterStroke;            ///< ドラッグで通った散布ブラシの中心をワールド座標で記録し、確定時にまとめて適用する。
};

} // namespace fbzz::editor
