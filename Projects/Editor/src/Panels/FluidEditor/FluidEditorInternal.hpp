/// @file    FluidEditorInternal.hpp
/// @brief   Fluid Editor パネルの中身 (Outliner / Viewport / Timeline) が共有する状態と小道具
/// @author  Hasegawa Jin
/// @date    2026-09-12
#pragma once

#include <Editor/Fluid/Authoring/FluidDocument.hpp>
#include <Editor/Fluid/Authoring/FluidPartOverlay.hpp>
#include <Editor/Fluid/Preview/FluidPreviewCache.hpp>
#include <Fluid/Recipe/FluidRecipe.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <imgui.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::editor {
struct EditorContext;
}

namespace fbzz::editor::fluideditor {

enum class TimelineDragKind : std::uint8_t { None, Scrub, BarBody, BarEnd, Key };

/// @note ビューポートの見せ方。3D は共有 Baker (VolumeFlipbookBaker) のライブプレビュー。
enum class ViewportMode : std::uint8_t { Flat2D, Volume3D };
/// @note 中心を通る参照平面。XY は Z=0、XZ は Y=0、YZ は X=0。
enum class VolumeCenterPlane : std::uint8_t { XY, XZ, YZ };
/// @note 3D のギズモで何を変えるか。
enum class GizmoOp : std::uint8_t { Translate, Rotate, Scale };

/// @note 3D ビューポートの方位ボールと、ベイク視点から独立した編集カメラ。
struct VolumeOrbitState {
    std::string recipePath; ///< 方位ボールが対象にしているレシピのパス。変わったら視点を初期化する。
    bool initialized = false; ///< 視点を初期化済みなら true。
    float yawDegrees = 0.0f; ///< 3D 編集視点の水平回転 [度]。
    float pitchDegrees = 0.0f; ///< 3D 編集視点の仰角 [度]。
    bool hovered = false; ///< 方位ボールにマウスが乗っていれば true。
    int hoveredAxis = -1; ///< ハイライトする軸。押下中は押した軸、ドラッグ中とホバーなしは -1。
    bool pressed = false; ///< 方位ボールを押している間 true。
    bool dragging = false; ///< 押したままドラッグで視点を回している間 true。
    int pressedAxis = -1; ///< 押した軸。なければ -1。
    ImVec2 pressPos{ 0.0f, 0.0f };
    bool animActive = false; ///< 軸クリックによる視点の補間中なら true。
    float animT = 0.0f; ///< 補間の進行度 (0 = fromYaw/fromPitch、1 = toYaw/toPitch)。
    float fromYaw = 0.0f; ///< 補間開始時の水平回転 [度]。
    float fromPitch = 0.0f; ///< 補間開始時の仰角 [度]。
    float toYaw = 0.0f; ///< 補間先の水平回転 [度]。
    float toPitch = 0.0f; ///< 補間先の仰角 [度]。
};

struct ViewportDrag {
    bool active = false; ///< ビューポート上の部品ドラッグ中なら true。
    bool moved = false; ///< 押してから実際に動かしたなら true。
    FluidPartHandle handle; ///< ドラッグ中のハンドル。
    ImVec2 pressMouse{ 0.0f, 0.0f };
    /// @note つかんだ点とハンドルの中心のずれ。そのまま置くと押した瞬間にハンドルがカーソルへ飛ぶ。
    ImVec2 grabOffset{ 0.0f, 0.0f };
    /// @note 最後に当てたときのマウスと Shift。止まっている間も毎フレーム当てると Revision が進み、プレビューが解き直し続ける。
    ImVec2 lastMouse{ 0.0f, 0.0f };
    bool lastShift = false; ///< 最後に値を当てたときの Shift の状態。
    const char* undoLabel = "Move Fluid Part"; ///< ドラッグ終了時に積む Undo の名前。
};

struct TimelineDrag {
    TimelineDragKind kind = TimelineDragKind::None; ///< ドラッグ対象の種別。
    FluidSelectionKind list = FluidSelectionKind::None; ///< ドラッグ対象の部品の種別。
    int index = -1; ///< ドラッグ対象の部品の添字。
    int keyIndex = -1; ///< ドラッグ対象のキー添字。部品全体なら -1。
    /// @note 押した位置のタイムライン時刻 (warmup の後を 0。はみ出しても切らない)。
    float pressTime = 0.0f; ///< 押した位置のタイムライン時刻 [秒]。
    /// @note 押した時点の startTime / duration / キーの時刻 (ソルバーの時計)。
    float baseStart = 0.0f; ///< ドラッグ開始時の開始時刻 [秒]。
    float baseDuration = 0.0f; ///< ドラッグ開始時の長さ [秒]。
    std::vector<float> baseKeyTimes; ///< ドラッグ開始時の動きキーの時刻 [秒]。
    /// @note 量のエンベロープのキーの時刻。タイムラインに菱形としては出さないが、帯を動かしたら一緒に動く
    /// @note (置いていくと «勢いの落ち方» が部品の出番から外れる)。障害物は量を持たないので空のまま。
    std::vector<float> baseAmountKeyTimes; ///< ドラッグ開始時の量キーの時刻 [秒]。
    bool moved = false; ///< 押してから実際に動かしたなら true。
    const char* undoLabel = "Edit Fluid Timing"; ///< ドラッグ終了時に積む Undo の名前。
};

struct State {
    FluidDocument document; ///< 編集中の Fluid 文書。
    FluidPreviewCache preview; ///< プレビューの結果とキャッシュ。

    /// @note プレビューへ最後に渡したもの。hide / solo は Revision を進めないので世代を別に数える。
    fluid::FluidRecipe sentRecipe; ///< プレビューへ最後に渡したレシピ。
    bool hasSent = false; ///< sentRecipe が有効なら true。
    std::uint64_t sentDocRevision = 0; ///< 最後に渡した時点の文書 Revision。
    std::uint64_t sentVisibilityGeneration = 0; ///< 最後に渡した時点の hide / solo の世代。
    std::uint64_t visibilityGeneration = 0; ///< hide / solo を変えるたびに進む世代。
    std::uint64_t previewSerial = 0; ///< プレビュー要求の通し番号。

    float playhead = 0.0f; ///< 再生位置 [秒]。
    bool playing = false; ///< 再生中なら true。
    bool loop = true; ///< ループ再生するなら true。

    bool checkerBackground = true; ///< プレビュー背景を市松にするなら true。
    bool showOverlays = true; ///< ガイドなどのオーバーレイを表示するなら true。
    float zoom = 1.0f; ///< プレビューの拡大率。
    ImVec2 pan{ 0.0f, 0.0f };
    bool panning = false; ///< プレビューをパン中なら true。

    /// @name 3D ライブプレビュー
    /// @{
    ViewportMode viewMode = ViewportMode::Flat2D; ///< ビューポートの表示モード。
    /// @note 開いた直後の 1 回だけ recipe.bake.mode に合わせる。人が切り替えたらもう触らない。
    bool viewModeChosen = false; ///< 表示モードを決め済みなら true。
    GizmoOp gizmoOp = GizmoOp::Translate; ///< ギズモの操作種別。
    /// @note 共有 Baker を焼きに取られている / コマを解いている。どちらも 2D の絵で代える。
    bool volumeBusy = false; ///< 共有 Baker が焼きに使われていて 3D を出せないなら true。
    bool volumePending = false; ///< 3D のコマを解いている最中なら true。
    /// @note ソルバーの切り替えが折り返し待ちか / 出ている絵が前のソルバーのものか (表示に使う)。
    bool volumeSwitchPending = false; ///< ソルバー切り替えの折り返し待ちなら true。
    bool volumeStale = false; ///< 出ている絵が前のソルバーのものなら true。
    /// @note 体積を切らず、位置の手がかりとして重ねる参照平面。
    bool showVolumeCenterPlane = true; ///< 参照平面を重ねるなら true。
    VolumeCenterPlane volumeCenterPlane = VolumeCenterPlane::XY; ///< 参照平面の向き。
    /// @note 前のフレームに 3D へ渡した再生位置。ループの折り返し (値が戻る) を見つけるためだけに持つ。
    float volumeSwitchPlayhead = 0.0f; ///< 前フレームに 3D へ渡した再生位置 [秒]。
    /// @note 切り替えを待たせている時間 [秒]。折り返しが来ないレシピ (loop = false) で待ち続けないための期限。
    float volumeSwitchWait = 0.0f; ///< 切り替えを待たせている時間 [秒]。
    /// @note 前のフレームに 3D の絵を出した一辺 (画面画素)。プレビューのタイルをこれに合わせないと、
    /// @note 小さく焼いた絵を引き伸ばすことになり «四角い» 絵になる。描く前に決める必要があるので持ち越す。
    float volumeViewSide = 0.0f; ///< 前フレームの 3D 表示の一辺 [px]。
    /// @note 方位ボールで動かす 3D 編集視点。Bake Camera Yaw と独立して保持する。
    VolumeOrbitState volumeOrbit; ///< 3D 編集視点の方位ボールの状態。
    /// @note 前のフレームに 2D の絵を出した一辺 (画面画素)。プレビューの画像をこれに合わせないと、
    /// @note 小さく解いた絵を引き伸ばすことになり «四角い» 絵になる。裏のスレッドが描く前に決める必要があるので持ち越す。
    float previewViewSide = 0.0f; ///< 前フレームの 2D 表示の一辺 [px]。
    /// @note RecordVolumePreview へ渡すレシピ。hide / solo を反映済み。毎フレーム作り直すと部品の
    /// @note vector を丸ごと複製するので、鍵が変わったときだけ組み直す (0 = まだ組んでいない)。
    fluid::FluidRecipe volumeRecipe; ///< 3D プレビューへ渡す hide / solo 反映済みのレシピ。
    std::uint64_t volumeRecipeKey = 0; ///< volumeRecipe を組んだときの鍵。0 は未構築。
    /// @note ギズモをつかんでいる間 true (Undo は離したフレームに 1 つ積む)。
    bool gizmoActive = false; ///< ギズモをつかんでいる間 true。
    const char* gizmoUndoLabel = "Move Fluid Part"; ///< ギズモ操作で積む Undo の名前。

    ViewportDrag viewDrag; ///< ビューポート上のドラッグ状態。
    TimelineDrag timelineDrag; ///< タイムライン上のドラッグ状態。
    FluidSelection timelineContextTarget; ///< タイムラインの右クリックメニューの対象。
    /// @note タイムラインで選んでいる動きのキー (3D のギズモが動かす対象)。index < 0 なら部品そのもの。
    FluidSelection keyOwner; ///< 選択中のキーを持つ部品。
    int selectedKey = -1; ///< 選択中のキーの添字。なければ -1。

    FluidSelection renameTarget; ///< 名前変更中の部品。
    char renameBuffer[128] = {}; ///< 名前変更の入力バッファ。
    bool renameNeedsFocus = false; ///< 次フレームで入力欄にフォーカスを当てるなら true。

    std::string status; ///< 画面下部に出す状態メッセージ。
    bool statusIsError = false; ///< status がエラーなら true。

    /// @note 編集中のプレビューの隣へ «焼き上がり» (.fluid の隣の Atlas) を並べる。
    /// @note 既定は単独表示 — 並べると 1 枚あたりの絵が半分になるので、要るときだけ人が開く。
    bool compareBaked = false; ///< 焼き上がりを編集中のプレビューと並べて表示するなら true。
    /// @}
};

/// @note 3 種類の部品 (FluidSource / FluidForce / FluidCollider) は enabled・name・center・startTime・duration・motion を
/// @note 同じ名前で持つので、種類を問わない処理はこれ 1 本で書く。list / index が不正なら何もせず false。
template <typename Recipe, typename Fn>
bool VisitPart(Recipe& recipe, FluidSelectionKind list, int index, Fn&& fn)
{
    const auto visit = [&](auto& parts) {
        if (index < 0 || index >= static_cast<int>(parts.size())) {
            return false;
        }
        fn(parts[static_cast<std::size_t>(index)]);
        return true;
    };
    switch (list) {
    case FluidSelectionKind::Source:
        return visit(recipe.sources);
    case FluidSelectionKind::Force:
        return visit(recipe.forces);
    case FluidSelectionKind::Collider:
        return visit(recipe.colliders);
    default:
        return false;
    }
}

/// @brief value を [lo, hi] に収める。
/// @param[in] value 入力値。
/// @param[in] lo 下限。
/// @param[in] hi 上限。
[[nodiscard]] float ClampF(float value, float lo, float hi);
/// @brief 部品の種別に対応する一覧の見出しを返す。
/// @param[in] list 部品の種別。
[[nodiscard]] const char* ListTitle(FluidSelectionKind list);
/// @brief 部品の種別に対応する表示色を返す。
/// @param[in] list 部品の種別。
/// @param[in] alpha 不透明度 (0..1)。
[[nodiscard]] ImU32 ListColor(FluidSelectionKind list, float alpha = 1.0f);
/// @brief 部品の種別ごとに追加できる最大数を返す。
/// @param[in] list 部品の種別。
[[nodiscard]] int MaxParts(FluidSelectionKind list);

/// @note キーの間を直線でつないだ、solverTime (warmup を含むソルバーの時計) での中心からのずれ。
[[nodiscard]] math::Vector3 MotionOffsetAt(const fluid::FluidMotion& motion, float solverTime);
/// @note hide と solo を合わせた «プレビューに出るか»。IsHidden は solo を含まない。
[[nodiscard]] bool PartShownInPreview(const FluidDocument& document, FluidSelectionKind list, int index);

/// @note タイムラインの長さ (output.duration。warmup は含まない)。
[[nodiscard]] float TimelineDuration(const fluid::FluidRecipe& recipe);
/// @note 1 コマの秒数 (焼きと同じ刻み)。
[[nodiscard]] float TimelineFrameDt(const State& state, const fluid::FluidRecipe& recipe);
void StepFrame(State& state, int delta);

/// @note 編集中のプレビューのコマ数と «いま出しているコマ» の添字。
/// @note ビューポートの見出し・焼き上がりとの突き合わせ・ツールバーの表示が同じ数え方をする必要があるため公開する。
[[nodiscard]] int FluidViewportLiveFrameCount(const State& state, const fluid::FluidRecipe& recipe);
[[nodiscard]] int FluidViewportLiveFrame(const State& state, const fluid::FluidRecipe& recipe, int frames);

/// @brief 状態メッセージを設定する。
/// @param[in,out] state 編集状態。
/// @param[in] text 表示する文。
/// @param[in] isError エラー表示にするなら true。
void SetStatus(State& state, std::string text, bool isError);
/// @note 部品の数が減った・選択先が消えたときに添字を有効な範囲へ戻す。
void ClampSelection(State& state);
/// @brief 部品を削除したあとの選択の添字を直す。
/// @param[in,out] selection 直す選択。
/// @param[in] list 削除した部品の種別。
/// @param[in] removedIndex 削除した添字。
/// @param[in] newCount 削除後の部品数。
void FixSelectionAfterRemove(FluidSelection& selection, FluidSelectionKind list, int removedIndex, int newCount);
/// @brief 部品を並べ替えたあとの選択の添字を直す。
/// @param[in,out] selection 直す選択。
/// @param[in] list 移動した部品の種別。
/// @param[in] from 移動元の添字。
/// @param[in] to 移動先の添字。
void FixSelectionAfterMove(FluidSelection& selection, FluidSelectionKind list, int from, int to);

/// @brief 選択中の部品を削除する。
/// @param[in,out] ctx パネルと操作が共有する Editor 状態。
/// @param[in,out] state 編集状態。
/// @return 削除したら true。
bool RemoveSelectedPart(EditorContext& ctx, State& state);
/// @note 選んでいる部品へ、再生位置に今のずれでキーを打つ (同じコマにあれば置き換える)。
bool InsertMotionKeyAtPlayhead(EditorContext& ctx, State& state);
/// @brief 部品の名前変更を始める。
/// @param[in,out] state 編集状態。
/// @param[in] list 部品の種別。
/// @param[in] index 部品の添字。
void BeginRename(State& state, FluidSelectionKind list, int index);

/// @note マウスを離したドラッグを閉じる (Undo を 1 つ積む)。文書側が操作中の編集を捨てていたら積まずに畳む。
void EndStaleDrags(EditorContext& ctx, State& state);

/// @note 選んでいるキーが消えた / 別の部品を選んだら外す。
void ClampKeySelection(State& state);
/// @note 3D のギズモが動かす «選んでいるキー» の添字。無ければ -1。
[[nodiscard]] int ActiveMotionKey(const State& state);

/// @brief 部品一覧 (アウトライナー) を描く。
/// @param[in,out] ctx パネルと操作が共有する Editor 状態。
/// @param[in,out] state 編集状態。
void DrawOutliner(EditorContext& ctx, State& state);
/// @brief プレビューのビューポートを描く。
/// @param[in,out] ctx パネルと操作が共有する Editor 状態。
/// @param[in,out] state 編集状態。
void DrawViewport(EditorContext& ctx, State& state);
/// @brief タイムラインを描く。
/// @param[in,out] ctx パネルと操作が共有する Editor 状態。
/// @param[in,out] state 編集状態。
void DrawTimeline(EditorContext& ctx, State& state);

/// @note 2D のプレビュー (市松 → コマ → 枠) を 1 辺 side の正方形へ描く。3D が使えないときの代わりでもある。
/// @note コマの細かさは previewViewSide (2D のビューポートが測った一辺) に合わせる — 代役で呼ばれたときに
/// @note 3D の都合で解像度が動くと、戻ったときに 2D のコマを描き直すことになる。
void DrawFluidPreviewSquare(ImDrawList* drawList, State& state, ImVec2 min, float side, const char* emptyText);

/// @note 3D のライブプレビューを共有 Baker へ記録する。GPU を積むのでレンダラーのフレーム内
/// @note (パネルの OnBeforeBegin) から毎フレーム呼ぶこと。
void TickVolumePreview(EditorContext& ctx, State& state);
/// @note 3D のビューポート (共有 Baker の絵 + ImGuizmo)。DrawViewport から呼ぶ。
void DrawViewport3D(EditorContext& ctx, State& state);

}
