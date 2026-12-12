/// @file    RenderExtensionState.hpp
/// @brief   ビュー資源・共有資源が持つ、拡張ごとの型消去された状態の置き場。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 拡張 (IRenderExtension) がビュー単位・共有の持ち物 (GPU ハンドル・履歴・準備結果) を、通常経路の構造体へ
/// @note       その拡張の型を持ち込まずに預ける。拡張 ID (拡張の Name) をキーに、値の型は拡張だけが知る。
/// @note 通常経路は中身を読まない。リセット・解放・フレーム開始の通知だけを、状態の型が持つ関数を介して伝える。
/// @note 拡張を登録していなければ空のまま。状態はビューの組み立ての最初 (IRenderExtension::RegisterStates) に Register で作り、以後は Find で読むだけにする。
/// @see Docs/design/RayTracing.md 拡張点
#pragma once
#include <memory>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

/// @brief 拡張 ID をキーに、拡張が決めた型の状態を 1 つずつ所有する箱。
/// @note 状態の型 T は、次の関数を持てば通知を受ける (どちらも省略してよい)。
/// @note       void BeginFrame();                        ビューの準備の開始時に、前フレームの一時値を戻す。
/// @note       void Release(ResourceManager& resources); 持っている GPU 資源を解放し、既定値へ戻す。
/// @note 描画スレッドだけが触る。コピーできない (所有する状態が共有されないようにするため)。
class RenderExtensionState {
public:
    RenderExtensionState() = default;
    RenderExtensionState(RenderExtensionState&&) noexcept = default;
    RenderExtensionState& operator=(RenderExtensionState&&) noexcept = default;
    RenderExtensionState(const RenderExtensionState&) = delete;
    RenderExtensionState& operator=(const RenderExtensionState&) = delete;

    /// @brief 拡張の状態を登録する。登録済みなら何もしない (ビューを組むたびに組み立てから呼ばれるため)。
    /// @tparam T 状態の型。既定構築できること。同じ ID を別の型で呼び出さないこと。
    /// @param[in] extension 拡張 ID。
    /// @return 当該 ID の状態への参照。参照は箱の寿命の間有効 (要素の実体は移動しない)。
    /// @note 呼んでよいのは組み立ての登録 (IRenderExtension::RegisterStates の実装) だけ。読む側は Find を使い、状態を作らない。
    template<typename T>
    T& Register(std::string_view extension)
    {
        if (T* existing = Find<T>(extension)) {
            return *existing;
        }
        Entry entry;
        entry.extension = std::string(extension);
        entry.type = &typeid(T);
        entry.value = std::make_shared<T>();
        if constexpr (requires(T& state) { state.BeginFrame(); }) {
            entry.beginFrame = [](void* state) { static_cast<T*>(state)->BeginFrame(); };
        }
        if constexpr (requires(T& state, ResourceManager& resources) { state.Release(resources); }) {
            entry.release = [](void* state, ResourceManager& resources) { static_cast<T*>(state)->Release(resources); };
        }
        T* created = static_cast<T*>(entry.value.get());
        m_entries.push_back(std::move(entry));
        return *created;
    }

    /// @tparam T 状態の型。
    /// @param[in] extension 拡張 ID。
    /// @return 状態への借用。ID が無い、または型が違う場合は nullptr。
    template<typename T>
    [[nodiscard]] T* Find(std::string_view extension)
    {
        for (auto& entry : m_entries) {
            if (entry.extension == extension && *entry.type == typeid(T)) {
                return static_cast<T*>(entry.value.get());
            }
        }
        return nullptr;
    }

    /// @tparam T 状態の型。
    /// @param[in] extension 拡張 ID。
    /// @return 状態への借用。ID が無い、または型が違う場合は nullptr。
    template<typename T>
    [[nodiscard]] const T* Find(std::string_view extension) const
    {
        for (const auto& entry : m_entries) {
            if (entry.extension == extension && *entry.type == typeid(T)) {
                return static_cast<const T*>(entry.value.get());
            }
        }
        return nullptr;
    }

    /// @brief すべての状態の BeginFrame を呼ぶ。BeginFrame を持たない型は何もしない。
    void BeginFrame()
    {
        for (auto& entry : m_entries) {
            if (entry.beginFrame) {
                entry.beginFrame(entry.value.get());
            }
        }
    }

    /// @brief すべての状態の Release を呼ぶ。状態そのものは残し、既定値に戻った状態を再利用する。
    /// @param[in] resources 状態が持つ GPU 資源の管理器。
    void ReleaseAll(ResourceManager& resources)
    {
        for (auto& entry : m_entries) {
            if (entry.release) {
                entry.release(entry.value.get(), resources);
            }
        }
    }

    /// @return 状態が 1 つも無ければ true。
    [[nodiscard]] bool Empty() const { return m_entries.empty(); }

private:
    struct Entry {
        std::string extension; ///< 状態を作った拡張の ID。
        const std::type_info* type = nullptr; ///< 状態の型。別の型での読み出しを弾く。
        std::shared_ptr<void> value; ///< 状態の実体。make_shared<T> が型 T の削除関数を持つ。箱はコピーできないので共有されない。
        void (*beginFrame)(void*) = nullptr; ///< 状態の BeginFrame。型が持たなければ null。
        void (*release)(void*, ResourceManager&) = nullptr; ///< 状態の Release。型が持たなければ null。
    };

    std::vector<Entry> m_entries; ///< 拡張 ID と状態の組。要素の実体は別に確保されるので、vector の再配置で状態の参照は動かない。
};

} // namespace fbzz::renderer
