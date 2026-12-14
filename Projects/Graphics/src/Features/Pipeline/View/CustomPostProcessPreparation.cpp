/// @file    CustomPostProcessPreparation.cpp
/// @brief   ビュー設定のカスタム効果を読み込み、挿入する段ごとに振り分ける。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include <Graphics/Features/Pipeline/View/CustomPostProcessPreparation.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>

#include <string>

namespace fbzz::renderer {

void PrepareCustomPostProcessing(ResourceManager& resources,
    const std::vector<CustomPostProcessSettings>& effects,
    std::vector<ResourceHandle<ShaderTag>>& customShaders, ViewPipelineOptions& options, CustomPostProcessLogState& log)
{
    // カスタムポストプロセス (利用者が書いたシェーダーによる効果) の準備。有効な効果のシェーダーを読み込み、段 (不透明の直後・シーン HDR・ポストプロセス) ごとに、効果の番号を振り分ける。
    // 数が前回から変わったときだけ、ログを出す。
    const profiler::ProfileScope profile(profiler::ProfilerMarker("RenderSystem::CustomPostProcessSetup", "Rendering"));
    // 前フレームの値が残らないよう、全件を無効なハンドルから始める。
    customShaders.assign(effects.size(), ResourceHandle<ShaderTag>{});
    // 同じ段の効果は RenderGraph の登録順に実行されるため、設定内の順番を保つ。
    options.customPostProcessIndices.reserve(effects.size());

    // 無効な効果と、シェーダーも材質も無い効果は飛ばす。それ以外を、段ごとの一覧へ入れる。
    for (uint32_t i = 0; i < static_cast<uint32_t>(effects.size()); ++i) {
        const auto& custom = effects[i];
        if (!custom.enabled) {
            continue;
        }
        // 材質経由のシェーダーとテクスチャは、パスの実行時に解決する。
        if (!custom.shaderPath.empty()) {
            customShaders[i] = resources.Shaders().LoadForScene(custom.shaderPath);
        }
        if (!customShaders[i].IsValid() && custom.materialPath.empty()) {
            continue;
        }
        switch (custom.stage) {
        case CustomPassStage::AfterOpaque:
            options.customAfterOpaqueIndices.push_back(i);
            break;
        case CustomPassStage::SceneHDR:
            options.customSceneHdrIndices.push_back(i);
            break;
        case CustomPassStage::PostProcess:
            options.customPostProcessIndices.push_back(i);
            break;
        }
    }

    // 段ごとの数が前回から変わったときだけ、効果の名前と有効・無効をログに出す。毎フレームは出さない。
    const bool countsChanged = options.customAfterOpaqueIndices.size() != log.afterOpaque
        || options.customSceneHdrIndices.size() != log.sceneHdr
        || options.customPostProcessIndices.size() != log.postProcess;
    if (!countsChanged) {
        return;
    }
    log.afterOpaque = options.customAfterOpaqueIndices.size();
    log.sceneHdr = options.customSceneHdrIndices.size();
    log.postProcess = options.customPostProcessIndices.size();
    std::string names;
    for (const auto& custom : effects) {
        names += custom.name;
        names += custom.enabled ? "(on) " : "(off) ";
    }
    FBZZ_LOG_INFO("CustomPass: afterOpaque=%zu sceneHdr=%zu postProcess=%zu / %s",
                  log.afterOpaque, log.sceneHdr, log.postProcess,
                  names.empty() ? "(no effects)" : names.c_str());
}

} // namespace fbzz::renderer
