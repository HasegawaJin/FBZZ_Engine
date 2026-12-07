/// @file    ManagedRenderTransfers.hpp
/// @brief   Line と手続き Mesh の未公開 CPU buffer を同期 scope 内で一度だけ commit する。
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
class Script;
namespace managed_detail {
struct ManagedServiceResult;
inline constexpr uint32_t MANAGED_MESH_VERTEX_PAGE_FLOAT_CAPACITY = 128u * 15u; ///< 128頂点分の座標・法線・接線・UV・色の合計要素数。

class ManagedRenderTransfers final {
public:
    FBZZ_ENGINE_API ManagedRenderTransfers();
    FBZZ_ENGINE_API ~ManagedRenderTransfers();
    /// @brief 点列・頂点列の一括転送 (開始・ページの追記・確定・中止) の selector かを返す。
    /// @param[in] request 受け取った要求。
    /// @return Line の点列転送、または手続き Mesh の転送の selector なら true。
    FBZZ_ENGINE_API static bool Handles(const ManagedBridgeRequest& request);
    /// @note 全 stage を owner/generation/instance/call/Scene/Entity/object token/Component birth に結ぶ。
    /// @return 失敗で live geometry と result は未変更。正常 commit だけが候補 buffer の所有を移す。
    FBZZ_ENGINE_API ManagedBridgeStatus Run(Scene& scene, GameObject& target, Script& view, const ManagedBridgeRequest& request,
        int64_t integer, std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result);
    FBZZ_ENGINE_API void CancelOwner(uint64_t owner);
    FBZZ_ENGINE_API void RetireGeneration(uint64_t generation);
    FBZZ_ENGINE_API void EndCall(uint64_t call);
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace managed_detail
} // namespace fbzz::scene
