/// @file    FiberAppearanceResources.hpp
/// @brief   エンジンの形状を保ったまま、プロジェクトの Fiber シェーダー群と反射情報に基づく材質データを解決する。
/// @author  Hasegawa Jin
/// @date    2026-10-21
#pragma once
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>

namespace fbzz::scene {
namespace fiber_extraction_detail {

struct FiberAppearanceResources {
    FiberAppearanceResources() = default;
    FiberAppearanceResources(FiberAppearanceResources&&) = default;
    FiberAppearanceResources& operator=(FiberAppearanceResources&&) = default;
    /// @note 静的キャッシュが資源管理者より長く残る場合があるため、通常の追い出し時は対応する管理者を通して明示解放する。
    ~FiberAppearanceResources() { material.paramsBuffer = {}; }
    renderer::Material material;
    std::shared_ptr<renderer::FiberAppearance> resolved;
    std::array<renderer::ResourceHandle<renderer::ShaderTag>, 10> shaders{}, finShaders{};
    bool finValid = false;
    renderer::ShaderVertexContract geometry = renderer::ShaderVertexContract::UNKNOWN;
    std::string path, warning;
    uint64_t shaderVersion = UINT64_MAX;
    mutable uint32_t mismatchWarnings = 0;
    bool valid = false;
};

inline void FiberAppearanceWarning(FiberAppearanceResources& state, const std::string& message)
{
    if (state.warning == message) {
        return;
    }
    state.warning = message;
    FBZZ_LOG_WARN("Fiber appearance: %s; using the compatible built-in family", message.c_str());
}

inline bool IsSharedFiberGeometry(renderer::ShaderVertexContract vertex)
{
    return vertex == renderer::ShaderVertexContract::FIBER_SHELL
        || vertex == renderer::ShaderVertexContract::FIBER_FIN
        || vertex == renderer::ShaderVertexContract::FIBER_BLADE;
}

/// @brief 主シェーダーが繊維用の共有ジオメトリ契約を宣言していないときの後始末: 解決結果を捨て、旧来の材質でなければ警告する。
/// @note プレビュー専用の旧メタデータを含む既存の Fiber 材質には、従来の固定シェーダー群を使い、警告を出さない。
inline void DiscardUndeclaredFiberAppearance(FiberAppearanceResources& state, const asset::MaterialAssetAuthoring& values,
    const renderer::ShaderCapabilities& capability)
{
    state.resolved.reset();
    const bool legacy = capability.preview == renderer::ShaderPreviewKind::FIBER_SHELL
        || capability.preview == renderer::ShaderPreviewKind::FIBER_FIN
        || capability.preview == renderer::ShaderPreviewKind::FIBER_BLADE;
    if (!legacy && !values.shaderPath.empty()) {
        FiberAppearanceWarning(state, "shader does not declare fiber_shell_v1, fiber_fin_v1 or fiber_blade_v1");
    }
}

/// @brief ステム名と描画モード・スキンの組から、副シェーダー 1 つを読み込んで契約と材質レイアウトを確かめる。
/// @return 契約・材質の先頭 128 バイト・レイアウトが参照シェーダーと一致すれば true。
inline bool LoadFiberFamilyShader(renderer::ResourceManager& resources, const std::string& name,
    renderer::ShaderVertexContract expectedVertex, const renderer::IShader* reference,
    renderer::ResourceHandle<renderer::ShaderTag>& output)
{
    const auto shader = resources.Shaders().Load(name);
    const auto* native = resources.Get(shader);
    output = shader;
    return native && resources.Shaders().GetCapabilities(shader).vertex == expectedVertex
        && renderer::HasFiberMaterialPrefix(native->GetDescriptor())
        && reference && renderer::HaveMatchingFiberMaterialLayouts(reference->GetDescriptor(), native->GetDescriptor());
}

/// @brief 通常シェーダー群: 描画モード 5 種 (本体・GBuffer・Velocity・Shadow・Selection) とスキン版を読み込む。
/// @return すべてが同じ契約と材質レイアウトを持てば true。
inline bool LoadFiberShaderFamily(FiberAppearanceResources& state, renderer::ResourceManager& resources,
    renderer::ResourceHandle<renderer::ShaderTag> primary, const renderer::ShaderCapabilities& capability, const std::string& stem)
{
    constexpr const char* suffixes[]{"", "GBuffer", "Velocity", "Shadow", "Selection"};
    const auto* reference = resources.Get(primary);
    bool valid = reference && renderer::HasFiberMaterialPrefix(reference->GetDescriptor());
    for (size_t mode = 0; mode < 5; ++mode) {
        const size_t skinCount = capability.vertex == renderer::ShaderVertexContract::FIBER_BLADE ? 1 : 2;
        for (size_t skin = 0; skin < skinCount; ++skin) {
            if (!LoadFiberFamilyShader(resources, stem + (skin ? "Skinned" : "") + suffixes[mode] + ".hlsl",
                capability.vertex, reference, state.shaders[mode * 2 + skin])) {
                valid = false;
            }
        }
    }
    return valid;
}

/// @brief Shell 材質は同じ材質 ABI の StemFin シェーダー群をすべて提供すると Hybrid を使える。
inline void LoadFiberFinShaderFamily(FiberAppearanceResources& state, renderer::ResourceManager& resources,
    renderer::ResourceHandle<renderer::ShaderTag> primary, const renderer::ShaderCapabilities& capability, const std::string& stem)
{
    constexpr const char* suffixes[]{"", "GBuffer", "Velocity", "Shadow", "Selection"};
    std::error_code finError;
    if (capability.vertex != renderer::ShaderVertexContract::FIBER_SHELL
        || !std::filesystem::is_regular_file(stem + "Fin.hlsl", finError)) {
        return;
    }
    const auto* reference = resources.Get(primary);
    state.finValid = true;
    for (size_t mode = 0; mode < 5; ++mode) {
        for (size_t skin = 0; skin < 2; ++skin) {
            if (!LoadFiberFamilyShader(resources, stem + "Fin" + (skin ? "Skinned" : "") + suffixes[mode] + ".hlsl",
                renderer::ShaderVertexContract::FIBER_FIN, reference, state.finShaders[mode * 2 + skin])) {
                state.finValid = false;
            }
        }
    }
    if (!state.finValid) {
        state.finShaders = {};
    }
}

/// @brief パス・シェーダーの版・ジオメトリ契約のどれかが変わったときに、副シェーダー群を読み直して検証する。
inline void RefreshFiberShaderFamily(FiberAppearanceResources& state, renderer::ResourceManager& resources,
    renderer::ResourceHandle<renderer::ShaderTag> primary, const renderer::ShaderCapabilities& capability, const std::string& path)
{
    state.path = path;
    state.shaderVersion = resources.Shaders().Version();
    state.geometry = capability.vertex;
    state.valid = false;
    state.shaders = {};
    state.finShaders = {};
    state.finValid = false;
    state.warning.clear();
    if (path.size() < 5 || path.substr(path.size() - 5) != ".hlsl") {
        FiberAppearanceWarning(state, "project family requires a .hlsl primary shader");
        state.resolved.reset();
        return;
    }
    // すべてが同じ契約と材質レイアウトを持つときだけ有効にする。
    const std::string stem = path.substr(0, path.size() - 5);
    const bool valid = LoadFiberShaderFamily(state, resources, primary, capability, stem);
    state.shaderVersion = resources.Shaders().Version();
    if (!valid) {
        FiberAppearanceWarning(state, "incomplete family, mismatched capability or incompatible 128-byte material prefix");
        state.resolved.reset();
        return;
    }
    LoadFiberFinShaderFamily(state, resources, primary, capability, stem);
    state.shaderVersion = resources.Shaders().Version();
    state.valid = true;
}

/// @brief 材質パラメーター: 既定値へ材質アセットの値と繊維設定を重ね、テクスチャを解決して GPU へ送る。
/// @return 主シェーダーを引けなければ false。
inline bool UploadFiberMaterial(FiberAppearanceResources& state, const asset::MaterialAssetAuthoring& values,
    const renderer::FiberMaterialSettings& settings, renderer::ResourceHandle<renderer::TextureTag> mask,
    renderer::ResourceManager& resources)
{
    const auto* native = resources.Get(state.shaders[0]);
    if (!native) {
        return false;
    }
    const auto& descriptor = native->GetDescriptor();
    state.material.Init(resources, descriptor.cbufferSize);
    asset::InitDefaultMaterialParams(descriptor, state.material.paramData);
    asset::ApplyMaterialAssetParams(values, descriptor, state.material.paramData);
    std::memcpy(state.material.paramData.data(), &settings, sizeof(settings));
    const auto textures = asset::ResolveMaterialTexturePaths(values);
    state.material.textures.resize(textures.size());
    for (size_t slot = 0; slot < textures.size(); ++slot) {
        state.material.textures[slot] = textures[slot].empty() ? renderer::ResourceHandle<renderer::TextureTag>{}
            : asset::StreamedTextureResolver::Engine().ResolveGpu(resources, textures[slot]);
    }
    // ジオメトリマスクには白テクスチャへのフォールバックを含め、解決済みの tex5 を使う。
    state.material.textures[renderer::srv::FIBER_MASK] = mask.IsValid() ? mask : resources.Textures().GetWhite();
    state.material.Upload(resources, descriptor);
    return true;
}

/// @brief 解決結果の更新: パラメーターやシェーダーが変わったときだけ、新しい FiberAppearance を作り直す。
inline void UpdateResolvedFiberAppearance(FiberAppearanceResources& state)
{
    if (state.resolved && state.resolved->params == state.material.paramData
        && state.resolved->shaders == state.shaders && state.resolved->finShaders == state.finShaders
        && state.resolved->supportsHybrid == state.finValid) {
        return;
    }
    auto value = std::make_shared<renderer::FiberAppearance>();
    value->geometry = state.geometry;
    value->shaders = state.shaders;
    value->finShaders = state.finShaders;
    value->supportsHybrid = state.finValid;
    value->params = state.material.paramData;
    value->materialCB = state.material.paramsBuffer;
    state.resolved = std::move(value);
}

inline void ResolveFiberAppearance(FiberAppearanceResources& state, const asset::MaterialAssetAuthoring& values,
    const renderer::FiberMaterialSettings& settings, renderer::ResourceHandle<renderer::TextureTag> mask,
    renderer::ResourceManager& resources)
{
    // シェーダーの種類の判定: 主シェーダーが繊維用の共有ジオメトリ契約を宣言していなければ、見た目の解決を打ち切る。
    // 旧来の固定シェーダー群を使う材質は警告を出さない。
    const auto primary = resources.Shaders().Load(values.shaderPath);
    const auto capability = resources.Shaders().GetCapabilities(primary);
    if (!IsSharedFiberGeometry(capability.vertex)) {
        DiscardUndeclaredFiberAppearance(state, values, capability);
        return;
    }
    // シェーダー群の解決: パス・シェーダーの版・ジオメトリ契約のどれかが変わったときだけ、副シェーダー群を読み直して検証する。
    const std::string path = asset::AssetDatabase::IsGuidRef(values.shaderPath)
        ? asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(values.shaderPath))
        : asset::AssetManager::ResolveAssetPath(values.shaderPath);
    if (state.path != path || state.shaderVersion != resources.Shaders().Version()
        || state.geometry != capability.vertex) {
        RefreshFiberShaderFamily(state, resources, primary, capability, path);
    }
    if (!state.valid || !UploadFiberMaterial(state, values, settings, mask, resources)) {
        state.resolved.reset();
        return;
    }
    UpdateResolvedFiberAppearance(state);
}
inline std::shared_ptr<const renderer::FiberAppearance> FiberAppearanceFor(const FiberAppearanceResources& state,
    renderer::FiberRenderMode mode)
{
    if (!state.resolved) {
        return {};
    }
    if (renderer::MatchesFiberAppearance(state.resolved->geometry, mode, state.resolved->supportsHybrid)) {
        return state.resolved;
    }
    const uint32_t mask = 1u << static_cast<uint32_t>(mode);
    if (!(state.mismatchWarnings & mask)) {
        state.mismatchWarnings |= mask;
        if (mode == renderer::FiberRenderMode::HYBRID)
            FBZZ_LOG_WARN("Fiber appearance: Hybrid requires a Shell primary and a complete matching StemFin static/skinned family with identical material layout; using built-in geometry and appearance");
        else {
            FBZZ_LOG_WARN("Fiber appearance: component mode does not match the project's declared family; using built-in geometry and appearance");
        }
    }
    return {};
}

} // namespace fiber_extraction_detail
} // namespace fbzz::scene
