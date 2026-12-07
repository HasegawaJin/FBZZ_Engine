/// @file    ManagedStoreServices.hpp
/// @brief   実 Save/Config ストアの同期操作 (Get/Set・Clear・ディスクとの保存/読み込み)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <span>
#include <string>
namespace fbzz::scene {
namespace managed_detail {
struct ManagedServiceResult;
/// @note Play 中だけ受け付ける。対象オブジェクトは使わない。
FBZZ_ENGINE_API ManagedBridgeStatus RunManagedStoreService(const ManagedBridgeRequest& request, int64_t integer,
    std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result);
} // namespace managed_detail
} // namespace fbzz::scene
