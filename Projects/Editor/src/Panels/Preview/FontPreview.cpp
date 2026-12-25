/// @file    FontPreview.cpp
/// @brief   TTF/TTC/OTF の字形を独立した画像へラスタライズする。
/// @author  Hasegawa Jin
/// @date    2026-09-25
#include <Editor/Panels/Preview/FontPreview.hpp>

#include <Editor/EditorContext.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

/// @note プレビューの実装は Editor 内へ閉じ、Graphics DLL の第三者ライブラリシンボルへ依存しない。
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <system_error>

namespace fbzz::editor {
namespace {

constexpr double FILE_CHECK_INTERVAL = 0.5;

bool HasGlyph(const stbtt_fontinfo& font, char32_t codepoint)
{
    return stbtt_FindGlyphIndex(&font, static_cast<int>(codepoint)) != 0;
}

/// @brief フォントに存在しない字形は代替フォントで埋めず、見本から除く。
/// @see https://github.com/nothings/stb/blob/master/stb_truetype.h stb_truetype glyph metrics and bitmap API
bool DrawLine(const stbtt_fontinfo& font, std::u32string_view sample,
              float emPixels, int baseline, FontPreviewImage& image)
{
    const float scale = stbtt_ScaleForMappingEmToPixels(&font, emPixels);
    float lineWidth = 0.0f;
    char32_t previous = 0;
    for (const char32_t codepoint : sample) {
        if (codepoint != U' ' && !HasGlyph(font, codepoint)) {
            continue;
        }
        if (previous != 0)
            lineWidth += static_cast<float>(stbtt_GetCodepointKernAdvance(
                &font, static_cast<int>(previous), static_cast<int>(codepoint))) * scale;
        int advance = 0;
        int bearing = 0;
        stbtt_GetCodepointHMetrics(&font, static_cast<int>(codepoint), &advance, &bearing);
        lineWidth += static_cast<float>(advance) * scale;
        previous = codepoint;
    }

    float penX = (static_cast<float>(image.width) - lineWidth) * 0.5f;
    previous = 0;
    bool painted = false;
    for (const char32_t codepoint : sample) {
        if (codepoint != U' ' && !HasGlyph(font, codepoint)) {
            continue;
        }
        if (previous != 0)
            penX += static_cast<float>(stbtt_GetCodepointKernAdvance(
                &font, static_cast<int>(previous), static_cast<int>(codepoint))) * scale;

        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetCodepointBitmapBox(&font, static_cast<int>(codepoint),
                                    scale, scale, &x0, &y0, &x1, &y1);
        const int glyphWidth = x1 - x0;
        const int glyphHeight = y1 - y0;
        if (glyphWidth > 0 && glyphHeight > 0) {
            std::vector<unsigned char> bitmap(
                static_cast<std::size_t>(glyphWidth) * glyphHeight);
            stbtt_MakeCodepointBitmap(&font, bitmap.data(), glyphWidth, glyphHeight,
                                      glyphWidth, scale, scale, static_cast<int>(codepoint));
            const int glyphX = static_cast<int>(std::floor(penX)) + x0;
            const int glyphY = baseline + y0;
            for (int y = 0; y < glyphHeight; ++y) {
                const int targetY = glyphY + y;
                if (targetY < 0 || targetY >= static_cast<int>(image.height)) {
                    continue;
                }
                for (int x = 0; x < glyphWidth; ++x) {
                    const int targetX = glyphX + x;
                    if (targetX < 0 || targetX >= static_cast<int>(image.width)) {
                        continue;
                    }
                    const unsigned int coverage = bitmap[static_cast<std::size_t>(y) * glyphWidth + x];
                    if (coverage == 0) {
                        continue;
                    }
                    std::uint8_t* pixel = image.rgba.data() +
                        (static_cast<std::size_t>(targetY) * image.width + targetX) * 4u;
                    constexpr unsigned int foreground[] = { 235u, 240u, 248u };
                    for (int channel = 0; channel < 3; ++channel)
                        pixel[channel] = static_cast<std::uint8_t>(
                            (foreground[channel] * coverage + pixel[channel] * (255u - coverage) + 127u) / 255u);
                    painted = true;
                }
            }
        }

        int advance = 0;
        int bearing = 0;
        stbtt_GetCodepointHMetrics(&font, static_cast<int>(codepoint), &advance, &bearing);
        penX += static_cast<float>(advance) * scale;
        previous = codepoint;
    }
    return painted;
}

} // namespace

bool RasterizeFontPreview(std::string_view path, bool large, FontPreviewImage& out)
{
    out = {};
    std::vector<std::uint8_t> fontBytes;
    if (!util::file_io::ReadBinary(util::path_util::FromUtf8(std::string(path)), fontBytes)
        || fontBytes.empty()) {
        return false;
    }

    stbtt_fontinfo font{};
    // TTC は複数書体を含むため、実行時の DynamicFontSource と同じく先頭を見本にする。
    const int offset = stbtt_GetFontOffsetForIndex(fontBytes.data(), 0);
    if (offset < 0 || !stbtt_InitFont(&font, fontBytes.data(), offset)) {
        return false;
    }

    out.width = large ? 512u : 128u;
    out.height = large ? 192u : 128u;
    out.rgba.resize(static_cast<std::size_t>(out.width) * out.height * 4u);
    for (std::size_t pixel = 0; pixel < out.rgba.size(); pixel += 4) {
        out.rgba[pixel] = 30;
        out.rgba[pixel + 1] = 35;
        out.rgba[pixel + 2] = 44;
        out.rgba[pixel + 3] = 255;
    }

    const bool latin = HasGlyph(font, U'A');
    const bool japanese = HasGlyph(font, U'あ');
    bool painted = false;
    if (!large) {
        if (latin && japanese) {
            painted = DrawLine(font, U"Aあ", 62.0f, 89, out);
        } else if (latin) {
            painted = DrawLine(font, U"Aa", 76.0f, 91, out);
        } else if (japanese) {
            painted = DrawLine(font, U"あ", 78.0f, 92, out);
        }
    } else {
        if (latin) {
            painted = DrawLine(font, U"Aa Bb Cc 0123456789", 50.0f, 79, out);
            if (!japanese) {
                painted |= DrawLine(font, U"The quick brown fox", 37.0f, 153, out);
            }
        }
        if (japanese) {
            painted |= DrawLine(font, U"あいうえお 漢字", 49.0f, 155, out);
        }
    }
    if (!painted) {
        out = {};
    }
    return painted;
}

FontPreviewView::~FontPreviewView()
{
    // 先に登録を外す (Manager が残っていれば ReleaseResources がテクスチャを返す)。
    m_binding.Unbind();
}

void FontPreviewView::CreateResources(renderer::ResourceManager&)
{
    // 見本は Draw が使う時に作る。
}

void FontPreviewView::ReleaseResources(renderer::ResourceManager& resources)
{
    if (m_texture.IsValid()) {
        resources.Release(m_texture);
    }
    m_texture = {};
    m_attempted = false;
}

void FontPreviewView::ReleaseTexture()
{
    if (auto* resources = renderer::ResourceLifetime::FindOwner(m_texture.owner)) {
        resources->Release(m_texture);
    }
    m_texture = {};
}

void FontPreviewView::Release()
{
    ReleaseTexture();
    m_path.clear();
    m_writeTime = 0;
    m_nextFileCheck = 0.0;
    m_checkedFile = false;
    m_fileExists = false;
    m_attempted = false;
}

void FontPreviewView::Draw(EditorContext& ctx, std::string_view path, float previewHeight)
{
    if (!ctx.resources || !ctx.imguiRenderer) {
        ImGui::TextDisabled("%s", LOCT("Font preview is unavailable."));
        return;
    }

    if (path != m_path) {
        Release();
        m_path = path;
    }
    if (!m_binding.IsBoundTo(ctx.resources->GetInstanceId())) {
        // 別の Manager へ移った。前の Manager のテクスチャを返してから作り直す。
        ReleaseTexture();
        m_attempted = false;
        m_binding.Bind(*ctx.resources, *this);
    }

    const double now = ImGui::GetTime();
    if (now >= m_nextFileCheck) {
        std::error_code error;
        const auto writeTime = std::filesystem::last_write_time(
            util::path_util::FromUtf8(m_path), error);
        const bool exists = !error;
        const std::int64_t revision = exists
            ? static_cast<std::int64_t>(writeTime.time_since_epoch().count()) : 0;
        if (!m_checkedFile || revision != m_writeTime || exists != m_fileExists) {
            ReleaseTexture();
            m_writeTime = revision;
            m_fileExists = exists;
            m_attempted = false;
        }
        m_checkedFile = true;
        m_nextFileCheck = now + FILE_CHECK_INTERVAL;
    }

    if (!m_fileExists) {
        ImGui::TextDisabled("%s", LOCT("Font file not found."));
        return;
    }
    if (!m_attempted) {
        m_attempted = true;
        FontPreviewImage image;
        if (RasterizeFontPreview(m_path, true, image)) {
            m_texture = ctx.resources->Textures().Create(image.rgba.data(), image.width, image.height);
        }
    }
    if (!m_texture.IsValid() || !ctx.resources->Get(m_texture)) {
        ImGui::TextDisabled("%s", LOCT("Could not render this font."));
        return;
    }
    void* rawId = ctx.imguiRenderer->GetImTextureID(m_texture, *ctx.resources);
    if (!rawId) {
        ImGui::TextDisabled("%s", LOCT("Font GPU view is unavailable."));
        return;
    }

    const float width = (std::max)(1.0f,
        (std::min)(ImGui::GetContentRegionAvail().x, previewHeight * (512.0f / 192.0f)));
    ImGui::Image(widgets::ToImTextureID(rawId), { width, width * (192.0f / 512.0f) });
    ImGui::TextDisabled("%s", LOCT("Glyphs absent from this font are omitted."));
}

} // namespace fbzz::editor
