/// @file    FontPreview.hpp
/// @brief   フォントファイルの字形プレビューを描画する。
/// @author  Hasegawa Jin
/// @date    2026-09-25
#pragma once

#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/ResourceOwnerBinding.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::editor {

struct EditorContext;

struct FontPreviewImage {
    std::uint32_t width = 0; ///< プレビュー画像の幅 [px]。
    std::uint32_t height = 0; ///< プレビュー画像の高さ [px]。
    std::vector<std::uint8_t> rgba; ///< プレビュー画像の RGBA 8 ビット画素を行優先で保持する。
};

/// @brief フォント自身が持つ字形だけで見本画像を作る。
/// @return 読めないフォント、または見本に使える字形が無ければ false。
/// @note large は Inspector 用、false は AssetBrowser 用の解像度を選ぶ。
[[nodiscard]] bool RasterizeFontPreview(std::string_view path, bool large, FontPreviewImage& out);

/// @note 見本のテクスチャを持つので、ビュー自身が ResourceManager の持ち主になる (Draw で登録)。
/// @note 登録中にアドレスが変わらないよう、コピー・移動は禁止する。
class FontPreviewView : private renderer::IGpuResourceOwner {
public:
    FontPreviewView() = default;
    ~FontPreviewView();
    FontPreviewView(const FontPreviewView&) = delete;
    FontPreviewView& operator=(const FontPreviewView&) = delete;

    /// @brief Inspector 内に見本画像を表示する。
    void Draw(EditorContext& ctx, std::string_view path, float previewHeight);
    /// @brief このプレビューが所有する GPU テクスチャを解放する。
    void Release();

private:
    void CreateResources(renderer::ResourceManager& resources) override;
    void ReleaseResources(renderer::ResourceManager& resources) override;
    void ReleaseTexture();

    renderer::ResourceOwnerBinding m_binding; ///< 持ち主としての登録先 Manager との結び付き。

    std::string m_path; ///< 現在ラスタライズしているフォントのパス。
    renderer::ResourceHandle<renderer::TextureTag> m_texture; ///< ラスタライズした見本を表示する GPU テクスチャのハンドル。
    std::int64_t m_writeTime = 0; ///< 見本を更新したときのフォントファイルの更新時刻。
    double m_nextFileCheck = 0.0; ///< フォントの更新時刻を次に確かめる ImGui の時刻 [s]。
    bool m_checkedFile = false; ///< 現在のパスのファイル情報を確認したか。
    bool m_fileExists = false; ///< 前回の確認でフォントファイルを見つけたか。
    bool m_attempted = false; ///< 現在のファイル版に対して見本の作成を試したか。
};

} // namespace fbzz::editor
