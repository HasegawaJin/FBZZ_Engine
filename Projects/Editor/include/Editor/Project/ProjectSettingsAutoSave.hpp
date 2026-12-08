/// @file    ProjectSettingsAutoSave.hpp
/// @brief   ProjectSettings.toml の自動保存。変化が止まってから一定時間後に書き出す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <string>

namespace fbzz::editor {

struct EditorContext;

/// @brief ProjectSettings の変化を TOML の比較で検出し、値が動かなくなってから書き出す。
/// @note 変化の検出は ToToml() の比較なので、Debug メニューや AI 経由の変更も同じ経路で拾える。EditorApp が所有し、EditorContext は呼び出しのたびに受け取る。
class ProjectSettingsAutoSave {
public:
    /// @brief 値が動かなくなってから書き出すまでの待ち [s]。スライダーを引いている間に何度も書かない。
    static constexpr float SAVE_DELAY_SEC = 1.0f;
    /// @brief ToToml() の比較間隔 [s]。直列化は数百行なので毎フレームは回さない。
    static constexpr float POLL_INTERVAL_SEC = 0.25f;

    /// @brief 保存先を決める。空のままなら保存も自動保存も何もしない。
    /// @param[in] path ProjectSettings.toml の保存先。
    void SetPath(const std::string& path) { m_path = path; }
    /// @return 現在の保存先。未設定なら空。
    [[nodiscard]] const std::string& Path() const { return m_path; }
    /// @brief 今の値を「保存済み」の基準にし、表示状態を Saved へ戻す。
    /// @note ファイルの本文ではなく今の値を基準にする。そうしないと、開いただけで表記揺れや個人設定の上書きが未保存扱いになり、すぐ書き直してしまう。
    /// @param[in,out] ctx projectSettingsSaveState と projectSettingsSavedClock を更新する。
    void CaptureBaseline(EditorContext& ctx);
    /// @brief 今すぐ書き、保存済みの内容と表示状態を更新する。
    /// @param[in,out] ctx projectSettings を直列化し、保存状態の表示を更新する。
    /// @return 書けたら true。保存先が未設定または書き込みに失敗したら false。
    bool SaveNow(EditorContext& ctx);
    /// @brief 保存要求の消費と、変化が止まってからの自動保存を進める。毎フレーム呼ぶ。
    /// @param[in,out] ctx request::SaveProjectSettings を消費し、保存状態の表示を更新する。
    /// @param[in] dt 前フレームからの経過時間 [s]。
    /// @param[in] anyItemActive ドラッグや文字入力でウィジェットを掴んでいる最中か。掴んでいる間は書かず、離してから待ちを数える。
    void Tick(EditorContext& ctx, float dt, bool anyItemActive);

private:
    std::string m_path; ///< 現在のプロジェクト設定の保存先。
    std::string m_savedToml; ///< 最後にディスクと一致していた ProjectSettings の TOML。
    std::string m_lastToml; ///< 前回ポーリング時の TOML。値が動き続けている間は保存を待つ。
    std::string m_failedToml; ///< 書き出しに失敗した TOML。同じ内容のままなら自動では再試行しない。
    float       m_pollTimer = 0.0f; ///< プロジェクト設定を次に確認するまでの周期管理 [s]。
    float       m_idleTime = 0.0f; ///< プロジェクト設定の変更が止まってからの経過時間 [s]。
};

} // namespace fbzz::editor
