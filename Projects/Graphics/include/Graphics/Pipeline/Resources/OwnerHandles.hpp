/// @file    OwnerHandles.hpp
/// @brief   機能ごとの GPU 資源の持ち主 (IGpuResourceOwner) のハンドルを読む・返す共通の関数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>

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

/// @brief 有効なハンドルだけを Manager へ返し、空に戻す。
/// @tparam Tag 資源の種類。
/// @param[in,out] resources 返却先の Manager。
/// @param[in,out] handle 返すハンドル。返した後は空になる。
/// @note 持ち主の ReleaseResources で使う。空のハンドルには何もしないので、何度呼んでも安全。
template<class Tag>
void ReleaseHandle(ResourceManager& resources, ResourceHandle<Tag>& handle)
{
    if (handle.IsValid()) {
        resources.Release(handle);
    }
    handle = {};
}

} // namespace fbzz::renderer
