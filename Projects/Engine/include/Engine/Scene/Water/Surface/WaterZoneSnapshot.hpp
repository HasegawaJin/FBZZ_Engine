/// @file    WaterZoneSnapshot.hpp
/// @brief   複数水域の和集合と河口属性を描画・照会・物理へ渡す数値契約。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Water/Surface/WaterSpline.hpp>
#include <array>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace fbzz::scene {
/// @brief 水域 (ゾーン) へ統合する水面 1 つの形状と優先度。
struct WaterZoneSource {
    std::shared_ptr<const WaterSplineSnapshot> geometry; ///< 水面のスプライン形状。不変のスナップショットを共有する。
    int priority = 0; ///< 重なったときの優先度。大きい方が勝つ。
};

/// @brief 河口で別の水面へ滑らかにつなぐための入力。
struct WaterZoneMouthInput {
    std::uint32_t sourceIndex = 0; ///< 河口を持つ水面の添字 (WaterZoneSource の並び)。
    math::Vector3 endpoint = math::Vector3::ZERO; ///< 河口の端点 (ワールド空間 [m])。
    math::Vector2 inwardDirection = math::Vector2::ZERO; ///< 河口から水域の内側へ向く方向 (ワールド XZ、正規化済み)。
    float blendLength = 20.0f; ///< 河口でつなぎ合わせる距離 [m]。
    std::uint32_t receiverIndex = 0; ///< 受け側の水面の添字 (WaterZoneSource の並び)。
    float riverEndpointDistance = -1.0f; ///< 河川中心線の始点から河口の端点までの距離 [ワールド m]。負なら未設定。
};

/// @brief 水域の頂点ごとの材質の混合。受け側と発生元の補間に使う。
struct WaterZoneMaterialSample {
    std::uint32_t receiver = 0; ///< 受け側の水面の添字。
    std::uint32_t source = 0; ///< 発生元の水面の添字。
    float sourceWeight = 0.0f; ///< 発生元の材質の重み (0..1)。
};

/// @brief 複数の水面を統合した水域の、不変の形状と材質の混合。
struct WaterZoneSnapshot {
    WaterSplineSnapshot geometry; ///< 統合した水面の形状。
    std::vector<std::array<std::uint32_t, 2>> boundaryEdges; ///< 境界の辺。頂点の添字の組。
    std::vector<WaterZoneMaterialSample> materials; ///< 形状の頂点順。水面と同じ発生元・受け側補間を用いる。
    std::uint32_t sourceCount = 0; ///< 統合に使った水面の数。
    std::uint32_t mouthCount = 0; ///< 統合に使った河口の数。
};

/// @brief 水域ゾーンの構築設定。水深の上限・メッシュの粗さ・材質の混合を決める。
struct WaterZoneBuildOptions {
    float maximumWaterDepth = 0.0f; ///< 頂点の水深の上限 [m]。有限で 0 以上。
    float maximumWorldCellSize = 0.0f; ///< メッシュ分割後の辺の長さの目標 [ワールド m]。正の有限値。
    bool blendMaterials = false; ///< 頂点ごとの材質の混合 (WaterZoneSnapshot::materials) を作るか。
};

/// @note source[0]はZoneの親水域で既定の接続先。同じpriorityでは入力順を優先する。
/// @return 無効入力・形状/演算予算超過ではfalse。outは未変更、diagnosticへ理由を返す。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/water-meshing-system-and-surface-rendering-in-unreal-engine Epic Water Zoneと共有水面メッシュ。
[[nodiscard]] FBZZ_ENGINE_API bool BuildWaterZoneSnapshot(std::span<const WaterZoneSource> sources,
    std::span<const WaterZoneMouthInput> mouths, const Transform& ownerTransform,
    const WaterZoneBuildOptions& options, WaterZoneSnapshot& out, std::string& diagnostic);
}
