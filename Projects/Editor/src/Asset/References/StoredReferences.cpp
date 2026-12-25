/// @file    StoredReferences.cpp
/// @brief   ファイルの形式ごとに、ほかのアセットを指しうる文字列の取り出し方を分ける。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "StoredReferences.hpp"
#include "StoredDocument.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Engine/Format/FzAssetFormat.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace fbzz::editor::assetrefs {
namespace {

/// @brief スクリプトとデータファイルを読む大きさの上限 [byte]。これより大きいデータは、パスを書いた表ではなく数値の並びとみなす。
constexpr std::size_t MAX_TEXT_FILE_BYTES = 8 * 1024 * 1024;
/// @brief 本文から拾う文字列の長さの上限 [byte]。
constexpr std::size_t MAX_TEXT_STRING_BYTES = 1024;
/// @brief GUID の桁数。
constexpr std::size_t GUID_DIGITS = 32;

bool IsDigits(std::string_view text)
{
    return !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

/// @brief サブアセットの指定として正しい形か。空は「指定なし」として正しい。
/// @note GuidRefCodec と同じく、Sprite の ID と数字のメッシュ番号だけを認める。
bool IsSubAssetSuffix(std::string_view suffix)
{
    constexpr std::string_view SPRITE = "::sprite::";
    if (suffix.empty()) {
        return true;
    }
    if (suffix.starts_with(SPRITE)) {
        return suffix.size() > SPRITE.size();
    }
    return suffix.front() == ':' && IsDigits(suffix.substr(1));
}

/// @brief 隣に置かれたファイルの名前を、絶対パスにして足す。
/// @param[in] ownerPath 名前を書いていたファイルの絶対パス。
/// @param[in] name 書かれていた名前。
/// @param[in] field 項目名。
/// @param[in] line 書かれていた行。行を持たない形式では 0。
/// @param[in,out] file 足す先。
void AddSibling(const std::string& ownerPath, std::string_view name, const char* field, std::uint32_t line, StoredFile& file)
{
    if (name.empty()) {
        return;
    }
    const auto sibling = util::path_util::FromUtf8(ownerPath).parent_path() / util::path_util::FromUtf8(std::string(name));
    file.strings.push_back({util::path_util::ToUtf8(sibling.lexically_normal()), field, line});
}

/// @brief 環境光の記述 (.ibl) を読む。同じフォルダーの DDS 4 つを名前で指すバイナリ。
StoredFile ReadIblFile(const std::string& path, std::size_t maxBytes)
{
    StoredFile file;
    std::string bytes;
    file.state = ReadStoredText(path, maxBytes, bytes);
    if (file.state != StoredReadState::OK) {
        return file;
    }
    file.bytesRead = bytes.size();
    asset::FzIblHeader header{};
    if (bytes.size() < sizeof(header) || !bytes.starts_with("FZIBL")) {
        file.state = StoredReadState::MALFORMED;
        return file;
    }
    std::memcpy(&header, bytes.data(), sizeof(header));

    const auto add = [&](const char (&name)[256], const char* field) {
        // 固定長の欄なので、終端の 0 が無い壊れたファイルでも欄の外は読まない。
        AddSibling(path, std::string_view(name, strnlen(name, sizeof(name))), field, 0, file);
    };
    add(header.envCubemapPath, "envCubemapPath");
    add(header.irradiancePath, "irradiancePath");
    add(header.prefilteredPath, "prefilteredPath");
    add(header.brdfLutPath, "brdfLutPath");
    return file;
}

/// @brief ビットマップフォント (.fnt) を読む。`page` 行の file が、同じフォルダーの画像を指す。
/// @note `page` 行の無い旧形式は、.fnt と同じ名前の .png を使う。
StoredFile ReadBitmapFontFile(const std::string& path, std::size_t maxBytes)
{
    StoredFile file;
    std::string text;
    file.state = ReadStoredText(path, maxBytes, text);
    if (file.state != StoredReadState::OK) {
        return file;
    }
    file.bytesRead = text.size();

    const std::string_view view = text;
    std::uint32_t line = 1;
    for (std::size_t begin = 0; begin < view.size(); ++line) {
        const std::size_t end = (std::min)(view.find('\n', begin), view.size());
        const std::string_view row = view.substr(begin, end - begin);
        begin = end + 1;
        const std::size_t attribute = row.find("file=");
        if (!row.starts_with("page") || attribute == std::string_view::npos) {
            continue;
        }
        std::string_view name = row.substr(attribute + std::string_view("file=").size());
        if (name.starts_with('"')) {
            name.remove_prefix(1);
            name = name.substr(0, name.find('"'));
        } else {
            name = name.substr(0, name.find_first_of(" \t\r"));
        }
        AddSibling(path, name, "page.file", line, file);
    }
    if (file.strings.empty()) {
        const auto image = util::path_util::FromUtf8(path).filename().replace_extension(".png");
        AddSibling(path, util::path_util::ToUtf8(image), "page.file", 0, file);
    }
    return file;
}

/// @brief スクリプトやデータファイルを本文のまま読む。
StoredFile ReadTextFile(const std::string& path, std::size_t maxBytes)
{
    StoredFile file;
    std::string text;
    file.state = ReadStoredText(path, (std::min)(maxBytes, MAX_TEXT_FILE_BYTES), text);
    if (file.state != StoredReadState::OK) {
        return file;
    }
    file.bytesRead = text.size();
    if (text.find('\0') != std::string::npos) {
        file.state = StoredReadState::MALFORMED;
        return file;
    }
    file.strings = CollectTextStrings(text);
    return file;
}

/// @brief 同じ行の中で、開き引用符に対応する閉じ引用符の位置を返す。
/// @return 見つからなければ npos。
std::size_t FindClosingQuote(std::string_view text, std::size_t begin)
{
    for (std::size_t index = begin + 1; index < text.size() && text[index] != '\n'; ++index) {
        if (text[index] == '\\') {
            ++index;
        } else if (text[index] == text[begin]) {
            return index;
        }
    }
    return std::string_view::npos;
}

/// @brief 引用符の中身のうち、パスや GUID に見えるものを足す。
/// @param[in] content 引用符の中身。`\\` は 1 文字の `\` に直してから調べる。
/// @param[in] line 書かれていた行。
/// @param[in,out] strings 足す先。
void AddQuotedString(std::string_view content, std::uint32_t line, std::vector<StoredString>& strings)
{
    if (content.empty() || content.size() > MAX_TEXT_STRING_BYTES) {
        return;
    }
    std::string value;
    value.reserve(content.size());
    for (std::size_t index = 0; index < content.size(); ++index) {
        if (content[index] == '\\' && index + 1 < content.size() && content[index + 1] == '\\') {
            ++index;
        }
        value.push_back(content[index]);
    }
    const bool looksLikePath = value.find_first_of("/\\") != std::string::npos
        || asset::ClassifyAssetPath(value) != asset::AssetKind::Unknown;
    if (asset::AssetDatabase::IsGuidRef(value) || looksLikePath || !NormalizeGraphGuid(value).empty()) {
        strings.push_back({std::move(value), {}, line});
    }
}

/// @brief 単引用符の中身が、文章のアポストロフィーに挟まれただけの並びか。
/// @note 開き引用符と取り違えると、挟まれた範囲にある本物の文字列を飲み込む。1 文字だけの C# の文字定数は引用符として扱ってよい。
bool IsBetweenApostrophes(std::string_view content)
{
    if (content.size() <= 2 || asset::AssetDatabase::IsGuidRef(content)) {
        return false;
    }
    const std::size_t root = util::StringUtils::ToLowerCopy(std::string(content)).find("assets");
    return content.find('"') != std::string_view::npos || (root != std::string::npos && root != 0);
}

/// @brief 引用符の外で `Assets/` から始まる並びの長さを返す。始まっていなければ 0。
std::size_t MeasureBarePath(std::string_view text, std::size_t begin)
{
    constexpr std::string_view ROOT = "assets";
    const std::string head = util::StringUtils::ToLowerCopy(std::string(text.substr(begin, ROOT.size())));
    if (head != ROOT || begin + ROOT.size() >= text.size()
        || (text[begin + ROOT.size()] != '/' && text[begin + ROOT.size()] != '\\')) {
        return 0;
    }
    const std::size_t end = text.find_first_of(" \t\r\n\"'<>|*?,;()", begin);
    return (std::min)(end, text.size()) - begin;
}

} // namespace

StoredReadState ReadStoredText(const std::string& path, std::size_t maxBytes, std::string& text)
{
    const auto native = util::path_util::FromUtf8(path);
    std::error_code error;
    const auto size = std::filesystem::file_size(native, error);
    if (error) {
        return StoredReadState::UNREADABLE;
    }
    if (size > maxBytes) {
        return StoredReadState::OVERSIZED;
    }
    const auto before = std::filesystem::last_write_time(native, error);
    if (error) {
        return StoredReadState::UNREADABLE;
    }
    std::ifstream input(native, std::ios::binary);
    if (!input) {
        return StoredReadState::UNREADABLE;
    }
    text.resize(static_cast<std::size_t>(size));
    input.read(text.data(), static_cast<std::streamsize>(size));
    if (input.gcount() != static_cast<std::streamsize>(size)
        || input.peek() != std::char_traits<char>::eof()) {
        return StoredReadState::UNREADABLE;
    }
    const auto after = std::filesystem::last_write_time(native, error);
    return !error && before == after ? StoredReadState::OK : StoredReadState::UNREADABLE;
}

StoredFile ReadStoredFile(const std::string& path, std::size_t maxBytes)
{
    switch (asset::ClassifyAssetPath(path)) {
    case asset::AssetKind::Ibl:
        return ReadIblFile(path, maxBytes);
    case asset::AssetKind::BitmapFont:
        return ReadBitmapFontFile(path, maxBytes);

    // 項目の決まっていないテキスト。
    case asset::AssetKind::Script:
    case asset::AssetKind::CppSource:
    case asset::AssetKind::Shader:
    case asset::AssetKind::DataFile:
    case asset::AssetKind::TextFile:
    case asset::AssetKind::Unknown:
        return ReadTextFile(path, maxBytes);

    // 画像や音声の本体に、ほかのアセットへの参照は無い。モデル原本が持つ画像の名前は、取り込みで作るマテリアルが参照に直して持つ。
    case asset::AssetKind::Texture:
    case asset::AssetKind::CompressedTexture:
    case asset::AssetKind::HdrTexture:
    case asset::AssetKind::Icon:
    case asset::AssetKind::Model:
    case asset::AssetKind::Mesh:
    case asset::AssetKind::BakedModel:
    case asset::AssetKind::Skeleton:
    case asset::AssetKind::Animation:
    case asset::AssetKind::Font:
    case asset::AssetKind::Audio:
    case asset::AssetKind::VelocityField:
    case asset::AssetKind::Waterfall:
        return {};
    default:
        break;
    }

    StoredFile file;
    const StoredDocument document = ReadStoredDocument(path, maxBytes);
    file.state = document.state;
    file.bytesRead = document.bytesRead;
    if (document.state == StoredReadState::OK) {
        file.limited = !CollectStoredStrings(document.table, file.strings);
    }
    return file;
}

std::vector<StoredString> CollectTextStrings(const std::string& text)
{
    std::vector<StoredString> strings;
    const std::string_view view = text;
    std::uint32_t line = 1;
    std::size_t index = 0;
    while (index < view.size()) {
        const char c = view[index];
        if (c == '\n') {
            ++line;
            ++index;
            continue;
        }
        if (c == '"' || c == '\'') {
            const std::size_t end = FindClosingQuote(view, index);
            const std::string_view content = end == std::string_view::npos ? std::string_view{} : view.substr(index + 1, end - index - 1);
            if (end == std::string_view::npos || (c == '\'' && IsBetweenApostrophes(content))) {
                ++index;
                continue;
            }
            AddQuotedString(content, line, strings);
            index = end + 1;
            continue;
        }
        const std::size_t length = c == 'A' || c == 'a' ? MeasureBarePath(view, index) : 0;
        if (length != 0 && length <= MAX_TEXT_STRING_BYTES) {
            strings.push_back({std::string(view.substr(index, length)), {}, line});
        }
        index += (std::max)(length, std::size_t{1});
    }
    return strings;
}

const char* StoredOwnerKind(std::string_view extension)
{
    switch (asset::ClassifyAssetExtension(extension)) {
    case asset::AssetKind::Scene:
        return "Scene";
    case asset::AssetKind::Prefab:
        return "Prefab";
    case asset::AssetKind::Material:
        return "Material";
    case asset::AssetKind::PhysicsMaterial:
        return "Physics material";
    case asset::AssetKind::TextureDescriptor:
        return "Texture description";
    case asset::AssetKind::AnimatorController:
        return "Animation controller";
    case asset::AssetKind::AvatarMask:
    case asset::AssetKind::AvatarMaskPreset:
        return "Avatar mask";
    case asset::AssetKind::Ragdoll:
        return "Ragdoll";
    case asset::AssetKind::Sequence:
        return "Sequence";
    case asset::AssetKind::BehaviorTree:
        return "Behavior tree";
    case asset::AssetKind::Vfx:
        return "VFX";
    case asset::AssetKind::Fluid:
        return "Fluid";
    case asset::AssetKind::Synth:
        return "Synth";
    case asset::AssetKind::Cloth:
        return "Cloth";
    case asset::AssetKind::FiberPaint:
        return "Fiber paint";
    case asset::AssetKind::Terrain:
        return "Terrain";
    case asset::AssetKind::TerrainPaint:
        return "Terrain paint";
    case asset::AssetKind::TerrainMix:
        return "Terrain mix";
    case asset::AssetKind::MeshInstances:
        return "Mesh instances";
    case asset::AssetKind::Pcg:
        return "PCG profile";
    case asset::AssetKind::WorldCells:
        return "World cells";
    case asset::AssetKind::DataAsset:
        return "Data asset";
    case asset::AssetKind::GenericAsset:
        return "Asset";
    case asset::AssetKind::Sprite:
        return "Sprite";
    case asset::AssetKind::Ibl:
        return "Image-based lighting";
    case asset::AssetKind::BitmapFont:
        return "Bitmap font";
    default:
        return nullptr;
    }
}

SubAssetPath SplitSubAssetPath(std::string value)
{
    if (const std::size_t sprite = value.find("::sprite::"); sprite != std::string::npos) {
        return {value.substr(0, sprite), value.substr(sprite)};
    }
    // `C:/...` のドライブ文字を番号と取り違えないよう、最後の区切りより後の `:数字` だけを切り離す。
    const std::size_t colon = value.find_last_of(':');
    const std::size_t slash = value.find_last_of("/\\");
    if (colon != std::string::npos && (slash == std::string::npos || colon > slash)
        && IsDigits(std::string_view(value).substr(colon + 1))) {
        return {value.substr(0, colon), value.substr(colon)};
    }
    return {std::move(value), {}};
}

std::optional<GuidReference> ParseGuidReference(std::string_view value)
{
    constexpr std::string_view PREFIX = asset::AssetDatabase::kGuidPrefix;
    if (!value.starts_with(PREFIX)) {
        return std::nullopt;
    }
    const std::size_t separator = value.find(asset::AssetDatabase::kRefHintSeparator);
    const std::string_view authority = value.substr(0, separator);
    if (authority.size() < PREFIX.size() + GUID_DIGITS) {
        return std::nullopt;
    }
    std::string guid = NormalizeGraphGuid(authority.substr(PREFIX.size(), GUID_DIGITS));
    const std::string_view suffix = authority.substr(PREFIX.size() + GUID_DIGITS);
    if (guid.empty() || !IsSubAssetSuffix(suffix)) {
        return std::nullopt;
    }
    const std::string_view hint = separator == std::string_view::npos ? std::string_view{} : value.substr(separator + 1);
    return GuidReference{std::move(guid), std::string(suffix), std::string(hint)};
}

std::string NormalizeGraphGuid(std::string_view input)
{
    if (input.starts_with(asset::AssetDatabase::kGuidPrefix)) {
        input.remove_prefix(asset::AssetDatabase::kGuidPrefix.size());
    }
    if (input.size() != GUID_DIGITS
        || !std::all_of(input.begin(), input.end(), [](unsigned char digit) { return std::isxdigit(digit) != 0; })) {
        return {};
    }
    return util::StringUtils::ToLowerCopy(std::string(input));
}

} // namespace fbzz::editor::assetrefs
