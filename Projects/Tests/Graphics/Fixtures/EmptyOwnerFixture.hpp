/// @file    EmptyOwnerFixture.hpp
/// @brief   テストが偽のハンドルを差し込めるよう、機能ごとの持ち主を空の状態で取り出す補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer_test {

/// @brief 機能ごとの持ち主を取得し、作成済みの資源をすべて返して空に戻す。
/// @tparam Owner ResourceLifetime::AcquireOwnedSystem で取得できる IGpuResourceOwner の型。
/// @param[in,out] resources 持ち主の寿命を管理する ResourceManager。
/// @return 空に戻した持ち主への参照。ReleaseResources は何度呼んでも安全なので、Reset 後も同じ参照を使える。
/// @note 持ち主は Acquire した時点で既定の資源を作る。テストが「資源がまだ無い」状態から偽のハンドルを差し込むために使う。
/// @note 作っただけで値を書いていない定数バッファを束縛した描画は、描画器が捨てる。本番ではビューの準備とパスが毎フレーム値を書く。
/// @note その準備を通さずにパスを直接呼ぶテストでは、値を書かない持ち主 (ShadowResources・ClusterLightResources など) をこの関数で空にする。
/// @note 空のスロットは 0 として読まれる (局所光源とその影が無いのと同じ)。
/// @note 前の呼び出しの後で持ち主へ入れたハンドルも返す。フィクスチャが使い続けるハンドルを貸すときは、最初に 1 回だけ呼ぶこと。
template <typename Owner>
Owner& AcquireEmptyOwner(renderer::ResourceManager& resources)
{
    auto& owner = resources.Lifetime().AcquireOwnedSystem<Owner>();
    owner.ReleaseResources(resources);
    return owner;
}

} // namespace fbzz::renderer_test
