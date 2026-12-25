/// @file    ManagedObjectRegistry.hpp
/// @brief   Scene と Entity の正確な寿命を単調 object token へ接続する。
/// @author  Hasegawa Jin
/// @date    2026-10-05
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace fbzz::scene {
class Scene;
class GameObject;
namespace managed_detail {
/// @brief 個体の UUID の写し。記録と同じ場所へ置き、照合のたびに別のメモリーを読まずに済ませる。
/// @note 標準の長さだけを中に持つ。手で書き換えられたほかの長さは、確保した文字列へ逃がす。
class ManagedObjectGuid final {
public:
    /// @param[in] value 写す UUID。
    FBZZ_ENGINE_API explicit ManagedObjectGuid(const std::string& value);
    /// @brief 個体の今の UUID が、写したときと同じか。
    /// @param[in] value 個体の今の UUID。
    [[nodiscard]] FBZZ_ENGINE_API bool Matches(const std::string& value) const;

private:
    static constexpr size_t UUID_LENGTH = 36; ///< 8-4-4-4-12 桁と区切りからなる UUID の文字数。
    std::array<char, UUID_LENGTH> m_text{}; ///< 標準の長さの UUID。m_other があるときは使わない。
    std::unique_ptr<const std::string> m_other; ///< 標準でない長さの UUID。標準の長さなら nullptr。
};

/// @note メインスレッド限定。Scene の破棄通知は pointer 比較だけで記録を回収し、managed callback を呼ばない。
class ManagedObjectRegistry final {
public:
    struct Record {
        Scene* scene;
        uint64_t sceneGeneration;
        EntityID entity;
        ManagedObjectGuid guid;
    };
    FBZZ_ENGINE_API ManagedObjectRegistry();
    FBZZ_ENGINE_API ~ManagedObjectRegistry();
    ManagedObjectRegistry(const ManagedObjectRegistry&) = delete;
    ManagedObjectRegistry& operator=(const ManagedObjectRegistry&) = delete;
    FBZZ_ENGINE_API uint64_t Register(Scene& scene, GameObject& object);
    FBZZ_ENGINE_API GameObject* Resolve(Scene& scene, uint64_t token) const;
    FBZZ_ENGINE_API const Record* Find(uint64_t token) const;
    FBZZ_ENGINE_API void RetireObject(Scene& scene, EntityID entity);
    FBZZ_ENGINE_API void RetireScene(Scene& scene);
    /// @note token sequence は reset しない。CLR が保持する旧 token と再起動後の token を区別する。
    FBZZ_ENGINE_API void Clear();
    FBZZ_ENGINE_API size_t Count() const;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace managed_detail
} // namespace fbzz::scene
