/// @file    RenderCustomPostExtractor.cpp
/// @brief   ユーザーシェーダーのパス。HDR (Composite 前) と PostProcess (後) の 2 系統。
/// @author  Hasegawa Jin
/// @date    2026-06-18
///
/// @note PostProcess 段は最終画を作り直す直列チェーン (トーンマップ後の LDR) で、足した光は
/// @note 1 で頭打ちのため滲まず露出とも噛み合わない。HDR の段 (AfterOpaque/SceneHDR) は
/// @note トーンマップ前で、書いた値がそのままブルームと露出へ流れる。
/// @note 「置き換え」だけ 1 パス余計に掛かるのは描き先を読みながら書けないため (一度写して
/// @note 描き戻す)。加算は入力を読まないので 1 パスで済む。縮小・反復は途中経過を置く RT が
/// @note 要り、HDR 段の ping-pong 用 2 枚は借りられるが PostProcess 段はその 2 枚を入出力に
/// @note 使い切っていて 3 枚目が無いため HDR 段限定にする。
#include <Engine/Rendering/Extraction/Effects/RenderCustomPostExtractor.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include "EffectMaterialBinding.hpp"
#include <Core/Logger/Logger.hpp>
#include <Core/Logger/LogOnceFilter.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <algorithm>
#include <cstddef>
#include <string>
#include <unordered_map>

namespace fbzz::scene {

namespace {

/// @name .mat の解決
/// @note 解決はシェーダーのロードとリフレクションを伴うので毎ドローやる値段ではない。
/// @note フレームに 1 度だけやり直して、.mat の編集をその場で絵へ出す (DecalPass と同じ作り)。
struct CustomMaterialBinding {
    renderer::Material         material;
    renderer::ShaderDescriptor descriptor;
    renderer::BlendMode        blendMode = renderer::BlendMode::OPAQUE_BLEND;
    uint64_t                   resolvedFrame = UINT64_MAX;
    bool                       resolved = false;
};

class CustomPostMaterialCache {
public:
    CustomMaterialBinding* Resolve(renderer::ResourceManager& resources, const std::string& path);
    void Clear();

private:
    bool WarnOnce(const std::string& path);
    std::unordered_map<std::string, CustomMaterialBinding> m_materials;
    core::LogOnceFilter m_warnedMaterials; ///< 警告済みの .mat パス。
};

CustomPostMaterialCache s_materials;

bool CustomPostMaterialCache::WarnOnce(const std::string& path)
{
    return m_warnedMaterials.First(path);
}

/// @note materialPath から «シェーダー + テクスチャ + b2» を揃える。解決できなければ nullptr
/// @note (呼び出し側は shaderPath の経路へ落ちる)。
CustomMaterialBinding* CustomPostMaterialCache::Resolve(renderer::ResourceManager& resources,
                                             const std::string& path)
{
    if (path.empty()) {
        return nullptr;
    }

    const auto assetHandle = asset::AssetManager::Load<asset::MaterialAsset>(path);
    const auto authoringSnapshot = assetHandle.IsValid()
        ? asset::ReadMaterialAuthoring(assetHandle) : asset::MaterialAsset::AuthoringSnapshotPtr{};
    const auto* authoring = authoringSnapshot ? &authoringSnapshot->Data() : nullptr;
    if (!authoring) {
        if (WarnOnce(path))
            FBZZ_LOG_WARN("Custom pass material load failed '%s' -> falling back to shaderPath.",
                          path.c_str());
        return nullptr;
    }
    // 用途を検査するのは、メッシュ用の .mat が頂点入力を前提にしたシェーダーを指す
    // ため。カスタムパスは頂点バッファを持たない SV_VertexID 描画なので、割り当てると
    // 入力レイアウト不一致で何も出ないか画面が塗り潰され、絵からは原因が読めない。
    if (authoring->renderPath != asset::RenderPath::PostProcess) {
        if (WarnOnce(path))
            FBZZ_LOG_WARN("Custom pass material '%s' is not declared for post process "
                          "(render_path must be \"post_process\") -> falling back to shaderPath.",
                          path.c_str());
        return nullptr;
    }
    if (authoring->shaderPath.empty()) {
        if (WarnOnce(path))
            FBZZ_LOG_WARN("Custom pass material '%s' has no shader -> falling back to shaderPath.",
                          path.c_str());
        return nullptr;
    }

    CustomMaterialBinding& binding = m_materials[path];
    if (binding.resolvedFrame == resources.Lifetime().FrameStamp()) {
        return binding.resolved ? &binding : nullptr;
    }
    binding.resolvedFrame = resources.Lifetime().FrameStamp();
    binding.resolved            = false;

    if (!BindEffectMaterial(resources, *authoring, binding.material, binding.descriptor)) {
        if (WarnOnce(path))
            FBZZ_LOG_WARN("Custom pass material '%s' shader '%s' failed to load -> falling back.",
                          path.c_str(), authoring->shaderPath.c_str());
        return nullptr;
    }

    binding.blendMode = authoring->blendMode;
    binding.resolved        = true;
    return &binding;
}

void CustomPostMaterialCache::Clear()
{
    m_materials.clear();
    m_warnedMaterials.Clear();
}

void BindCustomPostMaterial(renderer::RenderCustomPostInput& input, const CustomMaterialBinding& binding)
{
    input.shader = binding.material.shader;
    input.paramsBuffer = binding.material.paramsBuffer;
    input.parameters = binding.material.paramData;
    input.blendMode = binding.blendMode;
    for (size_t textureSlot = 0; textureSlot < input.textures.size() && textureSlot < binding.material.textures.size(); ++textureSlot) {
        input.textures[textureSlot] = binding.material.textures[textureSlot];
    }
}

} // namespace

void CollectCustomPostInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output)
{
    auto& inputs = output.customPost;
    const auto& effects = context.settings.postProcess.customEffects;
    inputs.resize(effects.size());
    // カスタムシェーダーはビュー専用資源が持つ。ビュー資源が無い文脈 (診断など) では、材質経由の効果だけを扱う。
    const auto* customShaders = context.viewResources ? &context.viewResources->customPostProcessShaders : nullptr;
    for (size_t effectIndex = 0; effectIndex < effects.size(); ++effectIndex) {
        const auto& effect = effects[effectIndex];
        if (!effect.enabled) {
            continue;
        }
        auto& input = inputs[effectIndex];
        input.blendMode = effect.blendMode;
        if (auto* binding = s_materials.Resolve(context.resources, effect.materialPath)) {
            BindCustomPostMaterial(input, *binding);
        } else if (customShaders && effectIndex < customShaders->size()) {
            input.shader = (*customShaders)[effectIndex];
        }
    }
}

void ReleaseCustomPassMaterialCache()
{
    s_materials.Clear();
}

} // namespace fbzz::scene
