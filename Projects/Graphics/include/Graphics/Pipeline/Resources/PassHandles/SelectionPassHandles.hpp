/// @file    SelectionPassHandles.hpp
/// @brief   選択マスク・選択輪郭・オブジェクト輪郭に使うシェーダー・定数バッファ・パイプライン状態のハンドル。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Pipeline/Resources/RenderConstants.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief 選択マスク・選択輪郭・オブジェクト輪郭に使うシェーダー・定数バッファ・パイプライン状態のハンドル。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct SelectionPassHandles {
    /// @note selectionMaskRT / outlineRT はここから外した。名前 "SelectionMask" / "Outline" を
    /// @note 申告したパスが res.Target() で引く。
    /// @note ここが «申告とは別» の第 2 の正本になると両者の食い違いに誰も気付けないため、
    /// @note 名前 1 本に寄せ切るまで引ける経路を順に閉じている。
    /// @note ランタイムの輪郭マスク (RGB=要求された色 / A=太さ)。エディタ選択のマスク
    /// @note («選ばれているか» の 1 ビット) とは別に持つ。
    renderer::ResourceHandle<renderer::ShaderTag> selectionMaskShader; ///< Editor で選択中の物体のマスク生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> selectionMaskSkinnedShader; ///< 選択したスキニング形状のマスク生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> selectionMaskParticleShader; ///< 選択した粒子のマスク生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> selectionMaskParticleGpuShader; ///< 選択した GPU 粒子のマスク生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> selectionOutlineShader; ///< 選択マスクを使った輪郭線の合成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> objectMaskShader; ///< ランタイム輪郭用のオブジェクトマスクの生成に使うシェーダーのハンドル。
    /// @note objectMaskShader のインスタンシング変種。
    /// @note 無効なら束ねずに 1 件ずつ出す (絵は変わらない)。
    /// @see Docs/design/gpu-instancing.md
    renderer::ResourceHandle<renderer::ShaderTag> objectMaskInstancedShader; ///< インスタンス描画時の輪郭マスクの生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> objectMaskSkinnedShader; ///< スキニングした形状の輪郭マスクの生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag> selectionMaskPSO; ///< Editor で選択中の物体のマスク生成に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> outlineCB; ///< マスクからの輪郭描画に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> objectMaskCB; ///< ランタイム輪郭用のオブジェクトマスクの生成に使う定数バッファのハンドル。
};

}
