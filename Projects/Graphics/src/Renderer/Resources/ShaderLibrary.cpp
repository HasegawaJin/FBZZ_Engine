/// @file    ShaderLibrary.cpp
/// @brief   ShaderLibrary の実装: シェーダーの読み込み・再読み込み・能力の照会・エラー材質。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実体を作って登録簿のプールへ入れ、パス → ハンドルの表と能力表を更新する。返却時の掃除は登録簿 (`ResourceTraits<ShaderTag>::Release`) が行う。
#include <Graphics/Renderer/Resources/ShaderLibrary.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/AssetPathService.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/Shaders/BuiltinShader.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {

namespace {
/// @note 表面宣言だけで標準 PBR と認定せず、実際にロードした PS に正規化可能な定数を要求する。
ShaderCapabilities LoadedShaderCapabilities(const IShader& shader, const std::string& path)
{
    if (IsErrorShader(path)) {
        ShaderCapabilities result;
        const bool skinned = path == ERROR_SKINNED_SHADER;
        result.vertex = skinned ? ShaderVertexContract::STANDARD_SKINNED : ShaderVertexContract::STANDARD_SURFACE;
        result.surface = ShaderSurfaceContract::UNLIT;
        result.opacity = ShaderOpacityContract::OPAQUE_OUTPUT;
        result.preview = skinned ? ShaderPreviewKind::SKINNED : ShaderPreviewKind::SURFACE;
        return result;
    }
    auto capabilities = ResolveShaderCapabilities(path);
    if (!capabilities.IsStandardPbr()) {
        return capabilities;
    }
    const auto& descriptor = shader.GetDescriptor();
    const auto matches = [&](std::string_view name, uint8_t columns) {
        const auto* variable = descriptor.FindVar(name);
        return variable && variable->IsWritable() && variable->varType == ShaderVarType::Float
            && variable->varClass == (columns == 1 ? ShaderVarClass::Scalar : ShaderVarClass::Vector)
            && variable->rows == 1 && variable->columns == columns && variable->elements == 0
            && variable->size == static_cast<uint32_t>(columns) * sizeof(float)
            && variable->offset <= descriptor.cbufferSize
            && static_cast<uint32_t>(columns) * sizeof(float) <= descriptor.cbufferSize - variable->offset;
    };
    if (!matches("albedo", 4) || !matches("metallic", 1) || !matches("roughness", 1)
        || !matches("uvTiling", 2) || !matches("uvOffset", 2) || !matches("alphaCutoff", 1)) {
        FBZZ_LOG_WARN("Shader capability contract does not match loaded constants: %s", path.c_str());
        return {};
    }
    return capabilities;
}
} // namespace

namespace {
/// @note Resolve an asset identity before the backend derives cache filenames; a derived GUID still identifies the original HLSL.
std::string ResolveShaderSource(const std::string& reference)
{
    if (!reference.starts_with("guid:")) {
        return reference;
    }
    const std::string source = ResolveAssetPath(reference);
    if (source.empty() || source.starts_with("guid:")) {
        FBZZ_LOG_ERROR("Shader asset reference is unresolved: %s", reference.c_str());
        return {};
    }
    return source;
}
} // namespace

ShaderLibrary::ShaderLibrary(ResourceManager& manager)
    : m_registry(manager)
{
}

ShaderLibrary::~ShaderLibrary() = default;

ResourceHandle<ShaderTag> ShaderLibrary::Load(std::string_view path)
{
    // TextureStore::Load と同様にパス区切りを統一し、大文字小文字の違いによる同一シェーダーの
    // 二重ロードを防ぐ。バックエンドの IShader 内部も同様に正規化する。
    std::string key(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    auto it = m_registry.m_shaderCache.find(key);
    if (it != m_registry.m_shaderCache.end()) {
        return it->second;
    }

    const std::string source = ResolveShaderSource(key);
    if (source.empty()) {
        return ResourceHandle<ShaderTag>::Null();
    }
    auto shader = m_registry.m_renderer.CreateNativeShader(source);
    if (!shader) {
        FBZZ_LOG_ERROR("Shader load failed: %s", key.c_str());
        return ResourceHandle<ShaderTag>::Null();
    }

    // 0 バイトとして登録: シェーダーバイトコードの実サイズはバックエンドの内側にあり、
    // ITexture/IBuffer のように寸法から復元することもできない。
    const auto capabilities = LoadedShaderCapabilities(*shader, key);
    ResourceHandle<ShaderTag> handle = m_registry.m_shaders.Insert(std::move(shader), 0, "Shader", __FILE__, __LINE__);
    m_registry.m_shaderCache[key] = handle;
    m_registry.m_shaderCapabilities[(static_cast<uint64_t>(handle.gen) << 32) | handle.id] = capabilities;
    return handle;
}

ResourceHandle<ShaderTag> ShaderLibrary::Reload(std::string_view path)
{
    std::string key(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    auto it = m_registry.m_shaderCache.find(key);
    if (it == m_registry.m_shaderCache.end()) {
        return Load(path);
    }

    const std::string source = ResolveShaderSource(key);
    if (source.empty()) {
        return it->second;
    }
    auto newShader = m_registry.m_renderer.CreateNativeShader(source);
    if (!newShader) {
        FBZZ_LOG_ERROR("ShaderLibrary::Reload failed: %s", key.c_str());
        return it->second;
    }
    const auto capabilities = LoadedShaderCapabilities(*newShader, key);
    if (!m_registry.m_renderer.PrepareShaderReload()) {
        FBZZ_LOG_WARN("ShaderLibrary::Reload: renderer rejected reload of %s", key.c_str());
        return it->second;
    }
    m_registry.m_shaders.Replace(it->second, std::move(newShader));
    m_registry.m_shaderCapabilities[(static_cast<uint64_t>(it->second.gen) << 32) | it->second.id] = capabilities;
    ++m_shaderVersion;
    return it->second;
}

bool ShaderLibrary::ReloadAll()
{
    std::vector<std::pair<ResourceHandle<ShaderTag>, std::unique_ptr<IShader>>> pending;
    std::vector<ShaderCapabilities> capabilities;
    pending.reserve(m_registry.m_shaderCache.size());
    for (const auto& [path, handle] : m_registry.m_shaderCache) {
        const std::string source = ResolveShaderSource(path);
        if (source.empty()) {
            return false;
        }
        auto newShader = m_registry.m_renderer.CreateNativeShader(source);
        if (!newShader) {
            FBZZ_LOG_WARN("ShaderLibrary::ReloadAll: failed to reload %s; keeping all previous shaders", path.c_str());
            return false;
        }
        capabilities.push_back(LoadedShaderCapabilities(*newShader, path));
        pending.emplace_back(handle, std::move(newShader));
    }
    if (pending.empty()) {
        return true;
    }
    if (!m_registry.m_renderer.PrepareShaderReload()) {
        FBZZ_LOG_WARN("ShaderLibrary::ReloadAll: renderer rejected reload; keeping all previous shaders");
        return false;
    }
    std::size_t index = 0;
    for (auto& [handle, shader] : pending) {
        m_registry.m_shaders.Replace(handle, std::move(shader));
        m_registry.m_shaderCapabilities[(static_cast<uint64_t>(handle.gen) << 32) | handle.id] = capabilities[index++];
    }
    ++m_shaderVersion;
    FBZZ_LOG_INFO("ShaderLibrary: %zu shader(s) hot-reloaded", pending.size());
    return true;
}

ShaderCapabilities ShaderLibrary::GetCapabilities(ResourceHandle<ShaderTag> handle) const
{
    if (!m_registry.OwnsHandle(handle)) {
        return {};
    }
    const auto found = m_registry.m_shaderCapabilities.find((static_cast<uint64_t>(handle.gen) << 32) | handle.id);
    return found != m_registry.m_shaderCapabilities.end() ? found->second : ShaderCapabilities{};
}

Material* ShaderLibrary::GetErrorMaterial(bool skinned)
{
    auto& material = skinned ? m_skinnedErrorMaterial : m_surfaceErrorMaterial;
    if (!material) {
        material = std::make_unique<Material>();
    }
    material->shaderPath = skinned ? ERROR_SKINNED_SHADER : ERROR_SURFACE_SHADER;
    material->shader = Load(material->shaderPath);
    return m_registry.Get(material->shader) ? material.get() : nullptr;
}

} // namespace fbzz::renderer
