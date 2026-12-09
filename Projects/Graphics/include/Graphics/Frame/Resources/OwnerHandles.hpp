/// @file    OwnerHandles.hpp
/// @brief   機能ごとの GPU 資源の持ち主 (IGpuResourceOwner) のハンドルを読む・返す共通の関数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {

/// @brief 持ち主を作らずに引き、そのメンバーのハンドルを読む。
/// @tparam Owner AcquireOwnedSystem に渡した持ち主の型。
/// @tparam Handle 読むメンバーの型。
/// @param[in] resources 持ち主を登録した Manager。
/// @param[in] member 読むメンバー (例: &DeferredResources::gbufferShader)。
/// @return メンバーの値。持ち主がまだ無ければ空のハンドル。
/// @note 計画や可否の判定のように、持ち主を «作らずに» 状態だけ知りたい呼び出し側が使う。
template<class Owner, class Handle>
[[nodiscard]] Handle OwnedHandle(ResourceManager& resources, Handle Owner::* member)
{
    const Owner* owner = resources.Lifetime().template TryGetOwnedSystem<Owner>();
    if (owner == nullptr) {
        return Handle{};
    }
    return owner->*member;
}

/// @brief 有効なハンドルだけを Manager へ返し、空に戻す。複数のハンドルを渡したときは、渡した順に返す。
/// @tparam Tags 資源の種類。ハンドルごとに違ってよい。
/// @param[in,out] resources 返却先の Manager。
/// @param[in,out] handles 返すハンドル。返した後はすべて空になる。
/// @note 持ち主の ReleaseResources で使う。空のハンドルには何もしないので、何度呼んでも安全。
template<class... Tags>
void ReleaseHandle(ResourceManager& resources, ResourceHandle<Tags>&... handles)
{
    const auto releaseOne = [&resources](auto& handle) {
        if (handle.IsValid()) {
            resources.Release(handle);
        }
        handle = {};
    };
    (releaseOne(handles), ...);
}

} // namespace fbzz::renderer
