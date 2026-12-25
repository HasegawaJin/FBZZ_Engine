/// @file    StoredReferences.hpp
/// @brief   保存済みのファイルから、ほかのアセットを指しうる文字列を取り出す。
/// @author  Hasegawa Jin
/// @date    2026-12-23
///
/// @note 参照を調べる画面・操作・アセット検査は、どれもここを通して読む。読める形式を増やすときは、ここだけを変える。
/// @see Docs/design/asset-reference-visibility.md
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::editor::assetrefs {

/// @brief 1 ファイルとして読む大きさの上限 [byte]。約 80 MB になる地形も読めるように取る。
inline constexpr std::size_t MAX_STORED_FILE_BYTES = std::size_t{256} * 1024 * 1024;

/// @brief 保存済みファイルを読んだ結果。
enum class StoredReadState : std::uint8_t {
    OK,         ///< 読めた。
    UNREADABLE, ///< 開けない、または読んでいる間に書き換えられた。
    OVERSIZED,  ///< 上限より大きいので読まなかった。
    MALFORMED,  ///< 読めたが、その形式として解釈できない。
};

/// @brief ファイル全体を読む。読んでいる間に書き換えられたら失敗にし、途中まで新しい内容を返さない。
/// @param[in] path 読むファイルの絶対パス (UTF-8)。
/// @param[in] maxBytes 読む大きさの上限 [byte]。
/// @param[out] text 読んだバイト列。OK 以外では中身を使わない。
/// @return 読めたら OK。解釈はしないので MALFORMED は返さない。
[[nodiscard]] StoredReadState ReadStoredText(const std::string& path, std::size_t maxBytes, std::string& text);

/// @brief ファイルに書かれていた、ほかのアセットを指しうる文字列 1 つ。
struct StoredString {
    std::string value; ///< 書かれていた文字列。隣の画像を名前だけで指す形式 (.ibl .fnt) では、絶対パスに直した値。
    std::string field; ///< 値の位置 (`mesh.parts[0].mesh` など)。項目名を持たないテキストでは空。
    std::uint32_t line = 0; ///< 書かれていた行 (1 始まり)。行を持たない形式では 0。
};

/// @brief ファイル 1 つから取り出した結果。
struct StoredFile {
    StoredReadState state = StoredReadState::OK; ///< 読んだ結果。OK 以外では strings は空。
    std::size_t bytesRead = 0; ///< 読んだ大きさ [byte]。
    bool limited = false; ///< 項目の数・入れ子の深さ・文字列の長さの上限で、一部を飛ばしたなら true。
    std::vector<StoredString> strings; ///< 取り出した文字列。ファイルに現れた順。
};

/// @brief ファイルの形式に合わせて、ほかのアセットを指しうる文字列を取り出す。
/// @param[in] path 読むファイルの絶対パス (UTF-8)。形式は拡張子で決める。
/// @param[in] maxBytes 読む大きさの上限 [byte]。
/// @return 取り出した結果。文字列が実際のアセットを指すかは調べない。
/// @note 任意のスレッドから呼べる。スクリプトなど項目を持たないテキストは CollectTextStrings と同じ規則で拾う。
[[nodiscard]] StoredFile ReadStoredFile(const std::string& path, std::size_t maxBytes = MAX_STORED_FILE_BYTES);

/// @brief スクリプトやデータファイルの本文から、アセットを指しうる文字列を拾う。
/// @param[in] text ファイルの本文 (UTF-8)。
/// @return 引用符で囲まれた文字列のうちパスや GUID に見えるものと、引用符の無い `Assets/` で始まる並び。
/// @note コメントの中も拾う。消してよいかの判断に使うので、見落とすより余分に拾う方を選ぶ。
[[nodiscard]] std::vector<StoredString> CollectTextStrings(const std::string& text);

/// @brief ほかのアセットへの参照を保存する形式なら、その種別の表示名を返す。
/// @param[in] extension ドット付きの拡張子。大小文字は区別しない。
/// @return 表示名 (英語)。参照を保存しない形式と、スクリプトなど参照の書き方が決まっていない形式では nullptr。
[[nodiscard]] const char* StoredOwnerKind(std::string_view extension);

/// @brief サブアセットの指定を分けたパス。
struct SubAssetPath {
    std::string base; ///< 元ファイルのパス。
    std::string suffix; ///< `:0` か `::sprite::<ID>`。指定が無ければ空。
};

/// @brief パスの末尾に付いたサブアセットの指定 (モデルのメッシュ番号・画像の Sprite) を切り離す。
/// @param[in] value パス。GUID 参照は渡さない。
[[nodiscard]] SubAssetPath SplitSubAssetPath(std::string value);

/// @brief `guid:` で始まる参照を分けたもの。
struct GuidReference {
    std::string guid; ///< 小文字にそろえた 32 桁の GUID。
    std::string suffix; ///< サブアセットの指定。無ければ空。
    std::string hint; ///< 保存したときのパス。書かれていなければ空。
};

/// @brief `guid:` で始まる参照を分ける。
/// @param[in] value 保存されていた文字列。
/// @return 参照の形をしていなければ nullopt。
[[nodiscard]] std::optional<GuidReference> ParseGuidReference(std::string_view value);

/// @brief GUID を小文字の 32 桁にそろえる。
/// @param[in] input GUID。`guid:` が付いていてもよい。
/// @return 正規化した 32 桁の GUID。不正な入力なら空。
[[nodiscard]] std::string NormalizeGraphGuid(std::string_view input);

} // namespace fbzz::editor::assetrefs
