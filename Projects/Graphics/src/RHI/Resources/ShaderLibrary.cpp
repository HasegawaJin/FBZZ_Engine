/// @file    ShaderLibrary.cpp
/// @brief   ShaderLibrary の実装: シェーダーの読み込み・再読み込み・能力の照会・エラー材質。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 実体を作って登録簿のプールへ入れ、パス → ハンドルの表と能力表を更新する。返却時の掃除は登録簿 (`ResourceTraits<ShaderTag>::Release`) が行う。
#include <Graphics/RHI/Resources/ShaderLibrary.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "../Commands/RenderThreadBoundary.hpp"
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Shaders/ShaderDependencyTracker.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::renderer {

namespace {
/// @note 表面宣言だけで標準 PBR と認定せず、実際にロードした PS に正規化可能な定数を要求する。
// 読み込んだシェーダーが「何ができるか」(頂点の形式・表面の種類・不透明かどうか等) の情報を作る。
// エラー用シェーダーなら固定の情報を返し、標準 PBR (物理ベースの質感表現) を名乗るシェーダーなら、必要な定数が本当に存在するかも確かめる。
ShaderCapabilities LoadedShaderCapabilities(const IShader& shader, const std::string& path)
{
    // エラー用の代替シェーダー (読み込み失敗時にピンク色などで目立たせるもの) は、光を計算しない (UNLIT)・不透明と決まっている。
    // スキニング版かどうかで頂点の形式とプレビューの種類だけが変わる。
    if (IsErrorShader(path)) {
        ShaderCapabilities result;
        const bool skinned = path == ERROR_SKINNED_SHADER;
        result.vertex = skinned ? ShaderVertexContract::STANDARD_SKINNED : ShaderVertexContract::STANDARD_SURFACE;
        result.surface = ShaderSurfaceContract::UNLIT;
        result.opacity = ShaderOpacityContract::OPAQUE_OUTPUT;
        result.preview = skinned ? ShaderPreviewKind::SKINNED : ShaderPreviewKind::SURFACE;
        return result;
    }
    // アセット側が宣言した情報を引く。標準 PBR でなければ、定数の確認は要らないのでそのまま返す。
    auto capabilities = ResolveShaderCapabilities(path);
    if (!capabilities.IsStandardPbr()) {
        return capabilities;
    }
    // シェーダーの定数バッファー (CPU から渡す値の表) の記述を取り出す。
    // 下のラムダは「名前が name で、float が columns 個、書き込み可能で、バッファーの範囲内にある変数」があるかを確かめる。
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
    // 標準 PBR が使う 6 つの定数 (基本色・金属度・粗さ・UV の拡大率と移動量・アルファ切り抜き閾値) が揃っていなければ、
    // 宣言を信用せず空の情報を返す。マテリアルが存在しない定数へ書き込むのを防ぐ。
    if (!matches("albedo", 4) || !matches("metallic", 1) || !matches("roughness", 1)
        || !matches("uvTiling", 2) || !matches("uvOffset", 2) || !matches("alphaCutoff", 1)) {
        FBZZ_LOG_WARN("Shader capability contract does not match loaded constants: %s", path.c_str());
        return {};
    }
    return capabilities;
}
} // namespace

namespace {
/// @note バックエンドがキャッシュのファイル名を決める前に、アセットの識別子を実パスへ解決する。GUID から導いた名前でも、元の HLSL を指す。
// シェーダー参照を、ファイルとして開けるパスに変換する。"guid:" で始まる参照はアセット管理に問い合わせ、
// 解決できなければ空文字列を返す。ほかはそのまま返す。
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

// シェーダーの読み込み窓口を、リソース管理に結び付ける。
ShaderLibrary::ShaderLibrary(ResourceManager& manager)
    : m_registry(manager)
{
}

ShaderLibrary::~ShaderLibrary() = default;

// シェーダーを読み込んでハンドルを返す。同じパスを読み込み済みなら、作り直さずに同じハンドルを返す。失敗時は null ハンドル。
ResourceHandle<ShaderTag> ShaderLibrary::Load(std::string_view path)
{
    return LoadCached(path, false);
}

ResourceHandle<ShaderTag> ShaderLibrary::LoadForScene(std::string_view path)
{
    return LoadCached(path, true);
}

ResourceHandle<ShaderTag> ShaderLibrary::LoadReduced(std::string_view reduced, std::string_view original)
{
    // 2 つのファイルが同じ Shaders の下にあるときだけ、省いた版は今の元のシェーダーから作られている。
    const auto rootOf = [](std::string_view path) {
        return shader_dependency::FindShaderRoot(ResolveShaderFilePath(util::path_util::FromUtf8(std::string(path))));
    };
    const auto handle = rootOf(reduced) == rootOf(original) ? Load(reduced) : ResourceHandle<ShaderTag>::Null();
    return handle.IsValid() ? handle : Load(original);
}

void ShaderLibrary::BeginTransientScene()
{
    m_transientScene = true;
}

void ShaderLibrary::EndTransientScene()
{
    m_transientScene = false;
    if (m_transientShaders.empty()) {
        return;
    }
    for (const auto handle : m_transientShaders) {
        m_registry.Release(handle);
    }
    m_transientShaders.clear();
    // 既定の材質を保存している抽出側にも、古いハンドルの再解決を促す。
    ++m_shaderVersion;
}

/// @brief 読み込み済みのシェーダーを引く。無くても読み込まない。
ResourceHandle<ShaderTag> ShaderLibrary::Find(std::string_view path) const
{
    std::string key(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    const auto found = m_registry.m_shaderCache.find(key);
    return found != m_registry.m_shaderCache.end() ? found->second : ResourceHandle<ShaderTag>::Null();
}

ResourceHandle<ShaderTag> ShaderLibrary::LoadCached(std::string_view path, bool sceneOnly)
{
    // TextureStore::Load と同様にパス区切りを統一し、大文字小文字の違いによる同一シェーダーの
    // 二重ロードを防ぐ。バックエンドの IShader 内部も同様に正規化する。
    // 区切り文字を "/" にそろえ、「同じファイルを別の書き方で指した」二重読み込みを防ぐキーにする。
    std::string key(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    auto it = m_registry.m_shaderCache.find(key);
    if (it != m_registry.m_shaderCache.end()) {
        if (!sceneOnly && !m_transientShaders.empty()) {
            const auto shared = it->second;
            std::erase_if(m_transientShaders, [shared](const auto handle) { return handle == shared; });
        }
        return it->second;
    }

    // 参照を実際のファイルに変換し、描画 API にコンパイル済みシェーダーを作らせる。
    const std::string source = ResolveShaderSource(key);
    if (source.empty()) {
        return ResourceHandle<ShaderTag>::Null();
    }
    // 前にコンパイルした結果が使えれば、積んだ描画の実行を待たずに読む。数秒かかるコンパイルが要るときだけ、描画スレッドに任せて待つ。
    auto shader = m_registry.m_renderer.LoadCompiledShader(source);
    if (!shader) {
        shader = m_registry.m_renderer.CreateNativeShader(source);
    }
    if (!shader) {
        FBZZ_LOG_ERROR("Shader load failed: %s", key.c_str());
        return ResourceHandle<ShaderTag>::Null();
    }

    // 作ったシェーダーの能力情報を確定し、登録簿のプールと、パス・ハンドルから引く表へ載せる。描画スレッドも引くので、止まっている間に書き換える。
    // 0 バイトとして登録: シェーダーバイトコードの実サイズはバックエンドの内側にあり、ITexture/IBuffer のように寸法から復元することもできない。
    const auto capabilities = LoadedShaderCapabilities(*shader, key);
    ResourceHandle<ShaderTag> handle;
    render_thread_boundary::RunWhileIdle(m_registry.m_renderer, [&] {
        handle = m_registry.m_shaders.Insert(std::move(shader), 0, "Shader", __FILE__, __LINE__);
        m_registry.m_shaderCache[key] = handle;
        m_registry.m_shaderCapabilities[(static_cast<uint64_t>(handle.gen) << 32) | handle.id] = capabilities;
    });
    if (sceneOnly && m_transientScene && handle.IsValid()) {
        m_transientShaders.push_back(handle);
    }
    return handle;
}

// 読み込み済みのシェーダーを、ファイルの最新の内容で作り直す (ホットリロード)。ハンドルは変えず、中身だけ差し替える。
// 新しいシェーダーを作れなかったときは、古いものを使い続ける。
ResourceHandle<ShaderTag> ShaderLibrary::Reload(std::string_view path)
{
    std::string key(path);
    std::replace(key.begin(), key.end(), '\\', '/');
    auto it = m_registry.m_shaderCache.find(key);
    // まだ読み込んでいなければ、再読み込みではなく通常の読み込みにする。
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
    // 差し替えの前に、描画器へ準備させる (GPU が使用中の旧シェーダーを触らないようにするため)。拒否されたら差し替えない。
    if (!m_registry.m_renderer.PrepareShaderReload()) {
        FBZZ_LOG_WARN("ShaderLibrary::Reload: renderer rejected reload of %s", key.c_str());
        return it->second;
    }
    // 同じハンドルのまま中身を新しいシェーダーに入れ替え、能力情報も更新する。
    // バージョンを進めて、シェーダーに依存するキャッシュ (PSO など) が作り直しの必要を知れるようにする。
    m_registry.m_shaders.Replace(it->second, std::move(newShader));
    m_registry.m_shaderCapabilities[(static_cast<uint64_t>(it->second.gen) << 32) | it->second.id] = capabilities;
    ++m_shaderVersion;
    return it->second;
}

// 読み込み済みのすべてのシェーダーを、まとめて作り直す。
// 1 つでも失敗したら何も差し替えず、全部古いまま使い続ける (一部だけ新しい中途半端な状態を避けるため)。
bool ShaderLibrary::ReloadAll()
{
    std::vector<std::pair<ResourceHandle<ShaderTag>, std::unique_ptr<IShader>>> pending;
    std::vector<ShaderCapabilities> capabilities;
    pending.reserve(m_registry.m_shaderCache.size());
    // まず全部を新しく作る。この間は古いものに一切触れない。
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
    // すべて作れたので、まとめて差し替える。
    std::size_t index = 0;
    for (auto& [handle, shader] : pending) {
        m_registry.m_shaders.Replace(handle, std::move(shader));
        m_registry.m_shaderCapabilities[(static_cast<uint64_t>(handle.gen) << 32) | handle.id] = capabilities[index++];
    }
    ++m_shaderVersion;
    FBZZ_LOG_INFO("ShaderLibrary: %zu shader(s) hot-reloaded", pending.size());
    return true;
}

// ハンドルのシェーダーの能力情報を返す。このリソース管理のものでなければ、何も要求しない既定値を返す。
ShaderCapabilities ShaderLibrary::GetCapabilities(ResourceHandle<ShaderTag> handle) const
{
    if (!m_registry.OwnsHandle(handle)) {
        return {};
    }
    const auto found = m_registry.m_shaderCapabilities.find((static_cast<uint64_t>(handle.gen) << 32) | handle.id);
    return found != m_registry.m_shaderCapabilities.end() ? found->second : ShaderCapabilities{};
}

// シェーダーが読み込めなかったときに使う代替マテリアルを返す。通常用とスキニング用の 2 種類があり、初回に作って使い回す。
// エラー用シェーダーさえ読めなければ nullptr。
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
