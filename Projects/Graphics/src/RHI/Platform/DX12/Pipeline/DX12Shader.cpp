/// @file    DX12Shader.cpp
/// @brief   DXC / SM 6.8 による DXIL コンパイルと DXBC / DXIL 両対応リフレクション。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Shader.hpp"
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include "ErrorSurfaceBytecode.inl"
#include "ErrorSkinnedBytecode.inl"
#include "ErrorPixelBytecode.inl"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/Fnv1a.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <Graphics/RHI/Shaders/ShaderCompileDiagnostics.hpp>
#include <Graphics/RHI/Shaders/ShaderDependencyTracker.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <atomic>
#include <string_view>
#include <bit>
#include <cassert>
#include <cctype>
#include <cwctype>
#include <d3dcompiler.h>
#include <d3d12shader.h>
#include <dxcapi.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string_view>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <wrl/client.h>
#include <wrl/implements.h>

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

/// @note 相対Assetsパスを実ファイルへ解決する。CWD探索とSDKのEngine assetルート探索は
/// @note ResolveShaderFilePath に集約している。
// アセット相対のパスを、ディスク上の実際のファイルの位置へ変換する。
std::wstring ResolveShaderPath(const std::string& path)
{
    return ResolveShaderFilePath(util::StringUtils::ToWide(path)).wstring();
}

/// @note 配布物の欠落を PATH / 環境変数で補わず、EXE 基準の検証済み一式だけをロードする。
/// @see https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR.
// DXC (DirectX Shader Compiler: HLSL を GPU 向けの DXIL へ変換するコンパイラ) の DLL を読み込み、そのファクトリー関数 DxcCreateInstance を返す。
// 最初の 1 回だけ読み込む。失敗したら nullptr を返し、シェーダーのコンパイルはできなくなる。
DxcCreateInstanceProc GetDxcCreateInstance()
{
    // 実行ファイルと同じフォルダーの dxcompiler.dll だけを読み込む。PATH 上の別バージョンを拾うと、検証済みの版と違う挙動になるため。
    static HMODULE module = [] {
        wchar_t hostPath[32768]{};
        const DWORD length = GetModuleFileNameW(nullptr, hostPath, static_cast<DWORD>(std::size(hostPath)));
        if (length == 0 || length >= std::size(hostPath)) {
            return static_cast<HMODULE>(nullptr);
        }
        const auto dllPath = std::filesystem::path(hostPath).parent_path() / "dxcompiler.dll";
        // LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR は、指定した DLL のフォルダーを依存 DLL (dxil.dll) の探索先にする指定。SYSTEM32 は OS 標準の DLL の探索先。
        // @see https://learn.microsoft.com/windows/win32/api/libloaderapi/nf-libloaderapi-loadlibraryexw LoadLibraryExW
        HMODULE loaded = LoadLibraryExW(dllPath.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        // すでに別の場所の dxcompiler.dll が読み込まれていると、LoadLibrary はそれを返してしまう。実際に読み込まれた DLL の場所が期待どおりか確かめる。
        wchar_t actualPath[32768]{};
        if (loaded && (!GetModuleFileNameW(loaded, actualPath, static_cast<DWORD>(std::size(actualPath)))
            || _wcsicmp(actualPath, dllPath.c_str()) != 0)) {
            FBZZ_LOG_ERROR("DX12Shader: another DXC compiler is already loaded: %ls (expected %ls)", actualPath, dllPath.c_str());
            FreeLibrary(loaded);
            return static_cast<HMODULE>(nullptr);
        }
        if (loaded) {
            FBZZ_LOG_INFO("DX12Shader: actual DXC compiler=%ls package=%s", actualPath, runtimecontract::DXC_PACKAGE_VERSION);
        }
        else {
            FBZZ_LOG_ERROR("DX12Shader: DXC load failed: %s (error=%lu)", dllPath.string().c_str(), GetLastError());
        }
        return loaded;
    }();
    if (!module) {
        return nullptr;
    }
    // DLL から関数 DxcCreateInstance のアドレスを取り出す。
    return std::bit_cast<DxcCreateInstanceProc>(GetProcAddress(module, "DxcCreateInstance"));
}

// DXC のユーティリティー (ファイル読み込みなど) と、必要ならコンパイラー本体を作る。
bool CreateDxcServices(Microsoft::WRL::ComPtr<IDxcUtils>& utils,
                       Microsoft::WRL::ComPtr<IDxcCompiler3>* compiler = nullptr)
{
    const DxcCreateInstanceProc createInstance = GetDxcCreateInstance();
    if (!createInstance) {
        return false;
    }
    if (FAILED(createInstance(CLSID_DxcUtils, IID_PPV_ARGS(&utils)))) {
        return false;
    }
    return !compiler || SUCCEEDED(createInstance(
        CLSID_DxcCompiler, IID_PPV_ARGS(compiler->ReleaseAndGetAddressOf())));
}

/// @note 初期導入・DXC 一式更新時は時刻が新しい CSO でも再生成する。
// 保存済みの CSO (コンパイル済みシェーダー) が、今のコンパイラーと設定で作られたものかを調べる。
// CSO の隣に書いた .compiler ファイルの 1 行目 (コンパイラーの版 + エントリー名 + プロファイル + 定義) を、期待値と比べる。
bool HasCompilerSignature(const std::string& csoPath, const char* entry, const char* profile)
{
    std::ifstream stamp(ResolveShaderPath(csoPath) + L".compiler", std::ios::binary);
    std::string signature;
    std::getline(stamp, signature);
    const std::string expected = std::string(runtimecontract::DXC_SIGNATURE) + "|" + entry + "|"
        + profile + "|FBZZ_BACKEND_DX12=1|HV2021";
    return signature == expected;
}

/// @note DXBC は D3DReflect、DXIL は DXC の container reflection で同じ D3D12 API に正規化する。
// シェーダーの中身 (定数バッファや入力の宣言) を読み取るリフレクションを作る。
Microsoft::WRL::ComPtr<ID3D12ShaderReflection> CreateShaderReflection(
    const std::vector<uint8_t>& blob)
{
    Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection;
    // 古い形式 (DXBC) なら D3DReflect で読める。読めなければ DXIL なので、DXC のリフレクションを試す。
    if (SUCCEEDED(D3DReflect(blob.data(), blob.size(), IID_PPV_ARGS(&reflection)))) {
        return reflection;
    }

    Microsoft::WRL::ComPtr<IDxcUtils> utils;
    if (!CreateDxcServices(utils)) {
        return {};
    }
    DxcBuffer buffer{};
    buffer.Ptr = blob.data();
    buffer.Size = blob.size();
    buffer.Encoding = DXC_CP_ACP;
    if (FAILED(utils->CreateReflection(&buffer, IID_PPV_ARGS(&reflection)))) {
        return {};
    }
    return reflection;
}

/// @note DXC の通常探索に失敗した include は、ホストの同じ論理パス探索へ戻して共有 SDK を参照する。
/// @see https://github.com/microsoft/DirectXShaderCompiler/blob/main/include/dxc/dxcapi.h IDxcIncludeHandler::LoadSource.
// HLSL の #include を解決するクラス。DXC は #include されたファイルが必要になると、このクラスの LoadSource を呼ぶ。
class ShaderIncludeHandler final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDxcIncludeHandler> {
public:
    // 標準の include 処理 (DXC が持つもの) を先に試すために作っておく。
    explicit ShaderIncludeHandler(IDxcUtils* utils) : m_utils(utils)
    {
        m_utils->CreateDefaultIncludeHandler(&m_default);
    }

    // include されたファイルの中身を読む。標準の探索で見つからなければ、パスの中の "shaders" 以降を取り出して、エンジンの Assets/Shaders からの相対パスとして探し直す。
    HRESULT STDMETHODCALLTYPE LoadSource(LPCWSTR filename, IDxcBlob** source) override
    {
        if (!filename || !source) {
            return E_INVALIDARG;
        }
        *source = nullptr;
        if (m_default && SUCCEEDED(m_default->LoadSource(filename, source))) {
            return S_OK;
        }
        const std::filesystem::path requested(filename);
        std::filesystem::path logical;
        bool shaderRelative = false;
        for (const auto& part : requested) {
            std::wstring name = part.wstring();
            std::transform(name.begin(), name.end(), name.begin(),
                [](wchar_t value) { return static_cast<wchar_t>(std::towlower(value)); });
            if (!shaderRelative && name == L"shaders") {
                shaderRelative = true;
                continue;
            }
            if (shaderRelative) {
                logical /= part;
            }
        }
        if (!shaderRelative) {
            if (requested.is_absolute()) {
                return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            }
            logical = requested;
        }
        // 論理パス (Assets/Shaders からの相対) を、共有 SDK も含めた実際の場所へ解決して読み込む。
        const auto resolved = ResolveShaderFilePath(std::filesystem::path(L"Assets/Shaders") / logical);
        Microsoft::WRL::ComPtr<IDxcBlobEncoding> blob;
        const HRESULT result = m_utils->LoadFile(resolved.c_str(), nullptr, &blob);
        if (FAILED(result)) {
            return result;
        }
        *source = blob.Detach();
        return S_OK;
    }
private:
    Microsoft::WRL::ComPtr<IDxcUtils> m_utils;  ///< DXC のユーティリティー。
    Microsoft::WRL::ComPtr<IDxcIncludeHandler> m_default;  ///< DXC の既定のインクルードハンドラー。
};

// DXC のコンパイラーメッセージ (エラーと警告) を取り出して、ログと診断へ送る。コンパイルの成否 (HRESULT) を返す。
// エラーならエラーログと診断 (エラー扱い) へ、警告なら警告ログと診断 (警告扱い) へ出す。メッセージが空なら何も出さない。
HRESULT ReportDxcMessages(IDxcResult* result, const std::string& path, const char* entryPoint, const char* target)
{
    Microsoft::WRL::ComPtr<IDxcBlobUtf8> errors;
    result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
    HRESULT status = E_FAIL;
    result->GetStatus(&status);
    if (errors && errors->GetStringLength() > 0) {
        const std::string message(errors->GetStringPointer(), errors->GetStringLength());
        if (FAILED(status)) {
            FBZZ_LOG_ERROR("DX12Shader: DXC compile failed %s (%s/%s)\n%s",
                           path.c_str(), entryPoint, target, message.c_str());
        }
        else {
            FBZZ_LOG_WARN("DX12Shader: DXC compile warning %s\n%s",
                          path.c_str(), message.c_str());
        }
        ReportShaderCompileDiagnostic(path, entryPoint, target, message, FAILED(status));
    }
    return status;
}

// 保存先の CSO のパスを決める。すでにファイルがあればその場所へ、なければ HLSL のあるシェーダーのルート配下の同じ相対位置へ作る。
// csoSavePath は呼び出し側が渡した保存先、resolved は解決済みの HLSL のパス。
std::filesystem::path ResolveCsoOutputPath(const std::string& csoSavePath, const std::wstring& resolved)
{
    std::filesystem::path output = shader_dependency::ResolveExistingPath(
        util::StringUtils::ToWide(csoSavePath));
    std::error_code error;
    if (!std::filesystem::is_regular_file(output, error)) {
        const std::filesystem::path sourcePath(resolved);
        const std::filesystem::path resolvedShaderRoot =
            shader_dependency::FindShaderRoot(sourcePath);
        std::string normalized = csoSavePath;
        std::replace(normalized.begin(), normalized.end(), '\\', '/');
        std::string lower = normalized;
        std::transform(lower.begin(), lower.end(), lower.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const std::string anchor = "shaders/";
        const size_t anchorIndex = lower.find(anchor);
        output = anchorIndex == std::string::npos
            ? resolvedShaderRoot / std::filesystem::path(normalized).filename()
            : resolvedShaderRoot / util::StringUtils::ToWide(
                normalized.substr(anchorIndex + anchor.size()));
    }
    return output;
}

// CSO を書き出す。書き込みが完全に成功したときだけ、コンパイラーの版を記録する .compiler ファイルも書く。途中で失敗した CSO を新しいものとして扱わないため。
void WriteCsoFile(const std::filesystem::path& output, const std::string& csoSavePath,
                  const char* entryPoint, const char* target, IDxcBlob* code)
{
    std::error_code error;
    std::filesystem::create_directories(output.parent_path(), error);
    std::ofstream binary(output, std::ios::binary);
    if (binary.is_open()) {
        binary.write(static_cast<const char*>(code->GetBufferPointer()),
                     static_cast<std::streamsize>(code->GetBufferSize()));
        binary.flush();
        if (binary.good()) {
            std::ofstream stamp(output.wstring() + L".compiler", std::ios::binary);
            stamp << runtimecontract::DXC_SIGNATURE << '|' << entryPoint << '|' << target
                << "|FBZZ_BACKEND_DX12=1|HV2021\n";
#if defined(_DEBUG)
            stamp << "-Zi -Qembed_debug -Od";
#else
            stamp << "-O3";
#endif
        }
        FBZZ_LOG_INFO("DX12Shader: updated CSO: %s", csoSavePath.c_str());
    } else {
        FBZZ_LOG_WARN("DX12Shader: cannot save CSO: %s", csoSavePath.c_str());
    }
}

// コンパイル結果を CSO ファイルへ保存して、次回起動時のコンパイルを避ける。
// 保存先が .cso でなければ拒否して、何も書かない。
void SaveCompiledShader(const std::string& csoSavePath, const std::wstring& resolved,
                        const char* entryPoint, const char* target, IDxcBlob* code)
{
    std::filesystem::path output = ResolveCsoOutputPath(csoSavePath, resolved);
    // リゾルバーは資産の識別子を元のソースへ戻すことがある。キャッシュの書き込み先が HLSL になってはならないので、拡張子 .cso 以外は拒否する。
    if (output.extension() != L".cso") {
        FBZZ_LOG_WARN("DX12Shader: rejected non-CSO cache destination: %s", csoSavePath.c_str());
        return;
    }
    WriteCsoFile(output, csoSavePath, entryPoint, target, code);
}

/// @note HLSLをDX12定義付きで SM 6.8 DXIL へコンパイルし、次回起動用に保存する。
// HLSL ソースを DXC で SM 6.8 (シェーダーモデル 6.8) の DXIL へコンパイルし、バイト列を返す。成功したら CSO ファイルへ保存して、次回起動時のコンパイルを省く。
// 失敗したら空の配列を返し、診断を ReportShaderCompileDiagnostic へ送る。
std::vector<uint8_t> CompileShader(
    const std::string& path, const char* entryPoint, const char* target,
    const std::string& csoSavePath)
{
    // 前回のコンパイルの診断 (エラー表示) を消してから始める。
    ClearShaderCompileDiagnosticsFor(path, entryPoint, target);
    const std::wstring resolved = ResolveShaderPath(path);
    const auto shaderRoot = shader_dependency::FindShaderRoot(std::filesystem::path(resolved));
    Microsoft::WRL::ComPtr<IDxcUtils> utils;
    Microsoft::WRL::ComPtr<IDxcCompiler3> compiler;
    if (!CreateDxcServices(utils, &compiler)) {
        const std::string message =
            "Place the verified dxcompiler.dll and dxil.dll set next to the executable";
        FBZZ_LOG_ERROR("DX12Shader: %s", message.c_str());
        ReportShaderCompileDiagnostic(path, entryPoint, target, message, true);
        return {};
    }

    // HLSL ファイルをメモリへ読み込む。
    Microsoft::WRL::ComPtr<IDxcBlobEncoding> source;
    if (FAILED(utils->LoadFile(resolved.c_str(), nullptr, &source))) {
        const std::string message = "Cannot read the HLSL file";
        FBZZ_LOG_ERROR("DX12Shader: %s: %s", message.c_str(), path.c_str());
        ReportShaderCompileDiagnostic(path, entryPoint, target, message, true);
        return {};
    }
    const std::wstring wideEntry = util::StringUtils::ToWide(entryPoint);
    const std::wstring wideTarget = util::StringUtils::ToWide(target);
    const std::wstring includePath = shaderRoot.wstring();
    // DXC に渡すコマンドライン引数。-E はエントリーポイント名、-T はターゲットプロファイル (例: ps_6_8)、-D は DX12 用の定義、-I は include の探索先、-HV 2021 は HLSL 2021 の言語バージョン。
    std::vector<LPCWSTR> arguments = {
        resolved.c_str(), L"-E", wideEntry.c_str(), L"-T", wideTarget.c_str(),
        L"-D", L"FBZZ_BACKEND_DX12=1", L"-I", includePath.c_str(), L"-HV", L"2021"
    };
#if defined(_DEBUG)
    // Debug ビルドは、デバッグ情報を埋め込み (-Zi, -Qembed_debug)、最適化なし (-Od) にして、デバッガーで追いやすくする。Release では -O3 (最大の最適化)。
    arguments.insert(arguments.end(), {L"-Zi", L"-Qembed_debug", L"-Od"});
#else
    arguments.push_back(L"-O3");
#endif
    // 上の include ハンドラーを作って、コンパイラーへ渡す。
    const auto includeHandler = Microsoft::WRL::Make<ShaderIncludeHandler>(utils.Get());
    if (!includeHandler) {
        return {};
    }
    // ソースを渡す入れ物。HLSL は UTF-8 で読む。
    DxcBuffer sourceBuffer{};
    sourceBuffer.Ptr = source->GetBufferPointer();
    sourceBuffer.Size = source->GetBufferSize();
    sourceBuffer.Encoding = DXC_CP_UTF8;
    Microsoft::WRL::ComPtr<IDxcResult> result;
    // 実際のコンパイルを実行する。ここでの失敗は呼び出し自体の失敗で、HLSL の文法エラーは下の status に入る。
    if (FAILED(compiler->Compile(&sourceBuffer, arguments.data(),
                                 static_cast<uint32_t>(arguments.size()), includeHandler.Get(),
                                 IID_PPV_ARGS(&result)))) {
        const std::string message = "Failed to invoke the DXC compiler";
        FBZZ_LOG_ERROR("DX12Shader: %s: %s", message.c_str(), path.c_str());
        ReportShaderCompileDiagnostic(path, entryPoint, target, message, true);
        return {};
    }

    // コンパイラーのメッセージ (エラーと警告) を、ログと診断へ出す。
    const HRESULT status = ReportDxcMessages(result.Get(), path, entryPoint, target);
    // コンパイルが成功していれば、成果物 (DXIL のバイト列) を取り出す。
    Microsoft::WRL::ComPtr<IDxcBlob> code;
    if (FAILED(status) || FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&code), nullptr)) || !code) {
        return {};
    }

    // 再コンパイル結果を保存し、次回起動時のコンパイルを避ける。
    if (!csoSavePath.empty()) {
        SaveCompiledShader(csoSavePath, resolved, entryPoint, target, code.Get());
    }
    const auto* begin = static_cast<const uint8_t*>(code->GetBufferPointer());
    return {begin, begin + code->GetBufferSize()};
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

namespace {

/// @note 添字フィールド名 → マテリアルのテクスチャ枠番号。該当しなければ UINT32_MAX。
// マテリアルの定数バッファのフィールド名から、マテリアルのテクスチャ枠 (アルベド・法線など) の番号を求める。枠でないフィールドなら UINT32_MAX。
uint32_t MaterialTextureSlotOf(std::string_view field)
{
    for (uint32_t slot = 0; slot < kMaterialTextureSlotCount; ++slot) {
        if (field == kMaterialTextureSlots[slot].field) {
            return slot;
        }
    }
    return UINT32_MAX;
}


/// @note legacy cbuffer の配列は 16 byte 境界、行列は格納方向のベクトルごとに 16 byte 境界。
/// @see https://github.com/microsoft/DirectXShaderCompiler/wiki/Buffer-Packing Legacy layout
// リフレクションで得た型が、定数バッファの中で占めるバイト数を求める。
// 定数バッファは 16 バイト境界で詰められる決まりで、配列の要素は 16 バイトごと、行列は列 (または行) ごとに 16 バイトに揃う。
uint32_t ReflectedExtent(ID3D12ShaderReflectionType* type, bool array = true)
{
    D3D12_SHADER_TYPE_DESC desc{};
    if (!type || FAILED(type->GetDesc(&desc))) {
        return 0;
    }
    uint32_t size = 0;
    if (desc.Class == D3D_SVC_STRUCT) {
        for (UINT i = 0; i < desc.Members; ++i) {
            auto* member = type->GetMemberTypeByIndex(i);
            D3D12_SHADER_TYPE_DESC child{};
            if (member && SUCCEEDED(member->GetDesc(&child))) {
                size = (std::max)(size, child.Offset + ReflectedExtent(member));
            }
        }
    } else {
        // スカラー 1 つの大きさ。double と 64 ビット整数は 8 バイト、それ以外 (float, int, uint, bool) は 4 バイト。
        const uint32_t scalarSize = desc.Type == D3D_SVT_DOUBLE
            || desc.Type == D3D_SVT_INT64 || desc.Type == D3D_SVT_UINT64 ? 8u : 4u;
        if (desc.Class == D3D_SVC_MATRIX_ROWS || desc.Class == D3D_SVC_MATRIX_COLUMNS) {
            const bool rowMajor = desc.Class == D3D_SVC_MATRIX_ROWS;
            const uint32_t major = rowMajor ? desc.Rows : desc.Columns;
            const uint32_t minor = rowMajor ? desc.Columns : desc.Rows;
            const uint32_t stride = (minor * scalarSize + 15u) & ~15u;
            size = major ? (major - 1u) * stride + minor * scalarSize : 0;
        } else {
            size = desc.Rows * desc.Columns * scalarSize;
        }
    }
    if (array && desc.Elements) {
        size = (desc.Elements - 1u) * ((size + 15u) & ~15u) + size;
    }
    return size;
}

// 定数バッファの変数 1 つを、Inspector で編集できる形 (ShaderVarDesc) にして一覧へ加える。
// 構造体なら中のメンバーへ再帰して、"名前.メンバー名" の形で 1 つずつ展開する。
void AppendReflectedVariables(ID3D12ShaderReflectionType* type, const std::string& name,
                              uint32_t offset, uint32_t size, std::vector<ShaderVarDesc>& variables)
{
    D3D12_SHADER_TYPE_DESC desc{};
    if (!type || FAILED(type->GetDesc(&desc))) {
        return;
    }
    if (desc.Class == D3D_SVC_STRUCT) {
        // 構造体の配列の要素間隔。1 要素の大きさを 16 バイトの倍数へ切り上げる。
        const uint32_t stride = (ReflectedExtent(type, false) + 15u) & ~15u;
        for (uint32_t element = 0; element < (desc.Elements ? desc.Elements : 1u); ++element) {
            const std::string prefix = name + (desc.Elements ? "[" + std::to_string(element) + "]" : "");
            for (UINT i = 0; i < desc.Members; ++i) {
                auto* member = type->GetMemberTypeByIndex(i);
                const char* memberName = type->GetMemberTypeName(i);
                D3D12_SHADER_TYPE_DESC child{};
                if (!memberName || !member || FAILED(member->GetDesc(&child))) {
                    continue;
                }
                AppendReflectedVariables(member, prefix + "." + memberName,
                    offset + element * stride + child.Offset, ReflectedExtent(member), variables);
            }
        }
        return;
    }
    // 葉 (スカラー・ベクトル・行列) の変数の情報を埋める。位置 (offset)、大きさ、行列の向きなど。
    ShaderVarDesc value;
    value.name = name;
    value.offset = offset;
    value.size = size;
    value.rows = static_cast<uint8_t>(desc.Rows);
    value.columns = static_cast<uint8_t>(desc.Columns);
    value.elements = desc.Elements;
    value.arrayStride = desc.Elements ? (ReflectedExtent(type, false) + 15u) & ~15u : 0u;
    value.rowMajor = desc.Class == D3D_SVC_MATRIX_ROWS;
    // 型の種類 (スカラー・ベクトル・行列) を、エンジン側の分類へ変換する。
    switch (desc.Class) {
    case D3D_SVC_SCALAR:
        value.varClass = ShaderVarClass::Scalar;
        break;
    case D3D_SVC_VECTOR:
        value.varClass = ShaderVarClass::Vector;
        break;
    case D3D_SVC_MATRIX_ROWS:
    case D3D_SVC_MATRIX_COLUMNS:
        value.varClass = ShaderVarClass::Matrix;
        break;
    default:
        value.varClass = ShaderVarClass::UNSUPPORTED;
        break;
    }
    // 要素の型 (float・int・uint・bool) を、エンジン側の分類へ変換する。ほかは未対応。
    switch (desc.Type) {
    case D3D_SVT_FLOAT:
        value.varType = ShaderVarType::Float;
        break;
    case D3D_SVT_INT:
        value.varType = ShaderVarType::Int;
        break;
    case D3D_SVT_UINT:
        value.varType = ShaderVarType::UInt;
        break;
    case D3D_SVT_BOOL:
        value.varType = ShaderVarType::Bool;
        break;
    default:
        value.varType = ShaderVarType::UNSUPPORTED;
        break;
    }
    // Inspector から書き込めない型は、理由を残して警告を出す (一覧には入れる)。
    if (!value.IsWritable()) {
        value.unsupportedReason = "Only 32-bit float/int/uint/bool scalar, vector and matrix leaves are writable";
        FBZZ_LOG_WARN("Shader reflection: %s: %s", name.c_str(), value.unsupportedReason.c_str());
    }
    variables.push_back(std::move(value));
}

} // namespace

// ピクセルシェーダーの中身を調べて、マテリアルの Inspector が使う情報 (編集できる変数・テクスチャ枠・定数バッファの大きさ) をまとめる。
ShaderDescriptor DX12Shader::BuildDescriptor(const std::vector<uint8_t>& psBlob)
{
    // DXBC / DXIL の PS reflection を共通化し、DX11 と同じ descriptor を構築する。
    // Inspector / SyncMaterialSlotPrepared / サムネイルへバックエンド差を漏らさないため。
    ShaderDescriptor desc;

    Microsoft::WRL::ComPtr<ID3D12ShaderReflection> refl = CreateShaderReflection(psBlob);
    if (!refl) {
        return desc;
    }

    // MaterialConstants (b2) から編集可能変数を列挙
    // MaterialConstants という定数バッファの変数を 1 つずつ調べる。
    auto* cb = refl->GetConstantBufferByName("MaterialConstants");
    if (cb)
    {
        D3D12_SHADER_BUFFER_DESC cbDesc{};
        if (SUCCEEDED(cb->GetDesc(&cbDesc)))
        {
            desc.cbufferSize = cbDesc.Size;
            for (UINT i = 0; i < cbDesc.Variables; ++i)
            {
                auto* var = cb->GetVariableByIndex(i);
                D3D12_SHADER_VARIABLE_DESC vDesc{};
                D3D12_SHADER_TYPE_DESC     tDesc{};
                if (FAILED(var->GetDesc(&vDesc))) {
                    continue;
                }
                if (FAILED(var->GetType()->GetDesc(&tDesc))) {
                    continue;
                }
                if (!vDesc.Name) {
                    continue;
                }

                // D3D Reflection は最適化済みシェーダーや匿名パディング相当の変数で Name が null になりうる。
                // std::string_view(nullptr) は MSVC STL の strlen 経路でクラッシュするため、
                // null は編集対象外として捨てる。
                std::string_view n = vDesc.Name;
                // パディング変数はスキップ
                if (n.starts_with("_")) {
                    continue;
                }
                // textureMask は Inspector に出さないが offset を記録する
                if (n == "textureMask") {
                    desc.textureMaskOffset = vDesc.StartOffset;
                    continue;
                }
                // テクスチャ添字フィールドは «編集可能変数» ではなくテクスチャ枠。
                // Inspector の数値欄に uint が並ぶのを避け、代わりにテクスチャ枠として出す。
                // テクスチャ枠の添字フィールドは、変数ではなくテクスチャ枠として登録する。
                if (const uint32_t slot = MaterialTextureSlotOf(n); slot != UINT32_MAX) {
                    ShaderTexBindDesc bind;
                    bind.name = vDesc.Name;
                    bind.slot = slot;
                    bind.constantOffset = vDesc.StartOffset;
                    desc.textures.push_back(std::move(bind));
                    continue;
                }

                AppendReflectedVariables(var->GetType(), vDesc.Name, vDesc.StartOffset, vDesc.Size, desc.vars);
            }
        }
    }

    // PostProcConstants (b5) から custom* 変数を列挙
    // 共通 PostProcess Inspector が実際にシェーダーで使用される入力だけを表示するため。
    // PostProcConstants からは、名前が custom で始まる変数だけを列挙する (共通のポストプロセス Inspector が、シェーダーが実際に使う入力だけを出すため)。
    if (auto* postCb = refl->GetConstantBufferByName("PostProcConstants"))
    {
            D3D12_SHADER_BUFFER_DESC cbDesc{};
        if (SUCCEEDED(postCb->GetDesc(&cbDesc)))
        {
            for (UINT i = 0; i < cbDesc.Variables; ++i)
            {
                auto* var = postCb->GetVariableByIndex(i);
                D3D12_SHADER_VARIABLE_DESC vDesc{};
                D3D12_SHADER_TYPE_DESC tDesc{};
                if (FAILED(var->GetDesc(&vDesc)) || FAILED(var->GetType()->GetDesc(&tDesc)) || !vDesc.Name) {
                    continue;
                }
                const std::string_view name = vDesc.Name;
                if (!name.starts_with("custom")) {
                    continue;
                }

                AppendReflectedVariables(var->GetType(), vDesc.Name, vDesc.StartOffset, vDesc.Size, desc.postProcessVars);
            }
        }
    }

        // D3D_SIT_TEXTURE の束縛 (t0〜t4) は列挙しない。bindless では
        // ResourceDescriptorHeap から引くテクスチャが DXIL に束縛情報を残さないため、
        // この経路は «どのシェーダーでもテクスチャ 0 件» になる。枠の正本は
        // MaterialConstants の添字フィールドが持つ (上のループ)。
    // テクスチャ枠を番号順に並べる。
    std::sort(desc.textures.begin(), desc.textures.end(),
        [](const auto& a, const auto& b) { return a.slot < b.slot; });

    return desc;
}

// CSO ファイルを丸ごとバイト列として読み込む。見つからなければ空の配列。
std::vector<uint8_t> DX12Shader::LoadBinary(const std::string& path)
{
    // CSO も HLSL と同じ解決規則に通す (SDK の共有 asset だけが実体を持つ構成があるため)。
    std::ifstream file(ResolveShaderPath(path), std::ios::binary | std::ios::ate);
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
std::vector<uint8_t> DX12Shader::LoadOrCompile(const std::string& path, const std::string& csoPath,
    const char* entry, const char* profile, bool warnWhenCompiling, bool& compiled)
{
    const bool stale = shader_dependency::IsBinaryStale(path, csoPath) || !HasCompilerSignature(csoPath, entry, profile);
    std::vector<uint8_t> blob = stale ? std::vector<uint8_t>{} : LoadBinary(csoPath);
    compiled = blob.empty();
    if (compiled) {
        if (warnWhenCompiling) {
            FBZZ_LOG_WARN("DX12Shader: CSO missing or stale, compiling from HLSL: %s", path.c_str());
        }
        blob = CompileShader(path, entry, profile, csoPath);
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
bool DX12Shader::InitMeshShader(const std::string& path, const std::string& base)
{
    // ジオメトリ処理とピクセル処理の両方で ResourceDescriptorHeap を使えるよう、MS も VS・PS・CS と同じ SM 6.8 でコンパイルする。
    /// @see https://github.com/microsoft/DirectX-Specs/blob/master/d3d/MeshShader.md Mesh Shader DXIL pipeline.
    bool compiled = false;
    m_meshBlob = LoadOrCompile(path, base + ".cso", "MSMain", "ms_6_8", false, compiled);
    m_pixelBlob = LoadOrCompile(path, base + ".ps.cso", "PSMain", "ps_6_8", false, compiled);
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
bool DX12Shader::InitComputeShader(const std::string& path, const std::string& base)
{
    bool compiled = false;
    m_computeBlob = LoadOrCompile(path, base + ".cso", "CSMain", "cs_6_8", true, compiled);
    if (!m_computeBlob.empty()) {
        FBZZ_LOG_DEBUG("DX12Shader: CS ready [%s] source=%s bytes=%zu",
                      path.c_str(), compiled ? "runtime" : "compiled_dx12", m_computeBlob.size());
    }
    return !m_computeBlob.empty();
}

/// @brief それ以外: 頂点シェーダー + ピクセルシェーダー。
bool DX12Shader::InitVertexPixelShader(const std::string& path, const std::string& base)
{
    bool vsCompiled = false;
    bool psCompiled = false;
    m_vertexBlob = LoadOrCompile(path, base + ".vs.cso", "VSMain", "vs_6_8", false, vsCompiled);
    m_pixelBlob = LoadOrCompile(path, base + ".ps.cso", "PSMain", "ps_6_8", false, psCompiled);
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
    if (path.ends_with(".ms.hlsl")) {
        return InitMeshShader(path, base);
    }
    if (path.ends_with(".cs.hlsl")) {
        return InitComputeShader(path, base);
    }
    return InitVertexPixelShader(path, base);
}

// 頂点シェーダーの入力宣言を読み取り、D3D12 の入力レイアウト (どの位置にどの型のデータがあるか) を作る。
// 頂点バッファは詰めて並んでいる前提で、要素の大きさを足して位置 (byteOffset) を決める。
bool DX12Shader::ReflectVertexInput()
{
    Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection =
        CreateShaderReflection(m_vertexBlob);
    if (!reflection) {
        return false;
    }
    D3D12_SHADER_DESC shaderDesc{};
    if (FAILED(reflection->GetDesc(&shaderDesc))) {
        return false;
    }
    // セマンティクス名 (POSITION, NORMAL など) の文字列は、入力要素が指すので、再確保で移動しないよう先に領域を確保しておく。
    m_semanticNames.reserve(shaderDesc.InputParameters);
    m_inputElements.reserve(shaderDesc.InputParameters);
    UINT byteOffset = 0;
    for (UINT index = 0; index < shaderDesc.InputParameters; ++index) {
        D3D12_SIGNATURE_PARAMETER_DESC parameter{};
        if (FAILED(reflection->GetInputParameterDesc(index, &parameter))
            // SV_VertexID のようなシステム値は頂点バッファの要素ではないので飛ばす。
            || parameter.SystemValueType != D3D_NAME_UNDEFINED) {
            continue;
        }
        m_semanticNames.emplace_back(parameter.SemanticName);
        D3D12_INPUT_ELEMENT_DESC element{};
        element.SemanticName = m_semanticNames.back().c_str();
        element.SemanticIndex = parameter.SemanticIndex;
        element.InputSlot = 0;
        element.AlignedByteOffset = byteOffset;
        element.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        // Mask は使う成分 (x, y, z, w) のビット。1 成分なら 4 バイト、2 成分なら 8 バイト、…のように、成分数から形式 (R32 / R32G32 / ...) と大きさを決める。
        const bool isUInt = parameter.ComponentType == D3D_REGISTER_COMPONENT_UINT32;
        if (parameter.Mask <= 0x1) {
            element.Format = isUInt ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R32_FLOAT;
            byteOffset += 4;
        } else if (parameter.Mask <= 0x3) {
            element.Format = isUInt ? DXGI_FORMAT_R32G32_UINT : DXGI_FORMAT_R32G32_FLOAT;
            byteOffset += 8;
        } else if (parameter.Mask <= 0x7) {
            element.Format = isUInt ? DXGI_FORMAT_R32G32B32_UINT : DXGI_FORMAT_R32G32B32_FLOAT;
            byteOffset += 12;
        } else {
            element.Format = isUInt ? DXGI_FORMAT_R32G32B32A32_UINT : DXGI_FORMAT_R32G32B32A32_FLOAT;
            byteOffset += 16;
        }
        m_inputElements.push_back(element);
        // 診断: リフレクションが決めた各要素のオフセットを残す。実バッファのレイアウトと
        // ずれていた場合 (パディングや宣言順の差)、ここのログが照合の起点になる。
        FBZZ_LOG_DEBUG("DX12Shader:   input[%zu] %s%u offset=%u mask=0x%X %s",
                      m_inputElements.size() - 1, parameter.SemanticName, parameter.SemanticIndex,
                      element.AlignedByteOffset, parameter.Mask, isUInt ? "uint" : "float");
    }
    m_reflectedStride = byteOffset;
    return true;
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
