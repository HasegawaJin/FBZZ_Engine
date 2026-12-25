/// @file    StoredDocument.cpp
/// @brief   数だけの長い配列を落としてから TOML を解析し、参照かもしれない文字列を集める。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "StoredDocument.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <string_view>
#include <utility>

namespace fbzz::editor::assetrefs {
namespace {

/// @brief 中身を落とす配列の長さの下限 [byte]。位置や色のような短い配列は、そのまま解析しても時間が変わらない。
constexpr std::size_t MIN_SKIPPED_ARRAY_BYTES = 4096;
/// @brief 1 ファイルで調べる項目の数の上限。
constexpr std::size_t MAX_DOCUMENT_NODES = 4 * 1024 * 1024;
/// @brief 調べる入れ子の深さの上限。
constexpr std::size_t MAX_DOCUMENT_DEPTH = 64;
/// @brief 参照として扱う文字列の長さの上限 [byte]。
constexpr std::size_t MAX_REFERENCE_BYTES = 1024;
/// @brief 項目の位置として残す長さの上限 [byte]。
constexpr std::size_t MAX_FIELD_BYTES = 512;

/// @brief 数だけの配列を、開き括弧から閉じ括弧まで調べた結果。
struct NumericArray {
    std::size_t length = 0; ///< 括弧を含む長さ [byte]。数以外を含む配列では 0。
    std::size_t elements = 0; ///< 一番外側の要素数。
    std::uint32_t lines = 0; ///< 途中で改行した回数。
};

/// @brief 数を書くのに使う文字か。inf と nan の文字を含む。
bool IsNumberCharacter(char c)
{
    return std::isdigit(static_cast<unsigned char>(c)) != 0 || std::strchr("+-._eEinfa", c) != nullptr;
}

/// @brief 配列が数だけでできているかを調べ、長さと要素数を求める。
/// @param[in] text TOML の本文。
/// @param[in] begin 開き括弧の位置。
/// @return 数以外を含むか、閉じていなければ length が 0。
NumericArray MeasureNumericArray(const std::string& text, std::size_t begin)
{
    NumericArray result;
    std::size_t depth = 0;
    bool insideElement = false;
    const auto startElement = [&] {
        if (depth == 1 && !insideElement) {
            ++result.elements;
            insideElement = true;
        }
    };
    for (std::size_t index = begin; index < text.size(); ++index) {
        const char c = text[index];
        if (c == '[') {
            // 座標の配列 `[[x, y, z], ...]` では、内側の配列 1 つを 1 要素と数える。
            startElement();
            ++depth;
        } else if (c == ']') {
            --depth;
            if (depth == 0) {
                result.length = index + 1 - begin;
                return result;
            }
        } else if (c == ',') {
            insideElement = insideElement && depth != 1;
        } else if (c == '\n') {
            ++result.lines;
        } else if (c != '\0' && IsNumberCharacter(c)) {
            startElement();
        } else if (c != ' ' && c != '\t' && c != '\r') {
            return {};
        }
    }
    return {};
}

/// @brief 引用符で始まる文字列の、閉じ引用符の次の位置を返す。
/// @param[in] text TOML の本文。
/// @param[in] begin 開き引用符の位置。
/// @return 1 行の文字列が閉じていなければ、その行の終わり。解析でエラーになるので、ここでは止まる場所だけを決める。
std::size_t FindStringEnd(const std::string& text, std::size_t begin)
{
    const char quote = text[begin];
    const std::string fence(3, quote);
    const bool multiline = text.compare(begin, fence.size(), fence) == 0;
    std::size_t index = begin + (multiline ? fence.size() : 1);
    while (index < text.size()) {
        const char c = text[index];
        if (quote == '"' && c == '\\') {
            index += 2;
            continue;
        }
        if (multiline && text.compare(index, fence.size(), fence) == 0) {
            return index + fence.size();
        }
        if (!multiline && c == quote) {
            return index + 1;
        }
        if (!multiline && c == '\n') {
            return index;
        }
        ++index;
    }
    return text.size();
}

/// @brief ほかのアセットを指しうる文字列か。オブジェクト名や説明文のような、参照になりえない値を先に落とす。
bool MayNameAsset(std::string_view value)
{
    if (asset::AssetDatabase::IsGuidRef(value) || value.find_first_of("/\\") != std::string_view::npos) {
        return true;
    }
    return !NormalizeGraphGuid(value).empty() || asset::ClassifyAssetPath(value) != asset::AssetKind::Unknown;
}

/// @brief 表の入れ子をたどって文字列を集める。
class StringCollector {
public:
    explicit StringCollector(std::vector<StoredString>& strings) : m_strings(strings) {}

    /// @brief 項目 1 つと、その中身を調べる。
    /// @param[in] node 調べる項目。
    /// @param[in] depth 一番外側の表からの深さ。
    void Visit(const toml::node& node, std::size_t depth)
    {
        if (depth > MAX_DOCUMENT_DEPTH || ++m_nodes > MAX_DOCUMENT_NODES) {
            m_complete = false;
            return;
        }
        if (const auto* text = node.as_string()) {
            Accept(text->get(), static_cast<std::uint32_t>(node.source().begin.line));
        } else if (const auto* table = node.as_table()) {
            VisitTable(*table, depth);
        } else if (const auto* array = node.as_array()) {
            VisitArray(*array, depth);
        }
    }

    /// @brief 上限で飛ばした項目が無ければ true。
    [[nodiscard]] bool Complete() const { return m_complete; }

private:
    void Accept(const std::string& value, std::uint32_t line)
    {
        if (value.size() > MAX_REFERENCE_BYTES) {
            // 長い説明文は参照ではないが、参照の形で始まる長い値は飛ばしたことを伝える。
            const std::string head = util::StringUtils::ToLowerCopy(value.substr(0, 16));
            m_complete = m_complete && !head.starts_with("guid:") && !head.starts_with("assets/") && !head.starts_with("library/baked/");
            return;
        }
        if (MayNameAsset(value)) {
            m_strings.push_back({value, m_field.substr(0, MAX_FIELD_BYTES), line});
        }
    }

    void VisitTable(const toml::table& table, std::size_t depth)
    {
        const std::size_t length = m_field.size();
        for (const auto& [key, child] : table) {
            if (length != 0) {
                m_field += '.';
            }
            m_field += key.str();
            Visit(child, depth + 1);
            m_field.resize(length);
        }
    }

    void VisitArray(const toml::array& array, std::size_t depth)
    {
        const std::size_t length = m_field.size();
        for (std::size_t index = 0; index < array.size(); ++index) {
            const toml::node& child = array[index];
            if (child.is_number() || child.is_boolean()) {
                continue;
            }
            m_field += '[' + std::to_string(index) + ']';
            Visit(child, depth + 1);
            m_field.resize(length);
        }
    }

    std::vector<StoredString>& m_strings; ///< 集めた文字列の書き込み先。
    std::string m_field; ///< 今調べている項目の位置。
    std::size_t m_nodes = 0; ///< 調べた項目の数。
    bool m_complete = true; ///< 上限で飛ばした項目が無いか。
};

} // namespace

std::vector<SkippedArray> SkipNumericArrays(std::string& text)
{
    std::vector<SkippedArray> skipped;
    std::size_t read = 0;
    std::size_t write = 0;
    std::uint32_t line = 1;
    bool afterEquals = false;

    // 残す文字を前へ詰めていく。書く位置は読む位置を追い越さないので、まだ読んでいない文字は壊れない。
    const auto keepUntil = [&](std::size_t end) {
        for (; read < end; ++read, ++write) {
            line += text[read] == '\n' ? 1u : 0u;
            text[write] = text[read];
        }
    };
    while (read < text.size()) {
        const char c = text[read];
        // 文字列とコメントの中の括弧は配列ではないので、まとめて写す。
        if (c == '#') {
            keepUntil((std::min)(text.find('\n', read), text.size()));
            continue;
        }
        if (c == '"' || c == '\'') {
            keepUntil(FindStringEnd(text, read));
            afterEquals = false;
            continue;
        }
        // 表の見出し `[terrain]` も括弧で始まるので、`=` の後にある括弧だけを配列とみなす。
        if (c == '[' && afterEquals) {
            const NumericArray array = MeasureNumericArray(text, read);
            if (array.length >= MIN_SKIPPED_ARRAY_BYTES) {
                skipped.push_back({line, array.elements});
                text[write++] = '[';
                std::fill_n(text.begin() + static_cast<std::ptrdiff_t>(write), array.lines, '\n');
                write += array.lines;
                text[write++] = ']';
                line += array.lines;
                read += array.length;
                afterEquals = false;
                continue;
            }
        }
        if (c != ' ' && c != '\t') {
            afterEquals = c == '=';
        }
        keepUntil(read + 1);
    }
    text.resize(write);
    return skipped;
}

std::size_t StoredDocument::ArraySize(const toml::array& array) const
{
    if (!array.empty()) {
        return array.size();
    }
    const auto line = static_cast<std::uint32_t>(array.source().begin.line);
    const auto found = std::find_if(skippedArrays.begin(), skippedArrays.end(),
        [line](const SkippedArray& skipped) { return skipped.line == line; });
    return found == skippedArrays.end() ? 0 : found->elements;
}

StoredDocument ReadStoredDocument(const std::string& path, std::size_t maxBytes)
{
    StoredDocument document;
    std::string text;
    document.state = ReadStoredText(path, maxBytes, text);
    if (document.state != StoredReadState::OK) {
        return document;
    }
    document.bytesRead = text.size();
    document.skippedArrays = SkipNumericArrays(text);
    auto parsed = toml::parse(text);
    if (!parsed) {
        document.state = StoredReadState::MALFORMED;
        return document;
    }
    document.table = std::move(parsed).table();
    return document;
}

bool CollectStoredStrings(const toml::table& table, std::vector<StoredString>& strings)
{
    StringCollector collector(strings);
    collector.Visit(table, 0);
    return collector.Complete();
}

} // namespace fbzz::editor::assetrefs
