/// @file    AiSettingsPanel.hpp
/// @brief   AI 連携の診断・登録・Command Bus 制御を集約する設定パネル。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once
#include <Editor/Ai/AiSetupService.hpp>
#include <Editor/Panels/IPanel.hpp>
#include <string>

namespace fbzz::editor {

/// AI クライアント設定と Editor 側の接続状態を一つのドッキング可能 Window として管理する。
class AiSettingsPanel final : public IPanel {
public:
    const char* GetWindowName() const override { return "AI Settings"; }
    bool GetDefaultVisibility() const override { return false; }
    const char* GetMenuCategory() const override { return "Settings"; }

protected:
    /// @brief 初めて開くときの大きさを設定する。保存済みの配置は維持する。
    void OnBeforeBegin(EditorContext& ctx) override;

    /// @brief 接続状態、クライアント設定、診断の順に描画する。
    void OnRenderContent(EditorContext& ctx) override;

private:
    /// @brief Node、MCP 成果物、Claude Desktop の登録状態を再検査する。
    void RefreshDiagnostics(const EditorContext& ctx);
    /// @brief Editor 側の待受状態とパイプ名を表示する。
    void DrawConnection(EditorContext& ctx);
    /// @brief 待受の開始・停止と起動時の設定を共通 Operator から更新する。
    void SetCommandBusEnabled(EditorContext& ctx, bool enabled);
    /// @brief Codex の権限選択と MCP 設定のコピーを描画する。
    void DrawCodexSetup();
    /// @brief Claude Code の権限選択と登録コマンドのコピーを描画する。
    void DrawClaudeCodeSetup();
    /// @brief Claude Desktop の登録状態と更新・起動操作を描画する。
    void DrawClaudeDesktopSetup(const EditorContext& ctx);
    /// @brief 実行環境の再検査と接続先の詳細を描画する。
    void DrawDiagnostics(const EditorContext& ctx);
    /// @brief 結果表示のテキストとエラー状態を更新する。
    void SetMessage(std::string message, bool error);

    ai::AiSetupStatus m_status; ///< 最新の AI 連携環境の診断結果。
    std::string m_inspectedEngineRoot; ///< m_status を取得したときに調べた Editor の SDK またはリポジトリのルート。
    std::string m_message; ///< 直近の AI 連携設定操作の結果を表示する文言。
    int m_codexPermission = 0; ///< Codex に書き出す権限の添字。初期値は read。
    int m_claudeCodePermission = 0; ///< Claude Code の登録コマンドに含める権限の添字。
    int m_desktopPermission = 0; ///< Claude Desktop に登録する権限の添字。
    bool m_hasDiagnostics = false; ///< 現在表示できる AI 連携の診断結果を取得済みか。
    bool m_messageIsError = false; ///< m_message をエラーとして表示するか。
};

} // namespace fbzz::editor
