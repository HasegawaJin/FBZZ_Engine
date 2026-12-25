/// @file    AuditInventory.hpp
/// @brief   検査を始めた時点の Assets のファイル一覧と、パスからの引き当て。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::editor::assetaudit {

/// @brief Assets にあるファイル 1 つ。
struct AuditFile {
    std::string path; ///< プロジェクトルートからのパス (`Assets/...`)。区切りは '/'。
    std::string key; ///< 照合に使う、小文字にした path。
    asset::AssetKind kind = asset::AssetKind::Unknown; ///< 拡張子で決めた種別。
    std::uint64_t bytes = 0; ///< 大きさ [byte]。
    bool packaged = false; ///< 配布物に入るなら true。
    bool hasMeta = false; ///< 隣に .meta があるなら true。
};

/// @brief 検査を始めた時点の、Assets のファイル一覧。
/// @note アセット検索の索引は使わない。索引は検索に出さない形式を省き、件数にも上限があるため、使っていない素材を見落とす。
class AuditInventory final {
public:
    /// @brief Assets を調べて一覧を作る。
    /// @param[in] projectRoot プロジェクトルートの絶対パス。
    /// @param[in] stop 停止要求。受けると、そこまでの一覧を返す。
    [[nodiscard]] static AuditInventory Build(const std::string& projectRoot, const std::stop_token& stop);

    /// @brief ファイルの一覧。key の順で、.meta は含まない。
    [[nodiscard]] const std::vector<AuditFile>& Files() const { return m_files; }
    /// @brief 一覧の添字から絶対パスを作る。
    [[nodiscard]] std::string AbsolutePath(std::size_t index) const;
    /// @brief プロジェクトルートからのパスを絶対パスにする。
    [[nodiscard]] std::string AbsolutePath(std::string_view relative) const;
    /// @brief 照合用のキーが完全に一致するファイルの添字を返す。
    [[nodiscard]] std::optional<std::size_t> Find(std::string_view key) const;
    /// @brief 照合用のキーが prefix で始まるファイルの範囲を返す。
    /// @return 先頭の添字と、最後の次の添字。無ければ両方が同じ値。
    [[nodiscard]] std::pair<std::size_t, std::size_t> FindPrefix(std::string_view prefix) const;
    /// @brief パスを照合用のキーに直す。
    /// @param[in] path 絶対パス、またはプロジェクトルートからのパス。
    /// @return プロジェクトの外を指す絶対パスなら空。
    [[nodiscard]] std::string KeyOf(std::string path) const;

private:
    std::string m_projectRoot; ///< プロジェクトルートの絶対パス。区切りは '/' で、末尾には付かない。
    std::string m_rootKey; ///< 小文字にした m_projectRoot に '/' を足した、絶対パスから落とす部分。
    std::vector<AuditFile> m_files; ///< ファイルの一覧。key の昇順。
};

} // namespace fbzz::editor::assetaudit
