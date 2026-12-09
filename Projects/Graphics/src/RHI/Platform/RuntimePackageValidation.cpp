/// @file    RuntimePackageValidation.cpp
/// @brief   PE データ export と app-local 描画ランタイムの事前検証。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#include <Graphics/RHI/Platform/RuntimePackageValidation.hpp>
#if FBZZ_ENABLE_DX12
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "GraphicsRuntimeContract.hpp"
#include <array>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
namespace fbzz::renderer {
namespace {
// PE (Portable Executable: Windows の .exe / .dll の形式) ファイルを自前で読む小さなパーサー。
// 実行ファイルを起動する前に「Agility SDK のバージョンとパスを示すデータ export」が正しく埋め込まれているかを調べるために使う。
// ファイルを実行・ロードせずバイト列として読むので、不正なファイルでも範囲外アクセスしないよう、読む前に必ず範囲を確かめる。
struct PeImage {
    std::vector<unsigned char> bytes;
    IMAGE_NT_HEADERS64 headers{};
    std::vector<IMAGE_SECTION_HEADER> sections;

    // ファイル先頭から offset バイト目にある T を value へコピーする。
    // ファイルの終端を越える場合は読まずに false を返す (壊れたファイルで落ちないため)。
    template<class T> bool Read(std::size_t offset, T& value) const
    {
        if (offset > bytes.size() || sizeof(T) > bytes.size() - offset) {
            return false;
        }
        std::memcpy(&value, bytes.data() + offset, sizeof(T));
        return true;
    }

    // ファイルを丸ごとメモリへ読み、PE ヘッダー (DOS ヘッダー → NT ヘッダー → セクション表) を順にたどって検証する。
    // 64 ビット (AMD64) の PE でなければ失敗にする。
    bool Open(const std::filesystem::path& path)
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream) {
            return false;
        }
        bytes.assign(std::istreambuf_iterator<char>(stream), {});
        // 先頭は DOS ヘッダー ("MZ" の目印) で、e_lfanew が本物の NT ヘッダーの位置を指している。
        IMAGE_DOS_HEADER dos{};
        if (!Read(0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) {
            return false;
        }
        const auto offset = static_cast<std::size_t>(dos.e_lfanew);
        if (!Read(offset, headers) || headers.Signature != IMAGE_NT_SIGNATURE
            || headers.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64
            || headers.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC
            || headers.FileHeader.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64)) {
            return false;
        }
        // セクション表は NT ヘッダー (シグネチャ 4 バイト + ファイルヘッダー + 可変長のオプションヘッダー) の直後に並ぶ。
        const auto sectionOffset = offset + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER)
            + headers.FileHeader.SizeOfOptionalHeader;
        // セクション (.text や .rdata などの区画) の一覧を読む。RVA をファイル上の位置へ変換するのに必要。
        sections.resize(headers.FileHeader.NumberOfSections);
        for (std::size_t i = 0; i < sections.size(); ++i) {
            if (!Read(sectionOffset + i * sizeof(IMAGE_SECTION_HEADER), sections[i])) {
                return false;
            }
        }
        return true;
    }

    // RVA (メモリへ読み込んだときの先頭からの相対アドレス) を、ファイル上のバイト位置へ変換する。
    // RVA とファイル位置はセクションごとにずれているため、RVA を含むセクションを探して差分を足す。
    // length バイトぶん読めない位置なら false を返す。
    bool Offset(DWORD rva, std::size_t length, std::size_t& offset) const
    {
        // ヘッダー領域の中は RVA とファイル位置が一致する。
        if (rva < headers.OptionalHeader.SizeOfHeaders) {
            offset = rva;
            return offset <= bytes.size() && length <= bytes.size() - offset;
        }
        // RVA が入っているセクションを探す。rva がセクションの範囲外なら次へ。
        for (const auto& section : sections) {
            if (rva < section.VirtualAddress) {
                continue;
            }
            const auto delta = static_cast<std::size_t>(rva - section.VirtualAddress);
            if (delta > section.SizeOfRawData || length > section.SizeOfRawData - delta) {
                continue;
            }
            offset = static_cast<std::size_t>(section.PointerToRawData) + delta;
            return offset <= bytes.size() && length <= bytes.size() - offset;
        }
        return false;
    }

    // RVA で指した位置から T を読む。Offset で位置を変換してから Read する。
    template<class T> bool ReadRva(DWORD rva, T& value) const
    {
        std::size_t offset = 0;
        return Offset(rva, sizeof(T), offset) && Read(offset, value);
    }

    // RVA で指した位置から、終端 '\0' までの文字列を読む。
    // 壊れたファイルで終端が無いと延々読んでしまうので、最大 1024 文字で打ち切って失敗にする。
    bool String(DWORD rva, std::string& value) const
    {
        value.clear();
        for (std::size_t i = 0; i < 1024; ++i) {
            char character = 0;
            // RVA は 32 ビットなので、足し算が桁あふれする前に止める。
            if (i > MAXDWORD - rva || !ReadRva(rva + static_cast<DWORD>(i), character)) {
                return false;
            }
            if (character == '\0') {
                return true;
            }
            value.push_back(character);
        }
        return false;
    }

    /// @see https://learn.microsoft.com/windows/win32/debug/pe-format Export address and name tables.
    // PE の export テーブル (外部へ公開している名前の一覧) から name を探し、その実体の RVA を rva に返す。
    // Agility SDK は D3D12SDKVersion / D3D12SDKPath という「データ」の export を EXE に埋め込むことで、使う D3D12 のバージョンを Windows に伝える。
    bool Export(const char* name, DWORD& rva) const
    {
        if (headers.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT) {
            return false;
        }
        // export テーブルの場所はオプションヘッダーのデータディレクトリに書かれている。export が無い EXE ではここが 0 になる。
        const auto& directory = headers.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        IMAGE_EXPORT_DIRECTORY exports{};
        if (!directory.VirtualAddress || !ReadRva(directory.VirtualAddress, exports)) {
            return false;
        }
        // 名前の数がファイルサイズから見てあり得ないほど大きければ、壊れたファイルとして拒否する。
        if (exports.NumberOfNames > bytes.size() / sizeof(DWORD)) {
            return false;
        }
        // 名前表を 1 件ずつ見て、探している名前と一致するものを見つける。
        for (DWORD i = 0; i < exports.NumberOfNames; ++i) {
            DWORD nameRva = 0;
            WORD ordinal = 0;
            std::string exportedName;
            if (!ReadRva(exports.AddressOfNames + i * sizeof(DWORD), nameRva)
                || !String(nameRva, exportedName)) {
                return false;
            }
            if (exportedName != name) {
                continue;
            }
            // 名前表の i 番目に対応する「序数」を序数表から引き、その序数で関数 (データ) 表から RVA を得る。
            if (!ReadRva(exports.AddressOfNameOrdinals + i * sizeof(WORD), ordinal)
                || ordinal >= exports.NumberOfFunctions
                || !ReadRva(exports.AddressOfFunctions + ordinal * sizeof(DWORD), rva)) {
                return false;
            }
            // RVA が export テーブル自身の範囲内を指す場合は別 DLL への転送 (forwarder) を意味する。データ export は実体を指していなければならないので、範囲外のときだけ成功とする。
            const auto end = static_cast<std::uint64_t>(directory.VirtualAddress) + directory.Size;
            return rva < directory.VirtualAddress || rva >= end;
        }
        return false;
    }
};

// 配布先に置かれた DLL のファイルバージョン (リソースに埋め込まれた 4 つの数字) が、期待値と一致するかを調べる。
// バージョンが違う DLL が混ざると D3D12 の動作が不安定になるため、起動前に弾く。失敗理由は reason に入れる。
bool ValidateVersion(const std::filesystem::path& file, const unsigned int (&expected)[4], std::string& reason)
{
    // まず 64 ビット PE として読めるかを確かめる (別アーキテクチャや壊れたファイルを弾く)。
    PeImage image;
    if (!image.Open(file)) {
        reason = file.string() + ": missing or invalid x64 PE file";
        return false;
    }
    DWORD ignored = 0;
    // Windows のバージョン情報 API で、バージョンリソースの大きさを調べて読み込み、固定情報 (VS_FIXEDFILEINFO) を取り出す。
    // @see https://learn.microsoft.com/en-us/windows/win32/api/winver/nf-winver-getfileversioninfow GetFileVersionInfoW
    const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    std::vector<unsigned char> buffer(size);
    void* data = nullptr;
    UINT length = 0;
    if (!size || !GetFileVersionInfoW(file.c_str(), 0, size, buffer.data())
        || !VerQueryValueW(buffer.data(), L"\\", &data, &length)
        || length < sizeof(VS_FIXEDFILEINFO)) {
        reason = file.string() + ": file version unavailable";
        return false;
    }
    const auto* version = static_cast<const VS_FIXEDFILEINFO*>(data);
    // バージョンは MS/LS の 32 ビット 2 つに「メジャー.マイナー.ビルド.リビジョン」が上位・下位 16 ビットずつ入っているので、4 つの数字に分ける。
    const std::array<unsigned int, 4> actual{HIWORD(version->dwFileVersionMS), LOWORD(version->dwFileVersionMS),
        HIWORD(version->dwFileVersionLS), LOWORD(version->dwFileVersionLS)};
    if (!std::equal(actual.begin(), actual.end(), std::begin(expected))) {
        reason = file.string() + ": file version mismatch (found " + std::to_string(actual[0]) + "."
            + std::to_string(actual[1]) + "." + std::to_string(actual[2]) + "." + std::to_string(actual[3])
            + "; expected " + std::to_string(expected[0]) + "." + std::to_string(expected[1]) + "."
            + std::to_string(expected[2]) + "." + std::to_string(expected[3]) + ")";
        return false;
    }
    return true;
}
}

/// @see https://microsoft.github.io/DirectX-Specs/d3d/D3D12Redistributable.html#application-and-games Data export contract.
// アプリ同梱の描画ランタイム (D3D12 Agility SDK・DXC) が、このエンジンのビルドが想定したものと一致するかを起動前に確認する。
// EXE に埋め込まれた SDK 版とパス、同梱 DLL のバージョンを調べ、食い違えば reason に理由を入れて false を返す。
bool ValidateGraphicsRuntimePackage(const std::filesystem::path& exePath, std::string& reason)
{
    reason.clear();
    PeImage image;
    DWORD versionRva = 0;
    DWORD pathRva = 0;
    unsigned int version = 0;
    std::uint64_t pathAddress = 0;
    std::string path;
    // EXE の export から D3D12SDKVersion (SDK のバージョン番号) と D3D12SDKPath (DLL を探すフォルダー) を読み出すラムダ。
    const auto readExports = [&] {
        // 両方のエクスポートを見つけてから値を読み、失敗時の診断にも読めた値を使う。
        if (!image.Open(exePath) || !image.Export("D3D12SDKVersion", versionRva)
            || !image.Export("D3D12SDKPath", pathRva)) {
            return false;
        }
        if (!image.ReadRva(versionRva, version) || !image.ReadRva(pathRva, pathAddress)) {
            return false;
        }

        // パスの仮想アドレスを、イメージ基点からの 32 ビット相対アドレスへ変換する。
        // D3D12SDKPath の export はパス文字列へのポインター (メモリ上の絶対アドレス) を持つ。ファイルを読むには RVA が要るので、イメージの基準アドレスを引いて相対アドレスへ戻す。
        const auto imageBase = image.headers.OptionalHeader.ImageBase;
        if (pathAddress < imageBase) {
            return false;
        }
        const std::uint64_t relativePathAddress = pathAddress - imageBase;
        if (relativePathAddress > MAXDWORD) {
            return false;
        }
        return image.String(static_cast<DWORD>(relativePathAddress), path);
    };
    // EXE が持つ値が、ビルド時の取り決め (GraphicsRuntimeContract) と同じかを確かめる。
    // 違うと Windows が別の D3D12 を読み込む恐れがある。
    if (!readExports() || version != runtimecontract::SDK_VERSION || path != runtimecontract::SDK_PATH) {
        reason = exePath.string() + ": Agility data exports missing or mismatched (found SDK="
            + std::to_string(version) + " path=" + path + "; expected SDK=" + std::to_string(runtimecontract::SDK_VERSION)
            + " path=" + runtimecontract::SDK_PATH + "); apply fbzz_enable_agility_sdk and relink the EXE";
        return false;
    }

    // EXE が要求する SDK に加え、配布先に置かれた DLL の版を照合する。
    // EXE が要求する SDK に加えて、同じフォルダーに置かれた DLL の版も照合する。D3D12Core は D3D12 本体、dxcompiler / dxil はシェーダーコンパイラー。
    const auto root = exePath.parent_path();
    if (!ValidateVersion(root / "D3D12/D3D12Core.dll", runtimecontract::CORE_VERSION, reason)
        || !ValidateVersion(root / "dxcompiler.dll", runtimecontract::DXC_VERSION, reason)
        || !ValidateVersion(root / "dxil.dll", runtimecontract::DXC_VERSION, reason)) {
        return false;
    }
    std::error_code error;
    // d3d12SDKLayers.dll (検証レイヤー) は開発用で、配布版には無くてもよい。あるときだけ版を照合する。
    const auto layers = root / "D3D12/d3d12SDKLayers.dll";
    if (std::filesystem::exists(layers, error)
        && !ValidateVersion(layers, runtimecontract::CORE_VERSION, reason)) {
        return false;
    }
    return true;
}
}
#else
namespace fbzz::renderer {
// DX12 を使わないビルドでは検証するものが無いので、常に成功とする。
bool ValidateGraphicsRuntimePackage(const std::filesystem::path&, std::string& reason)
{
    reason.clear();
    return true;
}
}
#endif
