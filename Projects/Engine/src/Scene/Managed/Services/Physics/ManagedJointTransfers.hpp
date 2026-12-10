/// @file    ManagedJointTransfers.hpp
/// @brief   Joint chain の全件候補と row birth を同期 call が所有する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <memory>
#include <span>
#include <string>
namespace fbzz::scene {
class Scene;
class GameObject;
}
namespace fbzz::scene::managed_detail {
struct ManagedServiceCall;
struct ManagedServiceResult;
class ManagedJointTransfers final {
public:
    using Resolver = ManagedBridgeStatus (*)(void*, uint64_t, GameObject*&);
    FBZZ_ENGINE_API ManagedJointTransfers();
    FBZZ_ENGINE_API ~ManagedJointTransfers();
    /// @brief 鎖の転送の続きの入力。Resolver は鎖の対象の ID から GameObject を解決する。
    struct ChainCall {
        Scene& scene;                        ///< 対象のシーン。
        GameObject& target;                  ///< 鎖を持つオブジェクト。
        const ManagedBridgeRequest& request; ///< 受け取った要求。
        Resolver resolver;                   ///< 鎖の対象の ID を解決する関数。
        void* context;                       ///< resolver へ渡す文脈。
        bool fixed;                          ///< 固定更新の中の呼び出しなら true。
    };
    FBZZ_ENGINE_API ManagedBridgeStatus Begin(const ManagedServiceCall& call, ManagedServiceResult& result);
    FBZZ_ENGINE_API ManagedBridgeStatus Run(const ChainCall& chain, ManagedServiceResult& result);
    FBZZ_ENGINE_API void EndCall(uint64_t call);
    FBZZ_ENGINE_API void CancelOwner(uint64_t owner);
    FBZZ_ENGINE_API void RetireGeneration(uint64_t generation);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace fbzz::scene::managed_detail
