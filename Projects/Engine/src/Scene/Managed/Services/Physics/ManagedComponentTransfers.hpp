/// @file    ManagedComponentTransfers.hpp
/// @brief   Ragdoll の骨名 recipe 全件を同期 call が未公開候補として所有する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <memory>
#include <span>
#include <string>
namespace fbzz::scene { class Scene; class GameObject; }
namespace fbzz::scene::managed_detail {
struct ManagedServiceResult;
class ManagedComponentTransfers final {
public:
    FBZZ_ENGINE_API ManagedComponentTransfers();
    FBZZ_ENGINE_API ~ManagedComponentTransfers();
    /// @brief Ragdoll の骨名 recipe の転送 (開始・chunk・確定・中止) の selector かを返す。
    FBZZ_ENGINE_API static bool Handles(const ManagedBridgeRequest& request);
    /// @note 開始 (BEGIN_ROOT_TRANSFER) は depth と count と対象 recipe、APPEND_ROOT_NAME_CHUNK は順序付き chunk、COMMIT_ROOT_TRANSFER は確定、ABORT_ROOT_TRANSFER は中止。
    FBZZ_ENGINE_API ManagedBridgeStatus Run(Scene& scene, GameObject& target, const ManagedBridgeRequest& request,
        int64_t integer, std::span<const float> values, std::span<const std::string> text,
        ManagedServiceResult& result, bool fixedUpdate);
    FBZZ_ENGINE_API void EndCall(uint64_t call);
    FBZZ_ENGINE_API void CancelOwner(uint64_t owner);
    FBZZ_ENGINE_API void RetireGeneration(uint64_t generation);
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace fbzz::scene::managed_detail
