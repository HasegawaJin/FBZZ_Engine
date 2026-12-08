/// @file    SceneAutoSaveService.hpp
/// @brief   編集シーンの定期退避 (オートセーブ)、セッションの生存印、クラッシュ復旧の提案。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <functional>
#include <utility>
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief SceneAutoSaveService が Editor の保存処理とシーン復元へ届くための呼び出し口。
struct SceneAutoSaveHooks {
    std::function<bool()> isSceneSaving; ///< 非同期のシーン保存が進行中なら true を返す。進行中は退避を始めない。
    std::function<bool(const std::string&)> startBackgroundSave; ///< 指定パスへ編集シーンを中間ファイルとして非同期に書き始める。本体のシーンパスと未保存状態は変えない。
    std::function<void(const std::string&)> restoreScene; ///< 指定した中間ファイルから編集シーンを復元する。成功時は未保存状態にし、成否の通知までここで行う。
};

/// @brief 未保存の変更がある間だけ時間を数え、間隔ごとに編集シーンを Library/AutoSave 配下へ退避する。
/// @note 直前 WARNING_SEC 秒は通知を出す。期限に操作中なら手を離すまで待つ (Unreal と同じ)。EditorApp が所有し、EditorContext は呼び出しのたびに受け取る。
class SceneAutoSaveService {
public:
    /// @brief オートセーブの何秒前から通知を出すか [s]。
    static constexpr float WARNING_SEC = 10.0f;
    /// @brief 間隔の下限 [s]。短すぎると保存の引っかかりが操作を邪魔し続ける。
    static constexpr int MIN_INTERVAL_SEC = 60;

    /// @brief 保存処理への呼び出し口を結ぶ。
    /// @param[in] hooks Editor 側の保存・復元処理。
    void Bind(SceneAutoSaveHooks hooks) { m_hooks = std::move(hooks); }

    /// @brief 未保存の間だけ経過時間を数え、期限が来たら退避する。毎フレーム呼ぶ。
    /// @param[in,out] ctx sceneAutoSaveRemainingSec を更新する。sceneDirty と playMode と editScene を読む。
    /// @param[in] dt 前フレームからの経過時間 [s]。
    /// @param[in] userInteracting ドラッグ・文字入力・マウスボタン押下の最中か。期限が来ても、手を離すまで退避を待つ。
    void Tick(EditorContext& ctx, float dt, bool userInteracting);
    /// @brief 今すぐ中間ファイルへ書き、タイマーを戻す。本体のシーンファイルと dirty 状態は変えない。
    /// @return 書き始められたら true。保存中・シーン無し・保存先が決まらないときは false。
    bool SaveNow(EditorContext& ctx);
    /// @brief 期限の直前に、カウントダウン通知 (今すぐ保存 / 延期) を描く。
    void DrawNotice(EditorContext& ctx);
    /// @return 期限を過ぎたが操作中なので待っているか。
    [[nodiscard]] bool IsWaitingForIdle() const { return m_waitingForIdle; }
    /// @return 前回の退避からの経過 [s]。
    [[nodiscard]] float ElapsedSec() const { return m_timer; }

    /// @brief 前回の印とオートセーブが残っていれば、復旧の提案を予約する。印を書く前、シーンを開いた後に呼ぶ。
    void DetectCrashRecovery(const EditorContext& ctx);
    /// @brief 起動時に、生存しているセッションの印を書く。
    void WriteSessionLock(const EditorContext& ctx);
    /// @brief 正常終了時に、印とオートセーブの中間物を掃除する。
    void ClearSessionLock(const EditorContext& ctx);
    /// @brief 予約された復旧の提案を、起動後 1 回だけ確認ダイアログとして出す。毎フレーム呼ぶ。
    void ProcessCrashRecovery();
    /// @return 復旧を提案する中間ファイルのパス。見つかっていなければ空。
    [[nodiscard]] const std::string& PendingRecoveryPath() const { return m_pendingRecovery; }

    /// @return 退避ファイルを置くディレクトリ (`<projectRoot>/Library/AutoSave`)。projectRoot が空なら空。
    [[nodiscard]] static std::string Directory(const std::string& projectRoot);
    /// @return 現在のシーン名を基にした退避ファイルのパス。シーンが無題なら Untitled を使う。保存先が決まらなければ空。
    [[nodiscard]] static std::string ScenePath(const std::string& projectRoot, const std::string& currentScenePath);
    /// @return 生存セッションの印のパス。projectRoot が空なら空。
    [[nodiscard]] static std::string SessionLockPath(const std::string& projectRoot);

private:
    SceneAutoSaveHooks m_hooks; ///< Editor 側の保存・復元処理。
    float       m_timer = 0.0f; ///< 前回オートセーブからの経過秒。
    bool        m_waitingForIdle = false; ///< 期限を過ぎたが操作中なので待っている。
    bool        m_crashRecoveryChecked = false; ///< 復旧プロンプトは起動後 1 回だけ。
    std::string m_pendingRecovery; ///< 前回異常終了時に見つかったオートセーブのパス。
};

} // namespace fbzz::editor
