/// @file    ManagedMaterialTransfers.hpp
/// @brief   Material 数値列の callback 所有 snapshot と全件検証後の atomic 書込み。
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
struct ManagedServiceCall;
struct ManagedServiceResult;
class ManagedMaterialTransfers final {
public:
    FBZZ_ENGINE_API ManagedMaterialTransfers();
    FBZZ_ENGINE_API ~ManagedMaterialTransfers();
    /// @brief Material 数値列の転送を開く (selector 30 と 32)。
    /// @param[in] call 1 回の呼び出しの入力。integer は Material のスロット番号。
    /// @param[out] result 成功したときだけ書き込む応答 (転送トークンと件数)。
    FBZZ_ENGINE_API ManagedBridgeStatus Open(const ManagedServiceCall& call, ManagedServiceResult& result);
    FBZZ_ENGINE_API ManagedBridgeStatus Run(Scene& scene, GameObject& target, Script& proxy, const ManagedBridgeRequest& request,
        ManagedServiceResult& result, ManagedBridgeReply* rawReply = nullptr);
    FBZZ_ENGINE_API void CancelOwner(uint64_t owner);
    FBZZ_ENGINE_API void RetireGeneration(uint64_t generation);
    FBZZ_ENGINE_API void EndCall(uint64_t call);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace managed_detail
} // namespace fbzz::scene
