/// @file    LineBreaking.cpp
/// @brief   日本語の改行の規則 (行頭・行末に置かない文字) と、幅に合わせた改行。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Editor/UI/Widgets/LineBreaking.hpp>

#include <cstddef>

namespace fbzz::editor {

namespace {

constexpr char32_t FIRST_WIDE_CHARACTER = 0x2E80; ///< これ以降を、文字の間で区切ってよい漢字・かな・全角記号として扱う。
constexpr std::u32string_view NOT_AT_LINE_START = U"、。，．・：；！？）］｝」』】〉》〕…ー〜々ぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮヵヶ%°),.:;!?]}"; ///< 行の頭に置かない文字。
constexpr std::u32string_view NOT_AT_LINE_END = U"（［｛「『【〈《〔([{"; ///< 行の終わりに置かない文字。

/// 文から読み出した 1 文字。
struct Character {
    char32_t code = 0; ///< Unicode の番号。
    std::size_t length = 1; ///< UTF-8 でのバイト数。
};

/// @brief UTF-8 の先頭のバイトから、その文字のバイト数を返す。
std::size_t CharacterLength(unsigned char lead)
{
    if (lead >= 0xF0) {
        return 4;
    }
    if (lead >= 0xE0) {
        return 3;
    }
    return lead >= 0xC0 ? 2 : 1;
}

/// @brief UTF-8 の 1 文字を読む。壊れた並びは 1 バイトを 1 文字として扱う。
Character ReadCharacter(std::string_view text, std::size_t offset)
{
    const auto byte = [&](std::size_t index) { return static_cast<unsigned char>(text[offset + index]); };
    const unsigned char lead = byte(0);
    const std::size_t length = CharacterLength(lead);
    if (length == 1 || offset + length > text.size()) {
        return {lead, 1};
    }
    char32_t code = lead & (0xFF >> (length + 1));
    for (std::size_t index = 1; index < length; ++index) {
        code = (code << 6) | (byte(index) & 0x3F);
    }
    return {code, length};
}

/// @brief 2 つの文字の間で、行を分けてよいか。
bool CanBreakBetween(char32_t previous, char32_t next)
{
    if (NOT_AT_LINE_START.find(next) != std::u32string_view::npos || NOT_AT_LINE_END.find(previous) != std::u32string_view::npos) {
        return false;
    }
    return previous == U' ' || previous >= FIRST_WIDE_CHARACTER || next >= FIRST_WIDE_CHARACTER;
}

} // namespace

std::string BreakLines(std::string_view text, float width, const std::function<float(unsigned int)>& advance)
{
    std::string result;
    result.reserve(text.size() + 8);
    // breakAt は、この行で最後に見つけた «区切ってよい位置»。lineStart と同じなら、まだ見つけていない。
    std::size_t breakAt = 0;
    std::size_t lineStart = 0;
    float lineWidth = 0.0f;
    float widthAtBreak = 0.0f;
    char32_t previous = 0;

    for (std::size_t offset = 0; offset < text.size();) {
        const Character character = ReadCharacter(text, offset);
        if (character.code != U'\n' && result.size() > lineStart && CanBreakBetween(previous, character.code)) {
            breakAt = result.size();
            widthAtBreak = lineWidth;
        }

        // はみ出すなら、最後の区切ってよい位置で行を分ける。無ければ、単語の途中でもここで分ける。
        const float characterWidth = character.code == U'\n' ? 0.0f : advance(character.code);
        const bool overflows = lineWidth + characterWidth > width && result.size() > lineStart && character.code != U' ';
        if (overflows) {
            if (breakAt == lineStart) {
                breakAt = result.size();
                widthAtBreak = lineWidth;
            }
            result.insert(breakAt, 1, '\n');
            lineStart = ++breakAt;
            lineWidth -= widthAtBreak;
        }

        result.append(text.substr(offset, character.length));
        lineWidth += characterWidth;
        previous = character.code;
        offset += character.length;
        if (character.code == U'\n') {
            lineStart = breakAt = result.size();
            lineWidth = 0.0f;
        }
    }
    return result;
}

} // namespace fbzz::editor
