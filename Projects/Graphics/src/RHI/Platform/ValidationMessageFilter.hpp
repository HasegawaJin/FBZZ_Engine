/// @file    ValidationMessageFilter.hpp
/// @brief   検証レイヤーの同じメッセージが毎フレーム出るとき、最初の数件だけを通し、残りは数える。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#pragma once
#include <Graphics/Api.hpp>

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

/// @brief 検証メッセージ 1 件ごとに、ログへ出すかを決める。
/// @note どのスレッドから呼んでもよい。D3D12 は、誤用した呼び出しと同じスレッドでメッセージを知らせる。
class ValidationMessageFilter final {
public:
    static constexpr uint32_t SAME_TEXT_LIMIT = 3; ///< 番号も本文も同じメッセージを、ログへ出す最大の件数。
    static constexpr uint32_t SAME_ID_LIMIT = 32; ///< 番号が同じメッセージを、ログへ出す最大の件数。本文にアドレスが入り、毎回違う文になる場合に効く。

    /// @brief 1 件をどう扱うか。
    enum class Decision : uint8_t {
        SHOW, ///< ログへ出す。
        SHOW_LAST, ///< ログへ出す。同じものを出すのはこれが最後だと書き添える。
        COUNT_ONLY, ///< ログへ出さず、数だけ数える。
    };

    /// @brief 出さなかった件数の、番号ごとの集計。
    struct Suppressed {
        int id = 0; ///< D3D12 のメッセージ番号 (D3D12_MESSAGE_ID)。
        uint64_t total = 0; ///< 届いた件数。
        uint64_t shown = 0; ///< そのうちログへ出した件数。
    };

    /// @brief 1 件を数え、ログへ出すかを返す。
    /// @param[in] id D3D12 のメッセージ番号。
    /// @param[in] text メッセージの本文。
    /// @return この 1 件の扱い。
    [[nodiscard]] FBZZ_GRAPHICS_API Decision Accept(int id, std::string_view text);

    /// @brief ログへ出さなかったものがある番号の集計を返し、数え直す。
    /// @return 番号の小さい順。無ければ空。
    [[nodiscard]] FBZZ_GRAPHICS_API std::vector<Suppressed> TakeSuppressed();

private:
    /// @brief 1 つの番号について、これまでに届いたもの。
    struct Entry {
        uint64_t total = 0; ///< 届いた件数。
        uint64_t shown = 0; ///< ログへ出した件数。SAME_ID_LIMIT を超えない。
        std::map<std::string, uint32_t, std::less<>> shownByText; ///< 本文ごとの、ログへ出した件数。出した本文だけが載るので、SAME_ID_LIMIT 件を超えない。
    };

    std::mutex m_mutex; ///< m_entries を守る。
    std::map<int, Entry> m_entries; ///< メッセージ番号ごとの記録。
};

} // namespace fbzz::renderer
