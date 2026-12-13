/// @file    DX12BarrierTranslation.hpp
/// @brief   API に依らないバリアの形 (GraphBarrier.hpp) を、D3D12 の従来の状態 (D3D12_RESOURCE_STATES) と Enhanced Barriers の同期・アクセス・レイアウトへ変換する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
///
/// @note GPU に触らない純粋な変換だけを置く。どの資源へいつ出すかは DX12StateTracker が決める。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html D3D12 Enhanced Barriers
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Commands/GraphBarrier.hpp>

#include <array>
#include <cstddef>
#include <d3d12.h>
#include <optional>

namespace fbzz::renderer {

/// @brief 使い方と面に当たる従来の資源の状態。
/// @param[in] use 使い方。UNDEFINED と EXTERNAL は COMMON。
/// @param[in] plane 面。描画先の深度は DEPTH_WRITE。
/// @param[in] queue その使い方で面を触るキュー。
/// @return シェーダーの読み取りは、描画キューが触るならピクセルとそれ以外の両方の読み取り (どの段階から読まれても遷移が要らない)、コンピュートキューだけが触るならピクセル以外の読み取り。
/// @note コンピュートキューは PIXEL_SHADER_RESOURCE を含む状態から切り替えられない。コンピュートキューで書き換える面を、ピクセルの読み取りを含む状態にしてはならない。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_states D3D12_RESOURCE_STATES
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization Multi-engine synchronization: Multi-queue resource access
[[nodiscard]] FBZZ_GRAPHICS_API D3D12_RESOURCE_STATES LegacyStateOf(GraphResourceUse use, GraphResourcePlane plane,
    GraphQueue queue = GraphQueue::GRAPHICS);

/// @brief 束縛が求める従来の状態に当たる使い方。描画先・深度の書き込み・UAV・シェーダーの読み取り以外は空。
/// @param[in] state 束縛が求める状態。
[[nodiscard]] FBZZ_GRAPHICS_API std::optional<GraphResourceUse> UseOfLegacyState(D3D12_RESOURCE_STATES state);

/// @brief 今の状態のままで、求められた状態の使い方ができるか。
/// @param[in] current 今の状態。
/// @param[in] required 束縛が求める状態。
/// @return 同じ状態か、読み取りだけの状態で current が required の読み取りを含むなら true (例: 両方の読み取り ⊇ ピクセルの読み取り)。
[[nodiscard]] FBZZ_GRAPHICS_API bool SatisfiesState(D3D12_RESOURCE_STATES current, D3D12_RESOURCE_STATES required);

/// @brief 範囲 1 つを、Enhanced Barriers の同期・アクセス・レイアウトへ変換する。
[[nodiscard]] FBZZ_GRAPHICS_API D3D12_BARRIER_SYNC ToBarrierSync(GraphSync sync);
/// @copydoc ToBarrierSync
[[nodiscard]] FBZZ_GRAPHICS_API D3D12_BARRIER_ACCESS ToBarrierAccess(GraphAccess access);
/// @copydoc ToBarrierSync
[[nodiscard]] FBZZ_GRAPHICS_API D3D12_BARRIER_LAYOUT ToBarrierLayout(GraphLayout layout);

/// @brief テクスチャ 1 枚の全サブリソースへの Enhanced Barrier を作る。
/// @param[in] resource 対象。
/// @param[in] before 前の範囲 (前の処理の完了を待ち、書き込みを書き戻す)。
/// @param[in] after 後の範囲。
/// @param[in] discard 前の中身を捨てて初期化するか (領域を引き継いだ描画先・深度)。before のレイアウトが UNDEFINED のときだけ使う。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#placed-resource-metadata-initialization D3D12 Enhanced Barriers: Placed Resource Metadata Initialization
[[nodiscard]] FBZZ_GRAPHICS_API D3D12_TEXTURE_BARRIER MakeTextureBarrier(ID3D12Resource* resource, const GraphBarrierScope& before,
    const GraphBarrierScope& after, bool discard);

/// @brief 領域を引き継ぐ前の全体の同期の本数。書き込みの種類 (描画先・深度・UAV) ごとに 1 本。
inline constexpr size_t ALIASING_SYNC_BARRIERS = 3;

/// @brief 領域を引き継ぐ前の全体の同期。前の持ち主 (同じビューの別の資源・別のビュー) の書き込みの完了と書き戻しを待つ。
/// @note Enhanced Barriers には aliasing barrier が無いので、全体の同期と UNDEFINED レイアウトからの遷移で同じ意味を作る。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#resource-aliasing D3D12 Enhanced Barriers: Resource Aliasing
[[nodiscard]] FBZZ_GRAPHICS_API std::array<D3D12_GLOBAL_BARRIER, ALIASING_SYNC_BARRIERS> MakeAliasingSync();

/// @brief 加速構造の構築の完了を、後の読み (レイの追跡・TLAS の構築) に待たせる全体の同期。
/// @note 加速構造はレイアウトを持たないので、遷移ではなく同期とアクセス (構築の書き込み → 読み取り) だけを指定する。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html#access-bits-barrier-sync-compatibility D3D12 Enhanced Barriers: Access Bits Barrier Sync Compatibility
[[nodiscard]] FBZZ_GRAPHICS_API D3D12_GLOBAL_BARRIER MakeAccelerationStructureSync();

} // namespace fbzz::renderer
