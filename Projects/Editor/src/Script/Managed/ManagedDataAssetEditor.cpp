/// @file    ManagedDataAssetEditor.cpp
/// @brief   .fzdata の編集候補を確認して保存し、元のバイト列から Undo する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include <Editor/Script/Managed/ManagedDataAssetEditor.hpp>
#include <Editor/Script/Managed/ManagedSettingsCodec.hpp>
#include <Editor/Script/Managed/ManagedPrimitiveWidgets.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Inspector/ImGuiReflector.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/AtomicFileReplace.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <imgui.h>
#include <toml++/toml.hpp>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <bit>
#include <algorithm>
#include <limits>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace fbzz::editor {
namespace {
using Runtime = scene::ManagedScriptRuntime;
using Operation = scene::ManagedBridgeOp;
std::string Text(const OpData& data, std::string_view key)
{
    const auto* value = data.Find(key);
    return value && value->IsString() ? value->AsString() : std::string{};
}
bool Fail(std::string& reason, std::string message)
{
    reason = std::move(message);
    return false;
}
bool Editable(const EditorContext& context)
{
    return !context.projectRoot.empty() && (!context.playMode || context.playMode->IsInEditor());
}
/// @brief ファイルを全バイト読む。
/// @param[in] path 読むファイルのパス。
/// @param[out] bytes 読んだバイト列。
/// @return 読めたら true。
/// @note 原本と履歴は改行・制御文字も含めて同じバイト列で競合判定する。
bool ReadFileBytes(const std::filesystem::path& path, std::string& bytes)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    std::ostringstream output;
    output << file.rdbuf();
    if (file.bad() || !output) {
        return false;
    }
    bytes = output.str();
    return true;
}
std::string DiskGuid(const std::string& path)
{
    std::string bytes;
    if (!util::file_io::ReadText(asset::MetaSidecarPath(path), bytes)) {
        return {};
    }
    auto parsed = toml::parse(bytes);
    return parsed ? parsed.table()["meta"]["guid"].value_or(std::string{}) : std::string{};
}
/// @brief 失敗した段階と Win32 エラーを「step (Win32 error N)」の形に整える。
std::string StepFailure(const char* step, DWORD error)
{
    return std::string(step) + " (Win32 error " + std::to_string(error) + ")";
}
/// @brief 新規ファイルを書く。
/// @param[in] path 書き込み先のパス。
/// @param[in] bytes 書き込む内容。
/// @param[out] failure 失敗した段階と Win32 エラー。成功時は空。
/// @return 書けたら true。
/// @note 同じディレクトリに準備してから、作成先が空いているときだけ改名する。準備中に他の編集が作ったファイルを保護する。
/// @note 改名は、書いた直後の大きなファイルをウイルス対策やインデクサーが開いている間だけ共有違反で失敗する。MoveFileNoReplace が有限回だけ再試行する。
bool WriteNewFile(const std::string& path, const std::string& bytes, std::string& failure)
{
    failure.clear();
    const auto target = util::path_util::FromUtf8(path);
    if (!util::dir_util::EnsureParentDirectory(target)) {
        failure = StepFailure("create-directory", GetLastError());
        return false;
    }
    const auto temporary = target.parent_path() / (".fbzz-asset-" + util::GenerateUUID() + ".tmp");
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        failure = StepFailure("create-temp", GetLastError());
        return false;
    }
    DWORD writeError = 0;
    const char* writeStep = "";
    size_t offset = 0;
    while (offset < bytes.size()) {
        const DWORD count = static_cast<DWORD>(std::min<size_t>(1024U * 1024U, bytes.size() - offset));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + offset, count, &written, nullptr) || written != count) {
            writeError = GetLastError();
            writeStep = "write";
            break;
        }
        offset += written;
    }
    if (writeStep[0] == '\0' && !FlushFileBuffers(file)) {
        writeError = GetLastError();
        writeStep = "flush";
    }
    CloseHandle(file);
    std::error_code error;
    if (writeStep[0] == '\0') {
        const std::error_code moved = util::MoveFileNoReplace(temporary, target);
        if (!moved) {
            return true;
        }
        failure = StepFailure("rename", static_cast<DWORD>(moved.value()));
    } else {
        failure = StepFailure(writeStep, writeError);
    }
    std::filesystem::remove(temporary, error);
    return false;
}
/// @brief 履歴の退避ファイルを、改名を挟まずに最終パスへ直接書く。
/// @param[in] path 書き込み先。呼び出し側が一意な名前で決め、他のプロセスが同じ名前を使わないこと。
/// @param[in] bytes 書き込む内容。
/// @param[out] lastError 失敗したときの Win32 エラーコード。成功時は 0。
/// @return 最後まで書けたら true。失敗時は書きかけのファイルを削除する。
/// @note 退避ファイルはこのプロセスだけが読む。作成先を横取りされる心配がないので WriteNewFile の「準備してから改名」は要らない。
/// 改名は、直前に書いた大きなファイルをウイルス対策やインデクサーが開いている間だけ失敗することがあり、全件実行のような高負荷時の不安定さの原因になる。
/// 永続化が目的ではないので FlushFileBuffers もしない。読み戻しは同じ OS のキャッシュ越しに行う。
bool WriteSpillFile(const std::string& path, const std::string& bytes, DWORD& lastError)
{
    lastError = 0;
    const auto target = util::path_util::FromUtf8(path);
    HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        lastError = GetLastError();
        return false;
    }
    bool complete = true;
    size_t offset = 0;
    while (offset < bytes.size()) {
        const DWORD count = static_cast<DWORD>(std::min<size_t>(1024U * 1024U, bytes.size() - offset));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + offset, count, &written, nullptr) || written != count) {
            lastError = GetLastError();
            complete = false;
            break;
        }
        offset += written;
    }
    CloseHandle(file);
    if (complete) {
        return true;
    }
    std::error_code error;
    std::filesystem::remove(target, error);
    return false;
}
bool ResolvePath(const EditorContext& context, const std::string& input, std::string& path, std::string& reason)
{
    if (input.empty() || input.find('\0') != std::string::npos || context.projectRoot.empty()) {
        return Fail(reason, "DataAsset requires a project Assets path.");
    }
    const std::string resolved = input.starts_with("guid:") ? asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(input)) : input;
    if (resolved.empty()) {
        return Fail(reason, "DataAsset GUID is missing.");
    }
    std::error_code error;
    const auto root = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(util::path_util::FromUtf8(context.projectRoot)), error);
    if (error) {
        return Fail(reason, "Assets root cannot be resolved.");
    }
    auto candidate = util::path_util::FromUtf8(resolved);
    if (!candidate.is_absolute()) {
        candidate = util::path_util::FromUtf8(context.projectRoot) / candidate;
    }
    candidate = std::filesystem::weakly_canonical(candidate, error);
    path = util::path_util::ToUtf8(candidate);
    if (error || candidate.extension() != ".fzdata" || !util::path_util::IsChildPathText(path, util::path_util::ToUtf8(root))) {
        return Fail(reason, "DataAsset target must remain inside project Assets and have .fzdata extension.");
    }
    return true;
}
/// @note 1 MiB を超える履歴は一時ファイルに置く。Undo が持つのは保存時のバイト列だけなので、C# の再読み込み後も比較できる。
class AssetHistorySnapshot {
    std::string m_memoryBytes; ///< 1 MiB 以下の履歴は元の改行までバイト単位で保持する。
    std::filesystem::path m_spillPath; ///< 大きい履歴の退避先。この個体が破棄時に削除する。
    DWORD m_lastError = 0; ///< 直近の Capture が退避ファイルの作成に失敗した原因 (Win32 エラーコード)。成功時は 0。
public:
    AssetHistorySnapshot() = default;
    AssetHistorySnapshot(const AssetHistorySnapshot&) = delete;
    AssetHistorySnapshot& operator=(const AssetHistorySnapshot&) = delete; ///< コピー代入の禁止。
    /// @brief 退避ファイルがあれば削除する。
    ~AssetHistorySnapshot()
    {
        if (m_spillPath.empty()) {
            return;
        }
        std::error_code error;
        std::filesystem::remove(m_spillPath, error);
    }
    /// @brief 履歴としてバイト列を採取する。1 MiB 以下はメモリに、それを超えるものは一時ファイルへ退避する。
    /// @param[in] bytes 採取する内容。
    /// @return 採取できたら true。失敗の原因は LastError で取れる。
    /// @pre 編集候補の準備時に、変更前と変更後をそれぞれ別の履歴へ一度だけ採取する。
    bool Capture(const std::string& bytes)
    {
        if (bytes.size() <= 1024U * 1024U) {
            m_memoryBytes = bytes;
            return true;
        }

        std::error_code error;
        const auto candidate = std::filesystem::temp_directory_path(error) / ("fbzz-asset-history-" + util::GenerateUUID() + ".tmp");
        if (error) {
            m_lastError = static_cast<DWORD>(error.value());
            return false;
        }
        if (!WriteSpillFile(util::path_util::ToUtf8(candidate), bytes, m_lastError)) {
            return false;
        }
        m_spillPath = candidate;
        return true;
    }

    /// @return 直近の Capture が失敗した原因の Win32 エラーコード。診断メッセージに載せる。
    DWORD LastError() const { return m_lastError; }

    bool Read(std::string& bytes) const
    {
        if (m_spillPath.empty()) {
            bytes = m_memoryBytes;
            return true;
        }
        return ReadFileBytes(m_spillPath, bytes);
    }

    /// @brief ディスク上のファイルが、採取した内容と同じバイト列か調べる。
    /// @param[in] path 比べるファイルのパス。
    /// @return 同じなら true。
    /// @note 大きい履歴をすべてメモリに戻さず、ディスク上の現在の内容と同じ長さ・同じバイト列かを調べる。
    bool Matches(const std::string& path) const
    {
        std::ifstream current(util::path_util::FromUtf8(path), std::ios::binary);
        if (!current) {
            return false;
        }
        std::ifstream saved;
        if (!m_spillPath.empty()) {
            saved.open(m_spillPath, std::ios::binary);
            if (!saved) {
                return false;
            }
        }

        std::array<char, 65536> actual{}, expected{};
        size_t position = 0;
        for (;;) {
            current.read(actual.data(), actual.size());
            const size_t count = static_cast<size_t>(current.gcount());
            if (!m_spillPath.empty()) {
                saved.read(expected.data(), expected.size());
                if (saved.gcount() != static_cast<std::streamsize>(count)
                    || !std::equal(actual.begin(), actual.begin() + count, expected.begin())) {
                    return false;
                }
            } else if (position > m_memoryBytes.size() || count > m_memoryBytes.size() - position
                       || m_memoryBytes.compare(position, count, actual.data(), count) != 0) {
                return false;
            }

            position += count;
            if (count < actual.size()) {
                return m_spillPath.empty() ? position == m_memoryBytes.size() : saved.peek() == std::char_traits<char>::eof();
            }
        }
    }
};
struct ManagedAssetDocument {
    uint64_t m_generation = 0; ///< 文書を開いた C# の世代。再読み込み前後の同じ番号を区別する。
    uint64_t m_documentId = 0; ///< 開いている文書の番号。0 は未取得またはクローズ済み。
    ManagedAssetDocument() = default;
    ManagedAssetDocument(const ManagedAssetDocument&) = delete;
    ManagedAssetDocument& operator=(const ManagedAssetDocument&) = delete; ///< コピー代入の禁止。

    /// @brief 開いている C# 側の文書を閉じる。
    /// @note 世代と ID の組が C# 側で開いた文書を指す。履歴へ渡す前に閉じた文書は破棄時に再度閉じない。
    void Close()
    {
        if (m_documentId && Runtime::Instance().IsLoaded()) {
            scene::ManagedBridgeRequest request;
            request.op = Operation::CLOSE_DATA_ASSET_DOCUMENT;
            request.generation = m_generation;
            request.instanceId = m_documentId;
            scene::ManagedBridgeReply reply;
            (void)Runtime::Instance().Dispatch(request, reply);
        }
        m_documentId = 0;
    }
    ~ManagedAssetDocument() { Close(); }
};
bool Call(Operation operation, const ManagedAssetDocument& document, uint32_t flags, std::string_view input, std::string& output,
          scene::ManagedBridgeReply& reply, uint64_t offset = 0, uint32_t count = 0)
{
    scene::ManagedBridgeRequest request;
    request.op = operation;
    request.generation = document.m_generation;
    request.instanceId = document.m_documentId;
    request.flags = flags;
    request.input = input.data();
    request.inputBytes = static_cast<uint32_t>(input.size());
    request.index = count;
    request.reserved0 = static_cast<uint32_t>(offset);
    request.reserved1 = static_cast<uint32_t>(offset >> 32);
    return Runtime::Instance().Dispatch(request, reply, &output);
}
bool Transfer(Operation operation, const ManagedAssetDocument& document, const std::string& bytes, OpData& summary, std::string& reason)
{
    scene::ManagedBridgeReply reply;
    std::string output;
    if (operation == Operation::PREPARE_DATA_ASSET_DOCUMENT && !Call(operation, document, 0, {}, output, reply)) {
        return Fail(reason, Runtime::Instance().LastDiagnostic());
    }
    for (size_t offset = 0; offset < bytes.size(); offset += 65536)
        if (!Call(operation, document, 1, std::string_view(bytes).substr(offset, std::min<size_t>(65536, bytes.size() - offset)), output, reply, offset)) {
            return Fail(reason, Runtime::Instance().LastDiagnostic());
        }
    if (!Call(operation, document, 2, {}, output, reply) || !ReadManagedSettingsJson(output, summary)) {
        return Fail(reason, Runtime::Instance().LastDiagnostic());
    }
    return true;
}
bool TypeSchema(const std::string& key, OpData& schema)
{
    for (uint32_t index = 0;; ++index) {
        scene::ManagedBridgeRequest request;
        request.op = Operation::GET_DATA_ASSET_SCHEMA;
        request.generation = Runtime::Instance().GetAppliedGeneration();
        request.index = index;
        scene::ManagedBridgeReply reply;
        std::string type;
        if (!Runtime::Instance().Dispatch(request, reply, &type)) {
            return false;
        }
        if (type != key) {
            continue;
        }
        request.flags = 1;
        std::string json;
        return Runtime::Instance().Dispatch(request, reply, &json) && ReadManagedSettingsJson(json, schema);
    }
}
bool Open(ManagedAssetDocument& document, const std::string& type, const std::string& guid, bool create, const std::string& source, OpData& summary, std::string& reason)
{
    document.m_generation = Runtime::Instance().GetAppliedGeneration();
    if (!document.m_generation) {
        return Fail(reason, "Build/apply the C# project before editing its DataAssets.");
    }
    OpData input = OpData::MakeObject();
    input.Set("type", type);
    input.Set("guid", guid);
    input.Set("create", create);
    std::string output, packet;
    scene::ManagedBridgeReply reply;
    if (!WriteOpDataJson(input, packet)) {
        return Fail(reason, "DataAsset open arguments cannot be represented as finite UTF8 JSON.");
    }
    if (!Call(Operation::OPEN_DATA_ASSET_DOCUMENT, document, 0, packet, output, reply)) {
        return Fail(reason, Runtime::Instance().LastDiagnostic());
    }
    document.m_documentId = std::bit_cast<uint64_t>(reply.integer);
    if (!create) {
        return Transfer(Operation::OPEN_DATA_ASSET_DOCUMENT, document, source, summary, reason);
    }
    if (!Call(Operation::READ_DATA_ASSET_PAGE, document, 0, "{\"path\":\"\",\"count\":0}", output, reply) || !ReadManagedSettingsJson(output, summary)) {
        return Fail(reason, Runtime::Instance().LastDiagnostic());
    }
    return true;
}
bool SourceJson(const std::string& bytes, std::string& type, std::string& json)
{
    auto parsed = toml::parse(bytes);
    if (!parsed) {
        return false;
    }
    type = parsed.table()["type"].value_or(std::string{});
    if (!type.starts_with("cs:" ) && !type.starts_with("cs-internal:")) {
        return false;
    }
    if (parsed.table()["formatVersion"].value_or(0) != 2) {
        return false;
    }
    const auto value = parsed.table()["json"].value<std::string>();
    if (!value) {
        return false;
    }
    json = *value;
    return true;
}
struct DataAssetEditPlan {
    std::string m_previewToken = util::GenerateUUID(); ///< プレビューを後続の確認・保存操作から指定する ID。
    std::string m_projectRoot; ///< 準備したプロジェクトのルート。他のプロジェクトではこの履歴を適用しない。
    std::string m_assetPath; ///< 保存と競合照合に使う正規化済みのファイルパス。
    std::string m_assetGuid; ///< プレビュー時に確定したアセットの識別子。
    std::string m_scriptType; ///< 保存内容の読み書きに使う C# の型キー。
    std::string m_metaBytes; ///< 作成時に書く、または既存の .meta と照合する内容。
    bool m_isCreation = false; ///< 新規作成の Undo では本体と .meta の両方を退避する。
    bool m_isApplied = false; ///< ディスクへの適用に成功してから立て、Undo 成功時に戻す。
    ManagedAssetDocument m_document; ///< 確認から保存確定まで開いておく C# 側の編集文書。
    AssetHistorySnapshot m_beforeEdit; ///< 既存ファイルを編集した場合に Undo で戻すバイト列。
    AssetHistorySnapshot m_afterEdit; ///< 適用・Redo に使い、Undo 前の外部編集の検出にも使うバイト列。
    OpData m_summary; ///< プレビューで利用者に返す変更内容。
    std::filesystem::path m_dataRecoveryPath; ///< 新規アセットの Undo で本体を退避したパス。
    std::filesystem::path m_metaRecoveryPath; ///< 対応する .meta の退避先。本体の退避に失敗した場合はここから戻す。
    bool m_needsManualRecovery = false; ///< 自動で元に戻せなかった退避ファイルを履歴破棄時の削除から保護する。
    /// @brief 手動の復旧が必要でなければ、本体と .meta の退避ファイルを削除する。
    ~DataAssetEditPlan()
    {
        // 元の名前に戻せなかった退避ファイルは、利用者が修復に使えるよう履歴の破棄後も残す。
        if (m_needsManualRecovery) {
            return;
        }
        std::error_code error;
        if (!m_dataRecoveryPath.empty()) {
            std::filesystem::remove(m_dataRecoveryPath, error);
        }
        if (!m_metaRecoveryPath.empty()) {
            std::filesystem::remove(m_metaRecoveryPath, error);
        }
    }
};
struct PendingAssetEdits {
    std::unordered_map<std::string, std::shared_ptr<DataAssetEditPlan>> m_byToken; ///< 確定または破棄までトークンから編集候補を引く。確定後は Undo 履歴が同じ候補を保持する。
};
std::shared_ptr<DataAssetEditPlan> Preview(EditorContext& context, const OpArgs& args, bool create, std::string& reason)
{
    if (!Editable(context)) {
        Fail(reason, "DataAsset file editing requires Edit mode.");
        return {};
    }
    auto plan = std::make_shared<DataAssetEditPlan>();
    plan->m_projectRoot = context.projectRoot;
    plan->m_isCreation = create;
    if (!ResolvePath(context, args.GetString("path"), plan->m_assetPath, reason)) {
        return {};
    }
    std::string bytes, source;
    if (create) {
        if (util::file_io::Exists(plan->m_assetPath) || util::file_io::Exists(asset::MetaSidecarPath(plan->m_assetPath))) {
            Fail(reason, "DataAsset file/meta already exists; create cannot replace it.");
            return {};
        }
        plan->m_assetGuid = asset::AssetDatabase::GenerateGuid();
        plan->m_scriptType = args.GetString("type");
        toml::table meta;
        meta.insert("meta", toml::table{{"guid", plan->m_assetGuid}});
        std::ostringstream serialized;
        serialized << meta;
        plan->m_metaBytes = serialized.str();
    } else {
        if (!ReadFileBytes(util::path_util::FromUtf8(plan->m_assetPath), bytes) || !SourceJson(bytes, plan->m_scriptType, source)) {
            Fail(reason, "Managed .fzdata format is invalid or unavailable.");
            return {};
        }
        plan->m_assetGuid = DiskGuid(plan->m_assetPath);
        if (plan->m_assetGuid.empty() || !util::file_io::ReadText(asset::MetaSidecarPath(plan->m_assetPath), plan->m_metaBytes) || !plan->m_beforeEdit.Capture(bytes)) {
            Fail(reason, "DataAsset requires intact stable meta identity and owned history storage.");
            return {};
        }
    }
    if (args.Has("expectedAssetGuid") && args.GetString("expectedAssetGuid") != plan->m_assetGuid) {
        Fail(reason, "ASSET_IDENTITY_CHANGED: meta GUID changed; reopen the selected asset before editing.");
        return {};
    }
    if (args.Has("expectedType") && args.GetString("expectedType") != plan->m_scriptType) {
        Fail(reason, "ASSET_TYPE_CHANGED: reopen the selected asset with its current type.");
        return {};
    }
    if (args.Has("expectedGeneration") && args.GetString("expectedGeneration") != std::to_string(Runtime::Instance().GetAppliedGeneration())) {
        Fail(reason, "ASSET_SCHEMA_CHANGED: C# reloaded; reopen the selected asset.");
        return {};
    }
    OpData schema;
    if (!TypeSchema(plan->m_scriptType, schema)) {
        Fail(reason, "DataAsset type is unavailable in the current C# schema; apply code or migrate the stored type.");
        return {};
    }
    OpData opened;
    if (!Open(plan->m_document, plan->m_scriptType, plan->m_assetGuid, create, source, opened, reason)) {
        return {};
    }
    if (args.Has("expectedRevision") && args.GetString("expectedRevision") != Text(opened, "revision")) {
        Fail(reason, "SETTINGS_CONFLICT: DataAsset changed since its displayed values; refresh before saving.");
        return {};
    }
    const OpData* fields = args.GetData("fields"), *patches = args.GetData("patches");
    if ((fields && !fields->IsObject()) || (patches && !patches->IsArray())) {
        Fail(reason, "DataAsset fields/patches require object/array values.");
        return {};
    }
    OpData request = OpData::MakeObject();
    request.Set("expectedRevision", Text(opened, "revision"));
    request.Set("fields", fields ? *fields : OpData::MakeObject());
    if (patches) {
        request.Set("patches", *patches);
    }
    std::string packet;
    if (!WriteOpDataJson(request, packet)) {
        Fail(reason, "DataAsset candidate arguments contain unsupported or nonfinite JSON values.");
        return {};
    }
    if (!Transfer(Operation::PREPARE_DATA_ASSET_DOCUMENT, plan->m_document, packet, plan->m_summary, reason)) {
        return {};
    }
    std::string prepared, output;
    scene::ManagedBridgeReply reply;
    for (uint64_t offset = 0;;) {
        if (!Call(Operation::READ_PREPARED_DATA_ASSET, plan->m_document, 0, {}, output, reply, offset, 65536)) {
            Fail(reason, Runtime::Instance().LastDiagnostic());
            return {};
        }
        if (reply.integer != static_cast<int64_t>(offset + output.size()) || (output.empty() && reply.flags == 0)) {
            Fail(reason, "Prepared DataAsset continuation is invalid.");
            return {};
        }
        prepared.append(output);
        offset += output.size();
        if (reply.flags == 1) {
            break;
        }
    }
    toml::table asset;
    asset.insert("formatVersion", 2);
    asset.insert("type", plan->m_scriptType);
    asset.insert("json", prepared);
    std::ostringstream file;
    file << asset;
    if (!plan->m_afterEdit.Capture(file.str())) {
        Fail(reason, "DataAsset candidate history storage is unavailable (Win32 error " + std::to_string(plan->m_afterEdit.LastError()) + ").");
        return {};
    }
    return plan;
}
bool MatchMeta(const DataAssetEditPlan& plan)
{
    std::string current;
    return util::file_io::ReadText(asset::MetaSidecarPath(plan.m_assetPath), current) && current == plan.m_metaBytes;
}
bool Publish(EditorContext& context, DataAssetEditPlan& plan, bool undo, std::string& reason)
{
    if (!Editable(context) || context.projectRoot != plan.m_projectRoot) {
        return Fail(reason, "DataAsset command belongs to another project or requires Edit mode.");
    }
    std::string canonical;
    if (!ResolvePath(context, plan.m_assetPath, canonical, reason) || canonical != plan.m_assetPath) {
        return Fail(reason, "DataAsset path ownership changed.");
    }
    if (undo) {
        if (!plan.m_isApplied || !MatchMeta(plan) || !plan.m_afterEdit.Matches(plan.m_assetPath)) {
            return Fail(reason, "DataAsset file/meta changed after save; Undo left the file and cursor unchanged.");
        }
        for (auto* previous : {&plan.m_dataRecoveryPath, &plan.m_metaRecoveryPath}) {
            if (previous->empty()) {
                continue;
            }
            std::error_code error;
            std::filesystem::remove(*previous, error);
            if (error) {
                return Fail(reason, "Previous owned DataAsset recovery storage is locked; original files are unchanged.");
            }
            previous->clear();
        }
        if (plan.m_isCreation) {
            const auto original = util::path_util::FromUtf8(plan.m_assetPath);
            const auto meta = util::path_util::FromUtf8(asset::MetaSidecarPath(plan.m_assetPath));
            const auto nonce = util::GenerateUUID();
            plan.m_metaRecoveryPath = original.parent_path() / (".fbzz-asset-undo-meta-" + nonce + ".tmp");
            plan.m_dataRecoveryPath = original.parent_path() / (".fbzz-asset-undo-data-" + nonce + ".tmp");
            // .meta を先に退避すれば、そのロックで本体だけを消すことがない。本体を移せなければ同じ .meta を元の名前に戻す。
            if (!MoveFileExW(meta.c_str(), plan.m_metaRecoveryPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
                plan.m_metaRecoveryPath.clear();
                plan.m_dataRecoveryPath.clear();
                return Fail(reason, "Created DataAsset meta is locked; original files and Undo cursor are unchanged.");
            }
            if (!MoveFileExW(original.c_str(), plan.m_dataRecoveryPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
                plan.m_dataRecoveryPath.clear();
                if (!MoveFileExW(plan.m_metaRecoveryPath.c_str(), meta.c_str(), MOVEFILE_WRITE_THROUGH)) {
                    plan.m_needsManualRecovery = true;
                    return Fail(reason, "DataAsset Undo requires meta repair from owned recovery file: " + util::path_util::ToUtf8(plan.m_metaRecoveryPath));
                }
                plan.m_metaRecoveryPath.clear();
                return Fail(reason, "Created DataAsset data is locked; meta rename was rolled back and Undo cursor is unchanged.");
            }
            asset::AssetDatabase::OnAssetRemoved(plan.m_assetPath);
        } else {
            std::string before;
            if (!plan.m_beforeEdit.Read(before) || !util::file_io::WriteTextAtomic(plan.m_assetPath, before)) {
                return Fail(reason, "DataAsset Undo atomic write failed; old file remains.");
            }
        }
        plan.m_isApplied = false;
    } else {
        if (plan.m_isApplied) {
            return Fail(reason, "DataAsset candidate already applied.");
        }
        if (plan.m_isCreation) {
            if (util::file_io::Exists(plan.m_assetPath) || util::file_io::Exists(asset::MetaSidecarPath(plan.m_assetPath))) {
                return Fail(reason, "DataAsset create file/meta conflict.");
            }
            std::string writeFailure;
            if (!WriteNewFile(asset::MetaSidecarPath(plan.m_assetPath), plan.m_metaBytes, writeFailure)) {
                return Fail(reason, "DataAsset owned meta write failed or conflicted: " + writeFailure + ".");
            }
        } else if (!MatchMeta(plan) || !plan.m_beforeEdit.Matches(plan.m_assetPath)) {
            return Fail(reason, "DataAsset file/meta conflict; refresh before saving.");
        }
        std::string after;
        if (!plan.m_afterEdit.Read(after)) {
            if (plan.m_isCreation && MatchMeta(plan)) {
                std::error_code error;
                std::filesystem::remove(util::path_util::FromUtf8(asset::MetaSidecarPath(plan.m_assetPath)), error);
            }
            return Fail(reason, "DataAsset candidate history could not be read back for saving (read-history); no successful save was exposed.");
        }
        std::string dataFailure;
        bool dataWritten = false;
        if (plan.m_isCreation) {
            dataWritten = WriteNewFile(plan.m_assetPath, after, dataFailure);
        } else {
            std::error_code atomicError;
            dataWritten = util::file_io::WriteBinaryAtomic(util::path_util::FromUtf8(plan.m_assetPath), after.data(), after.size(), atomicError, dataFailure);
            if (!dataWritten) {
                dataFailure += " (Win32 error " + std::to_string(atomicError.value()) + ")";
            }
        }
        if (!dataWritten) {
            if (plan.m_isCreation && MatchMeta(plan)) {
                std::error_code error;
                std::filesystem::remove(util::path_util::FromUtf8(asset::MetaSidecarPath(plan.m_assetPath)), error);
            }
            return Fail(reason, "DataAsset atomic data write failed; no successful save was exposed: " + dataFailure + ".");
        }
        (void)asset::AssetDatabase::GuidFromPath(plan.m_assetPath);
        plan.m_isApplied = true;
        // 保存自体は完了している。退避ファイルの削除に失敗したら名前を残し、次の Undo または履歴破棄時に再試行する。
        for (auto* previous : {&plan.m_dataRecoveryPath, &plan.m_metaRecoveryPath}) {
            if (previous->empty()) {
                continue;
            }
            std::error_code error;
            std::filesystem::remove(*previous, error);
            if (!error) {
                previous->clear();
            }
        }
    }
    context.requests.Post(request::RefreshAssetBrowser{});
    return true;
}
OpData Describe(const DataAssetEditPlan& plan)
{
    OpData result = plan.m_summary;
    result.Set("plan", plan.m_previewToken);
    result.Set("path", plan.m_assetPath);
    result.Set("assetGuid", plan.m_assetGuid);
    result.Set("type", plan.m_scriptType);
    result.Set("applied", plan.m_isApplied);
    return result;
}
OpParam Parameter(std::string name, OpParamType type, bool required)
{
    OpParam parameter;
    parameter.name = std::move(name);
    parameter.type = type;
    parameter.required = required;
    return parameter;
}
} // namespace

void RegisterManagedDataAssetOperators(OperatorRegistry& registry)
{
    auto state = std::make_shared<PendingAssetEdits>();
    EditorOperator catalog;
    catalog.id = "asset.data.catalog";
    catalog.label = "Managed DataAsset Types";
    catalog.category = "DataAsset";
    catalog.kind = OpKind::Query;
    catalog.params = {Parameter("start", OpParamType::Int, false), Parameter("count", OpParamType::Int, false)};
    catalog.exec = [](OpContext&, const OpArgs& args) {
        const int start = args.GetInt("start", 0), count = args.GetInt("count", 32);
        if (start < 0 || count < 0 || count > 64 || start > std::numeric_limits<int>::max() - count) {
            return OpResult::Err("BAD_RANGE", "Type catalog packet requires checked nonnegative bounds and at most64types.");
        }
        OpData result = OpData::MakeObject(), types = OpData::MakeArray();
        uint32_t total = 0;
        if (count == 0) {
            scene::ManagedBridgeRequest request;
            request.op = Operation::GET_DATA_ASSET_SCHEMA;
            request.generation = Runtime::Instance().GetAppliedGeneration();
            scene::ManagedBridgeReply reply;
            std::string ignored;
            if (!Runtime::Instance().Dispatch(request, reply, &ignored) && reply.status != scene::ManagedBridgeStatus::NOT_FOUND) {
                return OpResult::Err("ASSET_SCHEMA_UNAVAILABLE", Runtime::Instance().LastDiagnostic());
            }
            total = reply.index;
        }
        for (int index = start; index < start + count; ++index) {
            scene::ManagedBridgeRequest request;
            request.op = Operation::GET_DATA_ASSET_SCHEMA;
            request.generation = Runtime::Instance().GetAppliedGeneration();
            request.index = static_cast<uint32_t>(index);
            scene::ManagedBridgeReply reply;
            std::string key;
            if (!Runtime::Instance().Dispatch(request, reply, &key)) {
                if (reply.status == scene::ManagedBridgeStatus::NOT_FOUND) {
                    total = reply.index;
                    break;
                }
                return OpResult::Err("ASSET_SCHEMA_UNAVAILABLE", Runtime::Instance().LastDiagnostic());
            }
            total = reply.index;
            request.flags = 2;
            std::string name;
            if (!Runtime::Instance().Dispatch(request, reply, &name) || reply.index != total) {
                return OpResult::Err("ASSET_SCHEMA_UNAVAILABLE", "Current DataAsset catalog changed during its bounded page read.");
            }
            OpData row = OpData::MakeObject();
            row.Set("type", key);
            row.Set("displayName", name);
            row.Set("schemaQuery", "asset.data.schema");
            types.Push(std::move(row));
        }
        const size_t returned = types.AsArray().size();
        result.Set("types", std::move(types));
        result.Set("total", static_cast<int64_t>(total));
        result.Set("start", start);
        result.Set("returned", static_cast<int64_t>(returned));
        result.Set("nextStart", start + returned < total ? OpData(static_cast<int64_t>(start + returned)) : OpData{});
        return OpResult::Data(std::move(result));
    };
    registry.Register(std::move(catalog));
    EditorOperator schema;
    schema.id = "asset.data.schema";
    schema.label = "Managed DataAsset Schema";
    schema.category = "DataAsset";
    schema.kind = OpKind::Query;
    schema.params = {Parameter("type", OpParamType::String, true)};
    schema.exec = [](OpContext&, const OpArgs& args) { OpData result; return TypeSchema(args.GetString("type"), result) ? OpResult::Data(std::move(result)) : OpResult::Err("ASSET_SCHEMA_UNAVAILABLE", "Apply C# code and request a current persistent DataAsset type."); };
    registry.Register(std::move(schema));
    EditorOperator inspect;
    inspect.id = "asset.data.inspect";
    inspect.label = "Inspect Managed DataAsset Page";
    inspect.category = "DataAsset";
    inspect.kind = OpKind::Query;
    inspect.params = {Parameter("path", OpParamType::String, true), Parameter("page", OpParamType::Data, false)};
    inspect.exec = [](OpContext& context, const OpArgs& args) {
        std::string path, reason, bytes, type, json;
        if (!ResolvePath(context.ctx, args.GetString("path"), path, reason)) {
            return OpResult::Err("BAD_ASSET_PATH", reason);
        }
        if (!util::file_io::ReadText(path, bytes) || !SourceJson(bytes, type, json)) {
            return OpResult::Err("BAD_ASSET_FORMAT", "Managed .fzdata requires its portable format2 value document.");
        }
        const auto guid = DiskGuid(path);
        if (guid.empty()) {
            return OpResult::Err("MISSING_ASSET_META", "Import the asset to establish its stable meta GUID.");
        }
        ManagedAssetDocument document;
        OpData summary;
        if (!Open(document, type, guid, false, json, summary, reason)) {
            return OpResult::Err("ASSET_DOCUMENT_FAILED", reason);
        }
        const auto* page = args.GetData("page");
        std::string output;
        scene::ManagedBridgeReply reply;
        OpData result;
        std::string packet = "{\"path\":\"\"}";
        if (page && !WriteOpDataJson(*page, packet)) {
            return OpResult::Err("ASSET_PAGE_INPUT", "Page arguments contain unsupported or nonfinite JSON values.");
        }
        if (!Call(Operation::READ_DATA_ASSET_PAGE, document, 0, packet, output, reply) || !ReadManagedSettingsJson(output, result)) {
            return OpResult::Err("ASSET_PAGE_FAILED", Runtime::Instance().LastDiagnostic());
        }
        result.Set("type", type);
        result.Set("pathOnDisk", path);
        return OpResult::Data(std::move(result));
    };
    registry.Register(std::move(inspect));
    const auto preview = [&](const char* id, bool create) {
        EditorOperator operation;
        operation.id = id;
        operation.label = create ? "Create Managed DataAsset Preview" : "Edit Managed DataAsset Preview";
        operation.category = "DataAsset";
        operation.kind = OpKind::Action;
        operation.params = {Parameter("path", OpParamType::String, true), Parameter("type", OpParamType::String, create), Parameter("fields", OpParamType::Data, false), Parameter("patches", OpParamType::Data, false), Parameter("expectedRevision", OpParamType::String, false), Parameter("expectedAssetGuid", OpParamType::String, false), Parameter("expectedType", OpParamType::String, false), Parameter("expectedGeneration", OpParamType::String, false)};
        operation.exec = [state, create](OpContext& context, const OpArgs& args) {
            if (state->m_byToken.size() >= 32) {
                return OpResult::Err("ASSET_PLAN_LIMIT", "Discard unused DataAsset previews.");
            }
            std::string reason;
            auto plan = Preview(context.ctx, args, create, reason);
            if (!plan) {
                return OpResult::Err("ASSET_PREPARE_FAILED", reason);
            }
            state->m_byToken.emplace(plan->m_previewToken, plan);
            return OpResult::Data(Describe(*plan));
        };
        registry.Register(std::move(operation));
    };
    preview("asset.data.create.preview", true);
    preview("asset.data.configure.preview", false);
    EditorOperator commit;
    commit.id = "asset.data.commit";
    commit.label = "Save Managed DataAsset";
    commit.category = "DataAsset";
    commit.kind = OpKind::Mutation;
    commit.params = {Parameter("plan", OpParamType::String, true)};
    commit.exec = [state](OpContext& context, const OpArgs& args) {
        const auto found = state->m_byToken.find(args.GetString("plan"));
        if (found == state->m_byToken.end()) {
            return OpResult::Err("EXPIRED_ASSET_PLAN", "Prepare a fresh DataAsset candidate.");
        }
        auto plan = found->second;
        if (plan->m_document.m_generation != Runtime::Instance().GetAppliedGeneration()) {
            return OpResult::Err("STALE_GENERATION", "C# reloaded; reopen the DataAsset with the current schema.");
        }
        std::string reason;
        if (!Publish(context.ctx, *plan, false, reason)) {
            return OpResult::Err("ASSET_SAVE_FAILED", reason);
        }
        plan->m_document.Close();
        state->m_byToken.erase(found);
        auto* editor = &context.ctx;
        OpResult result = OpResult::Data(Describe(*plan));
        result.command = std::make_unique<CheckedLambdaCommand>("Save DataAsset " + plan->m_assetPath, [editor, plan](std::string& reason) { return Publish(*editor, *plan, false, reason); }, [editor, plan](std::string& reason) { return Publish(*editor, *plan, true, reason); });
        return result;
    };
    registry.Register(std::move(commit));
    EditorOperator review;
    review.id = "asset.data.review";
    review.label = "Review Managed DataAsset";
    review.category = "DataAsset";
    review.kind = OpKind::Query;
    review.params = {Parameter("plan", OpParamType::String, true), Parameter("page", OpParamType::Data, false)};
    review.exec = [state](OpContext&, const OpArgs& args) {
        const auto found = state->m_byToken.find(args.GetString("plan"));
        if (found == state->m_byToken.end()) {
            return OpResult::Err("EXPIRED_ASSET_PLAN", "Prepare a fresh DataAsset candidate.");
        }
        const auto* page = args.GetData("page");
        std::string output;
        scene::ManagedBridgeReply reply;
        OpData result;
        std::string packet = "{}";
        if (page && !WriteOpDataJson(*page, packet)) {
            return OpResult::Err("ASSET_REVIEW_INPUT", "Review arguments contain unsupported or nonfinite JSON values.");
        }
        if (!Call(Operation::READ_PREPARED_DATA_ASSET, found->second->m_document, 1, packet, output, reply) || !ReadManagedSettingsJson(output, result)) {
            return OpResult::Err("ASSET_REVIEW_FAILED", Runtime::Instance().LastDiagnostic());
        }
        return OpResult::Data(std::move(result));
    };
    registry.Register(std::move(review));
    EditorOperator discard;
    discard.id = "asset.data.discard";
    discard.label = "Discard Managed DataAsset Preview";
    discard.category = "DataAsset";
    discard.kind = OpKind::Action;
    discard.params = {Parameter("plan", OpParamType::String, true)};
    discard.exec = [state](OpContext&, const OpArgs& args) { state->m_byToken.erase(args.GetString("plan")); return OpResult::Ok(); };
    registry.Register(std::move(discard));
}

namespace {
struct DataAssetInspectorState {
    std::string m_projectRoot; ///< 未保存の編集を別プロジェクトの同名パスに適用しないためのルート。
    std::string m_assetPath; ///< 編集の再取得と保存の対象になるディスク上のパス。
    std::string m_scriptType; ///< この文書に適用する C# の型キー。
    std::string m_assetGuid; ///< パスの先のファイルが入れ替わったかを確かめる識別子。
    std::string m_loadedRevision; ///< 編集を始めた時点の版。保存時に元データとの競合を検出する。
    std::string m_diagnostic; ///< 開く操作や保存に失敗した理由を Inspector に表示する。
    std::filesystem::file_time_type m_lastWriteTime; ///< 表示を取得したときのファイル更新時刻。外部変更で再取得する判断に使う。
    uintmax_t m_fileSizeBytes = 0; ///< 外部変更の検出で更新時刻と併せて比較するファイルサイズ。
    ManagedAssetDocument m_document; ///< この Inspector が開いた文書。C# の世代が変わったら取り直す。
    OpData m_schema; ///< C# から取得したフィールド定義。型に合った編集欄を組み立てる。
    std::unordered_map<std::string, OpData> m_cachedPages; ///< 項目のパス・開始位置・件数をキーに、取得済みのページを再利用する。
    std::unordered_map<std::string, OpData> m_fieldValues; ///< 画面で編集している項目の現在値を、項目のパスごとに保持する。
    std::unordered_map<std::string, OpData> m_pendingPatches; ///< 保存時に適用する未確定の変更。選択が移っても保持する。
    std::unordered_map<std::string, ManagedSettingsPageCursor> m_pageCursors; ///< 各コレクションの、現在表示しているページ位置。
};
/// @note 選択が移っても未保存の値を保持し、SaveAll の callback と共有する。
std::unordered_map<std::string, std::shared_ptr<DataAssetInspectorState>> assetViews;
bool SaveAssetView(EditorContext& context, const std::shared_ptr<DataAssetInspectorState>& view)
{
    OpData patches = OpData::MakeArray();
    std::vector<std::string> order;
    for (const auto& [key, patch] : view->m_pendingPatches) {
        (void)patch;
        order.push_back(key);
    }
    std::sort(order.begin(), order.end());
    for (const auto& key : order) {
        patches.Push(view->m_pendingPatches.at(key));
    }
    OpArgs args;
    args.Set("path", view->m_assetPath);
    args.Set("expectedRevision", view->m_loadedRevision);
    args.Set("expectedAssetGuid", view->m_assetGuid);
    args.Set("expectedType", view->m_scriptType);
    args.Set("expectedGeneration", std::to_string(view->m_document.m_generation));
    args.Set("patches", patches);
    const auto prepared = InvokeOperator(context, "asset.data.configure.preview", args);
    if (!prepared.ok) {
        view->m_diagnostic = prepared.message;
        return false;
    }
    OpArgs commit;
    commit.Set("plan", Text(prepared.data, "plan"));
    const auto applied = InvokeOperator(context, "asset.data.commit", commit);
    if (!applied.ok) {
        view->m_diagnostic = applied.message;
        (void)InvokeOperator(context, "asset.data.discard", commit);
        return false;
    }
    view->m_pendingPatches.clear();
    assetViews.erase(view->m_assetPath);
    return true;
}
const OpData* Page(DataAssetInspectorState& view, const std::string& path, uint64_t start = 0, uint32_t count = 32)
{
    const std::string key = path + "#" + std::to_string(start) + ":" + std::to_string(count);
    if (auto found = view.m_cachedPages.find(key); found != view.m_cachedPages.end()) {
        return &found->second;
    }
    OpData request = OpData::MakeObject();
    request.Set("path", path);
    request.Set("start", static_cast<int64_t>(start));
    request.Set("count", static_cast<int64_t>(count));
    scene::ManagedBridgeReply reply;
    std::string json;
    OpData page;
    std::string packet;
    if (!WriteOpDataJson(request, packet)) {
        view.m_diagnostic = "DataAsset page request contains unsupported JSON values.";
        return nullptr;
    }
    if (!Call(Operation::READ_DATA_ASSET_PAGE, view.m_document, 0, packet, json, reply) || !ReadManagedSettingsJson(json, page)) {
        view.m_diagnostic = Runtime::Instance().LastDiagnostic();
        return nullptr;
    }
    return &view.m_cachedPages.emplace(key, std::move(page)).first->second;
}
bool ValidAssetPage(const OpData& page, uint64_t expectedStart)
{
    const OpData* start = page.Find("start");
    const OpData* returned = page.Find("returned");
    const OpData* total = page.Find("total");
    const OpData* next = page.Find("nextStart");

    // 要求した開始位置と一致し、各件数は負でない整数で届く必要がある。
    if (!start || !start->IsInt() || start->AsInt64() < 0
        || static_cast<uint64_t>(start->AsInt64()) != expectedStart) {
        return false;
    }
    const auto isNonNegativeInteger = [](const OpData* value) {
        return value && value->IsInt() && value->AsInt64() >= 0;
    };
    if (!isNonNegativeInteger(returned) || !isNonNegativeInteger(total) || !next) {
        return false;
    }

    // 合計件数から求めた残り件数を超えていないことを確認し、次ページの位置を計算する。
    const uint64_t count = static_cast<uint64_t>(returned->AsInt64());
    const uint64_t size = static_cast<uint64_t>(total->AsInt64());
    if (expectedStart > size || count > size - expectedStart) {
        return false;
    }
    const uint64_t following = expectedStart + count;
    if (next->IsNull()) {
        if (following != size) {
            return false;
        }
    } else if (!next->IsInt() || next->AsInt64() < 0 || static_cast<uint64_t>(next->AsInt64()) != following || following >= size) {
        return false;
    }
    if (const OpData* items = page.Find("items")) {
        if (!items->IsArray() || items->AsArray().size() != count) {
            return false;
        }
    } else if (const OpData* text = page.Find("text")) {
        const OpData* unit = page.Find("unit");
        if (!text->IsString() || !unit || !unit->IsString() || unit->AsString() != "utf16_code_units") {
            return false;
        }
    } else if (count != 1 || !page.Find("value")) {
        return false;
    }
    return count != 0 || size == 0 || expectedStart == size;
}
void Queue(DataAssetInspectorState& view, const std::string& path, const OpData& value)
{
    OpData patch = OpData::MakeObject();
    patch.Set("path", path);
    patch.Set("value", value);
    view.m_pendingPatches[path] = std::move(patch);
    view.m_fieldValues[path] = value;
}
void DrawValue(EditorContext& context, DataAssetInspectorState& view, const std::string& path, const std::string& label, const OpData& schema, const OpData& supplied)
{
    ImGui::PushID(path.c_str());
    const std::string kind = Text(schema, "valueKind");
    OpData value = supplied;
    if (const auto found = view.m_fieldValues.find(path); found != view.m_fieldValues.end()) {
        value = found->second;
    }
    if (value.Find("$deferred") || kind == "list" || kind == "object") {
        if (value.IsNull() && kind == "object") {
            ImGui::TextUnformatted(label.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(LOC("Create"))) {
                OpData patch = OpData::MakeObject();
                patch.Set("path", path);
                patch.Set("action", "create");
                view.m_pendingPatches[path] = std::move(patch);
            }
        } else if (ImGui::TreeNodeEx("##node", 0, "%s", label.c_str())) {
            ManagedSettingsPageCursor& cursor = view.m_pageCursors[path];
            const OpData* page = Page(view, path, cursor.Start(), 32);
            if (page && !ValidAssetPage(*page, cursor.Start())) {
                view.m_diagnostic = "DataAsset page response has an invalid range or payload shape.";
                page = nullptr;
            }
            ImGui::BeginDisabled(cursor.PageNumber() <= 1);
            if (ImGui::SmallButton(LOC("Previous")) && cursor.Back()) {
                page = Page(view, path, cursor.Start(), 32);
                if (page && !ValidAssetPage(*page, cursor.Start())) {
                    view.m_diagnostic = "DataAsset page response has an invalid range or payload shape.";
                    page = nullptr;
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!page || !cursor.CanAdvance(*page));
            if (ImGui::SmallButton(LOC("Next")) && page && cursor.Advance(*page)) {
                page = Page(view, path, cursor.Start(), 32);
                if (page && !ValidAssetPage(*page, cursor.Start())) {
                    view.m_diagnostic = "DataAsset page response has an invalid range or payload shape.";
                    page = nullptr;
                }
            }
            ImGui::EndDisabled();
            if (page) {
                const auto* pageStart = page->Find("start"), *pageReturned = page->Find("returned"), *pageTotal = page->Find("total");
                ImGui::SameLine();
                ImGui::Text("%zu · %lld +%lld / %lld", cursor.PageNumber(), pageStart->AsInt64(), pageReturned->AsInt64(), pageTotal->AsInt64());
                const auto* items = page->Find("items"), *text = page->Find("text");
                if (items && items->IsArray()) for (size_t index = 0; index < items->AsArray().size(); ++index) {
                    const auto& item = items->AsArray()[index];
                    const OpData* childSchema = schema.Find("element"), *child = &item;
                    std::string key = std::to_string(static_cast<size_t>(pageStart->AsInt64()) + index), childLabel = key;
                    if (kind == "object") {
                        key = Text(item, "name");
                        child = item.Find("value");
                        childSchema = nullptr;
                        if (const auto* fields = schema.Find("fields"); fields && fields->IsArray()) {
                            for (const auto& field : fields->AsArray()) {
                                if (Text(field, "name") == key) {
                                    childSchema = field.Find("value");
                                    childLabel = Text(field, "label");
                                    break;
                                }
                            }
                        }
                    }
                    if (child && childSchema) {
                        DrawValue(context, view, ManagedSettingChildPath(path, key), childLabel, *childSchema, *child);
                    }
                }
                if (text && text->IsString()) {
                    const int64_t observedStart = pageStart->AsInt64(), observedCount = pageReturned->AsInt64();
                    const std::string patchKey = path + "@text:" + std::to_string(observedStart);
                    std::string edited = text->AsString();
                    if (auto previous = view.m_pendingPatches.find(patchKey); previous != view.m_pendingPatches.end()) {
                        edited = Text(previous->second, "value");
                    }
                    const std::string pageId = std::to_string(observedStart);
                    ImGui::PushID(pageId.c_str());
                    ImGuiReflector ui;
                    ui.Field(label.c_str(), edited);
                    ImGui::PopID();
                    if (ui.m_changed) {
                        OpData patch = OpData::MakeObject();
                        patch.Set("path", path);
                        patch.Set("action", "text_replace");
                        patch.Set("index", observedStart);
                        patch.Set("count", observedCount);
                        patch.Set("value", edited);
                        view.m_pendingPatches[patchKey] = std::move(patch);
                        cursor.InvalidateFuture();
                    }
                }
            }
            if (kind == "list" && ImGui::SmallButton(LOC("Add"))) {
                OpData patch = OpData::MakeObject();
                patch.Set("path", path + "/-");
                patch.Set("action", "create");
                view.m_pendingPatches[path + "/-"] = std::move(patch);
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
        return;
    }
    ImGuiReflector ui;
    if (value.IsBool()) {
        bool next = value.AsBool();
        ui.Field(label.c_str(), next);
        if (ui.m_changed) {
            value = OpData(next);
        }
    } else if (DrawManagedPrimitive(ui, label.c_str(), schema, value)) {
    } else if (value.IsArray()) {
        float next[4]{};
        const auto count = value.AsArray().size();
        if (count >= 2 && count <= 4 && ui.BeginRow(label.c_str())) {
            for (size_t index = 0; index < count; ++index) next[index] = value.AsArray()[index].IsInt() ? static_cast<float>(value.AsArray()[index].AsInt64()) : static_cast<float>(value.AsArray()[index].AsDouble());
            ui.m_changed = widgets::DragAxes("##value", next, static_cast<int>(count), 0.01f);
            ui.EndRow();
            if (ui.m_changed) {
                value = OpData::MakeArray();
                for (size_t index = 0; index < count; ++index) {
                    value.Push(next[index]);
                }
            }
        }
    } else if (kind == "materialAssetRef" || kind == "textureAssetRef" || kind == "modelAssetRef" || kind == "dataAssetRef") {
        const std::string before = value.IsString() ? value.AsString() : std::string{};
        std::string selected = before.empty() ? std::string{} : asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(before));
        const char* extensions = kind == "materialAssetRef" ? ".mat" : kind == "textureAssetRef" ? ".png,.jpg,.jpeg,.dds,.tga,.bmp,.hdr"
            : kind == "modelAssetRef" ? ".fbx,.fzasset,.fzmodel,.obj,.gltf,.glb" : ".fzdata";
        if (ui.BeginRow(label.c_str())) {
            if (widgets::AssetPathField("##asset", selected, extensions, context.projectRoot)) {
                bool accepted = selected.empty();
                if (!selected.empty()) {
                    auto absolute = util::path_util::FromUtf8(selected);
                    if (!absolute.is_absolute()) {
                        absolute = util::path_util::FromUtf8(context.projectRoot) / absolute;
                    }
                    const std::string selectedPath = util::path_util::ToUtf8(absolute);
                    if (kind == "materialAssetRef") {
                        accepted = asset::AssetManager::Load<asset::MaterialAsset>(selectedPath).IsValid();
                    } else if (kind == "textureAssetRef") {
                        accepted = asset::AssetManager::Load<asset::TextureAsset>(selectedPath).IsValid();
                    } else if (kind == "modelAssetRef") {
                        accepted = asset::AssetManager::Load<asset::ModelAsset>(selectedPath).IsValid();
                    } else {
                        std::string bytes, type, json;
                        OpData selectedSchema;
                        accepted = util::file_io::ReadText(selectedPath, bytes) && SourceJson(bytes, type, json) && TypeSchema(type, selectedSchema) && Text(selectedSchema, "displayName") == Text(schema, "targetType");
                    }
                    if (accepted) {
                        const auto guid = asset::AssetDatabase::GuidFromPath(path);
                        accepted = !guid.empty();
                        if (accepted) {
                            value = OpData("guid:" + guid);
                        }
                    }
                } else {
                    value = OpData("");
                }
                ui.m_changed = accepted;
                if (!accepted) {
                    view.m_diagnostic = "The referenced asset type does not match the setting type.";
                }
            }
            ui.EndRow();
        }
    } else if (value.IsString()) {
        std::string next = value.AsString();
        ui.Field(label.c_str(), next);
        if (ui.m_changed) {
            value = OpData(std::move(next));
        }
    }
    if (ui.m_changed) {
        Queue(view, path, value);
    }
    ImGui::PopID();
}
} // namespace

bool DrawManagedDataAssetInspector(EditorContext& context, const std::string& input)
{
    std::string path, reason;
    if (!ResolvePath(context, input, path, reason)) {
        return false;
    }
    std::error_code error;
    const auto native = util::path_util::FromUtf8(path);
    const auto stamp = std::filesystem::last_write_time(native, error);
    if (error) {
        return false;
    }
    const auto size = std::filesystem::file_size(native, error);
    if (error) {
        return false;
    }
    const auto currentGuid = DiskGuid(path);
    for (auto it = assetViews.begin(); it != assetViews.end();) {
        if (it->first != path && !AssetDirtyRegistry::IsDirty(it->first)) {
            it = assetViews.erase(it);
        } else {
            ++it;
        }
    }
    auto selected = assetViews.find(path);
    if (selected != assetViews.end() && selected->second->m_projectRoot != context.projectRoot) {
        CloseManagedDataAssetEditorDocuments();
        selected = assetViews.end();
    }
    const bool pending = selected != assetViews.end() && !selected->second->m_pendingPatches.empty()
        && AssetDirtyRegistry::IsDirty(path);
    // 保留中の変更を保護する。再利用する文書は適用済み SDK 世代とディスク上のファイルに対応する必要がある。
    const auto needsReload = [&] {
        if (selected == assetViews.end()) {
            return true;
        }
        const auto& view = *selected->second;
        if (!view.m_pendingPatches.empty() || view.m_document.m_generation != Runtime::Instance().GetAppliedGeneration()) {
            return true;
        }
        return view.m_lastWriteTime != stamp || view.m_fileSizeBytes != size || view.m_assetGuid != currentGuid;
    };
    if (!pending && needsReload()) {
        std::string bytes, type, json;
        if (!util::file_io::ReadText(path, bytes) || !SourceJson(bytes, type, json)) {
            return false;
        }
        auto openedView = std::make_shared<DataAssetInspectorState>();
        auto& view = *openedView;
        view.m_projectRoot = context.projectRoot;
        view.m_assetPath = path;
        view.m_scriptType = type;
        view.m_lastWriteTime = stamp;
        view.m_fileSizeBytes = size;
        OpData opened;
        const auto guid = currentGuid;
        view.m_assetGuid = guid;
        if (guid.empty() || !TypeSchema(type, view.m_schema) || !Open(view.m_document, type, guid, false, json, opened, view.m_diagnostic)) {
            if (view.m_diagnostic.empty()) {
                view.m_diagnostic = "The type or reference is unavailable. Apply C# and then fetch again.";
            }
        } else {
            view.m_loadedRevision = Text(opened, "revision");
        }
        selected = assetViews.insert_or_assign(path, std::move(openedView)).first;
    }
    const auto selectedView = selected->second;
    auto& view = *selectedView;
    ImGui::TextUnformatted(Text(view.m_schema, "displayName").c_str());
    if (ImGui::Button(view.m_pendingPatches.empty() ? LOC("Reload") : LOC("Discard Changes and Reload"))) {
        AssetDirtyRegistry::MarkClean(path);
        assetViews.erase(path);
        return true;
    }
    if (!view.m_document.m_documentId || view.m_loadedRevision.empty()) {
        widgets::TextWrapped("%s", view.m_diagnostic.c_str());
        return true;
    }
    const bool currentGeneration = view.m_document.m_generation == Runtime::Instance().GetAppliedGeneration();
    if (!currentGeneration) {
        widgets::TextWrapped(LOCT("C# was reloaded. Unsaved changes are kept. Review the changes before reloading."));
    }
    ImGui::BeginDisabled(!Editable(context) || !currentGeneration);
    if (const auto* fields = view.m_schema.Find("fields"); fields && fields->IsArray()) for (const auto& field : fields->AsArray()) {
        const auto* saved = field.Find("setting");
        if (!saved || !saved->IsBool() || !saved->AsBool()) {
            continue;
        }
        const auto fieldPath = ManagedSettingChildPath("", Text(field, "name"));
        const auto* page = Page(view, fieldPath, 0, 1);
        const auto* value = page ? page->Find("value") : nullptr;
        const auto* schema = field.Find("value");
        if (value && schema) {
            DrawValue(context, view, fieldPath, Text(field, "label"), *schema, *value);
        } else if (page && schema) {
            OpData deferred = OpData::MakeObject();
            deferred.Set("$deferred", fieldPath);
            DrawValue(context, view, fieldPath, Text(field, "label"), *schema, deferred);
        }
    }
    if (!view.m_pendingPatches.empty()) {
        // EditorContext はプロジェクトを閉じるまで生存し、その前に CloseManagedDataAssetEditorDocuments が callback を解除する。
        AssetDirtyRegistry::Register(path, path, "DATA", [&context, selectedView] {
            return SaveAssetView(context, selectedView);
        });
        ImGui::TextDisabled(LOCT("There are unsaved changes."));
        if (ImGui::Button(LOC("Save Settings")) && AssetDirtyRegistry::Save(path)) {
            ImGui::EndDisabled();
            return true;
        }
    }
    ImGui::EndDisabled();
    if (!view.m_diagnostic.empty()) {
        widgets::TextWrapped("%s", view.m_diagnostic.c_str());
    }
    return true;
}

void DrawManagedDataAssetCreateMenu(EditorContext& context, const std::string& directory)
{
    static uint64_t generation = 0;
    static int start = 0;
    static std::unordered_map<int, OpData> pages;
    const uint64_t current = Runtime::Instance().GetAppliedGeneration();
    if (current != generation) {
        generation = current;
        start = 0;
        pages.clear();
    }
    if (!pages.contains(start)) {
        OpArgs request;
        request.Set("start", start);
        const auto catalog = InvokeOperator(context, "asset.data.catalog", request);
        if (!catalog.ok) {
            return;
        }
        pages.emplace(start, catalog.data);
    }
    const auto& catalog = pages.at(start);
    const auto* types = catalog.Find("types");
    if (!types || !types->IsArray()) {
        return;
    }
    for (const auto& type : types->AsArray()) {
        const auto label = Text(type, "displayName"), key = Text(type, "type");
        if (!ImGui::MenuItem(label.c_str(), nullptr, false, Editable(context))) {
            continue;
        }
        std::string name = label.substr(label.find_last_of('.') == std::string::npos ? 0 : label.find_last_of('.') + 1);
        std::string path = directory + "/New " + name + ".fzdata";
        int suffix = 1;
        while (util::file_io::Exists(path) || util::file_io::Exists(asset::MetaSidecarPath(path))) {
            path = directory + "/New " + name + " " + std::to_string(suffix++) + ".fzdata";
        }
        OpArgs create;
        create.Set("path", path);
        create.Set("type", key);
        const auto prepared = InvokeOperator(context, "asset.data.create.preview", create);
        if (!prepared.ok) {
            continue;
        }
        OpArgs commit;
        commit.Set("plan", Text(prepared.data, "plan"));
        const auto applied = InvokeOperator(context, "asset.data.commit", commit);
        if (applied.ok) {
            context.requests.Post(request::RevealAsset{ path, false });
            context.requests.Post(request::RefreshAssetBrowser{});
        } else {
            (void)InvokeOperator(context, "asset.data.discard", commit);
        }
    }
    ImGui::Separator();
    if (start > 0 && ImGui::MenuItem(LOC("Previous Type List"))) {
        start = std::max(0, start - 32);
    }
    const auto* next = catalog.Find("nextStart");
    int following = 0;
    if (next && next->TryGetInt32(following) && following > start && ImGui::MenuItem(LOC("Next Type List"))) {
        start = following;
    }
}
void CloseManagedDataAssetEditorDocuments()
{
    for (const auto& [path, view] : assetViews) {
        if (!view->m_pendingPatches.empty()) {
            AssetDirtyRegistry::MarkClean(path);
        }
    }
    assetViews.clear();
}
} // namespace fbzz::editor
