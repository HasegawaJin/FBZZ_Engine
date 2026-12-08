/// @file    TerrainPaintLibrary.hpp
/// @brief   TerrainTool の素材 Browser、3D サムネイルと作成・設定画面。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#pragma once
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace fbzz::editor {
struct EditorContext;

/// @note GPU 資源より先に破棄する。選択は Hierarchy / Asset Browser の選択から独立する。
class TerrainPaintLibrary {
public:
    /// @brief 内部状態を空で作る。
    TerrainPaintLibrary();
    /// @brief 保持している GPU 資源を解放する。
    ~TerrainPaintLibrary();
    /// @brief Paint アセットの新規作成フォームを開く。
    /// @param[in] directory 作成先のフォルダー。ファイル名は「New Paint.terrainpaint」になる。
    void OpenCreate(const std::string& directory);
    /// @brief Paint アセットの一覧とフォームを描く。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] selected 現在選択している素材の参照。
    /// @param[out] next 描画後の選択。最初に selected を写し、新規作成したアセットを末尾へ足す。
    /// @return 作成により next が変わったら true。
    [[nodiscard]] bool Draw(EditorContext& context, std::span<const std::string> selected, std::vector<std::string>& next);
    /// @brief 1 つの Paint アセットの設定とプレビューを描く。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] path 対象の Paint アセットのパス。
    void DrawInspector(EditorContext& context, const std::string& path);
    /// @brief Paint アセットの 3D サムネイルを返す。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] reference Paint アセットの参照。
    /// @return ImGui のテクスチャ ID。Paint アセットでない、読み込めないときは nullptr。
    [[nodiscard]] void* Thumbnail(EditorContext& context, const std::string& reference);
    [[nodiscard]] void* MixThumbnail(EditorContext& context, const std::string& key,
        std::span<const std::string> sources, std::span<const float> weights);
    /// @brief 地面マテリアルの代表テクスチャのサムネイルを返す。
    /// @param[in,out] context エディターコンテキスト。
    /// @param[in] reference マテリアルの参照。
    /// @return ImGui のテクスチャ ID。読み込めないときは nullptr。
    [[nodiscard]] void* GroundThumbnail(EditorContext& context, const std::string& reference);
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl; ///< 実装を隠す内部状態。
};

/// @brief Paint アセットのインスペクターを描く。
/// @param[in,out] context エディターコンテキスト。
/// @param[in] path 対象の Paint アセットのパス。
void DrawTerrainPaintAssetInspector(EditorContext& context, const std::string& path);
/// @brief 配置メッシュアセットのインスペクターを描く。
/// @param[in,out] context エディターコンテキスト。
/// @param[in] path 対象のアセットのパス。
void DrawMeshInstancesAssetInspector(EditorContext& context, const std::string& path);
} // namespace fbzz::editor
