/// @file    WaterMediumViewData.hpp
/// @brief   1 ビューが毎フレーム作り直す、水中媒質の表・水域の一覧・無効にした水域の印。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief 媒体表の 1 行とアトラスの 1 タイルに対応する、このビューの水域 1 つ。
/// @note 1 つの不変な RenderInputs スナップショット内で、表の行とアトラスタイルに同じ水域順を使う。
struct WaterMediumViewBody {
    uint32_t waterInputIndex = 0;  ///< RenderInputs 内の水域の番号。
    uint32_t tileX = 0;  ///< 水中アトラスのタイル X 番号。
    uint32_t tileY = 0;  ///< 水中アトラスのタイル Y 番号。
    math::Vector4 worldBoundsXZ{};  ///< 水域のワールド XZ 境界 (xy=最小、zw=最大)。
};

/// @brief 1 ビューの水中媒質のこのフレームの状態。ViewPipeline が組み立てのたびに空へ戻し、水中資源の準備 (PrepareWaterMediumResources) が埋める。
/// @note 持ち主は RenderViewResources::waterMedium。読み手は `ReadPart<RenderViewResources>(ctx).waterMedium` で読む。
/// @note 水中アトラスと界面マスクの描画先 (SizedRenderTarget) は持たない。それらはビューが持つ値で、RenderViewResources の
/// @note waterMediumAtlasRT / waterInterfaceRT を直接読む (以前は同じ物へのポインターをここに写していた)。
/// @note アトラスの描画に失敗したパスだけが書き換える (WaterMediumViewState)。失敗の伝達は後続パスがこの表の空を見て行う。
/// @see Docs/design/graphics-library.md
struct WaterMediumViewData {
    /// @note 水中データを読むパスでは、この表をピクセルシェーダーの t14 に、水中アトラスを t15 に束縛する。
    renderer::ResourceHandle<renderer::StructuredBufferTag> table; ///< 媒体表 (水域ごとの行) のハンドル。無効なら表なし。
    uint32_t bodyCount = 0;  ///< 媒体表に載せた水域の数。
    uint32_t tileResolution = 0;  ///< 水中アトラスの 1 タイルの解像度 [px]。
    std::vector<WaterMediumViewBody> bodies;  ///< このビューの媒体表に載せた水域。
    /// @note ビューの資源上限で省いた水域は、カラー、選択、水面境界の各パスでも描かない。
    std::vector<uint64_t> disabledOwnerKeys; ///< このビューで無効にした水域の持ち主の鍵 (重複なし)。
    /// @note 水域ごとの品質診断用に、縮小タイルを割り当てた水域を記録する。
    std::vector<uint64_t> qualityLimitedOwnerKeys; ///< 縮小タイルを割り当てた水域の持ち主の鍵。

    /// @brief 媒体表・水域の数・タイルの大きさ・水域の一覧を空に戻す。無効にした水域の鍵は残す。
    void ClearTable()
    {
        table = {};
        bodyCount = 0;
        tileResolution = 0;
        bodies.clear();
    }

    /// @brief 組み立てのたびに、表と無効・品質制限の印をすべて空に戻す。
    void ClearAll()
    {
        ClearTable();
        disabledOwnerKeys.clear();
        qualityLimitedOwnerKeys.clear();
    }
};

}
