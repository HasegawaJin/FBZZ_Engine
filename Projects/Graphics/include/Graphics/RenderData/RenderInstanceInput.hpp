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
    uint32_t id = 0;
    math::Vector3 position{};
    math::Vector3 eulerRadians{};
    math::Vector3 scale{1,1,1};
    bool active = true;
};
/// @note 変更前のリビジョンと変更スロットを使い、GPU キャッシュへ編集箇所だけを反映する。
struct InstanceSetData {
    uint64_t revision = 1, parentRevision = 0;
    std::vector<InstancePlacement> placements;
    std::vector<uint32_t> dirtySlots;
};
} // namespace fbzz::renderer
