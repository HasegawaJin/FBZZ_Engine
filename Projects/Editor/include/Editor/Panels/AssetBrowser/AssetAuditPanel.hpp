/// @file    AssetAuditPanel.hpp
/// @brief   使っていない素材・重複・大きいテクスチャ・LOD の無いモデルを一覧にするパネル。
/// @author  Hasegawa Jin
/// @date    2026-12-23
///
/// @note Tools > "Asset Audit..." から開く。View > Panels には表示しない。
/// @see Docs/design/asset-audit.md
#pragma once
#include <Editor/Panels/IPanel.hpp>
#include <memory>

namespace fbzz::editor::assetaudit {
class AssetAuditSession;
struct AuditReport;
}

namespace fbzz::editor {

/// @brief アセット検査の画面。調べて見せるだけで、ファイルは書き換えない。
class AssetAuditPanel final : public IPanel {
public:
    AssetAuditPanel();
    ~AssetAuditPanel() override;

    const char* GetWindowName() const override { return "Asset Audit"; }
    const char* GetViewMenuName() const override { return "Asset Audit"; }
    bool ShowInViewMenu() const override { return false; }
    bool GetDefaultVisibility() const override { return false; }
    void OnRegisterOperators(OperatorRegistry& registry) override;
    void OnUpdate(EditorContext& ctx, float dt) override;

protected:
    void OnRenderContent(EditorContext& ctx) override;

private:
    /// @brief 検査の開始・中止と、進み具合か結果の見出しを描く。
    void DrawHeader(const EditorContext& ctx);
    void DrawUnused(EditorContext& ctx, const assetaudit::AuditReport& report);
    void DrawDuplicates(EditorContext& ctx, const assetaudit::AuditReport& report);
    void DrawTextures(EditorContext& ctx, const assetaudit::AuditReport& report);
    void DrawModels(EditorContext& ctx, const assetaudit::AuditReport& report);

    std::shared_ptr<assetaudit::AssetAuditSession> m_session; ///< 走っている検査と最後の結果。操作とも共有する。
    int m_textureLimitMiB = 0; ///< これ以上の GPU メモリを使うテクスチャだけを出す [MiB]。
    int m_triangleLimit = 0; ///< これ以上の三角形を持つモデルだけを出す。
};

} // namespace fbzz::editor
