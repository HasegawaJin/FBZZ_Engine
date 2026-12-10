/// @file    ManagedScriptEditor.hpp
/// @brief   編集時の C# ビルドと適用済み世代を管理する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#pragma once

#include <cstddef>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene { class Scene; }
namespace fbzz::editor {

class Compiler;
class OperatorRegistry;
class ManagedScriptPublicationState;

struct ManagedSourceSnapshot {
    std::uint64_t revision = 0; ///< 監視セッション内で増える snapshot の版番号。
    std::uint64_t fingerprint = 0; ///< 依存入力の内容を含むソース全体の指紋。
    std::uint64_t withoutMetadataFingerprint = 0; ///< .meta を除いたソースの指紋。
    std::uint64_t rootInputFingerprint = 0; ///< ルートプロジェクトの入力だけの指紋。
    bool hasInputManifest = false; ///< MSBuild の入力 manifest を読めたなら true。
    bool valid = false; ///< snapshot が有効なら true。
};

/// @note 実装は読み取りだけを worker で行う。要求 ticket より前に始まった snapshot を検証に使わない。
class IManagedSourceWatcher {
public:
    /// @brief 実装側が監視を止めて破棄する。
    virtual ~IManagedSourceWatcher() = default;
    /// @brief ソース監視を開始する。
    /// @param[in] project 監視する C# プロジェクトファイルのパス。
    /// @param[in] inputManifest MSBuild の評価済み入力一覧のパス。
    virtual void Start(const std::filesystem::path& project, const std::filesystem::path& inputManifest) = 0;
    /// @brief ソース監視を停止する。
    virtual void Stop() = 0;
    /// @return 同じ監視セッション内で増加する非 0 ticket。要求より前の snapshot と区別する。
    [[nodiscard]] virtual std::uint64_t RequestRefresh() = 0;
    /// @note main thread は worker を待たない。結果を即時取得できなければ false を返し、次フレームへ延期する。
    [[nodiscard]] virtual bool Poll(ManagedSourceSnapshot& snapshot) = 0;
};

/// @note MSBuild の評価済み入力と各プロジェクトのソースを内容で照合し、日時を保持した変更も検出する。
/// @return 読み取り失敗なら false。削除された依存入力は欠損を版へ含める。
[[nodiscard]] bool ComputeManagedSourceFingerprint(const std::filesystem::path& project,
    const std::filesystem::path& inputManifest, std::uint64_t& fingerprint, bool includeMetadata = true);
/// @note 入力内容の読み取りを一回にまとめ、root と full graph の版を同じ byte stream から計算する。通常は worker、同期呼出は検証用。
[[nodiscard]] bool ComputeManagedSourceSnapshot(const std::filesystem::path& project,
    const std::filesystem::path& inputManifest, ManagedSourceSnapshot& snapshot);

enum class ManagedBuildState {
    SCANNING, QUEUED, COMPILING, VALIDATING, COMPILED, APPLYING, APPLIED, FAILED, DEFERRED, SUPERSEDED
};

struct ManagedBuildDiagnostic {
    bool warning = false; ///< true なら警告、false ならエラー。
    std::string file; ///< 診断の発生元ファイル。
    int line = 0; ///< 発生行 (1 始まり)。不明なら 0。
    int column = 0; ///< 発生桁 (1 始まり)。不明なら 0。
    std::string code; ///< コンパイラーの診断コード。
    std::string message; ///< 診断メッセージ。
};

struct ManagedBuildRequest {
    std::string managedRequestId; ///< 要求を識別する ID。
    std::uint64_t sourceFingerprint = 0; ///< 要求時点のソース指紋。
    std::uint64_t effectiveSourceFingerprint = 0; ///< 適用判定に使う有効なソース指紋。
    std::uint64_t previousGeneration = 0; ///< 要求時点で適用済みだった世代。
    std::uint64_t appliedGeneration = 0; ///< この要求で適用した世代。未適用なら 0。
    ManagedBuildState state = ManagedBuildState::QUEUED; ///< 要求の進行状態。
    bool automatic = false; ///< ファイル変更から自動で始まった要求なら true。
    unsigned inputDiscoveryRetries = 0; ///< 入力 graph の発見をやり直した回数。
    int exitCode = 0; ///< コンパイラーの終了コード。
    std::string candidateId; ///< ビルド成果物の候補 ID。
    std::string errorCode; ///< 失敗時のエラーコード。成功なら空。
    std::string message; ///< 状態を説明するメッセージ。
    std::string log; ///< コンパイラーのログ (切り詰め後)。
    std::string logFilePath; ///< ログ全文のファイルパス。
    std::uint64_t logOriginalBytes = 0; ///< 切り詰め前のログのバイト数。
    std::uint64_t logRetainedBytes = 0; ///< 保持したログのバイト数。
    std::vector<ManagedBuildDiagnostic> diagnostics; ///< コンパイラーの診断一覧。
    double elapsedMilliseconds = 0.0; ///< 要求全体の経過時間 [ms]。
    double queueMilliseconds = 0.0; ///< 待機に費やした時間 [ms]。
    double compileMilliseconds = 0.0; ///< コンパイルに費やした時間 [ms]。
    double applyMilliseconds = 0.0; ///< 適用に費やした時間 [ms]。
    double sourceMilliseconds = 0.0; ///< ソース snapshot の取得に費やした時間 [ms]。
    double validationMilliseconds = 0.0; ///< 成果物の検証に費やした時間 [ms]。
    std::chrono::steady_clock::time_point queuedAt{};
    std::chrono::steady_clock::time_point stageStartedAt{};
};

/// @brief コンパイラーの完了結果。履歴へ渡すときは指定初期化子で名前を付ける。
struct ManagedCompileResult {
    bool success = false;        ///< コンパイラーが成功で終わったか。
    bool assemblyExists = false; ///< 期待する Scripts アセンブリーが出力されているか。
    int exitCode = 0;            ///< コンパイラーの終了コード。
    std::string log;             ///< コンパイラーの出力ログ。
};

/// @note 要求 ID は Editor プロセス内で一意。履歴の外へ出た要求を最新要求へ読み替えない。
class ManagedBuildHistory final {
public:
    static constexpr std::size_t MAX_HISTORY = 32; ///< 保持する要求の最大数。超えると古い要求から捨てる。
    /// @note 同じ版の進行中要求へ合流し、異なる版の進行中要求は superseded で終了する。
    /// @param[in] fingerprint 要求時点のソース指紋。
    /// @param[in] automatic ファイル変更からの自動要求なら true。
    /// @param[in] previousGeneration 要求時点で適用済みの世代。
    /// @return 要求 ID。
    [[nodiscard]] std::string Queue(std::uint64_t fingerprint, bool automatic, std::uint64_t previousGeneration);
    /// @brief 要求をコンパイル中へ進める。
    /// @param[in] requestId 対象の要求 ID。
    /// @param[in] candidateId ビルド成果物の候補 ID。
    void BeginCompile(std::string_view requestId, std::string candidateId);
    /// @param[in] result コンパイラーの完了結果。
    /// @return 現在のソース版に一致するコンパイル成功だけ true。
    bool CompleteCompile(std::string_view requestId, std::uint64_t currentFingerprint, const ManagedCompileResult& result);
    /// @note 初回 graph 発見だけを同じ要求で再試行する。最初の成果物は適用せず、全 graph を捕捉して再コンパイルする。
    [[nodiscard]] bool CanRetryDiscoveredGraph(std::string_view requestId, const ManagedSourceSnapshot& captured,
        const ManagedSourceSnapshot& current) const;
    bool RetryDiscoveredGraph(std::string_view requestId, const ManagedSourceSnapshot& captured,
        const ManagedSourceSnapshot& current, const ManagedCompileResult& result);
    /// @note 終端状態を後続の古いコンパイラー応答で上書きしない。
    void Transition(std::string_view requestId, ManagedBuildState state,
        std::string errorCode = {}, std::string message = {});
    /// @note importer 自身の .cs.meta 生成は要求版を置換せず、有効版だけを更新する。
    void SetEffectiveFingerprint(std::string_view requestId, std::uint64_t fingerprint);
    /// @note 非同期の最初の snapshot が完了した時だけ、scanning 要求の版を固定する。
    void BindSourceFingerprint(std::string_view requestId, std::uint64_t fingerprint);
    void MarkApplied(std::string_view requestId, std::uint64_t generation);
    [[nodiscard]] const ManagedBuildRequest* Find(std::string_view requestId) const;
    [[nodiscard]] const ManagedBuildRequest* Latest() const;
    [[nodiscard]] const std::deque<ManagedBuildRequest>& History() const { return m_history; }
    [[nodiscard]] static bool IsTerminal(ManagedBuildState state);
    [[nodiscard]] static const char* StateName(ManagedBuildState state);
    /// @note 進行中の段階を含む経過時間のコピーを返し、履歴自体は変更しない。
    [[nodiscard]] static ManagedBuildRequest WithCurrentTiming(const ManagedBuildRequest& request);

private:
    [[nodiscard]] ManagedBuildRequest* FindMutable(std::string_view requestId);
    std::deque<ManagedBuildRequest> m_history; ///< 要求の履歴。古い順で、末尾が最新。
};

class ManagedScriptEditor final {
public:
    /// @param[in] watcher ソース監視の実装。空なら既定の実装を使う。
    explicit ManagedScriptEditor(std::unique_ptr<IManagedSourceWatcher> watcher = {});
    /// @brief ビルドと監視を止めて破棄する。
    ~ManagedScriptEditor();
    ManagedScriptEditor(const ManagedScriptEditor&) = delete;
    ManagedScriptEditor& operator=(const ManagedScriptEditor&) = delete;

    /// @note 起動Editorに対応するSDK/repositoryのTools・Host・APIを一緒に解決し、配布Editorは親repositoryへfallbackしない。
    void Init(const std::filesystem::path& projectRoot, const std::filesystem::path& engineRoot);
    /// @pre メインスレッドの Script callback 外で呼ぶ。
    /// @note Edit / Play の callback 後の安全点で適用する。
    void Tick(scene::Scene* scene, bool inEditor, float deltaSeconds, bool otherBuildRunning);
    /// @pre Scene を破棄する前に呼ぶ。
    void Shutdown(scene::Scene* scene);
    /// @pre メインスレッドから呼ぶ。worker の次の内容 snapshot を要求し、scanning 完了時に版を固定する。
    /// @return 利用不可なら false。requestId は未変更。
    [[nodiscard]] bool RequestBuild(std::string& requestId);
    void BeginPlaySession();
    /// @note Restores active Edit generation status; pending newer code requires an explicit build/apply request after Stop.
    void EndPlaySession();
    /// @brief Play 停止後に、明示的なビルド・適用が要るかを返す。
    [[nodiscard]] bool RequiresExplicitEditApply() const;
    [[nodiscard]] bool IsAvailable() const { return m_ready; }
    /// @brief ビルド中または適用待ちなら true を返す。
    [[nodiscard]] bool IsBusy() const;
    [[nodiscard]] const std::string& AvailabilityDiagnostic() const { return m_availabilityDiagnostic; }
    [[nodiscard]] const ManagedBuildHistory& Builds() const { return m_builds; }
    [[nodiscard]] std::uint64_t AppliedGeneration() const { return m_appliedGeneration; }
    /// @brief C# ビルド関連の Operator を登録する。
    /// @param[in,out] registry 登録先の OperatorRegistry。
    static void RegisterOperator(OperatorRegistry& registry);

private:
    /// @brief 待機中の要求のコンパイルを開始する。
    void StartBuild();
    /// @brief コンパイル済みの成果物をシーンへ適用する。
    /// @param[in,out] scene 適用先のシーン。null なら適用しない。
    void ApplyPending(scene::Scene* scene);
    /// @brief 前回の成果物を読み込んで初期状態に復元する。
    void LoadPrevious();
    /// @brief debounce を挟んだビルド要求を積む。
    /// @param[in] fingerprint 要求時点のソース指紋。
    /// @param[in] automatic ファイル変更からの自動要求なら true。
    /// @param[in] debounceSeconds 開始までの待ち時間 [秒]。
    void QueueBuild(std::uint64_t fingerprint, bool automatic, float debounceSeconds);
    /// @brief 適用待ちの成果物を拒否して要求を失敗にする。
    /// @param[in] code 失敗のエラーコード。
    /// @param[in] diagnostic 利用者へ見せる診断文。
    void RejectPending(const char* code, const std::string& diagnostic);
    /// @brief 不要になった世代のディレクトリの片付けを worker で始める。
    void CleanupOwnedGenerations();
    /// @note 通常フレームは完了済み結果だけを回収する。project 切替と終了だけ worker 完了を待つ。
    void CompleteGenerationCleanup(bool wait);
    /// @brief 所有する世代の一覧を保存する。
    void SaveOwnedGenerations();

    std::unique_ptr<Compiler> m_compiler; ///< C# をコンパイルする実体。
    std::unique_ptr<IManagedSourceWatcher> m_sourceWatcher; ///< ソース変更の監視。
    std::unique_ptr<ManagedScriptPublicationState> m_publication; ///< 成果物の公開状態。
    ManagedSourceSnapshot m_sourceSnapshot; ///< 監視側が最後に読み終えたソースの状態。ビルド中にも次の編集がここに届く。
    ManagedSourceSnapshot m_compileSnapshot; ///< ビルドを開始した時点のソース。完了時の状態と比べて再ビルドの要否を判断する。
    std::filesystem::path m_projectRoot; ///< プロジェクトのルートディレクトリ。
    std::filesystem::path m_engineRoot; ///< エンジン (または SDK) のルートディレクトリ。
    std::filesystem::path m_project; ///< コンパイラーと監視側に同じ入力を渡すための C# プロジェクトファイルのパス。
    std::filesystem::path m_agentBuild; ///< ビルド用スクリプトのパス。
    std::filesystem::path m_hostDirectory; ///< C# ホストのディレクトリ。
    std::string m_configuration; ///< ビルド構成名。
    std::filesystem::path m_outputRoot; ///< ビルド出力のルート。
    std::filesystem::path m_buildOutput; ///< 現在のビルドの出力先。
    std::filesystem::path m_pendingAssembly; ///< コンパイル済みで、シーンへの適用を待っている DLL のパス。
    std::filesystem::path m_appliedAssemblyDirectory; ///< 適用済みの DLL を置いたディレクトリ。
    std::filesystem::path m_previousAssemblyDirectory; ///< 一つ前の世代の DLL を置いたディレクトリ。
    std::filesystem::path m_parkedAssemblyDirectory; ///< Play を止めたときに編集時の DLL に戻せるよう、再生開始時の場所を退避する。
    std::filesystem::path m_latestPlayAssemblyDirectory; ///< Play 中に適用した最新世代のディレクトリ。
    bool m_playSession = false; ///< Play セッション中なら true。
    uint64_t m_parkedAppliedGeneration = 0; ///< Play 開始時に退避した適用世代。
    std::vector<std::filesystem::path> m_ownedGenerations; ///< このエディターが所有する世代のディレクトリを記録し、古い出力の片付けをその範囲に限る。
    /// @note 世代ディレクトリを削除する worker (TaskSystem) の結果。valid() の間は走行中。回収は CompleteGenerationCleanup (メインスレッド) だけが行い、worker は m_ownedGenerations などのメンバーを触らない。
    /// @note TaskSystem の future は破棄しても待たないので、終了時はデストラクターが CompleteGenerationCleanup(true) で明示的に待つ。
    std::future<std::vector<std::filesystem::path>> m_generationCleanup; ///< 世代ディレクトリの片付けを行う worker の結果。
    /// @note 所有世代一覧を書き出す worker の結果。valid() の間は、同じファイルへ別の書き込み (同期保存・次の保存) を始めない。回収はメインスレッドだけが行う。
    std::future<bool> m_generationOwnershipSave; ///< 所有世代一覧の保存を行う worker の結果。
    std::uint64_t m_observedFingerprint = 0; ///< 監視側が最後に観測したソース指紋。
    std::uint64_t m_buildFingerprint = 0; ///< 実行中ビルドのソース指紋。
    std::uint64_t m_nextBuild = 0; ///< 次に発行するビルドの連番。
    std::uint64_t m_appliedGeneration = 0; ///< 適用済みの世代番号。
    ManagedBuildHistory m_builds; ///< ビルド要求の履歴。
    std::string m_queuedRequestId; ///< debounce 待ちの要求 ID。なければ空。
    std::string m_compilingRequestId; ///< コンパイル中の要求 ID。なければ空。
    std::string m_pendingRequestId; ///< 適用待ちの要求 ID。なければ空。
    std::string m_availabilityDiagnostic = "C# build service is not initialized"; ///< ビルド機能が使えない理由。使えるなら空。
    std::string m_sourceRequestId; ///< ソース snapshot の確定待ちの要求 ID。
    std::uint64_t m_sourceRequestRevision = 0; ///< 明示的なビルド要求より後に監視側が読み直したことを確認するための版番号。
    std::uint64_t m_startVerificationRevision = 0; ///< ビルド開始前の検証に使う snapshot の版。
    std::uint64_t m_metadataVerificationRevision = 0; ///< .meta 生成後の検証に使う snapshot の版。
    std::uint64_t m_metadataSourceFingerprint = 0; ///< .meta 生成前のソース指紋。
    float m_debounceSeconds = 0.0f; ///< 連続したファイル保存をひとつのビルドにまとめるための残り待ち時間（秒）。
    float m_applyRetrySeconds = 0.0f; ///< 適用の再試行までの待ち時間 [秒]。
    float m_discoverySeconds = 0.0f; ///< 入力 graph の発見をやり直すまでの待ち時間 [秒]。
    float m_cleanupSeconds = 0.0f; ///< 世代ディレクトリの片付けまでの待ち時間 [秒]。
    bool m_ready = false; ///< ビルド機能が使える状態なら true。
    bool m_buildPending = false; ///< ビルド要求が未処理なら true。
    bool m_collectionWaiting = false; ///< ソース snapshot の回収待ちなら true。
    bool m_manifestPrepared = false; ///< 入力 manifest を準備済みなら true。
    bool m_initialSourcePending = false; ///< 初回のソース snapshot が未取得なら true。
};

} // namespace fbzz::editor
