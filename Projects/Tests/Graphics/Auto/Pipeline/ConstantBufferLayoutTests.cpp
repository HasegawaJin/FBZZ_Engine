/// @file    ConstantBufferLayoutTests.cpp
/// @brief   C++ の定数バッファ構造体と HLSL の cbuffer の大きさ・欄のオフセットが一致することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 片方だけ欄を足すと、シェーダーが黙って別の欄を読む。C++ 側の static_assert(sizeof) は
/// @note HLSL 側を見ないため、HLSL の宣言を読み、パック規則で計算した結果を C++ の sizeof / offsetof と照合する。
/// @note DXC は起動しないので GPU も DXC も要らず、通常の CTest で動く。
#include <TestKit/TestKit.hpp>
#include <Graphics/Frame/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Frame/Constants/AtmosphereConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/Frame/Constants/DecalConstantsCB.hpp>
#include <Graphics/Frame/Constants/FroxelFogConstantsCB.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/ParticleConstantsCB.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/SelectionConstantsCB.hpp>
#include <Graphics/Frame/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Frame/Constants/TerrainConstantsCB.hpp>
#include <Graphics/Frame/Constants/TrailConstantsCB.hpp>
#include <Graphics/Frame/Constants/WaterConstantsCB.hpp>
#include <Graphics/Frame/Constants/LightConstantsCB.hpp>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

/// @brief HLSL の cbuffer が持つ 1 つの欄。
struct HlslField {
    std::string name;      ///< HLSL で宣言した欄の名前。
    uint32_t    offset = 0; ///< cbuffer 先頭からのバイト位置。
    uint32_t    size   = 0; ///< 欄のバイト数。配列は最後の要素の余白を含まない。
};

/// @brief パック規則で求めた cbuffer の配置。
struct HlslLayout {
    uint32_t               size = 0; ///< 16 byte 境界へ切り上げた cbuffer 全体のバイト数。
    std::vector<HlslField> fields;   ///< 宣言順の最上位の欄。
    std::string            error;    ///< 解釈できなかった理由。空なら成功。
};

/// @brief C++ の欄と、それに対応する HLSL の欄の名前。
struct FieldBinding {
    const char* hlslName;  ///< 対応する HLSL の欄の名前。
    size_t      cppOffset; ///< C++ 構造体の offsetof。
};

/// @brief 1 つの cbuffer について、C++ 側の大きさと欄の一覧。
struct LayoutExpectation {
    const char*              shaderPath;   ///< Assets/Shaders からの cbuffer を持つ(または include する)ファイル。
    const char*              cbufferName;  ///< HLSL の cbuffer の名前。
    size_t                   cppSize;      ///< C++ 構造体の sizeof。
    bool                     hlslHasTail;  ///< true なら HLSL が C++ の末尾より後ろに欄を足している。
    std::vector<FieldBinding> fields;      ///< 比較する欄。
};

/// @brief 16 byte 境界へ切り上げる。
/// @param[in] value 切り上げる値。
/// @return value 以上で最小の 16 の倍数。
uint32_t AlignTo16(uint32_t value)
{
    return (value + 15u) & ~15u;
}

/// @brief 空白を前後から除く。
/// @param[in] text 対象の文字列。
/// @return 前後の空白を除いた文字列。
std::string Trim(const std::string& text)
{
    const char* const blanks = " \t\r\n";
    const size_t first = text.find_first_not_of(blanks);
    if (first == std::string::npos) {
        return {};
    }

    const size_t last = text.find_last_not_of(blanks);
    return text.substr(first, last - first + 1);
}

/// @brief 識別子に使える文字か。
/// @param[in] character 調べる文字。
/// @return 英数字か下線なら true。
bool IsIdentifierChar(char character)
{
    return std::isalnum(static_cast<unsigned char>(character)) != 0 || character == '_';
}

/// @brief 行コメントとブロックコメントを空白に置き換える。
/// @param[in] text HLSL のソース。
/// @return コメントを除いたソース。改行は残す。
std::string StripComments(const std::string& text)
{
    std::string result;
    result.reserve(text.size());
    size_t index = 0;
    while (index < text.size()) {
        const bool lineComment = text.compare(index, 2, "//") == 0;
        const bool blockComment = text.compare(index, 2, "/*") == 0;
        if (lineComment) {
            while (index < text.size() && text[index] != '\n') {
                ++index;
            }
            continue;
        }

        if (blockComment) {
            const size_t close = text.find("*/", index + 2);
            index = close == std::string::npos ? text.size() : close + 2;
            result.push_back(' ');
            continue;
        }

        result.push_back(text[index]);
        ++index;
    }
    return result;
}

class HlslShaderSource;

/// @brief #define の値に使う整数式 (数値・識別子・+ - * | と括弧) を評価する。
class ConstantExpression {
public:
    /// @param[in] source 識別子を展開する #define の持ち主。
    /// @param[in] text 評価する式。
    /// @param[in] depth 展開の深さ。循環した #define を止めるために使う。
    ConstantExpression(const HlslShaderSource& source, const std::string& text, int depth)
        : m_source(source), m_text(text), m_depth(depth)
    {
    }

    /// @brief 式全体を評価する。
    /// @param[out] value 評価結果。
    /// @return 式を解釈できたら true。
    bool Evaluate(int64_t& value)
    {
        value = ParseUnion();
        SkipBlanks();
        return m_ok && m_position == m_text.size();
    }

private:
    int64_t ParseUnion();
    int64_t ParseSum();
    int64_t ParseProduct();
    int64_t ParsePrimary();

    /// @brief 空白を読み飛ばす。
    void SkipBlanks()
    {
        while (m_position < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_position])) != 0) {
            ++m_position;
        }
    }

    const HlslShaderSource& m_source;  ///< 識別子を展開する #define の持ち主。
    const std::string       m_text;    ///< 評価する式。
    size_t                  m_position = 0; ///< 次に読む文字の位置。
    int                     m_depth = 0;    ///< 識別子の展開の深さ。
    bool                    m_ok = true;    ///< ここまでに式を解釈できているか。
};

/// @brief HLSL のソースから #define・struct・cbuffer を集め、cbuffer のパック配置を求める。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-packing-rules Packing Rules for Constant Variables
class HlslShaderSource {
public:
    /// @param[in] shaderRoot Assets/Shaders の絶対パス。
    explicit HlslShaderSource(std::filesystem::path shaderRoot)
        : m_root(std::move(shaderRoot))
    {
    }

    /// @brief ファイルと、それが #include する HLSL を読む。
    /// @param[in] relativePath shaderRoot からの相対パス。
    /// @return 先頭のファイルを開けたら true。include の欠落は無視する。
    bool Load(const std::string& relativePath)
    {
        if (!m_loaded.insert(relativePath).second) {
            return true;
        }

        std::ifstream stream(m_root / relativePath, std::ios::binary);
        if (!stream) {
            return false;
        }

        std::stringstream buffer;
        buffer << stream.rdbuf();
        const std::string text = StripComments(buffer.str());

        // 自分のファイルの定義を先に登録し、include 先の同名定義より優先させる。
        CollectBlocks(text, "struct", m_structs);
        CollectBlocks(text, "cbuffer", m_cbuffers);

        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line)) {
            const std::string trimmed = Trim(line);
            if (trimmed.rfind("#include", 0) == 0) {
                LoadInclude(trimmed);
            } else if (trimmed.rfind("#define", 0) == 0) {
                RegisterDefine(trimmed);
            }
        }
        return true;
    }

    /// @brief #define した整数定数を評価する。
    /// @param[in] name マクロ名。
    /// @param[out] value 評価結果。
    /// @return 定義があり整数式として評価できたら true。
    bool ResolveMacro(const std::string& name, int64_t& value, int depth = 0) const
    {
        const auto found = m_defines.find(name);
        if (found == m_defines.end() || depth > 16) {
            return false;
        }

        ConstantExpression expression(*this, found->second, depth + 1);
        return expression.Evaluate(value);
    }

    /// @brief 展開の深さを引き継いで式を評価する。
    /// @param[in] text 評価する式。
    /// @param[out] value 評価結果。
    /// @param[in] depth 展開の深さ。
    /// @return 評価できたら true。
    bool EvaluateExpression(const std::string& text, int64_t& value, int depth = 0) const
    {
        ConstantExpression expression(*this, text, depth);
        return expression.Evaluate(value);
    }

    /// @brief cbuffer の欄のオフセットと全体の大きさを求める。
    /// @param[in] name cbuffer の名前。
    /// @return 配置。解釈できなければ error に理由が入る。
    HlslLayout LayoutCbuffer(const std::string& name) const
    {
        HlslLayout layout;
        const auto found = m_cbuffers.find(name);
        if (found == m_cbuffers.end()) {
            layout.error = "cbuffer " + name + " が見つからない";
            return layout;
        }

        uint32_t end = 0;
        LayoutMembers(found->second, &layout.fields, end, layout.error);
        layout.size = AlignTo16(end);
        return layout;
    }

private:
    /// @brief "#include "path"" の行から include 先を読む。
    /// @param[in] line #include を含む行。
    void LoadInclude(const std::string& line)
    {
        const size_t open = line.find('"');
        const size_t close = line.find('"', open == std::string::npos ? 0 : open + 1);
        if (open == std::string::npos || close == std::string::npos) {
            return;
        }

        Load(line.substr(open + 1, close - open - 1));
    }

    /// @brief "#define NAME value" の行を登録する。関数形式のマクロと値の無いマクロは登録しない。
    /// @param[in] line #define を含む行。
    void RegisterDefine(const std::string& line)
    {
        const std::string rest = Trim(line.substr(7));
        size_t nameEnd = 0;
        while (nameEnd < rest.size() && IsIdentifierChar(rest[nameEnd])) {
            ++nameEnd;
        }

        const bool functionLike = nameEnd < rest.size() && rest[nameEnd] == '(';
        if (nameEnd == 0 || nameEnd == rest.size() || functionLike) {
            return;
        }

        m_defines.emplace(rest.substr(0, nameEnd), Trim(rest.substr(nameEnd)));
    }

    /// @brief "keyword Name { 本体 }" を集める。先に見つけた定義を優先する。
    /// @param[in] text コメントを除いたソース。
    /// @param[in] keyword struct か cbuffer。
    /// @param[out] blocks 名前から本体への対応表。
    static void CollectBlocks(const std::string& text, const std::string& keyword,
                              std::map<std::string, std::string>& blocks)
    {
        size_t position = 0;
        while ((position = text.find(keyword, position)) != std::string::npos) {
            const bool wordStart = position == 0 || !IsIdentifierChar(text[position - 1]);
            position += keyword.size();
            if (!wordStart || position >= text.size() || std::isspace(static_cast<unsigned char>(text[position])) == 0) {
                continue;
            }

            while (position < text.size() && std::isspace(static_cast<unsigned char>(text[position])) != 0) {
                ++position;
            }

            const size_t nameBegin = position;
            while (position < text.size() && IsIdentifierChar(text[position])) {
                ++position;
            }

            const std::string name = text.substr(nameBegin, position - nameBegin);
            const size_t open = text.find('{', position);
            const size_t semicolon = text.find(';', position);
            const bool declarationOnly = semicolon != std::string::npos && semicolon < open;
            if (name.empty() || open == std::string::npos || declarationOnly) {
                continue;
            }

            int depth = 0;
            size_t close = open;
            for (; close < text.size(); ++close) {
                depth += text[close] == '{' ? 1 : 0;
                depth -= text[close] == '}' ? 1 : 0;
                if (depth == 0) {
                    break;
                }
            }

            blocks.emplace(name, text.substr(open + 1, close - open - 1));
            position = close;
        }
    }

    /// @brief 型の名前からバイト数を求める。
    /// @param[in] type HLSL の型名。
    /// @param[out] size 型 1 つのバイト数。構造体は 16 の倍数へ切り上げる。
    /// @param[out] isVector スカラーまたはベクトルなら true。
    /// @param[out] error 解釈できない型の理由。
    /// @return 型を解釈できたら true。
    bool MeasureType(const std::string& type, uint32_t& size, bool& isVector, std::string& error) const
    {
        const auto structure = m_structs.find(type);
        if (structure != m_structs.end()) {
            uint32_t end = 0;
            LayoutMembers(structure->second, nullptr, end, error);
            size = AlignTo16(end);
            isVector = false;
            return error.empty();
        }

        size_t prefix = 0;
        for (const char* scalar : { "float", "uint", "int", "bool" }) {
            const std::string name = scalar;
            if (type.compare(0, name.size(), name) == 0) {
                prefix = name.size();
                break;
            }
        }

        const std::string dimensions = type.substr(prefix);
        const bool known = prefix != 0;
        const bool scalarOrVector = dimensions.size() == 0 || (dimensions.size() == 1 && dimensions[0] >= '1' && dimensions[0] <= '4');
        const bool matrix = dimensions.size() == 3 && dimensions[1] == 'x';
        if (known && scalarOrVector) {
            size = 4u * (dimensions.empty() ? 1u : static_cast<uint32_t>(dimensions[0] - '0'));
            isVector = true;
            return true;
        }

        // 列優先の 4 行行列は 1 列が 1 レジスタ (16 byte) を占める。ほかの形はこのテストが扱わない。
        if (known && matrix && dimensions[0] == '4') {
            size = 16u * static_cast<uint32_t>(dimensions[2] - '0');
            isVector = false;
            return true;
        }

        error = "未対応の型 " + type;
        return false;
    }

    /// @brief 本体の宣言を順に読み、パック規則で配置する。
    /// @param[in] body 波括弧の中身。
    /// @param[out] fields 欄の一覧。構造体の中身を測るだけなら null。
    /// @param[out] end 最後の欄の終わりのバイト位置。
    /// @param[in,out] error 解釈できなかった理由。
    void LayoutMembers(const std::string& body, std::vector<HlslField>* fields, uint32_t& end, std::string& error) const
    {
        end = 0;
        std::istringstream statements(body);
        std::string statement;
        while (error.empty() && std::getline(statements, statement, ';')) {
            const std::string declaration = Trim(statement);
            if (declaration.empty()) {
                continue;
            }

            PlaceMember(declaration, fields, end, error);
        }
    }

    /// @brief 1 つの宣言 (型 名前 [配列長]) を配置する。
    /// @param[in] declaration セミコロンを除いた宣言。
    /// @param[out] fields 欄の一覧。null なら記録しない。
    /// @param[in,out] end 直前の欄の終わりのバイト位置。配置後の終わりへ更新する。
    /// @param[in,out] error 解釈できなかった理由。
    void PlaceMember(const std::string& declaration, std::vector<HlslField>* fields, uint32_t& end, std::string& error) const
    {
        const size_t bracket = declaration.find('[');
        const std::string head = Trim(declaration.substr(0, bracket));
        const size_t split = head.find_last_of(" \t\r\n");
        if (split == std::string::npos) {
            error = "宣言を読めない: " + declaration;
            return;
        }

        const std::string name = Trim(head.substr(split));
        std::string type = Trim(head.substr(0, split));
        const size_t typeBegin = type.find_last_of(" \t\r\n");
        type = typeBegin == std::string::npos ? type : Trim(type.substr(typeBegin));

        uint32_t elementSize = 0;
        bool isVector = false;
        if (!MeasureType(type, elementSize, isVector, error)) {
            return;
        }

        // 配列は要素ごとに 16 byte 境界から始まり、最後の要素だけ余白を持たない。
        int64_t count = 1;
        const bool isArray = bracket != std::string::npos;
        if (isArray) {
            const size_t close = declaration.find(']', bracket);
            const std::string length = declaration.substr(bracket + 1, close - bracket - 1);
            if (close == std::string::npos || !EvaluateExpression(length, count)) {
                error = "配列長を評価できない: " + declaration;
                return;
            }
        }

        const uint32_t stride = AlignTo16(elementSize);
        const uint32_t totalSize = isArray ? stride * static_cast<uint32_t>(count - 1) + elementSize : elementSize;
        uint32_t offset = end;
        const bool straddles = (offset % 16u) + totalSize > 16u;
        if (!isVector || isArray || straddles) {
            offset = AlignTo16(offset);
        }

        if (fields != nullptr) {
            fields->push_back({ name, offset, totalSize });
        }
        end = offset + totalSize;
    }

    std::filesystem::path                m_root;      ///< Assets/Shaders の絶対パス。
    std::set<std::string>                m_loaded;    ///< 読み込み済みのファイル。include の循環を止める。
    std::map<std::string, std::string>   m_defines;   ///< マクロ名から値の文字列への対応表。
    std::map<std::string, std::string>   m_structs;   ///< struct 名から本体への対応表。
    std::map<std::string, std::string>   m_cbuffers;  ///< cbuffer 名から本体への対応表。
};

int64_t ConstantExpression::ParseUnion()
{
    int64_t value = ParseSum();
    while (m_ok) {
        SkipBlanks();
        if (m_position >= m_text.size() || m_text[m_position] != '|') {
            break;
        }

        ++m_position;
        value |= ParseSum();
    }
    return value;
}

int64_t ConstantExpression::ParseSum()
{
    int64_t value = ParseProduct();
    while (m_ok) {
        SkipBlanks();
        const char next = m_position < m_text.size() ? m_text[m_position] : '\0';
        if (next != '+' && next != '-') {
            break;
        }

        ++m_position;
        const int64_t right = ParseProduct();
        value = next == '+' ? value + right : value - right;
    }
    return value;
}

int64_t ConstantExpression::ParseProduct()
{
    int64_t value = ParsePrimary();
    while (m_ok) {
        SkipBlanks();
        if (m_position >= m_text.size() || m_text[m_position] != '*') {
            break;
        }

        ++m_position;
        value *= ParsePrimary();
    }
    return value;
}

int64_t ConstantExpression::ParsePrimary()
{
    SkipBlanks();
    if (m_position >= m_text.size()) {
        m_ok = false;
        return 0;
    }

    const char first = m_text[m_position];
    if (first == '(') {
        ++m_position;
        const int64_t inner = ParseUnion();
        SkipBlanks();
        const bool closed = m_position < m_text.size() && m_text[m_position] == ')';
        m_ok = m_ok && closed;
        m_position += closed ? 1 : 0;
        return inner;
    }

    const size_t begin = m_position;
    while (m_position < m_text.size() && IsIdentifierChar(m_text[m_position])) {
        ++m_position;
    }

    const std::string token = m_text.substr(begin, m_position - begin);
    if (token.empty()) {
        m_ok = false;
        return 0;
    }

    if (std::isdigit(static_cast<unsigned char>(token[0])) != 0) {
        // 数値の末尾の u / U (符号なしの接尾辞) は値に影響しない。
        return std::stoll(token, nullptr, 0);
    }

    int64_t macroValue = 0;
    m_ok = m_ok && m_source.ResolveMacro(token, macroValue, m_depth);
    return macroValue;
}

/// @brief C++ の sizeof / offsetof を HLSL の cbuffer の配置と照合する。
/// @param[in] expected C++ 側の大きさと欄。
void ExpectMatchesHlsl(const LayoutExpectation& expected)
{
    HlslShaderSource source(FBZZ_GRAPHICS_SHADER_ROOT);
    ASSERT_TRUE(source.Load(expected.shaderPath)) << expected.shaderPath << " を読めない";

    const HlslLayout layout = source.LayoutCbuffer(expected.cbufferName);
    ASSERT_TRUE(layout.error.empty()) << expected.cbufferName << ": " << layout.error;

    // 大きさ。HLSL が末尾に欄を足す cbuffer は、C++ の範囲を含んでいればよい。
    if (expected.hlslHasTail) {
        EXPECT_GE(layout.size, expected.cppSize) << expected.cbufferName << " の HLSL が C++ より小さい";
    } else {
        EXPECT_EQ(layout.size, expected.cppSize) << expected.cbufferName << " の大きさが C++ (sizeof) と HLSL で違う";
    }

    // 欄ごとのオフセット。HLSL に無い名前は C++ だけが持つ欄なので、取り違いとして失敗にする。
    std::set<std::string> compared;
    for (const FieldBinding& binding : expected.fields) {
        compared.insert(binding.hlslName);
        const HlslField* hlslField = nullptr;
        for (const HlslField& field : layout.fields) {
            if (field.name == binding.hlslName) {
                hlslField = &field;
            }
        }

        ASSERT_NE(hlslField, nullptr) << expected.cbufferName << "." << binding.hlslName << " が HLSL に無い";
        EXPECT_EQ(hlslField->offset, binding.cppOffset)
            << expected.cbufferName << "." << binding.hlslName << " のオフセットが C++ (offsetof) と HLSL で違う";
    }

    // HLSL にだけ足された欄。先頭が下線の欄は詰め物として照合を省く。
    for (const HlslField& field : layout.fields) {
        const bool isPadding = !field.name.empty() && field.name[0] == '_';
        const bool beyondCpp = expected.hlslHasTail && field.offset >= expected.cppSize;
        if (isPadding || beyondCpp) {
            continue;
        }

        EXPECT_TRUE(compared.contains(field.name)) << expected.cbufferName << "." << field.name << " が C++ の照合表に無い";
    }
}

/// @brief HLSL の #define の値が C++ の定数と同じか照合する。
/// @param[in] source #define を読み込んだ HLSL。
/// @param[in] macroName HLSL のマクロ名。
/// @param[in] cppValue C++ 側の値。
void ExpectMacroEquals(const HlslShaderSource& source, const char* macroName, int64_t cppValue)
{
    int64_t hlslValue = 0;
    ASSERT_TRUE(source.ResolveMacro(macroName, hlslValue)) << macroName << " を評価できない";
    EXPECT_EQ(hlslValue, cppValue) << macroName << " が C++ の定数と違う";
}

class ConstantBufferLayoutTest : public testkit::Fixture {};

TEST_F(ConstantBufferLayoutTest, CameraConstantsMatchesHlsl)
{
    using Cb = renderer::PerFrameCB;
    ExpectMatchesHlsl({ "Common/CameraConstants.hlsli", "CameraConstants", sizeof(Cb), false, {
        { "view", offsetof(Cb, view) },
        { "projection", offsetof(Cb, projection) },
        { "viewProjection", offsetof(Cb, viewProjection) },
        { "invViewProjection", offsetof(Cb, invViewProjection) },
        { "cameraPos", offsetof(Cb, cameraPos) },
        { "nearZ", offsetof(Cb, nearZ) },
        { "farZ", offsetof(Cb, farZ) },
        { "waterSsrEnabled", offsetof(Cb, waterSsrEnabled) },
        { "isOrthographic", offsetof(Cb, isOrthographic) },
        { "cameraPassFlag", offsetof(Cb, cameraPassFlag) },
    } });
}

TEST_F(ConstantBufferLayoutTest, ObjectConstantsMatchesHlsl)
{
    using Cb = renderer::PerObjectCB;
    ExpectMatchesHlsl({ "Common/Constants.hlsli", "ObjectConstants", sizeof(Cb), false, {
        { "world", offsetof(Cb, world) },
        { "worldInvTranspose", offsetof(Cb, worldInvTranspose) },
        { "objectParams", offsetof(Cb, objectParams) },
        { "objectTint", offsetof(Cb, objectTint) },
    } });
}

TEST_F(ConstantBufferLayoutTest, LightConstantsMatchesHlsl)
{
    using Cb = renderer::LightConstantsCB;
    ExpectMatchesHlsl({ "Common/LightConstants.hlsli", "LightConstants", sizeof(Cb), false, {
        { "lightDir", offsetof(Cb, lightDir) },
        { "lightColor", offsetof(Cb, lightColor) },
        { "lightIntensity", offsetof(Cb, lightIntensity) },
        { "pointLights", offsetof(Cb, pointLights) },
        { "spotLights", offsetof(Cb, spotLights) },
        { "pointLightCount", offsetof(Cb, pointLightCount) },
        { "spotLightCount", offsetof(Cb, spotLightCount) },
        { "skyDimmer", offsetof(Cb, skyDimmer) },
        { "ambientColor", offsetof(Cb, ambientColor) },
    } });
}

TEST_F(ConstantBufferLayoutTest, ShadowConstantsMatchesHlsl)
{
    using Cb = renderer::ShadowConstantsCB;
    ExpectMatchesHlsl({ "Common/ShadowConstants.hlsli", "ShadowConstants", sizeof(Cb), false, {
        { "lightViewProjection", offsetof(Cb, lightViewProjection) },
        { "cascadeViewProjection", offsetof(Cb, cascadeViewProjection) },
        { "cascadeAtlasRect", offsetof(Cb, cascadeAtlasRect) },
        { "cascadeBias", offsetof(Cb, cascadeBias) },
        { "shadowMapTexelSize", offsetof(Cb, shadowMapTexelSize) },
        { "shadowBias", offsetof(Cb, shadowBias) },
        { "shadowStrength", offsetof(Cb, shadowStrength) },
        { "shadowPcfRadius", offsetof(Cb, shadowPcfRadius) },
        { "cascadeCount", offsetof(Cb, cascadeCount) },
        { "cascadeBlend", offsetof(Cb, cascadeBlend) },
        { "cascadeDebugView", offsetof(Cb, cascadeDebugView) },
        { "cloudShadowStrength", offsetof(Cb, cloudShadowStrength) },
        { "cloudShadowCoverage", offsetof(Cb, cloudShadowCoverage) },
        { "cloudShadowScale", offsetof(Cb, cloudShadowScale) },
        { "cloudShadowSpeed", offsetof(Cb, cloudShadowSpeed) },
        { "cloudShadowTime", offsetof(Cb, cloudShadowTime) },
        { "cloudShadowWindX", offsetof(Cb, cloudShadowWindX) },
        { "cloudShadowWindZ", offsetof(Cb, cloudShadowWindZ) },
        { "cascadeSplitFar", offsetof(Cb, cascadeSplitFar) },
        { "shadowCameraPosition", offsetof(Cb, shadowCameraPosition) },
        { "shadowCameraForward", offsetof(Cb, shadowCameraForward) },
    } });
}

TEST_F(ConstantBufferLayoutTest, PunctualShadowConstantsMatchesHlsl)
{
    using Cb = renderer::PunctualShadowConstantsCB;
    ExpectMatchesHlsl({ "Common/PunctualShadowConstants.hlsli", "PunctualShadowConstants", sizeof(Cb), false, {
        { "punctualShadowVP", offsetof(Cb, punctualShadowVP) },
        { "punctualShadowRect", offsetof(Cb, punctualShadowRect) },
        { "punctualShadowParams", offsetof(Cb, punctualShadowParams) },
        { "lightCookieVP", offsetof(Cb, lightCookieVP) },
        { "lightCookieRect", offsetof(Cb, lightCookieRect) },
        { "legacyPunctualSlots", offsetof(Cb, legacyPunctualSlots) },
        { "legacyShapedLight", offsetof(Cb, legacyShapedLight) },
        { "punctualShadowTexel", offsetof(Cb, punctualShadowTexel) },
        { "punctualShadowCount", offsetof(Cb, punctualShadowCount) },
        { "punctualShadowPcf", offsetof(Cb, punctualShadowPcf) },
        { "lightCookieTexel", offsetof(Cb, lightCookieTexel) },
        { "lightCookieCount", offsetof(Cb, lightCookieCount) },
        { "legacyShapedLightCount", offsetof(Cb, legacyShapedLightCount) },
    } });
}

TEST_F(ConstantBufferLayoutTest, ClusterConstantsMatchesHlsl)
{
    using Cb = renderer::ClusterConstantsCB;
    ExpectMatchesHlsl({ "Common/ClusterConstants.hlsli", "ClusterConstants", sizeof(Cb), false, {
        { "clusterTilePx", offsetof(Cb, clusterTilePx) },
        { "clusterSliceScale", offsetof(Cb, clusterSliceScale) },
        { "clusterSliceBias", offsetof(Cb, clusterSliceBias) },
        { "clusterLightMode", offsetof(Cb, clusterLightMode) },
        { "punctualLightCount", offsetof(Cb, punctualLightCount) },
        { "clusterDebugMode", offsetof(Cb, clusterDebugMode) },
        { "manyLightControl", offsetof(Cb, manyLightControl) },
    } });
}

TEST_F(ConstantBufferLayoutTest, FroxelFogConstantsMatchesHlsl)
{
    using Cb = renderer::FroxelFogCB;
    ExpectMatchesHlsl({ "Common/FroxelFogConstants.hlsli", "FroxelFogConstants", sizeof(Cb), false, {
        { "froxelInvViewProj", offsetof(Cb, invViewProj) },
        { "froxelCameraPos", offsetof(Cb, cameraPos) },
        { "froxelNear", offsetof(Cb, nearDistance) },
        { "froxelAlbedo", offsetof(Cb, albedo) },
        { "froxelFar", offsetof(Cb, farDistance) },
        { "froxelEmissive", offsetof(Cb, emissive) },
        { "froxelDensity", offsetof(Cb, density) },
        { "froxelAnisotropy", offsetof(Cb, anisotropy) },
        { "froxelHeightFalloff", offsetof(Cb, heightFalloff) },
        { "froxelHeightStart", offsetof(Cb, heightStart) },
        { "froxelJitter", offsetof(Cb, jitter) },
        { "froxelGridX", offsetof(Cb, gridX) },
        { "froxelGridY", offsetof(Cb, gridY) },
        { "froxelGridZ", offsetof(Cb, gridZ) },
        { "froxelAmbient", offsetof(Cb, ambient) },
        { "froxelPrevViewProj", offsetof(Cb, prevViewProj) },
        { "froxelHistoryBlend", offsetof(Cb, historyBlend) },
        { "froxelHistoryValid", offsetof(Cb, historyValid) },
        { "froxelLightScattering", offsetof(Cb, lightScattering) },
    } });
}

TEST_F(ConstantBufferLayoutTest, AdvancedGraphicsConstantsMatchesHlsl)
{
    using Cb = renderer::AdvancedGraphicsCB;
    ExpectMatchesHlsl({ "Common/AdvancedGraphicsConstants.hlsli", "AdvancedGraphicsConstants", sizeof(Cb), false, {
        { "iblIntensity", offsetof(Cb, iblIntensity) },
        { "iblDiffuseScale", offsetof(Cb, iblDiffuseScale) },
        { "iblSpecularScale", offsetof(Cb, iblSpecularScale) },
        { "iblMaxMipLevel", offsetof(Cb, iblMaxMipLevel) },
        { "ssrMaxDistance", offsetof(Cb, ssrMaxDistance) },
        { "ssrThickness", offsetof(Cb, ssrThickness) },
        { "ssrSteps", offsetof(Cb, ssrSteps) },
        { "ssrIntensity", offsetof(Cb, ssrIntensity) },
        { "volLightIntensity", offsetof(Cb, volLightIntensity) },
        { "volScattering", offsetof(Cb, volScattering) },
        { "volSteps", offsetof(Cb, volSteps) },
        { "volMaxDist", offsetof(Cb, volMaxDist) },
        { "taaFeedback", offsetof(Cb, taaFeedback) },
        { "taaJitterX", offsetof(Cb, taaJitterX) },
        { "taaJitterY", offsetof(Cb, taaJitterY) },
        { "taaPreviousOrthographic", offsetof(Cb, taaPreviousOrthographic) },
        { "motionBlurStrength", offsetof(Cb, motionBlurStrength) },
        { "motionBlurSamples", offsetof(Cb, motionBlurSamples) },
        { "screenWidth", offsetof(Cb, screenWidth) },
        { "screenHeight", offsetof(Cb, screenHeight) },
        { "gtaoIntensity", offsetof(Cb, gtaoIntensity) },
        { "gtaoRadius", offsetof(Cb, gtaoRadius) },
        { "gtaoSlices", offsetof(Cb, gtaoSlices) },
        { "gtaoStepsPerSlice", offsetof(Cb, gtaoStepsPerSlice) },
        { "contactShadowStrength", offsetof(Cb, contactShadowStrength) },
        { "contactShadowRayLen", offsetof(Cb, contactShadowRayLen) },
        { "contactShadowSteps", offsetof(Cb, contactShadowSteps) },
        { "contactShadowThick", offsetof(Cb, contactShadowThick) },
        { "lensFlareIntensity", offsetof(Cb, lensFlareIntensity) },
        { "lensFlareGhostCount", offsetof(Cb, lensFlareGhostCount) },
        { "lensFlareHaloWidth", offsetof(Cb, lensFlareHaloWidth) },
        { "lensFlareDistort", offsetof(Cb, lensFlareDistort) },
        { "pcssLightRadius", offsetof(Cb, pcssLightRadius) },
        { "pcssEnabled", offsetof(Cb, pcssEnabled) },
        { "taaPreviousNearZ", offsetof(Cb, taaPreviousNearZ) },
        { "taaPreviousFarZ", offsetof(Cb, taaPreviousFarZ) },
        { "lutBlend", offsetof(Cb, lutBlend) },
        { "weatherWetness", offsetof(Cb, weatherWetness) },
        { "weatherDarkening", offsetof(Cb, weatherDarkening) },
        { "weatherPuddle", offsetof(Cb, weatherPuddle) },
        { "prevViewProjection", offsetof(Cb, prevViewProjection) },
        { "invPrevViewProjection", offsetof(Cb, invPrevViewProjection) },
        { "volMinDist", offsetof(Cb, volMinDist) },
        { "volDensity", offsetof(Cb, volDensity) },
        { "volHeightFalloff", offsetof(Cb, volHeightFalloff) },
        { "volHeightStart", offsetof(Cb, volHeightStart) },
        { "volTint", offsetof(Cb, volTintR) },
        { "volEdgeFade", offsetof(Cb, volEdgeFade) },
        { "autoExposureKey", offsetof(Cb, autoExposureKey) },
        { "autoExposureCompensation", offsetof(Cb, autoExposureCompensation) },
        { "autoExposureMinEV", offsetof(Cb, autoExposureMinEV) },
        { "autoExposureMaxEV", offsetof(Cb, autoExposureMaxEV) },
        { "screenAoStrength", offsetof(Cb, screenAoStrength) },
        { "screenContactShadowStrength", offsetof(Cb, screenContactShadowStrength) },
        { "screenAoScale", offsetof(Cb, screenAoScale) },
        { "screenContactShadowScale", offsetof(Cb, screenContactShadowScale) },
        { "probeVolumes", offsetof(Cb, probeVolumes) },
        { "probeSpecularOcclusion", offsetof(Cb, probeSpecularOcclusion) },
        { "probeVisibilityIndices", offsetof(Cb, probeVisibilityIndices) },
    } });
}

TEST_F(ConstantBufferLayoutTest, PostProcConstantsMatchesHlsl)
{
    using Cb = renderer::PostProcCB;
    ExpectMatchesHlsl({ "Common/Constants.hlsli", "PostProcConstants", sizeof(Cb), false, {
        { "texelSize", offsetof(Cb, texelSize) },
        { "screenSize", offsetof(Cb, screenSize) },
        { "exposure", offsetof(Cb, exposure) },
        { "time", offsetof(Cb, time) },
        { "fogDensity", offsetof(Cb, fogDensity) },
        { "bloomIntensity", offsetof(Cb, bloomIntensity) },
        { "fogColor", offsetof(Cb, fogColor) },
        { "fogFar", offsetof(Cb, fogFar) },
        { "contrast", offsetof(Cb, contrast) },
        { "saturation", offsetof(Cb, saturation) },
        { "hueShift", offsetof(Cb, hueShift) },
        { "temperature", offsetof(Cb, temperature) },
        { "tint", offsetof(Cb, tint) },
        { "vignetteIntensity", offsetof(Cb, vignetteIntensity) },
        { "vignetteSmoothness", offsetof(Cb, vignetteSmoothness) },
        { "vignetteRoundness", offsetof(Cb, vignetteRoundness) },
        { "vignetteColor", offsetof(Cb, vignetteColor) },
        { "filmGrainIntensity", offsetof(Cb, filmGrainIntensity) },
        { "filmGrainResponse", offsetof(Cb, filmGrainResponse) },
        { "chromaticAberration", offsetof(Cb, chromaticAberration) },
        { "lensDistortion", offsetof(Cb, lensDistortion) },
        { "ssaoIntensity", offsetof(Cb, ssaoIntensity) },
        { "customIntensity", offsetof(Cb, customIntensity) },
        { "customBlend", offsetof(Cb, customBlend) },
        { "customParameters", offsetof(Cb, customParameters) },
        { "underwaterStrength", offsetof(Cb, underwaterStrength) },
        { "underwaterDepth", offsetof(Cb, underwaterDepth) },
        { "underwaterColor", offsetof(Cb, underwaterColor) },
        { "underwaterFogDensity", offsetof(Cb, underwaterFogDensity) },
        { "sharpenStrength", offsetof(Cb, sharpenStrength) },
        { "sharpenRadius", offsetof(Cb, sharpenRadius) },
        { "dofFocusDistance", offsetof(Cb, dofFocusDistance) },
        { "dofFocusRange", offsetof(Cb, dofFocusRange) },
        { "dofBlurRadius", offsetof(Cb, dofBlurRadius) },
        { "sepiaIntensity", offsetof(Cb, sepiaIntensity) },
        { "invertIntensity", offsetof(Cb, invertIntensity) },
        { "posterizeLevels", offsetof(Cb, posterizeLevels) },
        { "pixelSize", offsetof(Cb, pixelSize) },
        { "toneMapper", offsetof(Cb, toneMapper) },
        { "dofAperture", offsetof(Cb, dofAperture) },
        { "dofAutoFocus", offsetof(Cb, dofAutoFocus) },
        { "bloomThreshold", offsetof(Cb, bloomThreshold) },
        { "bloomSoftKnee", offsetof(Cb, bloomSoftKnee) },
        { "clarityStrength", offsetof(Cb, clarityStrength) },
        { "clarityRadius", offsetof(Cb, clarityRadius) },
        { "shadowLift", offsetof(Cb, shadowLift) },
        { "highlightCompression", offsetof(Cb, highlightCompression) },
        { "colorFilterIntensity", offsetof(Cb, colorFilterIntensity) },
        { "stencilShadowStrength", offsetof(Cb, stencilShadowStrength) },
        { "colorFilter", offsetof(Cb, colorFilter) },
        { "userBrightness", offsetof(Cb, userBrightness) },
        { "screenFadeColor", offsetof(Cb, screenFadeColor) },
        { "screenFadeAlpha", offsetof(Cb, screenFadeAlpha) },
        { "fogSource", offsetof(Cb, fogSource) },
        { "radialBlur", offsetof(Cb, radialBlur) },
        { "causticsCenterX", offsetof(Cb, causticsCenterX) },
        { "causticsCenterZ", offsetof(Cb, causticsCenterZ) },
        { "causticsHalfExtentX", offsetof(Cb, causticsHalfExtentX) },
        { "causticsHalfExtentZ", offsetof(Cb, causticsHalfExtentZ) },
        { "causticsWaveAmp", offsetof(Cb, causticsWaveAmp) },
        { "causticsWaveFreq", offsetof(Cb, causticsWaveFreq) },
        { "causticsWaveSpeed", offsetof(Cb, causticsWaveSpeed) },
        { "bloomSrcTexel", offsetof(Cb, bloomSrcTexel) },
        { "bloomApplyThreshold", offsetof(Cb, bloomApplyThreshold) },
        { "bloomAdditive", offsetof(Cb, bloomAdditive) },
        { "customParameters2", offsetof(Cb, customParameters2) },
        { "customPassInfo", offsetof(Cb, customPassInfo) },
        { "shockRingCenter", offsetof(Cb, shockRingCenter) },
        { "shockRingRadius", offsetof(Cb, shockRingRadius) },
        { "shockRingWidth", offsetof(Cb, shockRingWidth) },
        { "shockRingAmplitude", offsetof(Cb, shockRingAmplitude) },
        { "rayReflectionEnabled", offsetof(Cb, rayReflectionEnabled) },
        { "reflectionResolveEnabled", offsetof(Cb, reflectionResolveEnabled) },
        { "reflectionSsrEnabled", offsetof(Cb, reflectionSsrEnabled) },
        { "underwaterAbsorption", offsetof(Cb, underwaterAbsorption) },
        { "underwaterOpticalMode", offsetof(Cb, underwaterOpticalMode) },
        { "underwaterScattering", offsetof(Cb, underwaterScattering) },
        { "underwaterPhaseG", offsetof(Cb, underwaterPhaseG) },
        { "underwaterSurfaceY", offsetof(Cb, underwaterSurfaceY) },
        { "underwaterBottomY", offsetof(Cb, underwaterBottomY) },
        { "underwaterMaxDistance", offsetof(Cb, underwaterMaxDistance) },
        { "underwaterLightStrength", offsetof(Cb, underwaterLightStrength) },
        { "underwaterWaveAmplitude", offsetof(Cb, underwaterWaveAmplitude) },
        { "underwaterWaveFrequency", offsetof(Cb, underwaterWaveFrequency) },
        { "underwaterWaveSpeed", offsetof(Cb, underwaterWaveSpeed) },
        { "underwaterDistortion", offsetof(Cb, underwaterDistortion) },
        { "underwaterCenter", offsetof(Cb, underwaterCenter) },
        { "underwaterHalfExtent", offsetof(Cb, underwaterHalfExtent) },
        { "underwaterCosYaw", offsetof(Cb, underwaterCosYaw) },
        { "underwaterSinYaw", offsetof(Cb, underwaterSinYaw) },
        { "underwaterLightSteps", offsetof(Cb, underwaterLightSteps) },
        { "underwaterLightReady", offsetof(Cb, underwaterLightReady) },
        { "waterOpticalDryTiles", offsetof(Cb, waterOpticalDryTiles) },
    } });
}

TEST_F(ConstantBufferLayoutTest, AtmosphereConstantsMatchesHlsl)
{
    using Cb = renderer::AtmosphereCB;
    ExpectMatchesHlsl({ "Common/Constants.hlsli", "AtmosphereConstants", sizeof(Cb), false, {
        { "rayleighScattering", offsetof(Cb, rayleighScattering) },
        { "mieScattering", offsetof(Cb, mieScattering) },
        { "planetRadius", offsetof(Cb, planetRadius) },
        { "atmosphereRadius", offsetof(Cb, atmosphereRadius) },
        { "sunIntensity", offsetof(Cb, sunIntensity) },
        { "mieG", offsetof(Cb, mieG) },
        { "moonEnabled", offsetof(Cb, moonEnabled) },
        { "moonSize", offsetof(Cb, moonSize) },
        { "moonBrightness", offsetof(Cb, moonBrightness) },
        { "starBrightness", offsetof(Cb, starBrightness) },
        { "moonColor", offsetof(Cb, moonColor) },
    } });
}

TEST_F(ConstantBufferLayoutTest, AutoExposureConstantsMatchesHlsl)
{
    using Cb = renderer::AutoExposureCB;
    ExpectMatchesHlsl({ "PostProcess/Color/ExposureCommon.hlsli", "AutoExposureConstants", sizeof(Cb), false, {
        { "exposureMinEV", offsetof(Cb, minEV) },
        { "exposureEvRange", offsetof(Cb, evRange) },
        { "exposureLowPercent", offsetof(Cb, lowPercent) },
        { "exposureHighPercent", offsetof(Cb, highPercent) },
        { "exposureSpeedUp", offsetof(Cb, speedUp) },
        { "exposureSpeedDown", offsetof(Cb, speedDown) },
        { "exposureDeltaTime", offsetof(Cb, deltaTime) },
        { "exposureCompensation", offsetof(Cb, compensation) },
        { "exposureMinEVClamp", offsetof(Cb, minEVClamp) },
        { "exposureMaxEVClamp", offsetof(Cb, maxEVClamp) },
        { "exposureReset", offsetof(Cb, reset) },
    } });
}

TEST_F(ConstantBufferLayoutTest, DecalConstantsMatchesHlsl)
{
    using Cb = renderer::DecalCB;
    ExpectMatchesHlsl({ "Material/Decal/DecalCommon.hlsli", "DecalConstants", sizeof(Cb), false, {
        { "invDecalWorld", offsetof(Cb, invDecalWorld) },
        { "decalTangent", offsetof(Cb, decalTangent) },
        { "decalBitangent", offsetof(Cb, decalBitangent) },
        { "decalNormal", offsetof(Cb, decalNormal) },
        { "decalAlpha", offsetof(Cb, alpha) },
        { "angleFadeStrength", offsetof(Cb, angleFadeStrength) },
        { "angleFadeCos", offsetof(Cb, angleFadeCos) },
        { "decalFlags", offsetof(Cb, flags) },
        { "decalReceiverMask", offsetof(Cb, receiverLayerMask) },
        { "decalFrameScale", offsetof(Cb, frameScale) },
        { "decalFrameIndex", offsetof(Cb, frameIndex) },
    } });
}

TEST_F(ConstantBufferLayoutTest, DecalReceiverConstantsMatchesHlsl)
{
    using Cb = renderer::DecalReceiverCB;
    ExpectMatchesHlsl({ "Material/Decal/DecalMask.hlsl", "DecalReceiverConstants", sizeof(Cb), false, {
        { "receiverLayerEncoded", offsetof(Cb, layerEncoded) },
    } });
}

TEST_F(ConstantBufferLayoutTest, TerrainConstantsMatchesHlsl)
{
    using Cb = renderer::TerrainObjectCB;
    ExpectMatchesHlsl({ "Terrain/TerrainSurface.hlsli", "TerrainCB", sizeof(Cb), false, {
        { "worldMatrix", offsetof(Cb, worldMatrix) },
        { "wvpMatrix", offsetof(Cb, wvpMatrix) },
        { "weather", offsetof(Cb, weather) },
        { "terrainParams", offsetof(Cb, terrainParams) },
        { "layerBufferIndex", offsetof(Cb, layerBufferIndex) },
        { "layerCount", offsetof(Cb, layerCount) },
        { "splatColumns", offsetof(Cb, splatColumns) },
        { "splatRows", offsetof(Cb, splatRows) },
        { "worldInvTranspose", offsetof(Cb, worldInvTranspose) },
        { "grassGroundColor", offsetof(Cb, grassGroundColor) },
        { "grassGroundLod", offsetof(Cb, grassGroundLod) },
        { "grassGroundWaterClip", offsetof(Cb, grassGroundWaterClip) },
    } });
}

TEST_F(ConstantBufferLayoutTest, ParticleRenderConstantsMatchesHlsl)
{
    using Cb = renderer::ParticleRenderCB;
    ExpectMatchesHlsl({ "Rendering/ParticleCommon.hlsli", "ParticleRenderConstants", sizeof(Cb), false, {
        { "gRenderMode", offsetof(Cb, renderMode) },
        { "gStretchedVelocityScale", offsetof(Cb, stretchedVelocityScale) },
        { "gStretchedLengthScale", offsetof(Cb, stretchedLengthScale) },
        { "gSoftParticleFadeDistance", offsetof(Cb, softParticleFadeDistance) },
        { "gSoftParticles", offsetof(Cb, softParticles) },
        { "gMaxParticles", offsetof(Cb, maxParticles) },
        { "gEffectsFlags", offsetof(Cb, effectsFlags) },
        { "gDistortionStrength", offsetof(Cb, distortionStrength) },
        { "gLightingStrength", offsetof(Cb, lightingStrength) },
        { "gEmissiveScale", offsetof(Cb, emissiveScale) },
        { "gMotionVectorStrength", offsetof(Cb, motionVectorStrength) },
        { "gScreenWidth", offsetof(Cb, screenWidth) },
        { "gScreenHeight", offsetof(Cb, screenHeight) },
        { "gSizeAxisScaleX", offsetof(Cb, sizeAxisScaleX) },
        { "gSizeAxisScaleY", offsetof(Cb, sizeAxisScaleY) },
        { "gShadowStrength", offsetof(Cb, shadowStrength) },
        { "gVolumetricSteps", offsetof(Cb, volumetricSteps) },
        { "gVolumetricDensity", offsetof(Cb, volumetricDensity) },
        { "gVolumetricAnisotropy", offsetof(Cb, volumetricAnisotropy) },
        { "gVolumetricNoiseScale", offsetof(Cb, volumetricNoiseScale) },
        { "gGpuSortEnabled", offsetof(Cb, gpuSortEnabled) },
        { "gSelfShadowStrength", offsetof(Cb, selfShadowStrength) },
        { "gSmokeWrap", offsetof(Cb, smokeWrap) },
        { "gSmokeTransmission", offsetof(Cb, smokeTransmission) },
        { "gTintColor", offsetof(Cb, tintColor) },
        { "gSmokeBackScatterPower", offsetof(Cb, smokeBackScatterPower) },
        { "gDistortionChromatic", offsetof(Cb, distortionChromatic) },
        { "gCameraFadeNear", offsetof(Cb, cameraFadeNear) },
        { "gCameraFadeFar", offsetof(Cb, cameraFadeFar) },
        { "gSixWayEmission", offsetof(Cb, sixWayEmission) },
    } });
}

TEST_F(ConstantBufferLayoutTest, TrailConstantsMatchesHlsl)
{
    using Cb = renderer::TrailCB;
    ExpectMatchesHlsl({ "Material/Effects/Trail.hlsl", "TrailConstants", sizeof(Cb), false, {
        { "colorStart", offsetof(Cb, colorStart) },
        { "colorEnd", offsetof(Cb, colorEnd) },
        { "uvScrollSpeed", offsetof(Cb, uvScrollSpeed) },
        { "uvTiling", offsetof(Cb, uvTiling) },
        { "trailTime", offsetof(Cb, time) },
        { "gTrailFlags", offsetof(Cb, flags) },
        { "gGradientColors", offsetof(Cb, gradientColors) },
        { "gGradientTimes", offsetof(Cb, gradientTimes) },
        { "gGradientKeyCount", offsetof(Cb, gradientKeyCount) },
        { "gGradientInterp", offsetof(Cb, gradientInterpolation) },
    } });
}

TEST_F(ConstantBufferLayoutTest, OutlineConstantsMatchesHlsl)
{
    using Cb = renderer::OutlineCB;
    ExpectMatchesHlsl({ "PostProcess/Outline/SelectionOutline.hlsl", "OutlineConstants", sizeof(Cb), false, {
        { "outlineColor", offsetof(Cb, color) },
        { "outlineWidth", offsetof(Cb, width) },
    } });
}

TEST_F(ConstantBufferLayoutTest, ObjectMaskConstantsMatchesHlsl)
{
    using Cb = renderer::ObjectMaskCB;
    ExpectMatchesHlsl({ "Pipeline/Mask/ObjectMask.hlsl", "ObjectMaskConstants", sizeof(Cb), false, {
        { "objectMaskPayload", offsetof(Cb, payload) },
        { "objectMaskFlags", offsetof(Cb, flags) },
    } });
}

TEST_F(ConstantBufferLayoutTest, CookieBlitConstantsMatchesHlsl)
{
    using Cb = renderer::CookieBlitCB;
    ExpectMatchesHlsl({ "Pipeline/Lighting/CookieBlit.hlsl", "CookieBlitConstants", sizeof(Cb), false, {
        { "cookieRotation", offsetof(Cb, cookieRotation) },
        { "cookieSrgb", offsetof(Cb, cookieSrgb) },
    } });
}

TEST_F(ConstantBufferLayoutTest, GpuParticleEmitterConstantsMatchesHlsl)
{
    using Cb = renderer::GpuParticleEmitterCB;
    ExpectMatchesHlsl({ "Material/Effects/ParticleGpuSim.cs.hlsl", "GpuEmitterCB", sizeof(Cb), false, {
        { "gEmitterPos", offsetof(Cb, emitterPos) },
        { "gDeltaTime", offsetof(Cb, deltaTime) },
        { "gGravity", offsetof(Cb, gravity) },
        { "gMaxParticles", offsetof(Cb, maxParticles) },
        { "gColorStart", offsetof(Cb, colorStart) },
        { "gColorEnd", offsetof(Cb, colorEnd) },
        { "gSpawnCount", offsetof(Cb, spawnCount) },
        { "gSpawnOffset", offsetof(Cb, spawnOffset) },
        { "gColorCurvePower", offsetof(Cb, colorCurvePower) },
        { "gFlowCoupling", offsetof(Cb, flowCoupling) },
        { "gSizeStart", offsetof(Cb, sizeStart) },
        { "gSizeEnd", offsetof(Cb, sizeEnd) },
        { "gSizeCurvePower", offsetof(Cb, sizeCurvePower) },
        { "gPad0", offsetof(Cb, pad0) },
        { "gSpriteColumns", offsetof(Cb, spriteColumns) },
        { "gSpriteRows", offsetof(Cb, spriteRows) },
        { "gSpriteStartFrame", offsetof(Cb, spriteStartFrame) },
        { "gSpriteEndFrame", offsetof(Cb, spriteEndFrame) },
        { "gTime", offsetof(Cb, time) },
        { "gNoiseStrength", offsetof(Cb, noiseStrength) },
        { "gNoiseFrequency", offsetof(Cb, noiseFrequency) },
        { "gNoiseSpeed", offsetof(Cb, noiseSpeed) },
        { "gFlowFieldCount", offsetof(Cb, flowFieldCount) },
        { "gFlipbookMode", offsetof(Cb, flipbookMode) },
        { "gFlipbookFramesPerSecond", offsetof(Cb, flipbookFramesPerSecond) },
        { "gPad1", offsetof(Cb, pad1) },
        { "gReservedFlowFields", offsetof(Cb, reservedFlowFields) },
        { "gCurveFlags", offsetof(Cb, curveFlags) },
        { "gSizeCurveKeys01", offsetof(Cb, sizeCurveKeys01) },
        { "gSizeCurveKeys23", offsetof(Cb, sizeCurveKeys23) },
        { "gVelocityCurveKeys01", offsetof(Cb, velocityCurveKeys01) },
        { "gVelocityCurveKeys23", offsetof(Cb, velocityCurveKeys23) },
        { "gGradientTimes", offsetof(Cb, gradientTimes) },
        { "gGradientColors", offsetof(Cb, gradientColors) },
        { "gViewProjection", offsetof(Cb, viewProjection) },
        { "gScreenWidth", offsetof(Cb, screenWidth) },
        { "gScreenHeight", offsetof(Cb, screenHeight) },
        { "gDepthThickness", offsetof(Cb, depthThickness) },
        { "gDepthBounciness", offsetof(Cb, depthBounciness) },
        { "gDepthCollision", offsetof(Cb, depthCollision) },
        { "gDepthResponse", offsetof(Cb, depthResponse) },
        { "gDepthDamping", offsetof(Cb, depthDamping) },
        { "gDepthPad", offsetof(Cb, depthPad) },
        { "gCurveFlags2", offsetof(Cb, curveFlags2) },
        { "gRotationCurveKeys01", offsetof(Cb, rotationCurveKeys01) },
        { "gRotationCurveKeys23", offsetof(Cb, rotationCurveKeys23) },
        { "gDragCurveKeys01", offsetof(Cb, dragCurveKeys01) },
        { "gDragCurveKeys23", offsetof(Cb, dragCurveKeys23) },
        { "gOrbitalAxis", offsetof(Cb, orbitalAxis) },
        { "gOrbitalVelocity", offsetof(Cb, orbitalVelocity) },
        { "gRadialVelocity", offsetof(Cb, radialVelocity) },
        { "gSpriteRandomFlags", offsetof(Cb, spriteRandomFlags) },
        { "gVelocityPad0", offsetof(Cb, velocityPad0) },
        { "gVelocityPad1", offsetof(Cb, velocityPad1) },
        { "gSizeCurveKeys45", offsetof(Cb, sizeCurveKeys45) },
        { "gSizeCurveKeys67", offsetof(Cb, sizeCurveKeys67) },
        { "gVelocityCurveKeys45", offsetof(Cb, velocityCurveKeys45) },
        { "gVelocityCurveKeys67", offsetof(Cb, velocityCurveKeys67) },
        { "gRotationCurveKeys45", offsetof(Cb, rotationCurveKeys45) },
        { "gRotationCurveKeys67", offsetof(Cb, rotationCurveKeys67) },
        { "gDragCurveKeys45", offsetof(Cb, dragCurveKeys45) },
        { "gDragCurveKeys67", offsetof(Cb, dragCurveKeys67) },
        { "gGradientTimes47", offsetof(Cb, gradientTimes47) },
        { "gGradientColors47", offsetof(Cb, gradientColors47) },
        { "gCurveKeyCounts", offsetof(Cb, curveKeyCounts) },
        { "gCurveModes", offsetof(Cb, curveModes) },
        { "gGradientMeta", offsetof(Cb, gradientMeta) },
    } });
}

TEST_F(ConstantBufferLayoutTest, WaterConstantsMatchesHlsl)
{
    using Cb = renderer::WaterCB;
    ExpectMatchesHlsl({ "Water/WaterSurface.hlsli", "WaterCB", sizeof(Cb), false, {
        { "g_worldMatrix", offsetof(Cb, worldMatrix) },
        { "g_wvpMatrix", offsetof(Cb, wvpMatrix) },
        { "g_shallowColorDepth", offsetof(Cb, shallowColorDepth) },
        { "g_deepColorDepth", offsetof(Cb, deepColorDepth) },
        { "g_surfaceParams", offsetof(Cb, surfaceParams) },
        { "g_normalParams", offsetof(Cb, normalParams) },
        { "g_timeParams", offsetof(Cb, timeParams) },
        { "g_foamParams", offsetof(Cb, foamParams) },
        { "g_refractionFlowParams", offsetof(Cb, refractionFlowParams) },
        { "g_waveDir", offsetof(Cb, waveDir) },
        { "g_waveParams", offsetof(Cb, waveParams) },
        { "g_detailParams", offsetof(Cb, detailParams) },
        { "g_sssParams", offsetof(Cb, sssParams) },
        { "g_reflectParams", offsetof(Cb, reflectParams) },
        { "g_flowParams", offsetof(Cb, flowParams) },
        { "g_waveShapeParams", offsetof(Cb, waveShapeParams) },
        { "g_surfaceFlowA", offsetof(Cb, surfaceFlowA) },
        { "g_surfaceFlowB", offsetof(Cb, surfaceFlowB) },
        { "g_surfaceFlowC", offsetof(Cb, surfaceFlowC) },
        { "g_surfaceFlowD", offsetof(Cb, surfaceFlowD) },
        { "g_surfaceFlowE", offsetof(Cb, surfaceFlowE) },
        { "g_gridParams", offsetof(Cb, gridParams) },
        { "g_patchRect", offsetof(Cb, patchRect) },
        { "g_patchCellSize", offsetof(Cb, patchCellSize) },
        { "g_patchEdgeCellSize", offsetof(Cb, patchEdgeCellSize) },
        { "g_patchCornerCellSize", offsetof(Cb, patchCornerCellSize) },
        { "g_crestFoamParams", offsetof(Cb, crestFoamParams) },
        { "g_foamColorRoughness", offsetof(Cb, foamColorRoughness) },
        { "g_farOceanParams", offsetof(Cb, farOceanParams) },
        { "g_terrainInfoParams", offsetof(Cb, terrainInfoParams) },
        { "g_wavePhasePacked", offsetof(Cb, wavePhasePacked) },
        { "g_waveControls", offsetof(Cb, waveControls) },
        { "g_absorptionCoefficients", offsetof(Cb, absorptionCoefficients) },
        { "g_scatteringCoefficients", offsetof(Cb, scatteringCoefficients) },
        { "g_opticalParams", offsetof(Cb, opticalParams) },
        { "g_patchMorphView", offsetof(Cb, patchMorphView) },
        { "g_patchMorphForward", offsetof(Cb, patchMorphForward) },
        { "g_patchMorphMetric", offsetof(Cb, patchMorphMetric) },
        { "g_patchMorphParams", offsetof(Cb, patchMorphParams) },
        { "g_patchMorphCellSize", offsetof(Cb, patchMorphCellSize) },
        { "g_waveDepthParams", offsetof(Cb, waveDepthParams) },
        { "g_horizonPatchDomain", offsetof(Cb, horizonPatchDomain) },
        { "g_terrainDomain", offsetof(Cb, terrainDomain) },
        { "g_riverHorizonCaps", offsetof(Cb, riverHorizonCaps) },
        { "g_waterfallSeams", offsetof(Cb, waterfallSeams) },
        { "g_materialBlendMouth", offsetof(Cb, materialBlendMouth) },
        { "g_horizonWaveSeams", offsetof(Cb, horizonWaveSeams) },
        { "g_horizonLinkedRiverMedia", offsetof(Cb, horizonLinkedRiverMedia) },
        { "g_materialBlendTarget", offsetof(Cb, materialBlendTarget) },
        { "g_riverWaveParams", offsetof(Cb, riverWaveParams) },
        { "g_riverWaveRocks", offsetof(Cb, riverWaveRocks) },
    } });
}

TEST_F(ConstantBufferLayoutTest, WaterEffectConstantsMatchesHlsl)
{
    using Cb = renderer::WaterEffectParams;
    ExpectMatchesHlsl({ "Water/WaterStandardAppearance.hlsli", "MaterialConstants", sizeof(Cb), false, {
        { "rimGlowStrength", offsetof(Cb, rimGlowStrength) },
        { "minShallowAlpha", offsetof(Cb, minShallowAlpha) },
        { "specularStrength", offsetof(Cb, specularStrength) },
        { "skyReflectTint", offsetof(Cb, skyReflectTint) },
        { "rippleRingColor", offsetof(Cb, rippleRingColor) },
        { "rippleRingStrength", offsetof(Cb, rippleRingStrength) },
    } });
}

TEST_F(ConstantBufferLayoutTest, DecalMaterialConstantsMatchesHlsl)
{
    using Cb = renderer::DecalMaterialCB;
    ExpectMatchesHlsl({ "Material/Decal/Decal.hlsl", "MaterialConstants", sizeof(Cb), true, {
        { "albedoTint", offsetof(Cb, albedoTint) },
        { "emissiveColor", offsetof(Cb, emissiveColor) },
        { "emissiveScale", offsetof(Cb, emissiveScale) },
        { "uvTiling", offsetof(Cb, uvTiling) },
        { "uvOffset", offsetof(Cb, uvOffset) },
        { "normalStrength", offsetof(Cb, normalStrength) },
        { "textureMask", offsetof(Cb, textureMask) },
    } });
}

TEST_F(ConstantBufferLayoutTest, ClusterLightMacrosMatchCpp)
{
    HlslShaderSource source(FBZZ_GRAPHICS_SHADER_ROOT);
    ASSERT_TRUE(source.Load("Common/ClusterConstants.hlsli"));
    ExpectMacroEquals(source, "FBZZ_CLUSTER_GRID_X", renderer::kClusterGridX);
    ExpectMacroEquals(source, "FBZZ_CLUSTER_GRID_Y", renderer::kClusterGridY);
    ExpectMacroEquals(source, "FBZZ_CLUSTER_GRID_Z", renderer::kClusterGridZ);
    ExpectMacroEquals(source, "FBZZ_CLUSTER_COUNT", renderer::kClusterCount);
    ExpectMacroEquals(source, "FBZZ_MAX_LIGHTS_PER_CLUSTER", renderer::kMaxLightsPerCluster);
    ExpectMacroEquals(source, "FBZZ_CLUSTER_STRIDE", renderer::kClusterStride);
    ExpectMacroEquals(source, "FBZZ_MAX_PUNCTUAL_LIGHTS", renderer::kMaxPunctualLights);
    ExpectMacroEquals(source, "FBZZ_MANY_LIGHT_POOL_SIZE", renderer::MANY_LIGHT_POOL_SIZE);
    ExpectMacroEquals(source, "FBZZ_LIGHT_TYPE_POINT", static_cast<int64_t>(renderer::PunctualLightType::Point));
    ExpectMacroEquals(source, "FBZZ_LIGHT_TYPE_SPOT", static_cast<int64_t>(renderer::PunctualLightType::Spot));
    ExpectMacroEquals(source, "FBZZ_LIGHT_TYPE_AREA", static_cast<int64_t>(renderer::PunctualLightType::Area));
    ExpectMacroEquals(source, "FBZZ_LIGHT_TYPE_SPHERE", static_cast<int64_t>(renderer::PunctualLightType::Sphere));
    ExpectMacroEquals(source, "FBZZ_LIGHT_TYPE_TUBE", static_cast<int64_t>(renderer::PunctualLightType::Tube));
    ExpectMacroEquals(source, "FBZZ_LIGHT_MODE_LEGACY", static_cast<int64_t>(renderer::ClusterLightMode::Legacy));
    ExpectMacroEquals(source, "FBZZ_LIGHT_MODE_LINEAR", static_cast<int64_t>(renderer::ClusterLightMode::Linear));
    ExpectMacroEquals(source, "FBZZ_LIGHT_MODE_CLUSTERED", static_cast<int64_t>(renderer::ClusterLightMode::Clustered));
    ExpectMacroEquals(source, "FBZZ_LIGHT_MODE_SAMPLED", static_cast<int64_t>(renderer::ClusterLightMode::SAMPLED));
}

TEST_F(ConstantBufferLayoutTest, PunctualShadowAndLegacyLightMacrosMatchCpp)
{
    HlslShaderSource shadowSource(FBZZ_GRAPHICS_SHADER_ROOT);
    ASSERT_TRUE(shadowSource.Load("Common/PunctualShadowConstants.hlsli"));
    ExpectMacroEquals(shadowSource, "FBZZ_MAX_PUNCTUAL_SHADOWS", renderer::kMaxPunctualShadows);
    ExpectMacroEquals(shadowSource, "FBZZ_MAX_LIGHT_COOKIES", renderer::kMaxLightCookies);
    ExpectMacroEquals(shadowSource, "FBZZ_LEGACY_SPOT_SLOT_BASE", renderer::kLegacySpotSlotBase);
    ExpectMacroEquals(shadowSource, "FBZZ_MAX_LEGACY_SHAPED_LIGHTS", renderer::kMaxLegacyShapedLights);
    ExpectMacroEquals(shadowSource, "FBZZ_LEGACY_SHAPED_STRIDE", renderer::kLegacyShapedLightStride);

    HlslShaderSource lightSource(FBZZ_GRAPHICS_SHADER_ROOT);
    ASSERT_TRUE(lightSource.Load("Common/LightConstants.hlsli"));
    ExpectMacroEquals(lightSource, "MAX_POINT_LIGHTS", renderer::kLegacySpotSlotBase);
    int64_t pointLights = 0;
    int64_t spotLights = 0;
    ASSERT_TRUE(lightSource.ResolveMacro("MAX_POINT_LIGHTS", pointLights));
    ASSERT_TRUE(lightSource.ResolveMacro("MAX_SPOT_LIGHTS", spotLights));
    EXPECT_EQ(pointLights + spotLights, renderer::kMaxLegacyPunctualLights);
}

TEST_F(ConstantBufferLayoutTest, ShadowCascadeMacroMatchesCpp)
{
    HlslShaderSource source(FBZZ_GRAPHICS_SHADER_ROOT);
    ASSERT_TRUE(source.Load("Common/ShadowConstants.hlsli"));
    ExpectMacroEquals(source, "FBZZ_MAX_SHADOW_CASCADES", renderer::kMaxShadowCascades);
}

TEST_F(ConstantBufferLayoutTest, ParticleFlagMacrosMatchCpp)
{
    HlslShaderSource source(FBZZ_GRAPHICS_SHADER_ROOT);
    ASSERT_TRUE(source.Load("Rendering/ParticleCommon.hlsli"));
    ExpectMacroEquals(source, "FBZZ_PFX_DISTORTION", renderer::kParticleFxDistortion);
    ExpectMacroEquals(source, "FBZZ_PFX_SIX_WAY", renderer::kParticleFxSixWay);
    ExpectMacroEquals(source, "FBZZ_PFX_MOTION_VECTOR", renderer::kParticleFxMotionVector);
    ExpectMacroEquals(source, "FBZZ_PFX_RECEIVE_SHADOW", renderer::kParticleFxReceiveShadow);
    ExpectMacroEquals(source, "FBZZ_PFX_VOLUMETRIC", renderer::kParticleFxVolumetric);
    ExpectMacroEquals(source, "FBZZ_PFX_PREMULTIPLIED", renderer::kParticleFxPremultiplied);
    ExpectMacroEquals(source, "FBZZ_PFX_SRGB_TEXTURE", renderer::kParticleFxSrgbTexture);
    ExpectMacroEquals(source, "FBZZ_PFX_DISTORTION_MAP", renderer::kParticleFxDistortionMap);
    ExpectMacroEquals(source, "FBZZ_PFX_PUNCTUAL", renderer::kParticleFxPunctual);
    ExpectMacroEquals(source, "FBZZ_PFX_SIX_WAY_MAPS", renderer::kParticleFxSixWayMaps);
    ExpectMacroEquals(source, "FBZZ_PFX_ADDITIVE", renderer::kParticleFxAdditive);
    ExpectMacroEquals(source, "FBZZ_PFX_SIX_WAY_COLOR_MAPS", renderer::kParticleFxSixWayColorMaps);
    ExpectMacroEquals(source, "FBZZ_PFX_HEAVY_FEATURES", renderer::kParticleFxHeavyFeatures);
    ExpectMacroEquals(source, "FBZZ_PALPHA_SHIFT", renderer::kParticleAlphaShift);
    ExpectMacroEquals(source, "FBZZ_PALPHA_MASK", renderer::kParticleAlphaMask);
}

TEST_F(ConstantBufferLayoutTest, ExposureHistogramMacroMatchesCpp)
{
    HlslShaderSource source(FBZZ_GRAPHICS_SHADER_ROOT);
    ASSERT_TRUE(source.Load("PostProcess/Color/ExposureCommon.hlsli"));
    ExpectMacroEquals(source, "FBZZ_EXPOSURE_BINS", renderer::kExposureHistogramBins);
}

}
}
