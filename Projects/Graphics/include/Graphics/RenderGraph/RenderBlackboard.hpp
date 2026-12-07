/// @file    RenderBlackboard.hpp
/// @brief   パス間で受け渡す小さな値の型付きブラックボードと、そのキー型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <any>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <utility>

namespace fbzz::renderer {

/// @brief ブラックボードの値を指すキー。値の型と名前を持ち、constexpr で宣言できる。
/// @note 名前がグラフの依存解析に使う識別子になる ("bb:" を前置した資源名)。同じ名前を別の型で宣言しないこと。
/// @note 宣言は機能ごとの inline constexpr 定数にまとめる (例: Pipeline/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp)。
/// @tparam T 値の型。既定構築とコピーができること。書かれなかったキーは T{} として読める。
template<typename T>
struct BlackboardKey {
    using Value = T;
    std::string_view name; ///< 依存解析と診断に使うキー名。静的な文字列リテラルを渡す。
};

/// @brief グラフの資源名に使う、ブラックボードのキー名の前置詞。
inline constexpr std::string_view BLACKBOARD_RESOURCE_PREFIX = "bb:";

/// @brief キー名からグラフの依存解析に使う資源名を作る。
/// @param[in] keyName BlackboardKey::name。
/// @return "bb:" を前置した資源名。
[[nodiscard]] inline std::string BlackboardResourceName(std::string_view keyName)
{
    std::string name(BLACKBOARD_RESOURCE_PREFIX);
    name += keyName;
    return name;
}

/// @brief 1 ビュー・1 フレームぶんのパス間の値を型付きで保持する。
/// @note RenderPipeline が持ち、BeginBuild で空になる。パスは PassResources::Blackboard 経由で読み書きする。
/// @note 書き手→読み手の順序と、読み手より前に書き手が居ることの検査はグラフ (資源と同じ仕組み) が行う。
/// @note 同じキーの参照は、別のキーを追加しても無効にならない。
class RenderBlackboard {
public:
    /// @brief すべての値を捨てる。
    void Clear() { m_values.clear(); }

    /// @brief 値への参照を返す。まだ無ければ T{} で作る。
    /// @param[in] key 値のキー。
    /// @return 読み書きできる値への参照。
    template<typename T>
    [[nodiscard]] T& Get(BlackboardKey<T> key)
    {
        std::any& slot = m_values[key.name];
        if (T* value = std::any_cast<T>(&slot)) {
            return *value;
        }
        slot = T{};
        return *std::any_cast<T>(&slot);
    }

    /// @brief 値のコピーを返す。書かれていなければ T{}。
    /// @param[in] key 値のキー。
    /// @return 保持している値、または既定値。
    template<typename T>
    [[nodiscard]] T Value(BlackboardKey<T> key) const
    {
        const auto it = m_values.find(key.name);
        if (it == m_values.end()) {
            return T{};
        }
        const T* value = std::any_cast<T>(&it->second);
        return value ? *value : T{};
    }

    /// @brief 値を書く。
    /// @param[in] key 値のキー。
    /// @param[in] value 書く値。
    template<typename T>
    void Set(BlackboardKey<T> key, T value)
    {
        Get(key) = std::move(value);
    }

    /// @brief このキーに値が書かれているかどうか。
    /// @param[in] key 値のキー。
    template<typename T>
    [[nodiscard]] bool Has(BlackboardKey<T> key) const
    {
        const auto it = m_values.find(key.name);
        return it != m_values.end() && it->second.type() == typeid(T);
    }

private:
    std::unordered_map<std::string_view, std::any> m_values; ///< キー名から値を引く表。キー名は静的な文字列を指す。
};

} // namespace fbzz::renderer
