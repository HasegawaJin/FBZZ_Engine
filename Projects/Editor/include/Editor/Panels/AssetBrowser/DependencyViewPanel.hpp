/// @file    DependencyViewPanel.hpp
/// @brief   選択アセットへの参照元一覧パネル（#11 依存関係ビュー）。
/// @author  Hasegawa Jin
/// @date    2026-06-16
#pragma once
#include <Editor/Panels/IPanel.hpp>
#include <memory>
#include <string>

namespace fbzz::editor::assetrefs {
class Scan;
}

namespace fbzz::editor {

/// @brief 選択しているアセットを指す、保存済みのアセットとスクリプトを並べる。
/// @note 探し方は、アセットブラウザーの「参照を探す」と同じ assetrefs::Scan。根拠の項目名や行は、そちらで見る。
class DependencyViewPanel final : public IPanel {
public:
    DependencyViewPanel();
    ~DependencyViewPanel() override;

    const char* GetWindowName()        const override { return "Dependency View"; }
    const char* GetViewMenuName()      const override { return "Dependency View"; }
    bool        GetDefaultVisibility() const override { return false; }

protected:
    void OnRenderContent(EditorContext& ctx) override;

private:
    /// @brief 今選択しているアセットの参照元を、最初から探し直す。
    void RequestScan(const EditorContext& ctx);

    std::string m_scannedPath; ///< 参照元を探しているアセットのパス。選択していなければ空。
    std::string m_scannedGuid; ///< 参照元を探しているアセットの GUID。まだ無ければ空。
    std::string m_projectRoot; ///< 探しているプロジェクトのルート。
    std::unique_ptr<assetrefs::Scan> m_scan; ///< 参照元の走査。表示している間だけ進める。
};

} // namespace fbzz::editor
