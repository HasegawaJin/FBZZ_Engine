/// @file    SymbolArchive.cpp
/// @brief   実行ファイルと PDB の署名を照合し、シンボルストアの配置で保管する。
/// @author  Hasegawa Jin
/// @date    2026-12-31
#include <Editor/BuildPipeline/SymbolArchive.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <DbgHelp.h>

#include <cwchar>

namespace fbzz::editor {
namespace {

/// @brief 保管するファイル 1 つ。照合を終えてから書くため、コピー先まで先に決めておく。
struct StoredFile {
    std::filesystem::path source;   ///< コピー元の実行ファイルまたは PDB。
    std::filesystem::path relative; ///< 保管先のルートからの相対パス。
};

/// @brief 実行ファイルと PDB に共通の署名を読む。
/// @param[in] file EXE・DLL・PDB のいずれか。
/// @param[out] info 読み取った署名を格納する。失敗時の内容は使わない。
/// @return 対応する形式で、署名を読めたら true。
/// @note DbgHelp は同時に呼べない。配布の処理が動くメインスレッドだけから使う。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/dbghelp/nf-dbghelp-symsrvgetfileindexinfow SymSrvGetFileIndexInfoW
bool ReadSignature(const std::filesystem::path& file, SYMSRV_INDEX_INFOW& info)
{
    info = {};
    info.sizeofstruct = sizeof(info);
    return SymSrvGetFileIndexInfoW(file.c_str(), &info, 0) != FALSE;
}

/// @brief PDB を置くフォルダー名。GUID の後ろに世代 (age) を 16 進でつなぐ。
/// @note リンカーは PDB を作り直しても GUID を保ち、世代だけを増やす。GUID だけでは前のビルドの PDB と区別できない。
std::wstring PdbFolderName(const SYMSRV_INDEX_INFOW& info)
{
    constexpr size_t FOLDER_NAME_CAPACITY = 48;
    wchar_t name[FOLDER_NAME_CAPACITY]{};
    const GUID& guid = info.guid;
    std::swprintf(name, std::size(name), L"%08X%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%X",
        static_cast<unsigned>(guid.Data1), guid.Data2, guid.Data3,
        guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
        guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7],
        static_cast<unsigned>(info.age));
    return name;
}

/// @brief 実行ファイルを置くフォルダー名。リンク時刻と読み込み後の大きさをつなぐ。
std::wstring ImageFolderName(const SYMSRV_INDEX_INFOW& info)
{
    constexpr size_t FOLDER_NAME_CAPACITY = 24;
    wchar_t name[FOLDER_NAME_CAPACITY]{};
    std::swprintf(name, std::size(name), L"%08X%x",
        static_cast<unsigned>(info.timestamp), static_cast<unsigned>(info.size));
    return name;
}

/// @brief 1 つの実行ファイルを PDB と照合し、合えば両方を保管の一覧へ足す。
/// @param[in] source 照合する実行ファイルと、PDB の探し場所。
/// @param[in,out] files 照合に通った 2 ファイルを末尾へ追加する。失敗時は変更しない。
/// @param[out] reason 失敗の理由を格納する。成功時は変更しない。
bool CollectMatchedPair(const SymbolSource& source, std::vector<StoredFile>& files, std::string& reason)
{
    const auto imageName = source.image.filename();
    const std::string shownImage = util::path_util::ToUtf8(imageName);

    SYMSRV_INDEX_INFOW image{};
    if (!ReadSignature(source.image, image)) {
        reason = "Cannot read the build signature of " + shownImage;
        return false;
    }

    // 実行ファイルに残るのはビルドした PC の絶対パスなので、名前だけを使って探す。
    const auto pdbName = std::filesystem::path(image.pdbfile).filename();
    if (pdbName.empty()) {
        reason = shownImage + " was built without a PDB. Republish the SDK and rebuild the game.";
        return false;
    }

    const auto pdbPath = source.pdbDirectory / pdbName;
    SYMSRV_INDEX_INFOW pdb{};
    if (!ReadSignature(pdbPath, pdb)) {
        reason = "PDB for " + shownImage + " was not found: " + util::path_util::ToUtf8(pdbPath);
        return false;
    }

    const std::wstring pdbFolder = PdbFolderName(image);
    if (PdbFolderName(pdb) != pdbFolder) {
        reason = "PDB for " + shownImage + " is from another build: " + util::path_util::ToUtf8(pdbPath);
        return false;
    }

    // デバッガーは <名前>/<署名>/<名前> の順にたどる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/debug/using-symstore Using SymStore (Symbol Storage Format)
    files.push_back({ source.image, imageName / ImageFolderName(image) / imageName });
    files.push_back({ pdbPath, pdbName / pdbFolder / pdbName });
    return true;
}

/// @brief 途中で止まっても壊れたファイルが正しい名前で残らないよう、別名で書いてから改名する。
bool StoreFile(const std::filesystem::path& source, const std::filesystem::path& destination)
{
    // 署名が同じなら中身も同じなので、変わっていない部品は書き直さない。
    if (util::file_io::Exists(destination)) {
        return true;
    }

    auto partial = destination;
    partial += L".partial";
    return util::dir_util::EnsureParentDirectory(destination)
        && util::file_io::CopyFile(source, partial)
        && util::file_io::Rename(partial, destination);
}

} // namespace

bool ArchivePackageSymbols(const std::vector<SymbolSource>& sources,
                           const std::filesystem::path& store, std::string& reason)
{
    // 取り違えを見つけたときに半端な組を残さないよう、書く前に全件を照合する。
    std::vector<StoredFile> files;
    files.reserve(sources.size() * 2);
    for (const SymbolSource& source : sources) {
        if (!CollectMatchedPair(source, files, reason)) {
            return false;
        }
    }

    for (const StoredFile& file : files) {
        if (!StoreFile(file.source, store / file.relative)) {
            reason = "Failed to store symbols: " + util::path_util::ToUtf8(store / file.relative);
            return false;
        }
    }
    return true;
}

} // namespace fbzz::editor
