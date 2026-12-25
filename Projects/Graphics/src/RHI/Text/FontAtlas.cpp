/// @file    FontAtlas.cpp
/// @brief   BMFont テキスト形式 / 旧独自形式の .fnt パースとページテクスチャのロード
/// @author  Hasegawa Jin
/// @date    2026-06-02
/// @note AngelCode BMFont テキスト形式と、gen_font_atlas.py が吐く旧独自形式 (互換維持) の両方を読み、
/// @note 旧形式は「均一セルの BMFont」に正規化して 1 本の描画パスに通す (焼き直せないフォントがあるため)。
/// @note 画素がカバレッジか距離場かを .fnt に書かせないのは、UIText.hlsl の 1px AA 式が両方を
/// @note       そのまま扱え、描画側に分岐先が無いため (`FontAtlas.hpp` 参照)。
#include <Graphics/RHI/Text/FontAtlas.hpp>
#include <Graphics/RHI/Text/DynamicFontSource.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/Utf8.hpp>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

namespace {

/// @note 空白文字か。BMFont 行のトークン区切り判定に使う。
bool IsSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/// @brief 行頭の空白を読み飛ばしつつ、次のトークン (空白まで) を返す。
/// @note string_view は文字列をコピーせず「どこからどこまで」だけを指す軽い参照。offset は読み進めた位置で、呼ぶたびに更新される。
std::string_view NextToken(std::string_view line, std::size_t& offset)
{
    while (offset < line.size() && IsSpace(line[offset])) {
        ++offset;
    }
    const std::size_t start = offset;
    while (offset < line.size() && !IsSpace(line[offset])) {
        ++offset;
    }
    return line.substr(start, offset - start);
}

/// @brief 1 行の中から、次の「キー=値」(BMFont の `key=value`) を 1 組読み取る。読み取った分だけ offset を進める。
/// @return 取り出せなければ false。
/// @note 値がダブルクォートで囲まれていれば、中の空白も含めて 1 つの値とする (例: face="Noto Sans JP")。
bool NextAttribute(std::string_view line,
                   std::size_t&     offset,
                   std::string_view& key,
                   std::string_view& value)
{
    while (offset < line.size() && IsSpace(line[offset])) {
        ++offset;
    }
    if (offset >= line.size()) {
        return false;
    }

    const std::size_t keyStart = offset;
    while (offset < line.size() && line[offset] != '=' && !IsSpace(line[offset])) {
        ++offset;
    }
    key = line.substr(keyStart, offset - keyStart);

    // '=' が無い単独トークンは属性ではない (値なしフラグ)。空の値で返す。
    if (offset >= line.size() || line[offset] != '=') {
        value = {};
        return !key.empty();
    }
    // '=' を消費
    ++offset;

    if (offset < line.size() && line[offset] == '"') {
        // 開きクォートを消費
        ++offset;
        const std::size_t valueStart = offset;
        while (offset < line.size() && line[offset] != '"') {
            ++offset;
        }
        value = line.substr(valueStart, offset - valueStart);
        // 閉じクォートを消費
        if (offset < line.size()) {
            ++offset;
        }
    } else {
        const std::size_t valueStart = offset;
        while (offset < line.size() && !IsSpace(line[offset])) {
            ++offset;
        }
        value = line.substr(valueStart, offset - valueStart);
    }
    return !key.empty();
}

/// @brief 文字列を整数に変換する。変換できなければ 0。
/// @note std::stoi は不正入力で例外を投げるが、AGENTS.md で throw は禁止。strtol は失敗時に 0 を返すだけで済む。
/// @note string_view は終端の '\0' が保証されないため、いったん std::string にコピーしてから変換する。
long ToLong(std::string_view s)
{
    const std::string buffer(s);
    return std::strtol(buffer.c_str(), nullptr, 10);
}

/// @brief 文字列を小数に変換する。理由と方法は ToLong と同じ。
float ToFloat(std::string_view s)
{
    const std::string buffer(s);
    return std::strtof(buffer.c_str(), nullptr);
}

/// @brief パスからディレクトリ部分 (末尾の区切りを含まない) を取り出す。区切りが無ければ空文字列を返す。
/// @note ページ画像は .fnt からの相対パスで書かれているので、.fnt のあるフォルダーを取り出すのに使う。
std::string DirectoryOf(const std::string& path)
{
    const std::size_t slash = path.find_last_of("/\\");
    if (slash == std::string::npos) {
        return {};
    }
    return path.substr(0, slash);
}

/// @brief 最初の意味のある行 (空行と \# で始まるコメントを除く) の先頭の語を見て、BMFont 形式かを判定する。
bool LooksLikeBMFont(const std::string& fntText)
{
    // 1 行ずつ読み、先頭の語 (common / page / char / kerning) ごとに処理を分ける。
    std::istringstream stream(fntText);
    std::string        line;
    while (std::getline(stream, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }

        std::size_t            offset = 0;
        const std::string_view tag    = NextToken(line, offset);
        if (tag.empty()) {
            continue;
        }

        return tag == "info" || tag == "common" || tag == "page"
            || tag == "chars" || tag == "char";
    }
    return false;
}

/// @brief 動的アトラスへ焼く解像度の段 (em px、昇順)。要求サイズを、これらのうち以上で最小の値へ丸める。
/// @note 48 を含む理由: 既存の静的アトラスが 48px 生成であり、fontSize は行高さ基準で正規化されるため、この段では静的/動的フォントで線の太さの印象が揃う。
/// @note 実質すべての既定サイズ (fontSize 36〜48) が等倍で 48 の段へ落ちる。
/// @note 段の粗さ: 細かいほど要求解像度に近づくがアトラス実体も増える。1 段の差は最大 1.5 倍で、SDF の縮小耐性 (padding 4px ぶん) に十分収まる。
constexpr float RASTER_PIXEL_HEIGHT_STEPS[] = {
    24.0f, 32.0f, 48.0f, 64.0f, 96.0f, 128.0f, 192.0f, 256.0f
};

} // namespace

/// @brief 自分で作ったページ (テクスチャ) だけを、それぞれの持ち主のリソース管理へ返して、一覧を空にする。
/// @note 持ち主がすでに終了していれば返さない。
/// @note 静的モードのページは TextureStore のパスキャッシュが他の利用者と共有しているので、返さずに手放す。返すと、同じフォントを使う別の画面の文字まで消える。
void FontAtlas::ReleaseOwnedPages()
{
    const bool ownsPages = m_dynamic != nullptr;
    if (ownsPages) {
        for (const auto page : m_pages) {
            if (auto* owner = ResourceLifetime::FindOwner(page.owner)) {
                owner->Release(page);
            }
        }
    }
    m_pages.clear();
}

/// @name 既定の構築・ムーブ構築
FontAtlas::FontAtlas()                                  = default;
FontAtlas::FontAtlas(FontAtlas&&) noexcept              = default;

/// @brief 壊れるとき、自分で作ったページを解放する。
FontAtlas::~FontAtlas()
{
    ReleaseOwnedPages();
}

/// @brief ムーブ代入。自分の古いページを先に手放してから、相手の中身を引き継ぐ。
/// @note メンバーを足したらここにも足すこと (既定のムーブに任せられないのは、上書きされる側のページを先に返す必要があるため)。
/// @note ページを所有しているかは m_dynamic の有無で決まるので、m_dynamic を上書きする前に手放す。
FontAtlas& FontAtlas::operator=(FontAtlas&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    // 上書きされる側のページを先に返す。ムーブ代入で «元のページを捨てる» のは
    // フォントを焼き直したときに通る (同じキーへ新しいアトラスを入れ直す)。
    ReleaseOwnedPages();

    m_pages           = std::move(other.m_pages);
    m_glyphs          = std::move(other.m_glyphs);
    m_kernings        = std::move(other.m_kernings);
    m_dynamic         = std::move(other.m_dynamic);
    m_lineHeight      = other.m_lineHeight;
    m_base            = other.m_base;
    m_fallbackAdvance = other.m_fallbackAdvance;
    other.m_pages.clear();
    return *this;
}

/// @brief パスの拡張子が .ttf / .ttc / .otf (フォントそのもの) か。大文字小文字は区別しない。
bool FontAtlas::IsDynamicFontPath(const std::string& path)
{
    const std::size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) {
        return false;
    }

    std::string ext = path.substr(dot);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return ext == ".ttf" || ext == ".ttc" || ext == ".otf";
}

/// @brief 希望の文字の高さ (px) を、用意した解像度の段のうち、それ以上で最小のものへ丸める。最大を超えるときは最大の段にする。
float FontAtlas::ResolveRasterPixelHeight(float desiredPixelHeight)
{
    float largest = RASTER_PIXEL_HEIGHT_STEPS[0];
    for (const float step : RASTER_PIXEL_HEIGHT_STEPS) {
        largest = step;
        if (desiredPixelHeight <= step) {
            return step;
        }
    }
    return largest;
}

/// @brief フォントを読み込み、GPU のテクスチャも作る。成功すれば true。
bool FontAtlas::Load(const std::string& path, ResourceManager& resources, float rasterPixelHeight)
{
    return LoadImpl(path, &resources, rasterPixelHeight);
}

/// @brief 文字の寸法の情報だけを読み込む (GPU のテクスチャは作らない)。
/// @note 画面に出さず、レイアウトの計算だけが要るときに使う。
bool FontAtlas::LoadMetrics(const std::string& path, float rasterPixelHeight)
{
    return LoadImpl(path, nullptr, rasterPixelHeight);
}

/// @brief 動的フォントで、文字列に含まれる文字の送り幅だけを先に登録する (画像は作らない)。レイアウト計算用。
void FontAtlas::PrepareTextMetrics(std::string_view utf8Text)
{
    if (!m_dynamic) {
        return;
    }
    std::size_t offset = 0;
    while (offset < utf8Text.size()) {
        const char32_t code = util::Utf8::Decode(utf8Text, offset);
        if (code == 0 || code == U'\n' || m_glyphs.contains(code)) {
            continue;
        }
        FontGlyph glyph{};
        glyph.advance = m_dynamic->GetAdvance(code);
        m_glyphs.emplace(code, glyph);
    }
}

/// @brief 読み込みの本体。resources が null なら GPU のテクスチャを作らない。
/// @note フォントファイルなら動的モード、そうでなければ .fnt (BMFont か旧形式) を読む。
bool FontAtlas::LoadImpl(const std::string& path, ResourceManager* resources, float rasterPixelHeight)
{
    // TTF/TTC/OTF を直接指定された場合は動的モード。日本語フォントは字種が多く
    // 静的アトラスに載せきれないため、`.ttf` を fontPath に書けばそのまま出る導線を用意する。
    if (IsDynamicFontPath(path)) {
        return LoadDynamic(path, rasterPixelHeight);
    }

    // .fnt を先に読み、BMFont か旧形式かを判別して解析する。最後に、行の高さとグリフの有無を確かめる (どちらかが無ければ使えない)。
    const std::string basePath = path;
    const std::string fntPath  = basePath + ".fnt";

    // 旧実装から順序を変更: BMFont はページ PNG のファイル名を .fnt 内の
    // `page ... file="..."` で宣言するため、テクスチャより先にメタデータを読む必要がある。
    std::string fntText;
    if (!util::file_io::ReadText(fntPath, fntText)) {
        FBZZ_LOG_ERROR("FontAtlas: failed to load FNT file: %s", fntPath.c_str());
        return false;
    }

    const bool parsed = LooksLikeBMFont(fntText)
        ? ParseBMFont(fntText, fntPath, resources)
        : ParseLegacy(fntText, basePath, resources);

    if (!parsed) {
        return false;
    }

    if (m_lineHeight <= 0.0f) {
        FBZZ_LOG_ERROR("FontAtlas: lineHeight is missing or zero: %s", fntPath.c_str());
        return false;
    }
    if (m_glyphs.empty()) {
        FBZZ_LOG_ERROR("FontAtlas: no glyphs were parsed: %s", fntPath.c_str());
        return false;
    }
    return true;
}

namespace {
/// BMFont の `common` 行から読む、行の高さ・ベースライン・アトラスの寸法。
struct BmCommon {
    float lineHeight = 0.0f;  ///< 行の高さ [px]。
    float base = 0.0f;        ///< ベースラインの位置 [px]。
    float scaleW = 0.0f;      ///< アトラスの幅 [px]。char の x/width を UV へ正規化するのに使う。
    float scaleH = 0.0f;      ///< アトラスの高さ [px]。char の y/height を UV へ正規化するのに使う。
};

/// BMFont の `kerning` 行から読む、文字の組とカーニング量。
struct BmKerning {
    char32_t first = 0;   ///< 前の文字。
    char32_t second = 0;  ///< 後の文字。
    float amount = 0.0f;  ///< 詰める量 [px]。0 なら登録しない。
};

/// 1 行の「キー=値」を順にすべて読み、1 組ごとに visit(key, value) を呼ぶ。
template <typename Visitor>
void ForEachAttribute(std::string_view line, std::size_t& offset, Visitor&& visit)
{
    std::string_view key, value;
    while (NextAttribute(line, offset, key, value)) {
        visit(key, value);
    }
}

/// `common` 行を読んで、行の高さ・ベースライン・アトラスの寸法を common へ入れる。
void ParseCommonLine(std::string_view line, std::size_t& offset, BmCommon& common)
{
    ForEachAttribute(line, offset, [&](std::string_view key, std::string_view value) {
        if (key == "lineHeight") {
            common.lineHeight = ToFloat(value);
        } else if (key == "base") {
            common.base = ToFloat(value);
        } else if (key == "scaleW") {
            common.scaleW = ToFloat(value);
        } else if (key == "scaleH") {
            common.scaleH = ToFloat(value);
        }
    });
}

/// `page` 行を読んで、ページ画像のファイル名を pageFiles の id 番目へ入れる。
/// ページ番号は宣言順とは限らないため、id をインデックスとして疎に埋める。
void ParsePageLine(std::string_view line, std::size_t& offset, std::vector<std::string>& pageFiles)
{
    int id = 0;
    std::string file;
    ForEachAttribute(line, offset, [&](std::string_view key, std::string_view value) {
        if (key == "id") {
            id = static_cast<int>(ToLong(value));
        } else if (key == "file") {
            file = std::string(value);
        }
    });
    if (id < 0 || file.empty()) {
        return;
    }
    if (static_cast<std::size_t>(id) >= pageFiles.size()) {
        pageFiles.resize(static_cast<std::size_t>(id) + 1);
    }
    pageFiles[static_cast<std::size_t>(id)] = file;
}

/// `char` 行の、そのまま浮動小数のメンバーへ入れるキーの対応表。
struct GlyphFloatField {
    std::string_view key;      ///< .fnt のキー名。
    float FontGlyph::* member; ///< 値を入れる FontGlyph のメンバー。
};
constexpr GlyphFloatField GLYPH_FLOAT_FIELDS[] = {
    {"width", &FontGlyph::width}, {"height", &FontGlyph::height},
    {"xoffset", &FontGlyph::xOffset}, {"yoffset", &FontGlyph::yOffset},
    {"xadvance", &FontGlyph::advance},
};

/// `char` 行を読んで、グリフ 1 つ分を作る。文字コードは code へ返す。
/// UV は char の画素矩形をアトラス寸法で割って求める (寸法が分かっているときだけ)。
FontGlyph ParseCharLine(std::string_view line, std::size_t& offset, const BmCommon& common, char32_t& code)
{
    code = 0;
    FontGlyph glyph{};
    float x = 0.0f, y = 0.0f;
    ForEachAttribute(line, offset, [&](std::string_view key, std::string_view value) {
        if (key == "id") {
            code = static_cast<char32_t>(ToLong(value));
        } else if (key == "x") {
            x = ToFloat(value);
        } else if (key == "y") {
            y = ToFloat(value);
        } else if (key == "page") {
            glyph.page = static_cast<int>(ToLong(value));
        }
        for (const GlyphFloatField& field : GLYPH_FLOAT_FIELDS) {
            if (key == field.key) {
                glyph.*field.member = ToFloat(value);
            }
        }
    });
    if (common.scaleW > 0.0f && common.scaleH > 0.0f) {
        glyph.u0 = x / common.scaleW;
        glyph.v0 = y / common.scaleH;
        glyph.u1 = (x + glyph.width)  / common.scaleW;
        glyph.v1 = (y + glyph.height) / common.scaleH;
    }
    return glyph;
}

/// `kerning` 行を読んで、文字の組とカーニング量を返す。
BmKerning ParseKerningLine(std::string_view line, std::size_t& offset)
{
    BmKerning kerning;
    ForEachAttribute(line, offset, [&](std::string_view key, std::string_view value) {
        if (key == "first") {
            kerning.first = static_cast<char32_t>(ToLong(value));
        } else if (key == "second") {
            kerning.second = static_cast<char32_t>(ToLong(value));
        } else if (key == "amount") {
            kerning.amount = ToFloat(value);
        }
    });
    return kerning;
}

/// ページ PNG を読み込んで pages へ積む。PNG は .fnt からの相対パスで書かれているので、.fnt のディレクトリを前置する。
/// resources が無ければ、読み込まずに無効なハンドルを積む (空のファイル名は Null)。
void LoadBMFontPages(ResourceManager* resources, const std::string& directory, const std::vector<std::string>& pageFiles,
                     std::vector<ResourceHandle<TextureTag>>& pages)
{
    pages.reserve(pageFiles.size());
    for (const std::string& file : pageFiles) {
        if (file.empty()) {
            pages.push_back(ResourceHandle<TextureTag>::Null());
            continue;
        }
        const std::string pngPath = directory.empty() ? file : directory + "/" + file;
        ResourceHandle<TextureTag> texture = resources ? resources->Textures().Load(pngPath) : ResourceHandle<TextureTag>{};
        if (resources && !texture.IsValid()) {
            FBZZ_LOG_ERROR("FontAtlas: failed to load page texture: %s", pngPath.c_str());
        }
        pages.push_back(texture);
    }
}
} // namespace

/// @brief BMFont 形式の .fnt を解析して、共通情報・ページ・グリフ・カーニングを登録し、ページ画像を読み込む。
bool FontAtlas::ParseBMFont(const std::string& fntText,
                            const std::string& fntPath,
                            ResourceManager*   resources)
{
    // common 行が無いときに以前の値を残すため、今の行高さとベースラインから始める。
    BmCommon common;
    common.lineHeight = m_lineHeight;
    common.base       = m_base;
    std::vector<std::string> pageFiles;

    // 1 行ずつ読み、先頭の語 (common / page / char / kerning) ごとに処理を分ける。
    std::istringstream stream(fntText);
    std::string        line;
    while (std::getline(stream, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        std::size_t            offset = 0;
        const std::string_view tag    = NextToken(line, offset);
        if (tag == "common") {
            ParseCommonLine(line, offset, common);
        } else if (tag == "page") {
            ParsePageLine(line, offset, pageFiles);
        } else if (tag == "char") {
            char32_t code = 0;
            const FontGlyph glyph = ParseCharLine(line, offset, common, code);
            m_glyphs[code] = glyph;
        } else if (tag == "kerning") {
            const BmKerning kerning = ParseKerningLine(line, offset);
            if (kerning.amount != 0.0f) {
                m_kernings[MakeKerningKey(kerning.first, kerning.second)] = kerning.amount;
            }
        }
    }
    m_lineHeight = common.lineHeight;
    m_base       = common.base;

    if (common.scaleW <= 0.0f || common.scaleH <= 0.0f) {
        FBZZ_LOG_ERROR("FontAtlas: common scaleW/scaleH missing: %s", fntPath.c_str());
        return false;
    }
    if (pageFiles.empty()) {
        FBZZ_LOG_ERROR("FontAtlas: no page declaration found: %s", fntPath.c_str());
        return false;
    }
    LoadBMFontPages(resources, DirectoryOf(fntPath), pageFiles, m_pages);

    // 未登録グリフの送り幅は半角スペースを基準にする。無ければ行高さの 1/4。
    if (const FontGlyph* space = GetGlyph(U' '); space && space->advance > 0.0f) {
        m_fallbackAdvance = space->advance;
    }
    else {
        m_fallbackAdvance = m_lineHeight * 0.25f;
    }
    return true;
}

/// @brief 旧独自形式の .fnt を解析する。単一ページで、すべてのグリフが同じ大きさのセルを持つ形式。
bool FontAtlas::ParseLegacy(const std::string& fntText,
                            const std::string& basePath,
                            ResourceManager*   resources)
{
    // 旧形式は単一ページ固定で、テクスチャ名は basePath + ".png"。
    const std::string pngPath = basePath + ".png";
    ResourceHandle<TextureTag> texture = resources ? resources->Textures().Load(pngPath) : ResourceHandle<TextureTag>{};
    if (resources && !texture.IsValid()) {
        FBZZ_LOG_ERROR("FontAtlas: failed to load texture: %s", pngPath.c_str());
        return false;
    }
    m_pages.push_back(texture);

    // 旧形式は全グリフが同じセルを占めるため、cell_w / line_height を
    // そのまま各グリフの width / height として展開する。
    float cellW = 0.0f;

    struct LegacyGlyph {
        char32_t code;
        FontGlyph glyph;
    };
    std::vector<LegacyGlyph> pending;

    std::istringstream stream(fntText);
    std::string        line;
    while (std::getline(stream, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }

        std::istringstream lineStream(line);
        std::string        token;
        lineStream >> token;

        if (token == "line_height") {
            lineStream >> m_lineHeight;
        } else if (token == "base") {
            lineStream >> m_base;
        } else if (token == "cell_w") {
            lineStream >> cellW;
        } else if (token == "glyph") {
            int   code = 0;
            float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f, advance = 0.0f;
            lineStream >> code >> u0 >> v0 >> u1 >> v1 >> advance;

            FontGlyph glyph{};
            glyph.u0      = u0;
            glyph.v0      = v0;
            glyph.u1      = u1;
            glyph.v1      = v1;
            glyph.advance = advance;
            glyph.page    = 0;
            // width / height は cell_w / line_height を読み終えてから埋める
            pending.push_back({ static_cast<char32_t>(code), glyph });
        }
    }

    // cell_w/line_height が glyph 行より後ろに現れても正しく展開できるよう、
    // グリフ矩形の確定は全行読み終えた後に回している。
    for (LegacyGlyph& entry : pending) {
        entry.glyph.width   = cellW;
        entry.glyph.height  = m_lineHeight;
        entry.glyph.xOffset = 0.0f;
        entry.glyph.yOffset = 0.0f;
        m_glyphs[entry.code] = entry.glyph;
    }

    // 旧 UISystem は未登録グリフに cellW * 0.5 を送っていた。その挙動を保つ。
    m_fallbackAdvance = cellW * 0.5f;
    return true;
}

/// @brief フォントファイルを直接読む動的モードの準備をする。文字の画像は、PrepareText で必要になったときに作る。
bool FontAtlas::LoadDynamic(const std::string& fontPath, float rasterPixelHeight)
{
    auto source = std::make_unique<DynamicFontSource>();
    if (!source->Load(fontPath, rasterPixelHeight)) {
        FBZZ_LOG_ERROR("FontAtlas: cannot open dynamic font: %s", fontPath.c_str());
        return false;
    }

    m_lineHeight      = source->GetLineHeight();
    m_base            = source->GetBase();
    m_fallbackAdvance = source->GetFallbackAdvance();
    m_dynamic         = std::move(source);

    // この時点ではまだグリフもテクスチャも無い。最初の PrepareText で作られる。
    return true;
}

/// @brief 文字列に含まれる、まだ無い文字の画像をアトラスへ追加する。描画の前に毎回呼んでよい (登録済みなら何もしない)。
void FontAtlas::PrepareText(std::string_view utf8Text, ResourceManager& resources)
{
    if (!m_dynamic || utf8Text.empty()) {
        return;
    }

    // 未登録のコードポイントだけを集める。
    std::vector<char32_t> missing;
    std::size_t offset = 0;
    while (offset < utf8Text.size()) {
        const char32_t code = util::Utf8::Decode(utf8Text, offset);
        if (code == 0 || code == U'\n') {
            continue;
        }
        if (!m_glyphs.contains(code)) {
            missing.push_back(code);
        }
    }
    if (missing.empty()) {
        return;
    }

    // 同じ文字が何度も出るテキストで重複ラスタライズしないよう畳む。
    std::sort(missing.begin(), missing.end());
    missing.erase(std::unique(missing.begin(), missing.end()), missing.end());

    m_dynamic->AddGlyphs(missing, m_glyphs, m_pages, resources);
}

/// @brief 使える状態かを返す。
bool FontAtlas::IsValid() const
{
    // 動的モードは最初の PrepareText までページを持たないため、
    // ソースが開けている時点で有効とみなす (そうしないと初回の描画がまるごと落ちる)。
    if (m_dynamic) {
        return m_dynamic->IsValid();
    }

    for (const ResourceHandle<TextureTag>& page : m_pages) {
        if (page.IsValid()) {
            return true;
        }
    }
    return false;
}

/// @brief 文字のグリフ情報を返す。未登録なら nullptr。
const FontGlyph* FontAtlas::GetGlyph(char32_t codePoint) const
{
    const auto it = m_glyphs.find(codePoint);
    return it == m_glyphs.end() ? nullptr : &it->second;
}

/// @brief 隣り合う 2 文字の字詰め量を返す。
float FontAtlas::GetKerning(char32_t previous, char32_t next) const
{
    // 動的モードはフォントの kern テーブルを直接引く (.fnt のカーニング表を持たない)。
    if (m_dynamic) {
        return m_dynamic->GetKerning(previous, next);
    }

    if (m_kernings.empty()) {
        return 0.0f;
    }
    const auto it = m_kernings.find(MakeKerningKey(previous, next));
    return it == m_kernings.end() ? 0.0f : it->second;
}

/// @brief ページ番号のテクスチャを返す。範囲外なら null ハンドル。
ResourceHandle<TextureTag> FontAtlas::GetTexture(int page) const
{
    if (page < 0 || static_cast<std::size_t>(page) >= m_pages.size()) {
        return ResourceHandle<TextureTag>::Null();
    }
    return m_pages[static_cast<std::size_t>(page)];
}

} // namespace fbzz::renderer
