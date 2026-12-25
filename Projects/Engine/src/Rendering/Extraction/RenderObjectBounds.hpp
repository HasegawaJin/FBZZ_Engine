/// @file    RenderObjectBounds.hpp
/// @brief   描画物のワールド境界 (球と箱) の計算。カリングと影の範囲が同じ規則を使う。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Frame/Visibility/RenderVisibility.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <cstddef>

namespace fbzz::renderer { struct Mesh; }

namespace fbzz::scene {

class GameObject;
struct SkinnedMeshRenderer;
struct Transform;

/// @note 形状密度の粗い指標。遮蔽登録は別途 Mesh::occlusionRadius と現在の材質被覆を要求する。
[[nodiscard]] FBZZ_ENGINE_API bool IsReliableOccluder(const renderer::Mesh& mesh);

/// @note boundsRadius が 0 なら未確定の半径 0。padding はワールド空間の外接球だけへ加える。
FBZZ_ENGINE_API renderer::WorldBounds ComputeWorldBounds(const Transform& tf, const renderer::Mesh& mesh,
                               float padding = 0.0f);

/// @return 現在のワールド行列の各軸の最大ノルム。非一様・負スケールにも対応する。
FBZZ_ENGINE_API float ComputeWorldBoundsScale(const math::Matrix4& world);
/// @return 選択した材質スロットのワールド空間における葉の変位。境界を解決できない場合は -1 を返し、カリング対象から外す。
/// @note インポーターや GPU のコールバックを起動せず現在の不変設定を読み、スロット上書きは材質同期と同順に適用する。
[[nodiscard]] FBZZ_ENGINE_API float ComputeLeafWindBoundsPadding(const GameObject& go, size_t slotCount);
/// @pre maximumScale はこのワールド行列から求め、両方の値をコールバックなしの同じ抽出で取得すること。
FBZZ_ENGINE_API renderer::WorldBounds ComputeWorldBounds(const math::Matrix4& world, float maximumScale,
                               const renderer::Mesh& mesh, float padding = 0.0f);

/// @brief ComputeWorldBounds と同じ中心で、メッシュを包むワールド AABB の半分の大きさを求める。
/// @param[in] world ローカルからワールドへの変換。非一様・負スケールと回転を含んでよい。
/// @param[in] mesh 境界を計算済みのメッシュ。
/// @return ワールド AABB の半分の大きさ [m]。箱が未計算、または境界球に届かず整合しない場合は renderer::UNKNOWN_BOUNDS_EXTENTS。
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 ComputeWorldExtents(const math::Matrix4& world, const renderer::Mesh& mesh);

/// @brief SkinnedMeshRenderer の全 submesh bounds を 1 つの保守的なワールド球へまとめる。false の場合は CPU bounds 未生成などで安全にカリングできないため、呼び出し側は描画を継続する。
/// @note Transform でなく GameObject を受ける。骨がバインドポーズから大きく離れる構成ではバインドポーズ球が実体と別の場所に残るため、親をたどって Animator を引き、そこに焼かれた «いまの骨の広がり» を使う (AnimatorSystem::UpdateSkinnedBounds)。
FBZZ_ENGINE_API bool ComputeSkinnedWorldBounds(const GameObject& go,
                               const SkinnedMeshRenderer& smr,
                               renderer::WorldBounds& outBounds,
                               float padding = 0.0f);

} // namespace fbzz::scene
