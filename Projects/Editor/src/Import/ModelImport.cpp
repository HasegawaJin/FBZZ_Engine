/// @file    ModelImport.cpp
/// @brief   モデル変換と設定保存の共通実行経路。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#include <Editor/Import/ModelImport.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Core/Util/PathUtil.hpp>
#include <filesystem>
#include <mutex>

namespace fbzz::editor {
namespace {
std::mutex& ImportMutex()
{
    // ImportMutex: モデルの変換 (ImportModelSource) と設定の保存 (SaveModelImportOptions) が、同時に同じ .meta・生成物を触らないようにするための排他。
    // 呼び出し元のスレッドは複数ありうる: Asset Browser のバックグラウンドインポート (TaskSystem のワーカー)、ModelImportOperators の Import 操作 (ワーカー) と設定保存 (メインスレッド側の Operator) など。
    // 関数内 static にしているのは、初期化順 (static initialization order) の問題を避けるため。C++11 以降、関数内 static の初期化はスレッドセーフに 1 回だけ行われる。
    // ロックはこの 1 本だけなので、ロック順の決まりは要らない (保持したまま別のロックを取らない)。
    static std::mutex importMutex;
    return importMutex;
}
} // namespace

ModelSettingsWriteResult SaveModelImportOptions(const std::string& path, const FbxImportOptions& options)
{
    // SaveModelImportOptions: .meta へインポート設定を保存する。メインスレッド (UI) から呼ばれることが多い。
    // インポートの最中に同じ .meta を書き換えると、変換が途中で古い設定と新しい設定を混ぜて読むため、保存と変換は同時に走らせない。
    // try_to_lock: ロックが取れなければ待たずに諦める。
    // UI スレッドがここで眠ると、インポート (数秒かかる) が終わるまで画面が固まるため、BUSY を返して呼び出し側に「あとでやり直す」判断を委ねる。
    std::unique_lock lock(ImportMutex(), std::try_to_lock);
    if (!lock.owns_lock()) {
        return ModelSettingsWriteResult::BUSY;
    }
    return FbxMetaSerializer::SaveOptions(path, options)
        ? ModelSettingsWriteResult::DONE : ModelSettingsWriteResult::FAILED;
}

ModelImportResult ImportModelSource(const std::string& path, const FbxImportOptions& options)
{
    // ImportModelSource: モデル原本 1 件を変換し、設定とキャッシュ情報を .meta に保存する。主に TaskSystem のワーカースレッドから呼ばれる。
    // 同じ原本の変換が 2 本同時に走ると生成物を取り合うので、全体を 1 本のロックで直列にする。
    // こちらは待つロック (lock_guard)。変換は必ず実行されるべきで、ワーカーは UI を止めないので、待ってよい。
    // ロックの範囲を関数全体にしているのは、変換 (Import) と、その結果の .meta 保存 (SaveOptions/SaveCacheInfo) の間に別の保存が割り込むと、生成物と .meta の内容がずれるため。
    std::lock_guard lock(ImportMutex());
    // 原本パスの隣 (同じフォルダー・同じ語幹) を、生成物の出力先にする。
    const std::filesystem::path source = util::path_util::FromUtf8(path);
    const std::string output = util::path_util::ToUtf8(source.parent_path() / source.stem());
    ModelImportResult result;
    result.imported = FbxImportTool::Import(path, output, path, options);
    if (result.imported) {
        // 変換に成功したときだけ、使った設定とキャッシュ情報 (原本のハッシュ・インポータ版) を保存する。次回の「古くなっていないか」判定の根拠になる。
        result.optionsSaved = FbxMetaSerializer::SaveOptions(path, options);
        result.cacheSaved = FbxMetaSerializer::SaveCacheInfo(path, options);
    }
    return result;
}

} // namespace fbzz::editor
