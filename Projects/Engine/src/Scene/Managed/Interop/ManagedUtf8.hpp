/// @file    ManagedUtf8.hpp
/// @brief   Managed から受信する UTF-8 を転送単位ごとに検証する。
/// @author  Hasegawa Jin
/// @date    2026-11-28
#pragma once

#include <cstdint>
#include <string_view>

namespace fbzz::scene::managed_detail {

class ManagedUtf8Validator {
public:
    /// @brief 受信済みのバイト列に続くチャンクを検証する。U+0000 は有効な UTF-8 として扱う。
    /// @param[in] bytes 前のチャンクに続けて検証するバイト列。
    /// @return 不正な並びなら false。その場合はこの検証状態を破棄すること。
    [[nodiscard]] bool Push(std::string_view bytes)
    {
        for (unsigned char byte : bytes) {
            if (m_remaining == 0) {
                if (!ReadLead(byte)) {
                    return false;
                }
                continue;
            }
            if ((byte & 0xC0) != 0x80) {
                return false;
            }
            m_codePoint = (m_codePoint << 6) | (byte & 0x3F);
            --m_remaining;

            // 完成した符号位置は最短形式かつ Unicode スカラー値の範囲内であることを確認する。
            if (m_remaining == 0 && !IsScalar()) {
                return false;
            }
        }
        return true;
    }

    /// @return 継続バイトの受信待ちがなければ true。
    [[nodiscard]] bool IsComplete() const { return m_remaining == 0; }

private:
    [[nodiscard]] bool ReadLead(unsigned char byte)
    {
        if (byte < 0x80) {
            return true;
        }
        if (byte >= 0xC2 && byte <= 0xDF) {
            m_codePoint = byte & 0x1F;
            m_minimum = 0x80;
            m_remaining = 1;
            return true;
        }
        if (byte >= 0xE0 && byte <= 0xEF) {
            m_codePoint = byte & 0x0F;
            m_minimum = 0x800;
            m_remaining = 2;
            return true;
        }
        if (byte >= 0xF0 && byte <= 0xF4) {
            m_codePoint = byte & 0x07;
            m_minimum = 0x10000;
            m_remaining = 3;
            return true;
        }
        return false;
    }

    [[nodiscard]] bool IsScalar() const
    {
        const bool surrogate = m_codePoint >= 0xD800 && m_codePoint <= 0xDFFF;
        return m_codePoint >= m_minimum && m_codePoint <= 0x10FFFF && !surrogate;
    }

    std::uint32_t m_codePoint = 0; ///< 現在の UTF-8 シーケンスから組み立てている符号位置。
    std::uint32_t m_minimum = 0; ///< 同じバイト数を使う最短形式の下限。
    std::uint32_t m_remaining = 0; ///< 現在の符号位置が完成するまでに必要な継続バイト数。
};

} // namespace fbzz::scene::managed_detail
