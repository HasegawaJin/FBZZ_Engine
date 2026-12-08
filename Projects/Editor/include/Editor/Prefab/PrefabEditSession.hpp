/// @file    PrefabEditSession.hpp
/// @brief   Prefab 編集モード。編集中シーンを退避して .prefab だけを開き、保存・復帰・ディスク変更の反映を行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Reflection/References/Entity.hpp>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::scene { class Scene; }

namespace fbzz::editor {

struct EditorContext;

/// @brief PrefabEditSession が EditorApp の描画・保存状態へ届くための呼び出し口。すべて必須。
struct PrefabEditHooks {
    std::function<bool()> rejectWhileSceneSaving; ///< シーン保存中なら通知して true を返す。保存中は編集モードへ入らない。
    std::function<void()> captureViewState; ///< 非表示とロックをシーンのサイドカーへ書き出す。退避の直前に呼ぶ。
    std::function<void()> applyViewState; ///< サイドカーから非表示とロックを復元する。シーンを戻した直後に呼ぶ。
    std::function<void()> removeEditorHiding; ///< 退避の前に editor-only の非表示を一時的に外す。
    std::function<void()> restoreEditorHiding; ///< 退避のあとに editor-only の非表示を再び適用する。
    std::function<void()> clearUndo; ///< シーンの中身を入れ替えるため Undo 履歴を捨てる。
    std::function<void()> rebuildEditorUi; ///< 入れ替えたシーンから Hierarchy などの表示を作り直す。
    std::function<void()> updateWindowTitle; ///< ウィンドウタイトルを編集対象に合わせて更新する。
    std::function<void()> markSceneDirty; ///< 反映でシーンが変わったことを未保存状態として記録する。
};

/// @brief .prefab を隔離状態で開いて直接編集する。
/// @note Scene オブジェクトは差し替えず、Scene の中身だけを入れ替える。各所が持つ Scene ポインタの張り替えが増え、「片方だけ古いシーンを見る」不具合が出やすいため。EditorApp が所有し、EditorContext は呼び出しのたびに受け取る。
class PrefabEditSession {
public:
    /// @brief 呼び出し口を結ぶ。
    /// @param[in] hooks Editor 側の描画・保存状態への呼び出し口。
    void Bind(PrefabEditHooks hooks) { m_hooks = std::move(hooks); }

    /// @brief 編集中シーンをメモリへ退避し、指定した .prefab だけの状態にする。
    /// @note 既に編集中なら保存して閉じてから開き直す。Play 中・シーン保存中・アセットが無いときは何もしない。
    /// @param[in,out] ctx activeScene の中身と選択と prefabEditPath を入れ替える。
    /// @param[in] assetRelPath 編集する .prefab のプロジェクト相対パス。
    void Enter(EditorContext& ctx, const std::string& assetRelPath);
    /// @brief 編集面のルート GameObject すべてを .prefab へ書き戻す。
    /// @param[in,out] ctx prefabEditDirty を下ろす。
    /// @return 書けたら true。編集中でない・ルートが無い・書き込み失敗のときは false。
    bool Save(EditorContext& ctx);
    /// @brief 退避したシーンへ戻る。
    /// @param[in,out] ctx 退避したシーン・シーンパス・未保存状態・選択を復元する。
    /// @param[in] save true なら戻る前に保存する。このセッションで一度でも保存していれば、戻ったシーンのインスタンスへ反映する。
    void Exit(EditorContext& ctx, bool save);
    /// @brief フレーム先頭で、ディスク上の .prefab 変更の反映と、開く・保存・閉じる要求の処理を行う。
    /// @note パネル描画の途中でシーンを差し替えると破棄済みの GameObject を掴むため、必ずフレーム先頭で呼ぶ。
    /// @param[in,out] ctx 各要求を消費する。
    void ProcessRequests(EditorContext& ctx);
    /// @brief ディスク上で書き換わった .prefab を、開いているシーンのインスタンスへ反映する。
    /// @param[in,out] ctx pendingPrefabReloads を消費する。
    void ProcessDiskReloads(EditorContext& ctx);
    /// @brief 編集中に、画面上部へ対象と戻り道を示す帯を描く。編集中でなければ何も描かない。
    static void DrawBar(EditorContext& ctx);
    /// @brief 編集シーンのルート GameObject (親を持たず、実行時生成でないもの) を集める。
    /// @param[in] scene 走査するシーン。
    /// @return ルートの ID。プレファブは複数ルートを持ちうる。
    [[nodiscard]] static std::vector<scene::EntityID> CollectRoots(scene::Scene& scene);

private:
    PrefabEditHooks          m_hooks; ///< Editor 側の呼び出し口。
    std::string              m_stashedScene; ///< 編集前のシーンをテキストで丸ごと保持する退避状態。
    std::string              m_stashedScenePath; ///< 編集から戻るときに復元する、元のシーンパス。
    bool                     m_stashedDirty = false; ///< 編集に切り替える直前のシーンの未保存状態。
    std::vector<std::string> m_stashedSelection; ///< 編集に切り替える直前の選択。EntityID は復元で変わるため GUID で控える。
    std::string              m_diskPath; ///< 編集中の .prefab の保存先の絶対パス。
    /// @note 「Save Prefab」→「Back to Scene」では閉じる操作自体は保存を伴わないが、これを見ないとシーンへ戻ったときにインスタンスへ反映されない。
    bool                     m_saved = false; ///< 現在の Prefab 編集セッションで一度でも保存したか。
};

} // namespace fbzz::editor
