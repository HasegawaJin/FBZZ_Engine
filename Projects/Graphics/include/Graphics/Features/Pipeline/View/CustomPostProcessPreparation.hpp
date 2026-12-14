/// @file    CustomPostProcessPreparation.hpp
/// @brief   ビュー設定のカスタム効果 (利用者が書いたシェーダーの効果) を読み込み、挿入する段ごとに振り分ける。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

#include <cstdint>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

/// @brief カスタム効果を挿入する段ごとの、効果の添字の並び。PrepareCustomPostProcessing が作り、BuildViewPipeline が読む。
/// @note 同じ段の効果は登録順に実行されるので、設定内の順番を保つ。
struct ViewPipelineOptions {
    std::vector<uint32_t> customAfterOpaqueIndices; ///< 不透明描画の後に挿入するカスタム効果の添字列。
    std::vector<uint32_t> customSceneHdrIndices; ///< シーンの HDR 色に適用するカスタム効果の添字列。
    std::vector<uint32_t> customPostProcessIndices; ///< ポストプロセス段階に挿入するカスタム効果の添字列。
};

/// @brief ビュー設定から実行可能なカスタムポストパスとシェーダーを準備する。
/// @param[in,out] resources シェーダーの読み込み先。
/// @param[in] effects ビュー設定のカスタム効果。シェーダー読込中のコールバックでも生存する、設定の所有するコピー。
/// @param[out] customShaders 効果と同じ添字で並べる、読み込んだカスタムシェーダー (RenderViewResources::customPostProcessShaders)。
/// @param[in,out] options 段ごとの効果の添字の並び。この関数が末尾へ足す。
/// @param[in,out] log 段ごとの効果の数の前回値。数が変わったときだけログを出すために使う。
FBZZ_GRAPHICS_API void PrepareCustomPostProcessing(ResourceManager& resources,
    const std::vector<CustomPostProcessSettings>& effects,
    std::vector<ResourceHandle<ShaderTag>>& customShaders, ViewPipelineOptions& options, CustomPostProcessLogState& log);

} // namespace fbzz::renderer
