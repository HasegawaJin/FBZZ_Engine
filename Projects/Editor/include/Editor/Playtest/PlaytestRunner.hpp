/// @file    PlaytestRunner.hpp
/// @brief   Playtest シナリオ (*.playtest.json) をフレームごとに進め、合否とレポートを出す。
/// @author  Hasegawa Jin
/// @date    2026-09-17
/// @see     Docs/design/ai-verification-loop.md «2. Playtest»
#pragma once
#include <Editor/Ai/Serialization/Json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::editor::playtest {

enum class PlaytestState { IDLE, RUNNING, PASSED, FAILED };

struct PlaytestOptions {
    /// @brief 基準画像を実画像で作り直す。比較はせず updated として記録する。
    bool updateBaselines = false;
    /// @brief compareImage を飛ばす (GPU の無い CI / WARP)。
    bool skipImages = false;
};

/// @brief 実行環境への口。EditorApp が用意する。
struct PlaytestHooks {
    /// @brief NDJSON 要求 1 行 → 応答 1 行。EditorBusDispatcher::Handle と同じ契約。
    std::function<std::string(const std::string& requestLine)> bus;
    /// @brief view ("scene" / "game" / "fluidBaked") の RT を PNG で読む。
    std::function<bool(std::string_view view, std::vector<uint8_t>& png)> capture;
    /// @brief Fluid の撮影設定を読み込み、GPU 再生画面を用意する。失敗時は error を返す。
    std::function<bool(const ai::JsonValue& step, std::string& error)> prepareFluidPlayback;
    /// @brief 隠れているビューポートも描かせ続ける (撮影の数フレーム前から呼ぶ)。
    std::function<void()> keepViewportsRendering;
};

class PlaytestRunner {
public:
    /// @brief シナリオを検証して開始する。実行中なら拒否する。
    /// @param[in] scenarioPath 相対パス (replay の入力列) の基準。インラインなら空。
    /// @param[in] projectRoot 基準画像 (`projectRoot/Tests/Golden`) の置き場の基準。
    /// @param[in] outputDirectory レポートと実画像・差分画像の出力先。
    /// @return 形式が不正・実行中なら false と error。
    bool Start(const ai::JsonValue& scenario, const std::filesystem::path& scenarioPath,
               const std::filesystem::path& projectRoot, const std::filesystem::path& outputDirectory,
               PlaytestOptions options, std::string& error);

    /// @brief 実行中なら失敗として打ち切る。
    void Cancel(const std::string& reason);

    /// @brief 1 フレーム進める。入力の評価前 (IModule::OnInputPolled) に毎フレーム呼ぶ。
    /// @note 待機を伴わない手順は同じフレームで続けて実行する。
    void Tick(const PlaytestHooks& hooks);

    [[nodiscard]] PlaytestState State() const { return m_state; }
    [[nodiscard]] bool IsRunning() const { return m_state == PlaytestState::RUNNING; }
    /// @brief 現在の手順が Fluid 専用 RT の撮影か。
    [[nodiscard]] bool IsFluidPlaybackCaptureStep() const;
    /// @brief 実行中は途中経過、終了後は最終結果。
    [[nodiscard]] ai::JsonValue Report() const;
    [[nodiscard]] const std::filesystem::path& ReportPath() const { return m_reportPath; }

private:
    enum class StepResult { DONE, WAIT, FAIL };

    /// @brief シナリオの手順を 1 つ進める。
    /// @param[in] step 実行する手順。
    /// @param[in] hooks Editor 側の操作口。
    /// @return 完了なら DONE、次のフレームも続けるなら WAIT、失敗なら FAIL。
    StepResult RunStep(const ai::JsonValue& step, const PlaytestHooks& hooks);
    /// @brief Query の応答が条件を満たすかを判定する手順を進める。
    /// @param[in] step 実行する手順。
    /// @param[in] hooks Editor 側の操作口。
    /// @param[in] waiting true なら条件を満たすまで待つ。false なら 1 回で判定する。
    StepResult RunQueryCondition(const ai::JsonValue& step, const PlaytestHooks& hooks, bool waiting);
    /// @brief 画面を撮影して基準画像と比較する手順を進める。
    /// @param[in] step 実行する手順。
    /// @param[in] hooks Editor 側の操作口。
    /// @param[in] captureOnly true なら比較せず撮影だけ行う。
    StepResult RunCompareImage(const ai::JsonValue& step, const PlaytestHooks& hooks, bool captureOnly);
    /// @brief 記録した入力を再生する手順を進める。
    /// @param[in] step 実行する手順。
    /// @param[in] hooks Editor 側の操作口。
    StepResult RunReplay(const ai::JsonValue& step, const PlaytestHooks& hooks);

    /// @brief Editor の bus へ Query / Command を 1 件投げて応答を受ける。
    /// @return 応答の ok。result / error はそれぞれへ書く。
    bool CallBus(const PlaytestHooks& hooks, const char* kind, const ai::JsonValue& payload,
                 ai::JsonValue& result, std::string& errorCode, std::string& errorMessage);
    /// @brief 手順が指定した値を応答から取り出して m_captures へ保存する。
    /// @param[in] step 保存の指定を持つ手順。
    /// @param[in] result 成功した応答。
    /// @param[out] error 失敗の理由。
    /// @return 保存できたか、指定がなければ true。
    bool CaptureResult(const ai::JsonValue& step, const ai::JsonValue& result, std::string& error);
    /// @brief 実行を終了して状態を確定し、レポートを書く。
    /// @param[in] state 確定する状態 (PASSED / FAILED)。
    /// @param[in] hooks 後始末に使う Editor 側の操作口。null なら使わない。
    void Finish(PlaytestState state, const PlaytestHooks* hooks);
    /// @brief 現在の手順の結果を m_stepLog へ記録する。
    /// @param[in] ok 手順が成功したか。
    /// @param[in] message 記録する説明。
    /// @param[in] result 非 null なら報告の手順に "result" として残す (bus の query の応答)。
    void RecordStep(bool ok, const std::string& message, const ai::JsonValue* result = nullptr);
    /// @brief 失敗として記録して FAIL を返す。
    /// @param[in] message 失敗の理由。
    /// @param[in] result 非 null なら手順の記録へ添える応答。
    StepResult Fail(const std::string& message, const ai::JsonValue* result = nullptr);

    PlaytestState         m_state = PlaytestState::IDLE; ///< 実行の進行状態。
    PlaytestOptions       m_options; ///< 起動時のオプション。
    ai::JsonValue         m_scenario; ///< 読み込んだシナリオ全体。
    std::string           m_name; ///< シナリオ名。
    std::filesystem::path m_scenarioDirectory; ///< シナリオファイルのあるディレクトリ。
    std::filesystem::path m_goldenDirectory; ///< 基準画像のディレクトリ。
    std::filesystem::path m_outputDirectory; ///< 撮影画像などの出力先ディレクトリ。
    std::filesystem::path m_reportPath; ///< レポートの出力先パス。

    size_t   m_stepIndex = 0; ///< 実行中の手順の添字。
    uint64_t m_frame = 0; ///< 実行開始からのフレーム数。
    bool     m_prepared = false; ///< 開始前の準備を終えていれば true。
    uint64_t m_waitFrames = 0; ///< 手順の途中状態。次の手順へ進むときに必ず 0 / 空へ戻す。
    uint64_t m_stepFrame = 0; ///< 手順ごとの作業カウンタ。経過フレーム数のほか、waitSeconds では開始時刻 [us]、撮影では残り待ちフレーム数に使い回す。
    int      m_stepPhase = 0; ///< 現在の手順の内部段階。
    ai::JsonValue m_replayEvents; ///< 再生中の入力イベント列。
    size_t   m_replayCursor = 0; ///< 次に再生する入力イベントの添字。
    uint64_t m_requestSerial = 0; ///< Editor 側へ出した要求の通し番号。

    ai::JsonValue m_stepLog = ai::JsonValue::MakeArray(); ///< 手順ごとの結果の記録。
    ai::JsonValue m_images = ai::JsonValue::MakeArray(); ///< 撮影・比較した画像の記録。
    ai::JsonValue m_captures = ai::JsonValue::MakeObject(); ///< 成功応答から明示保存した値だけを保持し、Start ごとに破棄する。
    std::string   m_failure; ///< 失敗の理由。成功なら空。
};

} // namespace fbzz::editor::playtest
