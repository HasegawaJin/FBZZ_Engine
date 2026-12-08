/// @file    RenderObjectSelection.hpp
/// @brief   ビュー固有の選択フラグと、公開時に確定したメッシュの添字。
/// @author  Hasegawa Jin
/// @date    2026-11-23
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @note 編集可能なコピーや移動先では添字を再利用しない。選択ゼロを確定済みの公開値は空の span を返す。
class RenderObjectSelection {
public:
    RenderObjectSelection() = default;
    /// @brief フラグだけをコピーする。公開済みの添字は引き継がない。
    /// @param[in] other コピー元。
    RenderObjectSelection(const RenderObjectSelection& other) : m_flags(other.m_flags) {}
    /// @brief フラグを移し取る。公開済みの添字は引き継がない。
    /// @param[in,out] other 移動元。フラグを取り出されて空になる。
    RenderObjectSelection(RenderObjectSelection&& other) noexcept : m_flags(std::move(other.EditFlags())) {}
    /// @brief フラグだけをコピー代入する。公開済みの添字は破棄する。
    /// @param[in] other コピー元。
    RenderObjectSelection& operator=(const RenderObjectSelection& other)
    {
        if (this != &other) {
            EditFlags() = other.m_flags;
        }
        return *this;
    }
    /// @brief フラグを移し取って代入する。公開済みの添字は破棄する。
    /// @param[in,out] other 移動元。フラグを取り出されて空になる。
    RenderObjectSelection& operator=(RenderObjectSelection&& other) noexcept
    {
        if (this != &other) {
            EditFlags() = std::move(other.EditFlags());
        }
        return *this;
    }

    /// @note 空なら各 RenderObject の selected、それ以外は Objects() 順のフラグを使う。
    [[nodiscard]] std::span<const uint8_t> Flags() const { return m_flags; }
    std::vector<uint8_t>& EditFlags() noexcept
    {
        m_ordinals.reset();
        return m_flags;
    }
    /// @brief 選択された物体の添字を公開する。
    /// @param[in] ordinals 選択された物体の添字。
    void Publish(std::vector<uint32_t> ordinals) { m_ordinals = std::move(ordinals); }
    /// @brief 公開済みの添字を返す。
    /// @return 公開していなければ nullopt。選択ゼロを公開した場合は空の span。
    [[nodiscard]] std::optional<std::span<const uint32_t>> Published() const
    {
        if (!m_ordinals) {
            return std::nullopt;
        }
        return std::span<const uint32_t>(*m_ordinals);
    }
private:
    std::vector<uint8_t> m_flags;  ///< Objects() 順の選択フラグ。空なら各 RenderObject の selected を使う。
    std::optional<std::vector<uint32_t>> m_ordinals;  ///< 公開済みの選択物体の添字。公開していなければ空。
};

}
