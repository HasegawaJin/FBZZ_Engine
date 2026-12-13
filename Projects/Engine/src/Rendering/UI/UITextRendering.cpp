/// @file    UITextRendering.cpp
/// @brief   テキストの表示設定、ページ別のグリフ頂点と描画バッチ。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "UIRendering.hpp"

#include "../../Scene/Systems/UI/UIRuntimeGeometry.hpp"
#include "../../Scene/Systems/UI/UITextLayout.hpp"

#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>

namespace fbzz::scene::ui_render_detail {

namespace {
using namespace ui_runtime_detail;

/// @note バッファ容量を超えるページは三角形境界で分割する。
constexpr uint32_t TEXT_VERTEX_CAPACITY = 4096;

void SubmitTextPages(const CanvasDrawContext& draw, const UIText& text, const renderer::FontAtlas& atlas);

using PageVertices = std::vector<std::vector<UIVertex2D>>;

/// @brief 1 つのテキストを描く間、行をまたいで変わらない値と積み先。
struct TextRun {
    const CanvasDrawContext& draw;              ///< 描画先 (クリップ面を読む)。
    const UIText& text;                         ///< 描くテキスト。
    const renderer::FontAtlas& atlas;           ///< グリフと字詰めの引き先。
    PageVertices& pageVertices;                 ///< ページごとの頂点の積み先。
    UIRect textRect;                            ///< テキストの矩形 (左上が基準)。
    math::Vector2 textSize;                     ///< テキストの箱の大きさ。
    float fontSize;                             ///< 有効なフォントサイズ。
    float baseScale;                            ///< フォントサイズをアトラスの行高へ合わせる倍率。
    const renderer::FontGlyph* ellipsisGlyph;   ///< 省略記号のグリフ。アトラスに無ければ null。
    float ellipsisAdvance;                      ///< 省略記号の送り幅。行末の打ち切り判定に使う。
    int visibleLimit;                           ///< 描く文字数の上限。-1 は無制限。
};

/// @brief 行をまたいで続く描画の進み具合。
struct TextProgress {
    UIRichTextState style{};                    ///< 見た目の状態。行ごとに作り直すと </color> が行頭で切れるため、行をまたいで持つ。
    int drawnCharacters = 0;                    ///< ここまでに描いた文字数。
    float penY = 0.0f;                          ///< 現在の行の上端。
};

/// @brief グリフの四角形 (描画先の座標)。
struct GlyphBox {
    float left;
    float top;
    float right;
    float bottom;
    float shear;                                ///< 疑似イタリックで上端をずらす量。
};

/// @brief グリフ 1 つを四角形として積む。マスクのクリップもここで通す。
/// @note ドロー単位で切ると「はみ出した 1 文字のために行ごと消える」になる。
/// @note 枠のところで文字が半分だけ見えるのが正しい。
void EmitGlyph(const TextRun& run, const renderer::FontGlyph& glyph, const GlyphBox& box, const math::Vector4& color)
{
    const std::size_t pageIndex =
        (glyph.page >= 0 && static_cast<std::size_t>(glyph.page) < run.pageVertices.size())
            ? static_cast<std::size_t>(glyph.page) : 0;
    std::vector<UIVertex2D>& vertices = run.pageVertices[pageIndex];

    // 疑似イタリックは下端を固定して上端をずらす。字が浮かないよう軸は足元。
    const ClipVertex quad[4] = {
        { { box.left + box.shear,  box.top    }, { glyph.u0, glyph.v0 }, color },
        { { box.left,              box.bottom }, { glyph.u0, glyph.v1 }, color },
        { { box.right,             box.bottom }, { glyph.u1, glyph.v1 }, color },
        { { box.right + box.shear, box.top    }, { glyph.u1, glyph.v0 }, color },
    };
    ClipVertex clippedGlyph[MAX_CLIP_POLYGON_VERTICES];
    const int clippedVertexCount = ClipPolygonToPlanes(run.draw.context.clipPlanes, quad, 4,
        clippedGlyph, MAX_CLIP_POLYGON_VERTICES);
    if (clippedVertexCount < 3) {
        return;
    }
    for (int triangleIndex = 1; triangleIndex + 1 < clippedVertexCount; ++triangleIndex) {
        const auto& first = clippedGlyph[0];
        const auto& second = clippedGlyph[triangleIndex];
        const auto& third = clippedGlyph[triangleIndex + 1];
        vertices.push_back({ first.position, first.uv, first.color });
        vertices.push_back({ second.position, second.uv, second.color });
        vertices.push_back({ third.position, third.uv, third.color });
    }
}

/// @brief align は「確保した矩形の中で行をどちらへ寄せるか」だけを決める。
/// @note position の意味まで変えると、中央揃えにした瞬間に文字が左へ半分ずれる。
float LineStartX(const TextRun& run, float lineWidth)
{
    if (run.text.align == TextAlign::Center) {
        return run.textRect.position.x + (run.textSize.x - lineWidth) * 0.5f;
    }
    if (run.text.align == TextAlign::Right) {
        return run.textRect.position.x + (run.textSize.x - lineWidth);
    }
    return run.textRect.position.x;
}

/// @brief ページごとの頂点の積み先を空にして返す。ページが 1 枚も無ければ null。
/// @note BMFont のマルチページアトラスではグリフごとに参照テクスチャが変わるので、
/// @note まとめてから分ければ切り替えが最小回数で済む。
PageVertices* PrepareTextPages(UISystemContext& context, const renderer::FontAtlas& atlas, const UIText& text)
{
    PageVertices& pageVertices = context.textPageScratch;
    if (pageVertices.size() < atlas.GetPageCount()) {
        pageVertices.resize(atlas.GetPageCount());
    }
    if (pageVertices.empty()) {
        return nullptr;
    }
    const std::size_t pageCount = atlas.GetPageCount();
    for (std::size_t pageIndex = 0; pageIndex < pageCount; ++pageIndex) {
        pageVertices[pageIndex].clear();
    }
    pageVertices[0].reserve(text.text.size() * 6);
    return &pageVertices;
}

/// @brief 画像を持つグリフ (空白文字のように画像を持たないものは送りだけ進めるので何もしない) を、太字なら 2 回重ねて積む。
void EmitVisibleGlyph(const TextRun& run, const UITextLine& line, const renderer::FontGlyph& glyph,
    float penX, float glyphScale, const TextProgress& progress)
{
    if (glyph.width <= 0.0f || glyph.height <= 0.0f) {
        return;
    }
    const UIRichTextState& style = progress.style;
    // 行の下端を揃える。`<size>` で大きい字が混ざっても足元が動かない。
    const float baselineShift = (line.height - run.fontSize * style.scale);
    const float glyphLeft = penX + glyph.xOffset * glyphScale;
    const float glyphTop = progress.penY + baselineShift + glyph.yOffset * glyphScale;
    const float glyphRight = glyphLeft + glyph.width * glyphScale;
    const float glyphBottom = glyphTop + glyph.height * glyphScale;
    const float shear = style.italic ? (glyphBottom - glyphTop) * kFauxItalicShear : 0.0f;

    EmitGlyph(run, glyph, { glyphLeft, glyphTop, glyphRight, glyphBottom, shear }, style.color);
    if (style.bold) {
        const float boldOffset = run.fontSize * style.scale * kFauxBoldOffset;
        EmitGlyph(run, glyph, { glyphLeft + boldOffset, glyphTop, glyphRight + boldOffset, glyphBottom, shear },
            style.color);
    }
}

/// @brief 打ち切った行の末尾へ省略記号を積む。
void EmitEllipsis(const TextRun& run, const UITextLine& line, float penX, const TextProgress& progress)
{
    const renderer::FontGlyph* glyph = run.ellipsisGlyph;
    if (!glyph || glyph->width <= 0.0f || glyph->height <= 0.0f) {
        return;
    }
    const float baselineShift = line.height - run.fontSize;
    const float glyphLeft = penX + glyph->xOffset * run.baseScale;
    const float glyphTop = progress.penY + baselineShift + glyph->yOffset * run.baseScale;
    EmitGlyph(run, *glyph, { glyphLeft, glyphTop, glyphLeft + glyph->width * run.baseScale,
        glyphTop + glyph->height * run.baseScale, 0.0f }, progress.style.color);
}

/// @brief 1 行ぶんのグリフを積む。文字数の上限や省略で打ち切ることがある。
void EmitTextLine(const TextRun& run, const UITextLine& line, TextProgress& progress)
{
    const UIText& text = run.text;
    float penX = LineStartX(run, line.width);
    // 省略する行は、記号ぶんの幅を残したところで打ち切る。
    // 基準は箱の右端であって、行の開始位置ではない。
    const float lineLimitX = run.textRect.position.x + run.textSize.x - run.ellipsisAdvance;

    char32_t previousCodePoint = 0;
    std::size_t cursor = line.begin;
    bool truncatedHere = false;

    while (cursor < line.end) {
        std::size_t characterStart = cursor;
        const char32_t codePoint =
            NextRichGlyph(text.text, cursor, text.richText, run.fontSize, progress.style, characterStart);
        if (codePoint == 0 || codePoint == U'\n') {
            break;
        }
        // 行末がタグで終わっていると、走査はタグを食べたあと次の行の 1 文字目まで
        // 読み進んでしまう。見た目の変化は残したまま、字だけをここで止める。
        if (characterStart >= line.end) {
            break;
        }
        if (run.visibleLimit >= 0 && progress.drawnCharacters >= run.visibleLimit) {
            truncatedHere = true;
            break;
        }

        const float glyphScale = run.baseScale * progress.style.scale;
        if (previousCodePoint != 0) {
            penX += run.atlas.GetKerning(previousCodePoint, codePoint) * glyphScale;
        }
        previousCodePoint = codePoint;

        const renderer::FontGlyph* glyph = run.atlas.GetGlyph(codePoint);
        if (!glyph) {
            penX += run.atlas.GetFallbackAdvance() * glyphScale + text.letterSpacing;
            ++progress.drawnCharacters;
            continue;
        }
        if (line.ellipsis && penX + glyph->advance * glyphScale > lineLimitX) {
            truncatedHere = true;
            break;
        }

        EmitVisibleGlyph(run, line, *glyph, penX, glyphScale, progress);
        penX += glyph->advance * glyphScale + text.letterSpacing;
        ++progress.drawnCharacters;
    }

    if (line.ellipsis && truncatedHere) {
        EmitEllipsis(run, line, penX, progress);
    }
}

void SubmitTextWithAtlas(const CanvasDrawContext& draw,
                         const UIText& text,
                         math::Vector2 position,
                         const math::Vector2& parentSize)
{
    const float fontSize = EffectiveFontSize(text);
    renderer::FontAtlas& atlas =
        GetOrLoadFontAtlas(text.fontPath, ResolveTextRasterPixelHeight(fontSize, draw.context),
                           draw.context, draw.resources);
    if (!atlas.IsValid() || atlas.GetLineHeight() <= 0.0f) {
        return;
    }

    // 描画経路からも焼いておく。UITextSizeSystem を通らないテキストでもグリフが要る。
    // 登録済みなら UTF-8 走査だけで戻る。
    atlas.PrepareText(text.text, draw.resources);

    const float baseScale = fontSize / atlas.GetLineHeight();

    // 整列と改行位置の決定に行分割が要るので常に事前計算する。
    // Left だけ別扱いにすると UTF-8 走査が 2 通りになり、そちらの方がズレの温床になる。
    std::vector<UITextLine>& lines = draw.context.textLineScratch;
    LayoutTextLines(text, atlas, fontSize, lines);
    ApplyTextOverflow(text, lines);
    if (lines.empty()) {
        return;
    }

    // 実測サイズは UITextSizeSystem が同じフレームの描画前に確定させている。
    // 測るのは ComputeTextLogicalSize だけ。2 箇所で出すと描画位置と当たり判定がずれる。
    const math::Vector2 textSize = (text.resolvedSize.x > 0.0f || text.resolvedSize.y > 0.0f)
        ? text.resolvedSize
        : math::Vector2{ 0.0f, lines.front().height };

    // 矩形の左上。ここから先は画像とまったく同じ規則で置かれる。
    const UIRect textRect = ResolveUIRect(parentSize, position, textSize, text.anchoring);

    // 縦揃え。箱に余りがあるときだけ意味を持つ (余りが無ければ 0 になる)。
    const float contentHeight = TotalTextHeight(lines, text.lineSpacing);
    const float verticalSpace = (std::max)(0.0f, textSize.y - contentHeight);
    const float originY = textRect.position.y
        + (text.verticalAlign == TextVerticalAlign::Middle ? verticalSpace * 0.5f
         : text.verticalAlign == TextVerticalAlign::Bottom ? verticalSpace : 0.0f);

    PageVertices* pageVertices = PrepareTextPages(draw.context, atlas, text);
    if (!pageVertices) {
        return;
    }

    // 省略記号の送り幅。行末をどこで打ち切るかの判定に要る。
    const renderer::FontGlyph* ellipsisGlyph = atlas.GetGlyph(U'…');
    const float ellipsisAdvance = ellipsisGlyph
        ? ellipsisGlyph->advance * baseScale + text.letterSpacing : 0.0f;

    // 描く文字数の上限。-1 は無制限。計測は全文で行う ─ 1 文字ずつ出す間に箱が
    // 伸び縮みすると周りのレイアウトが毎フレーム動く。
    const TextRun run{ draw, text, atlas, *pageVertices, textRect, textSize, fontSize, baseScale,
        ellipsisGlyph, ellipsisAdvance, text.visibleCharacters };
    TextProgress progress;
    progress.penY = originY;
    for (const UITextLine& line : lines) {
        EmitTextLine(run, line, progress);
        progress.penY += line.height * text.lineSpacing;
        if (run.visibleLimit >= 0 && progress.drawnCharacters >= run.visibleLimit) {
            break;
        }
    }
    SubmitTextPages(draw, text, atlas);
}

void SubmitTextPages(const CanvasDrawContext& draw, const UIText& text, const renderer::FontAtlas& atlas)
{
    // 定数バッファは全ページ・全チャンク共通なので 1 回だけ更新する。
    UIConstantsCB constants{};
    constants.ortho  = draw.canvasToClip;
    constants.color  = text.color;
    constants.uvRect = { 0.0f, 0.0f, 1.0f, 1.0f };
    // テキストは 1 ドローに複数グリフを詰めるため、矩形が 1 つに定まらない。
    // 図形を描くための寸法は無い、という意味でゼロを渡す。
    constants.rect   = { 0.0f, 0.0f, 0.0f, 0.0f };
    draw.resources.Update(draw.context.constants, &constants, sizeof(constants));

    renderer::DrawCall drawCall;
    // UIText.hlsl の .r チャンネルを coverage として使い、alpha チャンネル依存を排除する。
    drawCall.shader             = draw.context.textShader;
    drawCall.pipelineState      = draw.pipelineState;
    drawCall.constantBuffers[renderer::cb::UI] = draw.context.constants;
    drawCall.layer              = draw.layer;
    drawCall.topology           = renderer::PrimitiveTopology::TRIANGLE_LIST;

    // 未設定 (大多数) なら nullptr が返り、以降は組み込みのテキスト描画になる。
    if (const UIMaterialBinding* material =
            ResolveUIMaterial(draw.context, draw.resources, text.materialPath);
        material && material->valid) {
        BindUIMaterial(draw, *material, drawCall, 1);
    }

    const auto& pageVertices = draw.context.textPageScratch;
    for (std::size_t pageIndex = 0; pageIndex < pageVertices.size(); ++pageIndex) {
        const std::vector<UIVertex2D>& vertices = pageVertices[pageIndex];
        if (vertices.empty()) {
            continue;
        }

        drawCall.textures[renderer::srv::ALBEDO] = atlas.GetTexture(static_cast<int>(pageIndex));
        if (!drawCall.textures[renderer::srv::ALBEDO].IsValid()) {
            continue;
        }

        // TEXT_VERTEX_CAPACITY を超えるテキストはチャンク分割して複数ドローで描く。
        // 3 の倍数へ丸めるのは、4096 が 3 で割り切れず、そのまま切ると境目に
        // 三角形 1 枚に足りない頂点が残って画面を横切る破片になるため。
        // クリップで 1 文字あたりの頂点数が一定でなくなった今は短い文章でも当たりうる。
        constexpr uint32_t TEXT_CHUNK_VERTEX_COUNT = (TEXT_VERTEX_CAPACITY / 3) * 3;
        uint32_t vertexOffset = 0;
        const uint32_t totalVertices = static_cast<uint32_t>(vertices.size());
        while (vertexOffset < totalVertices) {
            const uint32_t chunkVertexCount = (std::min)(totalVertices - vertexOffset, TEXT_CHUNK_VERTEX_COUNT);
            // チャンクごとに別実体を借りる。1 本を上書きすると、記録型バックエンドでは
            // 全チャンクが最後のグリフ群になる。
            // HUD の短い文字列には画像と同じ容量を使い、長文は実際の頂点数を満たす列から借りる。
            const auto capacity = (std::max)(SMALL_UI_VERTEX_CAPACITY, chunkVertexCount);
            const auto vertexBuffer = draw.context.vertexPool.Acquire(
                draw.resources, capacity, static_cast<uint32_t>(sizeof(UIVertex2D)));
            if (!vertexBuffer.IsValid()) {
                break;
            }
            draw.resources.Update(vertexBuffer, vertices.data() + vertexOffset, chunkVertexCount * sizeof(UIVertex2D));
            drawCall.vertexBuffer = vertexBuffer;
            drawCall.vertexCount  = chunkVertexCount;
            draw.device.Submit(drawCall, draw.resources);
            vertexOffset += chunkVertexCount;
        }
    }
}

void SubmitText(const CanvasDrawContext& draw,
                const UIText& text,
                math::Vector2 position,
                const math::Vector2& parentSize)
{
    if (!text.enabled || text.text.empty() || text.fontSize <= 0.0f) {
        return;
    }

    if (text.fontPath.empty()) {
        UIText textWithDefaultFont = text;
        textWithDefaultFont.fontPath = draw.context.defaultFontPath;
        // resolvedSize は UITextSizeSystem が本体へ書き済み。複製は fontPath を
        // 補うだけなので、書き戻すものは何も無い。
        SubmitTextWithAtlas(draw,
                            textWithDefaultFont, position, parentSize);
        return;
    }
    SubmitTextWithAtlas(draw,
                        text, position, parentSize);
}

} // namespace

void DrawTextElement(const CanvasDrawContext& draw, const UIText& text, const UITransform2D& transform,
    float groupOpacity, const asset::UIThemeStyle* theme)
{
    if (!theme && groupOpacity >= 1.0f) {
        SubmitText(draw, text, transform.position, transform.parentSize);
        return;
    }

    // 実行時のテーマと透明度を保存対象のコンポーネントへ書き戻さない。
    UIText styledText = text;
    if (theme) {
        ApplyUIThemeToText(*theme, styledText);
    }
    styledText.color.w *= groupOpacity;
    SubmitText(draw, styledText, transform.position, transform.parentSize);
}

} // namespace fbzz::scene::ui_render_detail
