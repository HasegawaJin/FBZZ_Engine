/// @file    DX12ShaderCompiler.cpp
/// @brief   DXC (DirectX Shader Compiler) の読み込みと、HLSL から DXIL へのコンパイル・CSO 保存。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include "DX12ShaderInternal.hpp"

#include <Core/Logger/Logger.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <Graphics/RHI/Shaders/ShaderCompileDiagnostics.hpp>
#include <Graphics/RHI/Shaders/ShaderDependencyTracker.hpp>
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Core/Util/PackageUserData.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <algorithm>
#include <bit>
#include <cctype>
#include <cwctype>
#include <dxcapi.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <wrl/client.h>
#include <wrl/implements.h>

namespace fbzz::renderer::shader_detail {

/// @note 相対Assetsパスを実ファイルへ解決する。CWD探索とSDKのEngine assetルート探索は
/// @note ResolveShaderFilePath に集約している。
// アセット相対のパスを、ディスク上の実際のファイルの位置へ変換する。
std::wstring ResolveShaderPath(const std::string& path)
{
    return ResolveShaderFilePath(util::StringUtils::ToWide(path)).wstring();
}

std::string UserShaderCachePath(const std::string& csoPath)
{
    // 配布版では同梱の CSO を読み取り専用で扱う。
    // 論理パス全体を数値にして、同名の別シェーダーや絶対パスの混入を防ぐ。
    const auto& profile = util::package_user_data::Root();
    if (profile.empty() || !csoPath.ends_with(".cso")) {
        return {};
    }
    auto hash = util::FNV1A_64_OFFSET_BASIS;
    for (const unsigned char byte : csoPath) {
        hash = util::Fnv1aMixByte(hash, byte);
    }
    return util::path_util::ToUtf8(profile / L"Cache/Shaders" / (std::to_string(hash) + ".cso"));
}

namespace {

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

} // namespace

// DXC のユーティリティー (ファイル読み込みなど) と、必要ならコンパイラー本体を作る。
bool CreateDxcServices(Microsoft::WRL::ComPtr<IDxcUtils>& utils,
                       Microsoft::WRL::ComPtr<IDxcCompiler3>* compiler)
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

namespace {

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
                [](wchar_t character) { return static_cast<wchar_t>(std::towlower(character)); });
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

// 保存先の CSO のパスを決める。すでにファイルがあればその場所へ、なければ HLSL のあるシェーダーのルート配下の同じ相対位置へ作る。既存の CSO が別の HLSL のもの (プロジェクトが置き換えた SDK のシェーダー) のときも、SDK を書き換えないよう HLSL の側へ作る。
// csoSavePath は呼び出し側が渡した保存先、resolved は解決済みの HLSL のパス。
std::filesystem::path ResolveCsoOutputPath(const std::string& csoSavePath, const std::wstring& resolved)
{
    // 構造化配布はインストール先を変更しない。変換できないパスは保存処理側で拒否する。
    if (!util::package_user_data::Root().empty()) {
        return util::path_util::FromUtf8(UserShaderCachePath(csoSavePath));
    }
    std::filesystem::path output = shader_dependency::ResolveExistingPath(
        util::StringUtils::ToWide(csoSavePath));
    const std::filesystem::path sourcePath(resolved);
    std::error_code error;
    if (!std::filesystem::is_regular_file(output, error)
        || shader_dependency::BelongsToAnotherSource(sourcePath, output)) {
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

} // namespace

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

} // namespace fbzz::renderer::shader_detail
