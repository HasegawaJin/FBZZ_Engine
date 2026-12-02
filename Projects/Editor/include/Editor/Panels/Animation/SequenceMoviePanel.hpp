/// @file    SequenceMoviePanel.hpp
/// @brief   シーンと Sequence から Reference Path Tracer の映像を書き出す。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#pragma once
#include <Editor/Panels/IPanel.hpp>
#include <array>
#include <filesystem>
#include <memory>
#include <string>

namespace fbzz::editor {
class SequenceMoviePanel final : public IPanel {
public:
    SequenceMoviePanel();
    ~SequenceMoviePanel() override;
    const char* GetWindowName() const override { return "Sequence Movie"; }
    bool GetDefaultVisibility() const override { return false; }
    void OnRegisterOperators(OperatorRegistry& registry) override;
    void OnShutdown() override;

    /// @brief 出力時と同じ形式の TOML を読み込み、新しいフォルダーへ再出力する。
    bool StartFromSettings(EditorContext& ctx, const std::filesystem::path& path);
    [[nodiscard]] bool IsRunning() const { return m_job != nullptr; }
    [[nodiscard]] bool Succeeded() const { return m_state == "done"; }
    [[nodiscard]] const std::string& Message() const { return m_message; }

    /// @brief 終了済みの描画を読み戻し、出力フレームの進捗を確定する。
    void CompleteFrame(EditorContext& ctx);

    /// @brief 次の描画を現在の Editor フレームへ記録する。
    void RecordFrame(EditorContext& ctx);

protected:
    void OnRenderContent(EditorContext& ctx) override;

private:
    struct Job;
    bool Start(EditorContext& ctx, bool preview);
    void Finish(const char* state, const char* message);
    std::unique_ptr<Job> m_job; ///< 進行中の出力専用シーン、描画先、エンコーダー。
    std::array<char, 512> m_scenePath{}; ///< プロジェクト相対の撮影シーンパス。
    std::array<char, 512> m_sequencePath{}; ///< プロジェクト相対の Sequence パス。
    std::array<char, 80> m_camera{}; ///< 固定カメラの GUID。空なら Sequence の有効なメインカメラ。
    std::array<char, 80> m_name{}; ///< 新規に作る出力フォルダー名。
    int m_width = 1920; ///< 出力フレーム幅 [px]。
    int m_height = 1080; ///< 出力フレーム高さ [px]。
    int m_fps = 60; ///< 出力 FPS。時刻はこの単位で指定する。
    int m_firstFrame = 0; ///< シーケンス上の開始フレーム番号。
    int m_frameCount = 720; ///< 開始フレームから書き出す連続フレーム数。
    int m_samples = 32; ///< 画素ごとに蓄積してから保存するサンプル数。
    std::string m_state = "idle"; ///< 操作と UI が公開する出力状態。
    std::string m_message; ///< 出力先、進捗の補足または失敗理由。
    std::string m_output; ///< 最後に開始した出力先の絶対パス。
    uint32_t m_saved = 0; ///< 最後のジョブで保存済みの枚数。
    uint32_t m_total = 0; ///< 最後のジョブで出力する枚数。
    uint32_t m_committed = 0; ///< 現在のフレームの成功サンプル数。
    double m_seconds = 0.0; ///< 直近のジョブ開始からの経過時間 [秒]。
};
} // namespace fbzz::editor
