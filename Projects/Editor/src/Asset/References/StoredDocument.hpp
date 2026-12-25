/// @file    StoredDocument.hpp
/// @brief   保存済みのアセットファイルを TOML の表として読む。
/// @author  Hasegawa Jin
/// @date    2026-12-23
///
/// @note 地形の高さや配置の座標は、数だけの配列が数十 MB 続く。参照を調べるのに要らないので、解析する前に中身を落とす。
#pragma once
#include "StoredReferences.hpp"
#include <toml++/toml.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::editor::assetrefs {

/// @brief 解析の前に中身を落とした配列 1 つ。
struct SkippedArray {
    std::uint32_t line = 0; ///< 配列が始まる行 (1 始まり)。
    std::size_t elements = 0; ///< 落とす前の、一番外側の要素数。
};

/// @brief 数だけの長い配列を、空の配列に置き換える。
/// @param[in,out] text TOML の本文。配列の中の改行は残すので、置き換えた後も行番号は変わらない。
/// @return 置き換えた配列。行の昇順。
[[nodiscard]] std::vector<SkippedArray> SkipNumericArrays(std::string& text);

/// @brief TOML の表として読んだアセットファイル。
struct StoredDocument {
    StoredReadState state = StoredReadState::UNREADABLE; ///< 読んだ結果。OK 以外では table は空。
    std::size_t bytesRead = 0; ///< 読んだ大きさ [byte]。
    toml::table table; ///< 読んだ表。数だけの長い配列は空になっている。
    std::vector<SkippedArray> skippedArrays; ///< 中身を落とした配列。

    /// @brief 保存されていた要素数を返す。中身を落とした配列でも、落とす前の数になる。
    /// @param[in] array この文書の table に含まれる配列。
    [[nodiscard]] std::size_t ArraySize(const toml::array& array) const;
};

/// @brief ファイルを読んで解析する。
/// @param[in] path 読むファイルの絶対パス (UTF-8)。
/// @param[in] maxBytes 読む大きさの上限 [byte]。
[[nodiscard]] StoredDocument ReadStoredDocument(const std::string& path, std::size_t maxBytes = MAX_STORED_FILE_BYTES);

/// @brief 表に書かれた文字列のうち、ほかのアセットを指しうるものを集める。
/// @param[in] table 調べる表。
/// @param[in,out] strings 見つけた文字列を末尾へ足す。
/// @return 項目の数・入れ子の深さ・文字列の長さの上限で一部を飛ばしたら false。
[[nodiscard]] bool CollectStoredStrings(const toml::table& table, std::vector<StoredString>& strings);

} // namespace fbzz::editor::assetrefs
