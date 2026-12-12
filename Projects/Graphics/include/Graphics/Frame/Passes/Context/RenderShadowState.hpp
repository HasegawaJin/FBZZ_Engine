/// @file    RenderShadowState.hpp
/// @brief   影のビュー単位の状態。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/View/Lighting/RenderLightingInput.hpp>
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Graphics/Frame/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <cstdint>
#include <Graphics/Frame/RenderData/Effects/RenderSkinningInput.hpp>
#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace fbzz::renderer {

/// @note 検証済みの当該ビュー用の借用ハンドル。フレームを越えて保持しない。
struct DirectionalShadowBakeView {
    ResourceHandle<TextureTag> depth; ///< ベイク済みの通常 Z 深度を参照する非所有ハンドル。
    ResourceHandle<ShaderTag> restoreShader; ///< ベイク深度を当該カスケードに復元するシェーダー。
    ResourceHandle<PipelineStateTag> restorePipeline; ///< ベイク深度の復元に使うパイプライン状態。
    math::Matrix4 cascadeToBakeClip; ///< カスケードのクリップ座標をベイク時のクリップ座標へ変換する行列。
    float maxSmoothDepthStep = 0.0f; ///< ベイク深度から連続面として補間を許す最大深度差。
    float sourceDepthBias = 0.0f; ///< ベイク元深度を復元する際の深度バイアス。
    bool includesStaticMeshes = false; ///< ベイク済み深度に静的メッシュが含まれるかどうか。
};

struct StaticShadowCacheView {
    ResourceHandle<RenderTargetTag> atlas; ///< 当該ビューの静的シャドウを保持する非所有アトラスハンドル。
    uint32_t cascadeMask = 0; ///< 静的キャッシュの対象となるカスケードのビット集合。
    uint32_t reuseMask = 0; ///< 前回の内容を再利用できるカスケードのビット集合。
    std::array<uint64_t, kMaxShadowCascades> contentKeys{}; ///< 前フレームのカスケード番号に対応するキャッシュ内容の照合キー。
    /// @note 今回の実行で決まる準備済み・更新・次のキーは、RenderPassOutputs::staticShadowCache が持つ。
};

/// @brief このビューの固定 Spot タイルを再利用し、描画成功後に次フレームへ公開する。
struct StaticPunctualShadowCacheView {
    ResourceHandle<RenderTargetTag> atlas; ///< ライトと同一座標で静的深度を保持する非所有ハンドル。
    uint32_t reuseMask = 0; ///< 前フレームに有効だった物理タイルのビット集合。
    std::array<uint64_t, kMaxPunctualShadows> contentKeys{}; ///< 前フレームの物理タイル順の射影・キャスター内容キー。
    /// @note 今回の実行で決まる準備済み・公開・更新・次のキーは、RenderPassOutputs::staticPunctualShadowCache が持つ。
};

/// @brief 平行光源 (太陽) の影を担う経路。ビューを組む側 (RenderSystem の SubmitViewLighting) が 1 回だけ決める。
/// @note RT の影 (RAY_TRACED) は、影の効果を実装する段で値と書き手を足す (今の挙動で取れる値だけを置く)。
enum class DirectionalShadowProvider : uint8_t {
    NONE,       ///< 平行光源の影を描かない (影の設定が無効、または光源が影を落とさない)。
    SHADOW_MAP, ///< カスケードの影マップ。
};

/// @brief 静的影キャッシュと平行光源のベイク入力のビュー単位の状態。
/// @note RenderViewInputs が束ねる基底型の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct RenderShadowState {
    DirectionalShadowProvider directionalProvider = DirectionalShadowProvider::NONE; ///< 当該ビューで平行光源の影を担う経路。
    StaticShadowCacheView staticShadowCache; ///< このビューが参照できる静的影キャッシュの状態。
    StaticPunctualShadowCacheView staticPunctualShadowCache; ///< このビューの固定 Spot の静的影キャッシュ。
    /// @note 選択中の Directional Light が Auto Bake のとき true。ベイクの有効性は directionalShadowBake が持つ。
    bool directionalShadowBakeEnabled = false; ///< 選択中の平行光源が静的影の自動ベイクを使うかどうか。
    DirectionalShadowBakeView directionalShadowBake; ///< 当該ビューで検証済みの平行光源のベイク深度入力。
};

}
