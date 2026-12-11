/// @file    InstanceInputRules.hpp
/// @brief   配置物の描画入力が、描画・GPU カリング・Hi-Z 遮蔽判定の前提を満たすかを調べる規則。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>

namespace fbzz::renderer::instancing {
/// @brief 描画入力の構造 (LOD 数・部品数・レイヤー・配置数) が GPU の固定長配列とビューのマスクに収まるか調べる。
/// @param[in] cullingMask このビューで描画を許すレイヤーのビット集合。
/// @param[in] input 調べる描画入力。
/// @return カリングと描画を組み立ててよければ true。
[[nodiscard]] bool HasValidInput(uint32_t cullingMask,const RenderInstanceInput& input);

/// @brief カメラ視点の Hi-Z 遮蔽判定に使える材質だけで構成された入力か調べる。
/// @param[in] input 調べる描画入力。
/// @return 不透明部品が 1 つ以上あり、全部品が G-buffer 対応で深度バイアスと葉の揺れの異常がなければ true。
[[nodiscard]] bool HasHiZMaterials(const RenderInstanceInput& input);

/// @brief 地形の深度 Hi-Z で GPU 可視判定する候補か調べる。
/// @param[in] input 調べる描画入力。
/// @return 選択専用でなく、GPU 処理の最小配置数以上で、Hi-Z 向けの材質なら true。
[[nodiscard]] bool IsTerrainHiZCandidate(const RenderInstanceInput& input);

/// @brief 現在の設定と描画装置が、深度 Hi-Z を使った配置物の GPU カリングに対応しているか調べる。
/// @param[in] visibility 描画方式・GPU インスタンス化・表示モード・遮蔽設定と描画装置の能力を読む部品の束。
[[nodiscard]] bool SupportsTerrainHiZMode(const ViewVisibility& visibility);

/// @brief 影の Hi-Z 遮蔽判定で、幾何境界が影の位置を代表できる材質だけの入力か調べる。
/// @param[in] input 調べる描画入力。
[[nodiscard]] bool HasShadowHiZBounds(const RenderInstanceInput& input);
} // namespace fbzz::renderer::instancing
