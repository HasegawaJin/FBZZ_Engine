/// @file    DX12Shader.cpp
/// @brief   DX12 のシェーダーの読み込み・CSO の置き場所の決定・入力の初期化。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Shader.hpp"
#include "DX12ShaderInternal.hpp"
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include "ErrorSurfaceBytecode.inl"
#include "ErrorSkinnedBytecode.inl"
#include "ErrorPixelBytecode.inl"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Graphics/RHI/Shaders/ShaderDependencyTracker.hpp>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cctype>
#include <fstream>
#include <iterator>
#include <string_view>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <wrl/client.h>

namespace fbzz::renderer {

namespace {

// シェーダーごとに重ならない番号 (識別子) を発行する。PSO キャッシュのキーに使うため、同じ内容を読み直した新しいシェーダーとも区別できる。
// 複数スレッドから呼ばれても番号が重ならないよう atomic で数える。0 は「未設定」の意味に取っておく。
uint64_t NextShaderCacheIdentity()
{
    static std::atomic<uint64_t> next{1};
    const uint64_t identity = next.fetch_add(1, std::memory_order_relaxed);
    assert(identity != 0);
    return identity;
}

} // namespace

// HLSL のパスから、コンパイル済み CSO の置き場所 (拡張子なしのパス) を決める。
// "shaders/" 以降の相対パスのフォルダー区切りを "." に変えて、compiled_dx12 フォルダーの下に平らに置く。
std::string DX12Shader::CompiledBase(const std::string& path)
{
    std::string normalized = path;
    for (char& c : normalized) {
        if (c == '\\') {
            c = '/';
        }
    }
    std::string lower = normalized;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    // パスの中の "shaders/" を目印にして、その前 (ルート) と後ろ (相対パス) に分ける。
    const std::string anchor = "shaders/";
    const size_t anchorIndex = lower.find(anchor);
    if (anchorIndex == std::string::npos) {
        const size_t slash = normalized.find_last_of('/');
        const size_t dot = normalized.find_last_of('.');
        return normalized.substr(0, slash + 1) + "compiled_dx12/"
             + normalized.substr(slash + 1, dot - slash - 1);
    }
    std::string base = normalized.substr(0, anchorIndex + anchor.size());
    std::string relative = normalized.substr(anchorIndex + anchor.size());

    // 既存アセットの互換エイリアスを DX11 と同じ CSO 名へ正規化する。
    // 以前のパスで参照されているアセットを、現在のフォルダー構成での名前へ読み替える (DX11 の CSO 名と同じにそろえる)。
    // 旧い配置の名前で参照されているアセットを、現在の配置の名前へ読み替える表。
    struct Alias {
        std::string_view from; ///< 旧い相対パス。
        std::string_view to;   ///< 現在の相対パス。
    };
    static constexpr Alias ALIASES[] = {
        {"Debug.hlsl", "Debug/DebugDraw.hlsl"},
        {"Material/Unlit.hlsl", "Material/Surface/Unlit.hlsl"},
        {"Material/Lit.hlsl", "Material/Surface/Lit.hlsl"},
        {"Material/Phong.hlsl", "Material/Surface/Phong.hlsl"},
        {"Material/BlinnPhong.hlsl", "Material/Surface/BlinnPhong.hlsl"},
        {"Material/PBR.hlsl", "Material/Surface/PBR.hlsl"},
        {"Material/Toon.hlsl", "Material/Surface/Toon.hlsl"},
        {"Material/SkinnedPBR.hlsl", "Material/Skinned/SkinnedPBR.hlsl"},
        {"Material/Particle.hlsl", "Material/Effects/Particle.hlsl"},
        {"Pipeline/GBuffer.hlsl", "Pipeline/Deferred/GBuffer.hlsl"},
        {"Pipeline/DeferredLighting.hlsl", "Pipeline/Deferred/DeferredLighting.hlsl"},
        {"Pipeline/ShadowMap.hlsl", "Pipeline/Shadow/ShadowMap.hlsl"},
    };
    for (const Alias& alias : ALIASES) {
        if (relative == alias.from) {
            relative = alias.to;
            break;
        }
    }

    const size_t dot = relative.find_last_of('.');
    if (dot != std::string::npos) {
        relative.resize(dot);
    }
    for (char& c : relative) {
        if (c == '/' || c == '\\') {
            c = '.';
        }
    }
    return base + "compiled_dx12/" + relative;
}

// CSO ファイルを丸ごとバイト列として読み込む。見つからなければ空の配列。
std::vector<uint8_t> DX12Shader::LoadBinary(const std::string& path)
{
    // CSO も HLSL と同じ解決規則に通す (SDK の共有 asset だけが実体を持つ構成があるため)。
    std::ifstream file(shader_detail::ResolveShaderPath(path), std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        return {};
    }
    const size_t size = static_cast<size_t>(file.tellg());
    file.seekg(0);
    std::vector<uint8_t> bytes(size);
    file.read(static_cast<char*>(static_cast<void*>(bytes.data())), static_cast<std::streamsize>(size));
    return bytes;
}

/// @brief CSO (前回のコンパイル結果) が新しければ読み込み、古い (HLSL や include より古い、またはコンパイラーの署名が違う) か無ければ HLSL からコンパイルし直す。
/// compiled には、コンパイルし直したかを返す。warnWhenCompiling なら、コンパイルし直す前に警告を出す。
std::vector<uint8_t> DX12Shader::LoadOrCompile(const std::string& path,
    const shader_dependency::SourceState& source, const std::string& csoPath,
    const char* entry, const char* profile, bool warnWhenCompiling, bool& compiled)
{
    // 同梱のバイナリを優先し、再生成が必要なときだけユーザー側のキャッシュも照合する。
    // どちらもソースと include の更新時刻、コンパイラー署名が一致するものだけを使う。
    const auto readCurrent = [&](const std::string& candidate) {
        if (shader_dependency::IsBinaryStale(source, util::path_util::FromUtf8(candidate))
            || !shader_detail::HasCompilerSignature(candidate, entry, profile)) {
            return std::vector<uint8_t>{};
        }
        return LoadBinary(candidate);
    };
    std::vector<uint8_t> blob = readCurrent(csoPath);
    if (blob.empty()) {
        const auto cache = shader_detail::UserShaderCachePath(csoPath);
        if (!cache.empty()) {
            blob = readCurrent(cache);
        }
    }
    compiled = blob.empty();
    if (compiled) {
        if (warnWhenCompiling) {
            FBZZ_LOG_WARN("DX12Shader: CSO missing or stale, compiling from HLSL: %s", path.c_str());
        }
        blob = shader_detail::CompileShader(path, entry, profile, csoPath);
    }
    return blob;
}

/// @brief エラー表示用のシェーダー (マゼンタなどで「壊れている」と見せるもの) は、あらかじめ埋め込んだバイトコードを使う。コンパイルもリフレクションもしないので、DXC が無くても動く。
void DX12Shader::InitErrorShader(const std::string& path)
{
    // 固定入力の offset は CPU 頂点型から取得し、DXC DLL の reflection を呼ばない。
    /// @see https://learn.microsoft.com/windows/win32/api/d3d12/ns-d3d12-d3d12_input_element_desc AlignedByteOffset.
    const bool skinned = path == ERROR_SKINNED_SHADER;
    const auto* vertex = skinned ? ERROR_SKINNED_BYTECODE : ERROR_SURFACE_BYTECODE;
    const size_t vertexSize = skinned ? sizeof(ERROR_SKINNED_BYTECODE) : sizeof(ERROR_SURFACE_BYTECODE);
    m_vertexBlob.assign(vertex, vertex + vertexSize);
    m_meshBlob.clear();
    m_pixelBlob.assign(std::begin(ERROR_PIXEL_BYTECODE), std::end(ERROR_PIXEL_BYTECODE));
    m_computeBlob.clear();
    m_semanticNames.clear();
    m_inputElements = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,
        static_cast<UINT>(offsetof(Vertex, position)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    if (skinned) {
        m_inputElements.push_back({"BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0,
            static_cast<UINT>(offsetof(SkinnedVertex, boneIndices)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0});
        m_inputElements.push_back({"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
            static_cast<UINT>(offsetof(SkinnedVertex, boneWeights)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0});
    }
    m_reflectedStride = skinned ? sizeof(SkinnedVertex) : sizeof(Vertex);
}

/// @brief .ms.hlsl: メッシュシェーダー + ピクセルシェーダー。
bool DX12Shader::InitMeshShader(const std::string& path, const shader_dependency::SourceState& source,
    const std::string& base)
{
    // ジオメトリ処理とピクセル処理の両方で ResourceDescriptorHeap を使えるよう、MS も VS・PS・CS と同じ SM 6.8 でコンパイルする。
    /// @see https://github.com/microsoft/DirectX-Specs/blob/master/d3d/MeshShader.md Mesh Shader DXIL pipeline.
    bool compiled = false;
    m_meshBlob = LoadOrCompile(path, source, base + ".cso", "MSMain", "ms_6_8", false, compiled);
    m_pixelBlob = LoadOrCompile(path, source, base + ".ps.cso", "PSMain", "ps_6_8", false, compiled);
    if (m_meshBlob.empty() || m_pixelBlob.empty()) {
        return false;
    }
    m_descriptor = std::make_shared<const ShaderDescriptor>(BuildDescriptor(m_pixelBlob));
    m_semanticNames.clear();
    m_inputElements.clear();
    m_reflectedStride = 0;
    FBZZ_LOG_DEBUG("DX12Shader: MS/PS ready [%s] ms=%zu ps=%zu",
                  path.c_str(), m_meshBlob.size(), m_pixelBlob.size());
    return true;
}

/// @brief .cs.hlsl: コンピュートシェーダー。
bool DX12Shader::InitComputeShader(const std::string& path, const shader_dependency::SourceState& source,
    const std::string& base)
{
    bool compiled = false;
    m_computeBlob = LoadOrCompile(path, source, base + ".cso", "CSMain", "cs_6_8", true, compiled);
    if (!m_computeBlob.empty()) {
        FBZZ_LOG_DEBUG("DX12Shader: CS ready [%s] source=%s bytes=%zu",
                      path.c_str(), compiled ? "runtime" : "compiled_dx12", m_computeBlob.size());
    }
    return !m_computeBlob.empty();
}

/// @brief それ以外: 頂点シェーダー + ピクセルシェーダー。
bool DX12Shader::InitVertexPixelShader(const std::string& path, const shader_dependency::SourceState& source,
    const std::string& base)
{
    bool vsCompiled = false;
    bool psCompiled = false;
    m_vertexBlob = LoadOrCompile(path, source, base + ".vs.cso", "VSMain", "vs_6_8", false, vsCompiled);
    m_pixelBlob = LoadOrCompile(path, source, base + ".ps.cso", "PSMain", "ps_6_8", false, psCompiled);
    if (m_vertexBlob.empty() || m_pixelBlob.empty()) {
        return false;
    }
    FBZZ_LOG_DEBUG("DX12Shader: VS/PS ready [%s] source=%s vs=%zu ps=%zu",
                  path.c_str(), (vsCompiled || psCompiled) ? "runtime" : "compiled_dx12",
                  m_vertexBlob.size(), m_pixelBlob.size());
    // PS バイトコードから MaterialConstants とテクスチャバインドを取得する。Material Inspector・
    // SyncMaterialSlotPrepared・AssetBrowser サムネイルは ShaderDescriptor を頼りに Material CB を構築するため、
    // 省くとマテリアル値が反映されずプレビューも生成できない (DX11 と同じ処理が必須)。
    // 頂点シェーダーのバイトコードから、入力レイアウト (頂点バッファの並び) を読み取る。
    if (!ReflectVertexInput()) {
        FBZZ_LOG_ERROR("DX12Shader: vertex input reflection failed [%s]", path.c_str());
        return false;
    }
    // ピクセルシェーダーのバイトコードから、マテリアルの情報を作る。
    m_descriptor = std::make_shared<const ShaderDescriptor>(BuildDescriptor(m_pixelBlob));
    FBZZ_LOG_DEBUG("DX12Shader: vertex input reflection done [%s] elements=%zu",
                  path.c_str(), m_inputElements.size());
    return true;
}

// シェーダーを使える状態にする。前回のコンパイル結果 (CSO) が新しければそれを読み、古いか無ければ HLSL からコンパイルし直す。
// ファイル名で種類が分かれる。.ms.hlsl はメッシュシェーダー + ピクセル、.cs.hlsl はコンピュート、それ以外は頂点 + ピクセル。
bool DX12Shader::Init(const std::string& path)
{
    // 読み込みの成否に関わらず、残った中身からハッシュを作り直す。古い中身のハッシュが残ると、別の中身の PSO を引いてしまう。
    const bool loaded = LoadStages(path);
    ComputeContentHash();
    return loaded;
}

void DX12Shader::ComputeContentHash()
{
    // FNV-1a 64 で、ステージごとの長さと中身、入力レイアウトの各要素を順に混ぜる。長さを混ぜるのは、境界のずれで同じ列にならないようにするため。
    /// @see http://www.isthe.com/chongo/tech/comp/fnv/index.html FNV-1a
    uint64_t hash = util::FNV1A_64_OFFSET_BASIS;
    const auto mixBytes = [&hash](const void* data, size_t size) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t index = 0; index < size; ++index) {
            hash ^= bytes[index];
            hash *= util::FNV1A_64_PRIME;
        }
    };
    const auto mixValue = [&mixBytes](uint64_t value) { mixBytes(&value, sizeof(value)); };
    for (const auto* blob : {&m_vertexBlob, &m_pixelBlob, &m_meshBlob}) {
        mixValue(blob->size());
        mixBytes(blob->data(), blob->size());
    }
    mixValue(m_inputElements.size());
    for (const auto& element : m_inputElements) {
        const std::string_view name = element.SemanticName ? element.SemanticName : "";
        mixValue(name.size());
        mixBytes(name.data(), name.size());
        mixValue(element.SemanticIndex);
        mixValue(static_cast<uint64_t>(element.Format));
        mixValue(element.InputSlot);
        mixValue(element.AlignedByteOffset);
        mixValue(static_cast<uint64_t>(element.InputSlotClass));
        mixValue(element.InstanceDataStepRate);
    }
    m_contentHash = hash;
}

bool DX12Shader::LoadStages(const std::string& path)
{
    // 読み込みのたびに新しい識別子にして、古い PSO を使い回さないようにする。
    m_cacheIdentity = NextShaderCacheIdentity();
    m_path = path;
    m_vertexBlob.clear();
    m_meshBlob.clear();
    m_pixelBlob.clear();
    m_computeBlob.clear();
    m_descriptor.reset();
    if (IsErrorShader(path)) {
        InitErrorShader(path);
        return true;
    }
    // ここから先は通常のシェーダー。CSO の置き場所を決める。
    const std::string base = CompiledBase(path);
    // include は 100 個を超えることがあるので、ステージごとに調べ直さず 1 回で済ませる。
    const auto source = shader_dependency::InspectSource(util::path_util::FromUtf8(path));
    if (path.ends_with(".ms.hlsl")) {
        return InitMeshShader(path, source, base);
    }
    if (path.ends_with(".cs.hlsl")) {
        return InitComputeShader(path, source, base);
    }
    return InitVertexPixelShader(path, source, base);
}

// PSO を作るためのバイトコード (ポインターと大きさ) を返す。以下の 4 つは種類ごとで同じ形。
D3D12_SHADER_BYTECODE DX12Shader::GetVertexBytecode() const
{
    return {m_vertexBlob.data(), m_vertexBlob.size()};
}

D3D12_SHADER_BYTECODE DX12Shader::GetPixelBytecode() const
{
    return {m_pixelBlob.data(), m_pixelBlob.size()};
}

D3D12_SHADER_BYTECODE DX12Shader::GetMeshBytecode() const
{
    return {m_meshBlob.data(), m_meshBlob.size()};
}

D3D12_SHADER_BYTECODE DX12Shader::GetComputeBytecode() const
{
    return {m_computeBlob.data(), m_computeBlob.size()};
}

} // namespace fbzz::renderer
