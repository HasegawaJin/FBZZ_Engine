/// @file    AssetImportQueue.hpp
/// @brief   Asset Browser のモデル・テクスチャ取り込みの待ち行列と、モデルのバックグラウンドインポート。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Editor/Import/Fbx/FbxImportTool.hpp>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::editor {

/// @brief ワーカーへ渡せる状態になった、モデル原本 1 件のインポート要求。
struct PendingModelImport {
    std::string      path; ///< インポートを待っているモデル原本の絶対パス。
    FbxImportOptions options; ///< 待機中のモデルに適用する FBX インポート設定。
};

/// @brief インポートのバッチが終わったときに Update が返す結果。
struct ImportBatchResult {
    bool                     finished = false; ///< このフレームでバッチが終わったか。false なら他のフィールドは空。
    std::vector<std::string> completed; ///< インポートに成功した原本の絶対パス。
    std::size_t              attempted = 0; ///< バッチで焼こうとした原本の数。attempted - completed.size() が失敗数。
};

/// @brief 自動インポートの対象にしない原本か (`_backup` `_old` `_wip` などで終わる名前)。
/// @param[in] absPath 原本のパス。拡張子を除いたファイル名の末尾だけを大文字小文字を区別せずに見る。
/// @return 除外する名前なら true。
[[nodiscard]] bool IsExcludedFromAutoImport(const std::string& absPath);

/// @brief 取り込み待ちの管理。確認待ち (設定をユーザーが見る)・実行待ち・再インポートの猶予・実行中のバッチを持つ。
/// @note 描画スレッド専用。ワーカースレッドは ImportModelSource を呼ぶだけで、結果は Update が受け取る。
/// @note ワーカーが this を参照するので、バッチの実行中は移動しない (Asset Browser のメンバーとして使う)。破棄はデストラクターが実行中のバッチの終了を待つので安全だが、待つ間はメインスレッドが止まる。
class AssetImportQueue {
public:
    AssetImportQueue() = default;
    /// @brief 実行中のバッチがあれば、ワーカーが終わるまで待つ。ワーカーは this のメンバー (m_statusMutex など) を触るので、待たずに破棄すると解放後の使用になる。
    ~AssetImportQueue();
    AssetImportQueue(const AssetImportQueue&) = delete;
    AssetImportQueue& operator=(const AssetImportQueue&) = delete;

    /// @brief 通知が途切れてから実際に流すまでの猶予。書き出しの分割保存をまたげる程度に取る。
    static constexpr std::chrono::milliseconds QUIET_TIME{ 700 };

    /// @brief ユーザーの確認を待つ原本の一覧と、各項目を取り込むかのチェック状態。
    struct ConfirmList {
        std::vector<std::string> paths; ///< 設定の確認を待っている原本の絶対パス。
        std::vector<bool>        includes; ///< paths の各項目を取り込むか (true = 取り込む)。ダイアログが表示のたびに作り直す。
    };

    /// @brief モデルの確認待ち。インポート設定ウィンドウが読み書きする。
    [[nodiscard]] ConfirmList& ModelConfirmation() { return m_modelConfirm; }
    /// @brief テクスチャの確認待ち。.meta サイドカー生成は FBX 変換とは別処理なので、モデルと混在させない。
    [[nodiscard]] ConfirmList& TextureConfirmation() { return m_textureConfirm; }

    /// @brief 新しく見つけた原本を、種類別の確認待ちへ積む。
    /// @param[in] absPath 原本の絶対パス。
    /// @return 積んだら true。モデル・テクスチャ以外、導入済み、除外名、既に実行待ち・確認待ちのいずれかなら false。
    bool QueueNewSource(const std::string& absPath);

    /// @brief フォルダー以下を再帰的に走査し、未導入の原本を確認待ちへ、古くなった導入済みモデルを自動再インポートへ積む。
    /// @param[in] dirAbsPath 走査するフォルダーの絶対パス。
    void ScanAndQueueUnimported(const std::string& dirAbsPath);

    /// @brief 導入済みモデルが原本またはインポータより古いとき、保存済み設定で自動再インポートを積む。
    /// @param[in] absPath モデル原本の絶対パス。
    /// @note 既に積んだ・焼いている最中の原本は積まない。
    void QueueAutomaticReimport(const std::string& absPath);

    /// @brief 保存済み設定でモデル原本を再インポートする要求を積む (手動の Re-import メニュー)。
    /// @param[in] absPath モデル原本の絶対パス。
    /// @return 積んだら true。既に積んだ・焼いている最中なら false。
    /// @note 保存済み設定を読み直してから積む。既定の設定で押し流すと選択メッシュ・クリップ範囲が黙って初期値へ戻る。
    bool RequestReimportWithSavedSettings(const std::string& absPath);

    /// @brief 原本が再インポート待ち、または焼いている最中か。
    [[nodiscard]] bool IsReimportInFlight(const std::string& absPath) const { return m_inFlightSources.contains(absPath); }

    /// @brief ファイル変更の通知を「再インポート候補」として受け取る。
    /// @param[in] absPath 変更があったファイルの絶対パス。`<原本>.meta` なら原本へ読み替える。
    /// @param[in] now     通知を受けた時刻。
    /// @note DCC の書き出しは 1 回の保存で Added / Modified を何度も撒き、通知の時点ではまだ書き込み途中のことがある。
    /// @note その瞬間に Assimp を走らせると失敗するため、静かになるまで待って 1 回流す。
    void NotifyAssetTouched(const std::string& absPath, std::chrono::steady_clock::time_point now);

    /// @brief 候補を「最後の通知時刻」で控える。モデル・除外・導入済みの判定はしない。
    /// @param[in] source 原本の絶対パス。同じ原本の通知は時刻を上書きする。
    /// @param[in] now    通知を受けた時刻。
    void ScheduleReimport(const std::string& source, std::chrono::steady_clock::time_point now);

    /// @brief 通知が途切れてから QUIET_TIME を過ぎた候補を取り出し、控えから外す。
    /// @param[in] now 現在時刻。
    /// @return 取り出した原本のパス。古い通知の順で、同じ時刻なら辞書順。
    [[nodiscard]] std::vector<std::string> TakeDueReimports(std::chrono::steady_clock::time_point now);

    /// @brief 猶予を過ぎた候補を、実際の再インポート要求へ移す。毎フレーム呼ぶ。
    /// @param[in] now 現在時刻。
    void FlushScheduledReimports(std::chrono::steady_clock::time_point now);

    /// @brief 実行待ちに 1 件積む。重複は除かない。
    /// @param[in] path    原本の絶対パス。
    /// @param[in] options 適用するインポート設定。
    void Enqueue(std::string path, FbxImportOptions options);

    /// @brief 実行待ちに積む。同じ原本が既にあれば設定だけを置き換える。
    void EnqueueOrUpdate(const std::string& path, const FbxImportOptions& options);

    /// @brief 実行待ちを、次の Update で走らせるよう要求する。
    /// @note ポップアップ内から直接インポートを呼ぶと popup が閉じる前に EditorTaskOverlay::Begin が呼ばれ、
    /// @note ImGui の popup スタックが壊れる。要求だけ立てて 1 フレーム遅延させる。
    void RequestStart() { m_startRequested = true; }

    /// @brief 実行待ちと再インポートの猶予を捨てる (プロジェクトの切り替え用)。確認待ちと実行中のバッチは触らない。
    void ForgetQueuedWork();

    /// @brief 毎フレーム呼ぶ。ワーカーの完了を回収するか、進捗を表示するか、実行待ちがあればバッチを始める。
    /// @return バッチが終わったフレームだけ finished が true。そのフレームはバッチを新しく始めない。
    /// @note EditorTaskOverlay の開始・進捗・終了も、ここが行う。
    [[nodiscard]] ImportBatchResult Update();

private:
    bool IsQueuedAnywhere(const std::string& absPath) const;
    void StartBatch();

    ConfirmList m_modelConfirm; ///< ファイルウォッチャーが検出した未確認モデルの確認待ち。ユーザーが設定を確認してから実行待ちへ移す。
    ConfirmList m_textureConfirm; ///< 未確認テクスチャの確認待ち。
    std::vector<PendingModelImport> m_pending; ///< ユーザー確認を終え、ワーカーへ渡せるモデルインポート要求。
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_scheduledReimports; ///< 再インポート候補と、その「最後に変更通知を受け取った時刻」。
    std::unordered_set<std::string> m_inFlightSources; ///< 自動再インポートのキューへ入れた、または焼いている最中の原本のパス。完了で取り除く。重複を避ける印。
    std::vector<std::string> m_batchSources; ///< 実行中のバッチが処理する原本パス。完了時に m_inFlightSources から外すために持つ。
    bool m_startRequested = false; ///< 実行待ちを次の Update で走らせる要求があるか。

    /// @note TaskSystem::Submit が返す future。破棄しても std::async と違って完了を待たないので、m_threadDone を見てから回収する。
    std::future<void>   m_future; ///< 実行中のモデルインポートワーカーを待機・回収する future。
    /// @note m_statusMutex が守るのは m_statusText と m_completedPaths。ワーカーが書き、メインの Update が読む。守らないと文字列の読み書きが重なって壊れる。
    /// @note ロックは 1 本だけで、保持中に他のロックを取らない。ロック順の決まりは無い。
    std::mutex          m_statusMutex; ///< ワーカーと UI の間でインポート状況の文字列と完了パスを同期する。
    std::string         m_statusText; ///< 現在のインポート処理を UI に表示する文言。
    std::vector<std::string> m_completedPaths; ///< ワーカーが完了し、メインスレッド側で結果を反映する原本のパス。
    /// @note m_isImporting・m_done・m_total・m_threadDone は、ワーカーと UI の間で渡す単純な数値・フラグ。既定の seq_cst で十分に安全側であり、更新は 1 バッチあたり少ない。
    /// @note m_threadDone はワーカーの最後に true にする。UI が true を見たら、m_completedPaths などワーカーが書いた状態はもう変更されない。
    /// @note メモリオーダー (ある書き込みが他スレッドからいつ見えるかの約束) は、既定の seq_cst (最も強い) を選び、検討を省いている。
    std::atomic<bool>   m_isImporting{ false }; ///< ワーカーがモデルのインポートを進めているか。
    std::atomic<size_t> m_done{ 0 }; ///< 現在のバッチで処理済みの項目数。
    std::atomic<size_t> m_total{ 0 }; ///< 現在のバッチで処理する総項目数。
    std::atomic<bool>   m_threadDone{ false }; ///< ワーカーが終了し、UI 側で結果を回収できるか。
};

} // namespace fbzz::editor
