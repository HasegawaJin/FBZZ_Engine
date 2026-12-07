/// @file    EmptyOwnerFixture.hpp
/// @brief   テストが偽のハンドルを差し込めるよう、機能ごとの持ち主を空の状態で取り出す補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Renderer/Resources/ResourceManager.hpp>

namespace fbzz::renderer_test {

/// @brief 機能ごとの持ち主を取得し、作成済みの資源をすべて返して空に戻す。
/// @tparam Owner ResourceLifetime::AcquireOwnedSystem で取得できる IGpuResourceOwner の型。
/// @param[in,out] resources 持ち主の寿命を管理する ResourceManager。
/// @return 空に戻した持ち主への参照。ReleaseResources は何度呼んでも安全なので、Reset 後も同じ参照を使える。
/// @note 持ち主は Acquire した時点で既定の資源を作る。テストが「資源がまだ無い」状態から偽のハンドルを差し込むために使う。
template <typename Owner>
Owner& AcquireEmptyOwner(renderer::ResourceManager& resources)
{
    auto& owner = resources.Lifetime().AcquireOwnedSystem<Owner>();
    owner.ReleaseResources(resources);
    return owner;
}

} // namespace fbzz::renderer_test
