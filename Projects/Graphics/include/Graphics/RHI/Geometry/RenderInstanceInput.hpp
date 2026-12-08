/// @file    RenderInstanceInput.hpp
/// @brief   樹木とディテールが共有する不変の配置データと、解決済みのメッシュ・LOD。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <memory>
#include <vector>

namespace fbzz::renderer {
struct InstancePlacement {
    uint32_t id = 0;  ///< 配置の識別子。
    math::Vector3 position{};  ///< 位置 (ワールド空間 [m])。
    math::Vector3 eulerRadians{};  ///< オイラー角の回転 [rad]。
    math::Vector3 scale{1,1,1};  ///< スケール。
    bool active = true;  ///< 有効か。false なら描かない。
};
/// @note 変更前のリビジョンと変更スロットを使い、GPU キャッシュへ編集箇所だけを反映する。
struct InstanceSetData {
    uint64_t revision = 1, parentRevision = 0;  ///< 配置集合の版と、基にした親の版。
    std::vector<InstancePlacement> placements;  ///< 個々の配置。
    std::vector<uint32_t> dirtySlots;  ///< 前回から更新した配置のスロット番号。
};
} // namespace fbzz::renderer
