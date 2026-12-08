/// @file    AnimationGraphPanel.hpp
/// @brief   AnimatorComponent のステートマシンをノードグラフとして編集するパネル。
/// @author  Hasegawa Jin
/// @date    2026-06-08
///
/// @note Inspector の縦リストでは遷移関係が追いづらいため、状態と遷移を同じ画面で直接編集できる UI を提供する。
#pragma once
#include <Editor/GraphEditor/GraphCanvas.hpp>
#include <Editor/GraphEditor/GraphView.hpp>
#include <Editor/Panels/IPanel.hpp>
#include <string>
#include <vector>


namespace fbzz::scene {
class GameObject;
struct AnimatorComponent;
} // namespace fbzz::scene

namespace fbzz::editor {

class AnimationGraphPanel final : public IPanel {
public:
    HotkeyScope GetHotkeyScope() const override { return HotkeyScope::AnimationGraph; }
    const char* GetWindowName()        const override { return "Animation Graph"; }
    bool        GetDefaultVisibility() const override { return false; }
    void OnInit(EditorContext& ctx) override;
    void OnRegisterOperators(OperatorRegistry& registry) override;
    void OnShutdown() override;

    /// 編集する .animcontroller を明示的に開く (BehaviorTreePanel::RequestOpen と同じ方式)。
    /// @note ctx.selectedAssetPath に追従すると、Asset Browser の操作だけで編集対象が切り替わり、
    ///       未保存の変更が確認なしに失われるため、「開く」を独立した操作にしている。
    void RequestOpen(const std::string& path) { m_requestedPath = path; }

protected:
    void OnRenderContent(EditorContext& ctx) override;
    /// 中身を描かなかったフレーム (閉じている / 非アクティブなタブ) では、ここが公開した選択を取り下げる。
    /// @note 公開した選択は Inspector の表示対象を最優先で決めるため、残ったままだと
    ///       他の面で何を選んでも Inspector が古いステートを映し続ける。
    void OnAfterEnd(EditorContext& ctx) override;

private:
    /// グラフ上のノード種別。
    /// @note 種別は fromStateIndex の符号 (-2=Any State / -3=Entry) ではなく型で持つ。
    ///       符号で表すと、Entry がコンテキストメニューの分岐から漏れるため。
    enum class NodeKind { None, State, AnyState, Entry, Slot };

    struct LinkRef {
        int fromStateIndex = -1;   ///< -2 = Any State 由来 (ResolveSelectionIndices が設定する)
        int transitionIndex = -1; ///< 遷移の始点が所有する遷移配列の添字。選択がなければ -1。
    };

    /// @name 選択の同一性
    /// @{
    /// @note データ側は名前をキーにする (layout.nodePositions[state.name] / transition.toStateName)。
    ///       UI 側が states[] の添字を保持すると削除で添字がずれ、別ステートを指したまま残る。
    ///       名前を権威にし、添字は毎フレーム名前から解決する派生値として扱う。
    std::vector<std::string> m_selectedStateNames;   ///< 複数選択 (先頭がプライマリ)
    NodeKind                 m_selectedKind = NodeKind::None; ///< Graph Canvas で選択したノードの種別。
    /// 選択中の遷移の起点。kind=AnyState なら Any State 由来、State なら fromName のステート。
    NodeKind                 m_selectedLinkKind = NodeKind::None; ///< 選択した遷移の始点ノードの種別。
    std::string              m_selectedLinkFromName; ///< 遷移の始点を配列の再構築後も解決するためのステート名。
    std::string              m_openBlendTreeStateName; ///< 表示中の BlendTree を所有するステートの名前。
    /// 遷移作成モードの起点 (Unity の "Make Transition")。
    NodeKind                 m_pendingTransitionKind = NodeKind::None; ///< 作成途中の遷移の始点の種別。
    std::string              m_pendingTransitionFromName; ///< 遷移を作成中に控えた始点ステートの名前。

    /// 名前 → 現在の添字。states[] が変わるたびに解決し直す。
    [[nodiscard]] static int IndexOfState(const scene::AnimatorComponent& animator,
                                          const std::string& name);
    /// 権威 (名前) から派生値 (添字) を作り直す。描画の先頭で必ず 1 回呼ぶ。
    void ResolveSelectionIndices(const scene::AnimatorComponent& animator);
    /// キャンバスが報告した選択を名前として取り込む。
    void CaptureCanvasSelection(const scene::AnimatorComponent& animator,
                                const std::vector<int>& selectedNodes,
                                const std::vector<int>& selectedLinks);
    /// 単一ステートを選択し直し、キャンバス側のハイライトも合わせる。
    void SelectStateByName(const scene::AnimatorComponent& animator, const std::string& name);
    /// @brief パネルが保持する選択状態を空にする。
    void ClearSelectionState();

    /// @brief ステートのノード ID を返す。
    /// @param[in] stateIndex ステートの添字。
    static int NodeId(int stateIndex);
    /// @brief ステートの入力ピン ID を返す。
    /// @param[in] stateIndex ステートの添字。
    static int InputPinId(int stateIndex);
    /// @brief ステートの出力ピン ID を返す。
    /// @param[in] stateIndex ステートの添字。
    static int OutputPinId(int stateIndex);
    /// @brief 遷移のリンク ID を返す。
    /// @param[in] fromStateIndex 遷移元ステートの添字。
    /// @param[in] transitionIndex 遷移元ステート内の遷移の添字。
    static int LinkId(int fromStateIndex, int transitionIndex);
    /// @brief Any State 疑似ノードのノード ID を返す。
    static int AnyStateNodeId();
    /// @brief Any State 疑似ノードの出力ピン ID を返す。
    static int AnyStateOutputPinId();
    /// @brief Any State からの遷移のリンク ID を返す。
    /// @param[in] transitionIndex Any State 内の遷移の添字。
    static int AnyStateLinkId(int transitionIndex);
    /// @brief Entry 疑似ノードのノード ID を返す。
    static int EntryNodeId();
    /// @brief Entry 疑似ノードの出力ピン ID を返す。
    static int EntryOutputPinId();
    /// @brief Entry からデフォルトステートへのリンク ID を返す。
    static int EntryLinkId();
    /// Slot 疑似ノード。遷移グラフに繋がらないためピンを持たない。
    static int SlotNodeId();

    /// @brief Inspector で起きた改名要求を取り込み、名前で保持している選択・編集状態へ反映する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void ApplyInspectorRenames(EditorContext& ctx);
    /// @brief 選択中のアセットから、編集対象の Controller のパスを更新する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void UpdateControllerPath(EditorContext& ctx);
    /// @brief Controller アセットを読み込んで編集対象にする。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] docPath Controller アセットのパス。
    /// @return 読み込めたら true。
    bool LoadControllerDocument(EditorContext& ctx, const std::string& docPath);
    /// @brief アセットとして開いた Controller のグラフを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] docPath Controller アセットのパス。
    /// @param[in] allowEditing false なら閲覧のみにする。
    void DrawControllerDocument(EditorContext& ctx, const std::string& docPath, bool allowEditing);
    /// @brief シーン上の Animator のグラフを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] allowEditing false なら閲覧のみにする。
    void DrawSceneAnimator(EditorContext& ctx, bool allowEditing);
    /// @brief 開いている Blend Tree の階層をパンくずリストとして描く。
    /// @param[in] animator 対象の Animator。
    void DrawBlendTreeBreadcrumb(const scene::AnimatorComponent& animator);
    /// @brief ノードグラフのキャンバスを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in,out] animator 編集対象の Animator。
    /// @param[in] graphKey キャンバスの状態を識別するキー。
    void DrawGraphCanvas(EditorContext& ctx, scene::AnimatorComponent& animator, const std::string& graphKey);
    /// @brief Controller アセットの選択を Inspector へ公開する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] docPath Controller アセットのパス。
    void PublishControllerSelection(EditorContext& ctx, const std::string& docPath) const;

    /// 編集対象レイヤー (Base Layer / 各 AnimationLayer) を切り替えるツールバー。
    void DrawLayerSelector(EditorContext& ctx, scene::AnimatorComponent& animator,
                           bool allowEditing);
    /// @brief ツールバーを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in,out] animator 編集対象の Animator。
    void DrawToolbar(EditorContext& ctx, scene::AnimatorComponent& animator);
    /// Base Layer と各レイヤーのマスクを重ねた結果を、ボーンごとの持ち分として見せる。
    /// @note マスクを 1 枚ずつ開いても「Base が何 % 残るか」は出てこない。合成後の数字はここにしか置き場がない。
    void DrawLayerComposition(EditorContext& ctx, scene::AnimatorComponent& animator);
    /// 名前でステートを探し、一致したノードを選択してビューを寄せる。
    /// @note グラフ本体にはステートを探す手段が無く、20 ステート級のグラフでは目視走査になっていた。
    void DrawSearchBox(EditorContext& ctx, const scene::AnimatorComponent& animator);
    /// 実行しないと分からない壊れ方 (参照切れ・クリップ未設定・到達不能) を 1 箇所に集める。
    /// @note 警告は BlendTree 編集画面とマスク監査に散っており、遷移条件の参照切れはどこにも出ていなかった。
    void DrawGraphIssues(EditorContext& ctx, scene::AnimatorComponent& animator);
    /// @brief ズーム倍率の操作 UI を描く。
    void DrawZoomControls();
    /// ホイールズーム (カーソル位置固定) + Shift/Alt ホイールパン。
    /// メインキャンバスと Blend Tree キャンバスで同じ操作感を共有する。
    void DrawParameterSidebar(EditorContext& ctx, scene::AnimatorComponent& animator);
    /// @brief ステートマシンのノードキャンバスを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in,out] animator 編集対象の Animator。
    /// @param[in] instanceId ctx.graphLayouts の鍵。GameObject の instanceId、Controller アセットでは docPath。
    void DrawNodeCanvas(EditorContext& ctx, scene::AnimatorComponent& animator, const std::string& instanceId);
    void DrawBlendTreeCanvas(EditorContext& ctx,
                             scene::AnimatorComponent& animator,
                             const std::string& instanceId);
    /// @brief シーン上のオブジェクトの選択を Inspector へ公開する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in] gameObject 選択する GameObject。
    void PublishSelection(EditorContext& ctx, const scene::GameObject& gameObject) const;
    /// @brief ステートを追加する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in,out] animator 編集対象の Animator。
    /// @param[in] baseName 新しいステート名の元になる名前。
    void AddState(EditorContext& ctx, scene::AnimatorComponent& animator, const char* baseName);
    /// 右クリック位置やドロップ位置など、論理グリッド座標を指定してステートを作成する。
    void AddStateAt(EditorContext& ctx,
                    scene::AnimatorComponent& animator,
                    const char* baseName,
                    const std::string& instanceId,
                    float spawnX,
                    float spawnY);
    /// 複製元の隣へ配置する。AutoLayout で全体を崩さないための専用経路。
    void DuplicateState(EditorContext& ctx,
                        scene::AnimatorComponent& animator,
                        int stateIndex,
                        const std::string& instanceId);
    /// @brief ステート間に遷移を追加する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in,out] animator 編集対象の Animator。
    /// @param[in] fromStateIndex 遷移元ステートの添字。
    /// @param[in] toStateIndex 遷移先ステートの添字。
    void AddTransition(EditorContext& ctx, scene::AnimatorComponent& animator, int fromStateIndex, int toStateIndex);
    /// @brief ステートの位置を自動で整列する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in,out] animator 編集対象の Animator。
    /// @param[in] instanceId ctx.graphLayouts の鍵。GameObject の instanceId、Controller アセットでは docPath。
    void AutoLayoutStates(EditorContext& ctx, scene::AnimatorComponent& animator, const std::string& instanceId);
    /// @brief ステートを削除する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    /// @param[in,out] animator 編集対象の Animator。
    /// @param[in] stateIndex 削除するステートの添字。
    /// @param[in] instanceId ctx.graphLayouts の鍵。GameObject の instanceId、Controller アセットでは docPath。
    void DeleteState(EditorContext& ctx, scene::AnimatorComponent& animator, int stateIndex, const std::string& instanceId);
    void RenameState(EditorContext& ctx,
                     scene::AnimatorComponent& animator,
                     int stateIndex,
                     const std::string& oldName,
                     const std::string& newName,
                     const std::string& instanceId);
    /// Layer 名と、その Layer を名前で参照する Graph/Inspector の選択状態を同期する。
    void RenameLayer(EditorContext& ctx,
                     scene::AnimatorComponent& animator,
                     const std::string& oldName,
                     const std::string& newName);
    /// 起きた改名を、名前で覚えている選択・編集状態へ反映する。
    /// パネル自身の RenameState からも、Inspector の Name 欄からの改名通知
    /// (request::AnimationGraphStateRenamed) からも通る。
    void AdoptStateRename(const std::string& oldName, const std::string& newName);
    /// Inspector の Layers 欄で起きた改名を、Graph が名前で保持する編集対象へ反映する。
    void AdoptLayerRename(const std::string& oldName, const std::string& newName);
    /// @brief 存在しなくなったステート・遷移を指す選択を外す。
    /// @param[in] animator 対象の Animator。
    void ClearInvalidSelection(const scene::AnimatorComponent& animator);
    /// @brief リンク ID を、遷移元・遷移先と遷移の添字へ引き直す。
    /// @param[in] linkId 引き直すリンク ID。
    /// @param[in] animator 対象の Animator。
    LinkRef ResolveLink(int linkId, const scene::AnimatorComponent& animator) const;

    /// VFX と Animation のパン・ズーム・選択・リンク操作を同じ実装へ集約する。
    /// 旧コンテキストは移行中の比較用フォールバックとして残し、通常経路では使わない。
    GraphCanvas           m_graphCanvas; ///< ノード配置と描画時の入力を扱うパネル所有のキャンバス。
    /// @}
    /// @name 以下は ResolveSelectionIndices() が毎フレーム作り直す派生値
    /// @{
    /// 直接代入しないこと。選択を変えるときは名前側 (m_selectedStateNames 等) を更新する。
    LinkRef               m_selectedLink; ///< 現在選択している遷移の位置。
    int                   m_selectedNode = -1; ///< 編集中のレイヤーで選択しているステートの添字。なければ -1。
    int                   m_openBlendTreeState = -1; ///< 現在開いている BlendTree の親ステート添字。なければ -1。
    /// 編集中のレイヤー名。空 = Base Layer。
    /// @note 上半身レイヤーは独自の遷移グラフを持つため、どのグラフを見ているかをここで保持し、
    ///       描画時に LayerGraphScope で差し替える。
    std::string           m_editingLayer; ///< 現在グラフを表示するレイヤー名。空なら Base Layer。
    int                   m_selectedMotion = -1; ///< 開いている BlendTree の選択 Motion の添字。なければ -1。
    bool                  m_selectedAnyState = false; ///< ステートではなく Any State を選択しているか。
    float                 m_canvasZoom = 1.0f; ///< Graph Canvas の表示倍率。
    std::string           m_selectionOwnerInstanceId; ///< 選択情報を流用できるか照合する、編集中の Animator 所有者の instanceId。
    int                   m_renamingNode = -1; ///< インラインで改名中のステート添字。改名していなければ -1。
    char                  m_renameBuffer[128] = {}; ///< ステートのインライン改名で編集中の文字列。
    /// リネーム対象のステート名 (権威)。m_renamingNode はここから解決する派生値。
    std::string           m_renamingStateName; ///< 入力確定時に対象と照合する改名前のステート名。
    /// 次フレームの描画先頭で ImGui::OpenPopup を呼ぶための 1 ショット。
    /// @note MenuItem ハンドラから直接 OpenPopup すると、ImGui は開いているポップアップの子として扱い、
    ///       親メニューが閉じると一緒に閉じてしまう。フラグを立てて外側のフレーム先頭で開く。
    bool                  m_renameRequested = false; ///< グラフ上の選択位置でインライン改名を始める要求。
    /// 入力欄へフォーカスを移すのは開いた最初のフレームだけ。
    bool                  m_renameFocusPending = false; ///< 開いた改名入力欄へ次の描画でフォーカスする要求。
    /// 重複名・空名で弾いた理由。無言で失敗しないための表示用。
    std::string           m_renameError; ///< ステート改名時の検証に失敗した理由。
    /// Layer の名前変更は入力中に states[] を差し替えないよう、確定時だけ反映する。
    char                  m_layerRenameBuffer[128] = {}; ///< アニメーションレイヤーの新しい名前を編集する入力欄。
    bool                  m_layerRenameActive = false; ///< レイヤーの名前をインラインで編集しているか。
    bool                  m_layerRenameFocusPending = false; ///< 開いたレイヤー改名入力欄にフォーカスする要求。
    std::string           m_layerRenameError; ///< レイヤーの改名時の検証に失敗した理由。
    /// Unity の "Make Transition" モード。起点は m_pendingTransitionKind /
    /// m_pendingTransitionFromName が権威で、これはその派生値
    /// (-1: 非アクティブ / -2: Any State / -3: Entry / 0以上: ステート index)。
    int                   m_pendingTransitionFrom = -1; ///< 作成途中の遷移の始点ステート添字。使わない場合は -1。
    /// 右クリックメニューを開いた瞬間の論理グリッド座標。"New State" をカーソル位置に生成するために保持する。
    float                 m_contextSpawnX = 80.0f; ///< コンテキストメニューから追加するノードのキャンバス X 座標。
    float                 m_contextSpawnY = 80.0f; ///< コンテキストメニューから追加するノードのキャンバス Y 座標。
    /// レイヤー合成ビューの表示状態と絞り込み。
    bool                  m_showComposition = false; ///< アニメーション構成のサマリーを表示するか。
    bool                  m_compositionIssuesOnly = false; ///< アニメーション構成の表示を問題のある項目に絞るか。
    char                  m_compositionFilter[64] = {}; ///< アニメーション構成の絞り込み入力欄。
    /// ステート検索 (Ctrl+F)。空なら検索していない。
    char                  m_searchBuffer[64] = {}; ///< グラフのノード検索欄で使う入力バッファ。
    bool                  m_searchFocusPending = false; ///< グラフ検索欄へフォーカスを移す要求。
    /// 検索にヒットしたステート名。ノードのタイトル帯を染めるために毎フレーム作り直す。
    std::vector<std::string> m_searchHits; ///< 現在のグラフ検索に一致したノードを識別する文字列。
    /// Issues ビューの開閉。
    bool                  m_showIssues = false; ///< グラフの問題表示を開くか。
    /// 削除しようとしているパラメーターと、それを参照している条件の本数。
    std::string           m_paramPendingDelete; ///< 削除確認中の Animator パラメーター名。
    int                   m_paramPendingDeleteRefs = 0; ///< 削除確認中のパラメーターを参照する箇所の件数。
    /// RequestOpen() で積まれた「次に開くパス」。描画の先頭で 1 回だけ消費する。
    std::string           m_requestedPath; ///< パネルの更新時に開く Controller アセットのパス。空なら保留なし。
    /// @}
};

} // namespace fbzz::editor
