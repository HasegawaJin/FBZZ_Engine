/// @file    SurfacePatchIndices.cpp
/// @brief   パッチのインデックス列 (粗い隣との境界の縫合を含む) と、規則的な格子のストリップ列を作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "SurfacePatchLodInternal.hpp"
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cfenv>
#include <cmath>
#include <queue>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <type_traits>
#include <utility>


namespace fbzz::renderer {

using surface_patch_detail::ALL_EDGES;
using surface_patch_detail::STRIP_CUT;
using surface_patch_detail::ValidResolution;

namespace {

template<class Visitor>
// パッチの格子を 2x2 セルごとの「扇」に分けて、扇ごとに中心と外周の頂点番号を visit へ渡す。
// 外周 8 点のうち、粗い隣に接する辺の途中の頂点は省く。省くことで、細かいパッチと粗い隣パッチの境界に隙間ができない。
void VisitSurfacePatchFans(uint32_t cellsPerPatch, uint8_t coarseEdgeMask, Visitor&& visit)
{
    // 頂点の列数はセル数 + 1。頂点番号は「行 x 列数 + 列」。
    const uint32_t columns = cellsPerPatch + 1u;
    constexpr std::array<std::array<uint32_t, 2>, 8> perimeterOffsets = {{
        {0, 0}, {0, 1}, {0, 2}, {1, 2}, {2, 2}, {2, 1}, {2, 0}, {1, 0}
    }};
    // 2x2 セルの中心から辺を扇状に張る。複数辺の縫合が角で交わっても内部 T 接合を作らない。
    for (uint32_t z = 0; z < cellsPerPatch; z += 2u) {
        for (uint32_t x = 0; x < cellsPerPatch; x += 2u) {
            std::array<uint32_t, 8> perimeter{};
            uint32_t count = 0;
            for (const auto& offset : perimeterOffsets) {
                const uint32_t px = x + offset[0], pz = z + offset[1];
                const bool omitZ = ((px == 0 && (coarseEdgeMask & 1u))
                    || (px == cellsPerPatch && (coarseEdgeMask & 2u))) && (pz & 1u);
                const bool omitX = ((pz == 0 && (coarseEdgeMask & 4u))
                    || (pz == cellsPerPatch && (coarseEdgeMask & 8u))) && (px & 1u);
                if (!omitX && !omitZ) {
                    perimeter[count++] = pz * columns + px;
                }
            }
            const uint32_t center = (z + 1u) * columns + x + 1u;
            visit(center, std::span<const uint32_t>{perimeter.data(), count});
        }
    }
}

} // namespace

// パッチ 1 枚ぶんの三角形リストのインデックスを作る。粗い辺のマスクごとに 16 通りあり、共有して使う。
// 扇ごとに、中心と外周の隣り合う 2 点で三角形を作る。
bool BuildSurfacePatchIndices(uint32_t cellsPerPatch, uint8_t coarseEdgeMask,
                             std::vector<uint32_t>& outIndices)
{
    if (!ValidResolution(cellsPerPatch) || (coarseEdgeMask & ~ALL_EDGES) != 0) {
        return false;
    }
    std::vector<uint32_t> indices;
    indices.reserve(static_cast<size_t>(cellsPerPatch) * cellsPerPatch * 6u);
    VisitSurfacePatchFans(cellsPerPatch, coarseEdgeMask, [&](uint32_t center, std::span<const uint32_t> perimeter) {
        for (size_t edge = 0; edge < perimeter.size(); ++edge) {
            indices.insert(indices.end(), {center, perimeter[edge], perimeter[(edge + 1u) % perimeter.size()]});
        }
    });
    outIndices = std::move(indices);
    return true;
}

// 三角形ストリップ形式のインデックスを作る (リスト形式と同じ面を、より少ないインデックスで)。
// 扇の 8 面を最大 3 面ずつの帯に分け、帯の間を STRIP_CUT で区切る。
bool BuildSurfacePatchStripIndices(uint32_t cellsPerPatch, uint8_t coarseEdgeMask,
    std::vector<uint32_t>& outIndices)
{
    if (!ValidResolution(cellsPerPatch) || (coarseEdgeMask & ~ALL_EDGES) != 0) {
        return false;
    }
    constexpr size_t FACES_PER_STRIP = 3;
    // 8 面の扇は最大 3 本に分かれ、各 Strip に追加 2 頂点と再開値が要る。
    constexpr size_t MAX_INDICES_PER_FAN = 8 + 3 * 3;
    const size_t fansPerAxis = cellsPerPatch / 2u;
    std::vector<uint32_t> indices;
    indices.reserve(fansPerAxis * fansPerAxis * MAX_INDICES_PER_FAN - 1u);
    VisitSurfacePatchFans(cellsPerPatch, coarseEdgeMask, [&](uint32_t center, std::span<const uint32_t> perimeter) {
        const size_t count = perimeter.size();
        // List と同じ扇・面順を保つ。中心を 3 番目に置くと交互の巻き順で連続する 3 面を表せる。
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d9/triangle-strips Triangle Strips の面の巻き順。
        for (size_t edge = 0; edge < count; edge += FACES_PER_STRIP) {
            if (!indices.empty()) {
                indices.push_back(STRIP_CUT);
            }
            indices.insert(indices.end(), {perimeter[edge], perimeter[(edge + 1u) % count], center});
            const size_t end = (std::min)(count, edge + FACES_PER_STRIP);
            for (size_t next = edge + 1u; next < end; ++next) {
                indices.push_back(perimeter[(next + 1u) % count]);
            }
        }
    });
    outIndices = std::move(indices);
    return true;
}

// 欠けのない規則的な格子を、1 本の三角形ストリップで作る。行ごとに STRIP_CUT で区切り、列ごとに上下の頂点を交互に並べる。
bool BuildRegularSurfaceStripIndices(uint32_t cellsX, uint32_t cellsZ, std::vector<uint32_t>& outIndices)
{
    if (cellsX == 0 || cellsZ == 0 || cellsX > 512 || cellsZ > 512) {
        return false;
    }
    const uint32_t columns = cellsX + 1u;
    std::vector<uint32_t> strip;
    strip.reserve(static_cast<size_t>(2u * columns + 1u) * cellsZ - 1u);
    for (uint32_t z = 0; z < cellsZ; ++z) {
        if (z != 0) {
            strip.push_back(STRIP_CUT);
        }
        for (uint32_t x = 0; x < columns; ++x) {
            strip.push_back(z * columns + x);
            strip.push_back((z + 1u) * columns + x);
        }
    }
    outIndices = std::move(strip);
    return true;
}

}
