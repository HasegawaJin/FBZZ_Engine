/// @file    ShadowTileRenderer.hpp
/// @brief   影アトラスのタイル 1 枚 (カスケード / Spot・Point) を描く ShadowTileRenderer。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 影パス内部のヘッダー。公開 API ではない。
#pragma once
#include "ShadowCaster.hpp"
#include "../Instancing/InstanceShadowBatch.hpp"
#include "../Surfaces/TerrainShadowBatch.hpp"
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer::shadow_detail {

/// @brief タイルの描画が参照する、可視性の準備結果。
struct ShadowSelections {
    const PreparedInstanceShadowBatch& instances;  ///< 準備済みのインスタンスの影描画。
    const PreparedTerrainShadowBatch& terrain;  ///< 準備済みの地形の影描画。
    std::span<const uint8_t> receipts;  ///< 提出した描画の受領情報。
    std::span<const DirectionalShadowBatchEntry> directionalBatchOrder; ///< 方向光のカスケード間で共有するインスタンス描画順。
};

/// @brief タイルの描画を段階に分ける種類。Hi-Z を使うときは OCCLUDERS の後に INSTANCES を描く。
enum class ShadowTilePhase { ALL, OCCLUDERS, INSTANCES };

/// @brief 影アトラスのタイル 1 枚へ、ビューポート・フレーム定数・caster の提出を行う。
/// @note caster 配列と可視性の準備結果は全タイルで共有し、タイルごとに違う行列とビューポートだけを受け取る。
class ShadowTileRenderer {
public:
    /// @param[in,out] ctx パスの文脈。
    /// @param[in,out] out 統計と提出数の書き込み先。
    /// @param[in] casters 光源に近い順に並んだ caster。呼び出し側がタイル描画の間保持する。
    /// @param[in] selections 可視性の準備結果。呼び出し側がタイル描画の間保持する。
    ShadowTileRenderer(const RenderViewInputs& ctx, RenderPassOutputs& out, const std::vector<ShadowCaster>& casters, const ShadowSelections& selections);

    /// @brief カスケード 1 枚をアトラスの担当タイルへ描く。
    /// @param[in] cascade 描くカスケード。
    /// @param[in] cascadeIndex アトラス内の元のカスケード番号。
    /// @param[in] selectionIndex 可視性の準備結果の中でのビュー番号。
    /// @param[in] usesBakedStaticDepth ベイク済みの静的深度を復元して描くか。
    /// @param[in] staticDepth 静的キャッシュの深度。無効なら全 caster を描く。
    /// @param[in] phase 描く段階。
    void DrawCascade(const ShadowCascade& cascade, int cascadeIndex, size_t selectionIndex,
        bool usesBakedStaticDepth, ResourceHandle<TextureTag> staticDepth, ShadowTilePhase phase) const;

    /// @brief Spot / Point のタイル 1 枚を描く。
    /// @param[in] view 描くビュー。
    /// @param[in] viewIndex Spot / Point スロット番号。
    /// @param[in] selectionIndex 可視性の準備結果の中でのビュー番号。
    /// @param[in] staticDepth 静的キャッシュの深度。無効なら全 caster を描く。
    /// @param[in] phase 描く段階。
    void DrawPunctualView(const PunctualShadowView& view, int viewIndex, size_t selectionIndex,
        ResourceHandle<TextureTag> staticDepth, ShadowTilePhase phase) const;

    /// @brief 描き終えたタイルの範囲だけ Hi-Z を作り、各ビューへ割り当てる。
    /// @param[in,out] ctx パスの文脈。
    /// @param[in] atlas 深度を書いたアトラス。
    /// @param[in,out] views アトラス内のビュー。選んだビューへ Hi-Z と範囲内の座標を書く。
    /// @param[in] viewMask Hi-Z を作るビューのビットマスク。
    static void PrepareAtlasHiZ(const RenderViewInputs& ctx, ResourceHandle<RenderTargetTag> atlas,
        std::span<InstanceShadowView> views, uint32_t viewMask);

private:
    const RenderViewInputs& m_ctx; ///< パスの文脈。
    RenderPassOutputs& m_out; ///< 統計と提出数の書き込み先。
    const std::vector<ShadowCaster>& m_casters; ///< 光源に近い順の caster。
    const ShadowSelections& m_selections; ///< 可視性の準備結果。
};

} // namespace fbzz::renderer::shadow_detail
