/// @file    ReferenceResolver.hpp
/// @brief   保存されていた文字列を、Assets の実際のファイルに結び付ける。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fbzz::editor::assetaudit {

class AuditInventory;

/// @brief 文字列をどれだけ緩く解釈するか。
enum class ReferenceSource {
    ASSET, ///< 参照の書き方が決まっているアセットファイル。
    TEXT,  ///< スクリプトやデータファイル。パスを継ぎ足して作ることがあるので、途中までのパスも受け付ける。
};

/// @brief 保存されていた文字列を、一覧のファイルに結び付ける。
/// @note 消してよいかの判断に使うので、迷う書き方は「指している」とみなす。フォルダーや途中までのパスは、その先にある全てを指すと扱う。
class ReferenceResolver final {
public:
    /// @param[in] inventory 引き当てる一覧。このオブジェクトより長く生きていること。
    explicit ReferenceResolver(const AuditInventory& inventory) : m_inventory(inventory) {}

    /// @brief 文字列が指すファイルを返す。
    /// @param[in] value 保存されていた文字列。
    /// @param[in] source 文字列を拾ったファイルの種類。
    /// @return 一覧の添字。プロジェクトのファイルを指していなければ空。
    /// @note 返す参照は次の呼び出しまで有効。同じ文字列は何千回も現れるので、結果を控えて使い回す。
    [[nodiscard]] const std::vector<std::size_t>& Resolve(const std::string& value, ReferenceSource source);

    /// @brief 絶対パスが指すファイルを返す。
    /// @param[in] path 絶対パス。取り込みで作られたファイル (`Library/Baked/`) なら、その原本を返す。
    [[nodiscard]] std::optional<std::size_t> FromAbsolutePath(const std::string& path) const;

private:
    [[nodiscard]] std::vector<std::size_t> Lookup(const std::string& value, ReferenceSource source) const;
    [[nodiscard]] std::vector<std::size_t> FromPath(const std::string& value, ReferenceSource source) const;
    /// @brief 取り込みで作られたファイルを、モデルの隣の `<モデル名>/` に置いてあるように書いた旧形式のパスから、原本を探す。
    [[nodiscard]] std::optional<std::size_t> FromPackagePath(std::string_view key) const;
    /// @brief 移動する前のパスから、今のファイルを探す。
    [[nodiscard]] std::optional<std::size_t> FromMovedPath(const std::string& key) const;

    const AuditInventory& m_inventory; ///< 引き当てる一覧。
    std::unordered_map<std::string, std::vector<std::size_t>> m_assetResults; ///< アセットファイルの文字列を調べた結果。
    std::unordered_map<std::string, std::vector<std::size_t>> m_textResults; ///< スクリプトやデータファイルの文字列を調べた結果。
};

} // namespace fbzz::editor::assetaudit
