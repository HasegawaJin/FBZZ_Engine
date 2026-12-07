/// @file    RenderExtensionPayloads.hpp
/// @brief   描画入力の構造体が持つ、拡張ごとの型付きペイロードの箱。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 拡張 (IRenderExtension / Engine の IRenderExtractionExtension) が抽出した固有の入力を、通常経路の型へ
/// @note       その拡張の型を持ち込まずに載せる。拡張 ID (拡張の Name) をキーに、値の型は拡張だけが知る。
/// @note 拡張を登録していなければ空のまま。通常経路は中身を読まない。
/// @see Docs/design/graphics-library.md 拡張点 (IRenderExtension)
#pragma once
#include <any>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @brief 拡張 ID をキーに、拡張が決めた型の値を 1 つずつ持つ箱。
/// @note 値の型は書き手と読み手の拡張が一致させる。型が違う読み出しは nullptr を返す。
class RenderExtensionPayloads {
public:
    /// @tparam T 保持する値の型。コピーできること。
    /// @param[in] extension 拡張 ID。同じ ID の値があれば置き換える。
    /// @param[in] value 保持する値。
    template<typename T>
    void Set(std::string_view extension, T value)
    {
        if (Entry* entry = FindEntry(extension)) {
            entry->value = std::move(value);
            return;
        }
        m_entries.push_back(Entry{std::string(extension), std::any(std::move(value))});
    }

    /// @tparam T 読み出す値の型。
    /// @param[in] extension 拡張 ID。
    /// @return 値への借用。ID が無い、または型が違う場合は nullptr。箱への次の書き込みまで有効。
    template<typename T>
    [[nodiscard]] const T* Find(std::string_view extension) const
    {
        const Entry* entry = FindEntry(extension);
        return entry ? std::any_cast<T>(&entry->value) : nullptr;
    }

    /// @tparam T 読み出す値の型。
    /// @param[in] extension 拡張 ID。
    /// @return 値への借用。ID が無い、または型が違う場合は nullptr。箱への次の書き込みまで有効。
    template<typename T>
    [[nodiscard]] T* Find(std::string_view extension)
    {
        Entry* entry = FindEntry(extension);
        return entry ? std::any_cast<T>(&entry->value) : nullptr;
    }

    /// @return 値が 1 つも無ければ true。
    [[nodiscard]] bool Empty() const { return m_entries.empty(); }

    /// @brief すべての値を捨てる。
    void Clear() { m_entries.clear(); }

private:
    struct Entry {
        std::string extension; ///< 値を書いた拡張の ID。
        std::any value; ///< 拡張が決めた型の値。
    };

    [[nodiscard]] Entry* FindEntry(std::string_view extension)
    {
        for (auto& entry : m_entries) {
            if (entry.extension == extension) {
                return &entry;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const Entry* FindEntry(std::string_view extension) const
    {
        for (const auto& entry : m_entries) {
            if (entry.extension == extension) {
                return &entry;
            }
        }
        return nullptr;
    }

    std::vector<Entry> m_entries; ///< 拡張 ID と値の組。拡張の数は少ないので線形に探す。
};

} // namespace fbzz::renderer
