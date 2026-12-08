/// @file    RenderLayer.hpp
/// @brief   描画レイヤーの分類。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note RenderLayer と RenderQueue の基準値を定義する。
#pragma once
#include <cstdint>

/// @note wingdi.h が OPAQUE=2, TRANSPARENT=1 を定義するため、公開 API 名には接尾辞を付ける。
/// @note `#undef` に依存すると include 順で再定義される危険が残るため、名前自体を衝突しない形にする。

namespace fbzz::renderer {

    enum class RenderLayer : uint32_t {
        OPAQUE_LAYER      = 0,  ///< 不透明オブジェクト (ソートなし、前から後へ)
        TRANSPARENT_LAYER = 1,  ///< 半透明オブジェクト (デプスソートあり、後から前へ)
        OVERLAY_LAYER     = 2,  ///< デバッグ描画・UI  (デプステストなし、最後に描画)
    };

    /// @note RenderQueue — MaterialAsset::renderQueue に入れる描画順のプリセット値。小さい値ほど先に描く。
    /// @note 値を enum class に閉じると Custom VFX や水面の微調整で 3000 + 10 のような差し込みが
    /// @note       できない。あえて int32_t 定数にし、標準帯とユーザー定義帯だけを共有する。
    struct RenderQueue {
        static constexpr int32_t BACKGROUND   = 1000;  ///< 背景。
        static constexpr int32_t GEOMETRY     = 2000;  ///< 不透明ジオメトリの標準値。
        static constexpr int32_t ALPHA_TEST   = 2450;  ///< アルファテスト。
        static constexpr int32_t TRANSPARENT_QUEUE = 3000;  ///< 半透明の標準値。
        static constexpr int32_t CUSTOM       = 3500;  ///< ユーザー定義帯の基準値。
        static constexpr int32_t OVERLAY      = 4000;  ///< オーバーレイ。

        static constexpr int32_t CUSTOM_MIN   = 3100;  ///< ユーザー定義帯の下限。
        static constexpr int32_t CUSTOM_MAX   = 3999;  ///< ユーザー定義帯の上限。
    };

} // namespace fbzz::renderer
