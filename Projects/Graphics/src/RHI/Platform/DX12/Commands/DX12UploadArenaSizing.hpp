/// @file    DX12UploadArenaSizing.hpp
/// @brief   起動時に指定できる DX12 アップロード領域の診断用サイズ設定。
/// @author  Hasegawa Jin
/// @date    2026-10-23
#pragma once

#include <cstddef>
#include <string_view>
#include <utility>

namespace fbzz::renderer::upload_arena_detail {

inline constexpr size_t MIB = 1024u * 1024u;
inline constexpr size_t DEFAULT_BYTES_PER_FRAME = 16u * MIB;

struct UploadArenaSizing {
    size_t bytesPerFrame = DEFAULT_BYTES_PER_FRAME; ///< フレームスロット 1 個のアップロード領域 [バイト]。
    bool valid = true; ///< 指定がないか、許可された文字列に一致していれば true。
    bool specified = false; ///< 起動時に上書きの入力が与えられていれば true。
};

/// @note 許可された MiB 値の文字列との完全一致で受け付ける。指定がなければ警告なしで 16 MiB を使う。
/// @return 明示した値が無効なら、数値に変換せず既定値と valid=false を返す。
[[nodiscard]] constexpr UploadArenaSizing ParseUploadArenaMiB(std::string_view value, bool specified)
{
    if (!specified) {
        return {};
    }
    constexpr std::pair<std::string_view, size_t> SIZE_OPTIONS[] = {
        {"16", DEFAULT_BYTES_PER_FRAME},
        {"32", 32u * MIB},
        {"64", 64u * MIB},
        {"128", 128u * MIB},
    };
    for (const auto& [token, bytesPerFrame] : SIZE_OPTIONS) {
        if (value == token) {
            return {bytesPerFrame, true, true};
        }
    }
    return {DEFAULT_BYTES_PER_FRAME, false, true};
}

} // namespace fbzz::renderer::upload_arena_detail
