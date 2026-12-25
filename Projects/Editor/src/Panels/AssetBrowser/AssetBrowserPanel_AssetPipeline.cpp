/// @file    AssetBrowserPanel_AssetPipeline.cpp
/// @brief   Asset Browser のファイル監視とインポートの駆動 (OnBeforeBegin)。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include "AssetBrowserCommon.hpp"
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/Import/Queue/AssetImportQueue.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/Fluid/Import/VectorFieldFile.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <chrono>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor {

namespace {

/// @brief 中身を差し替えるだけで反映できるアセットか。
/// @note 原本 (.fbx / .png) は含めない。あちらは再インポートで生成物を焼き直す経路 (NotifyAssetTouched) が別にあり GPU 資源の作り直しも伴うため、ここはキャッシュ済みの値を入れ替えるだけで済む軽くて失敗しても巻き戻せる対象に限る。
bool IsHotReloadableAsset(const std::string& absPath)
{
    // 判定は AssetManager が持つ 1 つの表にする。写しを置いていた頃は «並びは ReloadPath と一致させること» というコメントで守る運用で、実際 .curve / .gradient を足したときに片方だけ更新されていた。
    if (asset::IsVectorFieldPng(absPath)) {
        return true;
    }
    return asset::AssetManager::IsHotReloadableExtension(
        util::path_util::GetExtension(absPath));
}

} // namespace

/// @name インポートキュー処理
/// @note OnRenderContent はウィンドウが collapsed のとき呼ばれないため、OnBeforeBegin (毎フレーム確実に呼ばれる) でウォッチャーとインポートを処理する。

void AssetBrowserPanel::OnBeforeBegin(EditorContext& ctx)
{
    // エクスプローラーからの D&D 取り込み
    // 実コピーはドロップ位置のフォルダを判定できる OnRenderContent 末尾で行う。前フレームで解決されなかったドロップ (パネルが畳まれていた等) はここで現在フォルダへ確定する。
    if (m_externalDrop.active) {
        FinalizeExternalDrop();
    }
    AcceptExternalDrop(ctx);

    // ファイル監視とインポートは 1 枚目のパネルだけが回す。Asset Browser は複数開けるが、監視もインポートもプロジェクト全体に対する 1 つの仕事で、枚数ぶん走らせると同じファイルを何度も焼きインポート確認ウィンドウも枚数ぶん出る。他の枚は純粋な閲覧側に徹し、一覧の作り直しは ctx の世代番号を通じて受け取る。
    if (!IsAssetPipelineOwner()) {
        return;
    }

    // ファイルシステム監視
    // Poll() を OnBeforeBegin に置くことで、パネルが collapsed / 非表示でもイベントを取りこぼさず、追加ファイルのインポートとツリー更新が即座に走る。
    bool needsDirectoryRefresh = false;
    const std::vector<AssetFileWatcher::FileEvent> watcherEvents = m_watcher.Poll();
    if (!watcherEvents.empty()) {
        ++ctx.assetBrowserMetadataGeneration;
    }

    // 素材を一度に大量投入すると OS の通知バッファが溢れ、その回の変更が丸ごと捨てられる。 個別イベントに追従する処理は全て空振りするので、ここだけは総取っ替えで作り直す。
    if (m_watcher.ConsumeOverflow()) {
        ++ctx.assetBrowserMetadataGeneration;
        ResyncAfterWatcherOverflow();
        Toast::Info(LOCT("Asset Browser resynced (file notifications overflowed)"));
    }

    // 共通アセット索引へ同じイベントを流し、検索結果を実ファイルに追従させる。AssetBrowser が唯一の AssetFileWatcher 所有者であり Poll() はイベントを消費してキューを空にするため、ここを通さないと索引は次のフル再構築まで古いままになる。
    AssetSearch::ApplyFileEvents(watcherEvents);

    for (const auto& ev : watcherEvents)
    {
        // 文字列連結では m_rootPath 末尾に '/' がない場合、監視パスが壊れる。
        const std::filesystem::path watcherRoot = util::path_util::FromUtf8(m_rootPath);
        const std::string absPath = util::path_util::ToUtf8(
            (watcherRoot / util::path_util::FromUtf8(ev.path)).lexically_normal());
        const std::string oldAbsPath = ev.oldPath.empty()
            ? std::string{}
            : util::path_util::ToUtf8(
                (watcherRoot / util::path_util::FromUtf8(ev.oldPath)).lexically_normal());

        // 中身が変わったアセットのサムネイルは作り直させる。プレビューは「まだ書き込み途中」「まだインポートされていない」を失敗として抱え込む。素材を一括で入れた直後は必ずその状態を通るので、書き終わりの通知でキャッシュを捨てないと直ったこと自体に気付けずアイコンのまま残る。
        {
            const std::string touched = util::path_util::NormalizePathSeparators(absPath);
            m_thumbnails.Reset(touched);
            // `<原本>.meta` の更新は原本の見た目 (Sprite 切り抜き / インポート設定) に効く。
            if (asset::ClassifyAssetPath(touched) == asset::AssetKind::Meta) {
                m_thumbnails.Reset(touched.substr(0, touched.size() - 5));
            }
            if (!oldAbsPath.empty()) {
                m_thumbnails.Reset(util::path_util::NormalizePathSeparators(oldAbsPath));
            }
        }

        if (ev.type == AssetFileWatcher::EventType::Added   ||
            ev.type == AssetFileWatcher::EventType::Removed ||
            ev.type == AssetFileWatcher::EventType::Renamed)
        {
            if (ev.type == AssetFileWatcher::EventType::Removed
                && asset::ClassifyAssetPath(absPath) != asset::AssetKind::Meta) {
                // 削除後に同じ名前で別アセットを作成しても、旧 GUID の逆引きが残らないよう watcher の Removed を索引にも通知する。.meta 単体の通知は本体が残るため無視する。
                asset::AssetDatabase::OnAssetRemoved(absPath);
            }
            if (ev.type == AssetFileWatcher::EventType::Renamed && !oldAbsPath.empty()) {
                // Explorer / IDE からの移動も Asset Browser 内の移動と同じ GUID 更新経路へ 通す。ここを欠くと .meta は一緒に移動しても、実行中の索引だけが旧パスを 保持し、次回保存時に参照を正しく GUID 化できない。
                asset::AssetDatabase::OnAssetMoved(oldAbsPath, absPath);
            }

            // 変更が起きたディレクトリのツリーキャッシュを無効化
            InvalidateTreeCache(util::path_util::GetDirectory(absPath));
            if (!oldAbsPath.empty()) {
                InvalidateTreeCache(util::path_util::GetDirectory(oldAbsPath));
            }

            // 移動元・移動先、または表示中フォルダ自体の変化ならグリッドも再スキャンする。
            if (util::path_util::IsChildPathText(absPath, m_currentPath) ||
                util::path_util::IsChildPathText(m_currentPath, absPath) ||
                (!oldAbsPath.empty() &&
                 (util::path_util::IsChildPathText(oldAbsPath, m_currentPath) ||
                  util::path_util::IsChildPathText(m_currentPath, oldAbsPath)))) {
                needsDirectoryRefresh = true;
            }
        }

        if (ev.type == AssetFileWatcher::EventType::Added) {
            m_importQueue.QueueNewSource(util::path_util::ToUtf8(
                util::path_util::FromUtf8(m_rootPath) / util::path_util::FromUtf8(ev.path)));
            // 追加された対象に guid (.meta) を発行する。フォルダもここを通る。生成箇所 (Create メニュー / ツリー右クリック / エクスプローラー D&D / OS 側の操作) ごとに .meta 発行を書くと必ずどれかが抜けるため、ウォッチャーの Added という全経路が合流する唯一の地点に集約する。ただしモデル原本は Import ボタンまで原本の .meta を作らない。
            const std::string addedExt = util::StringUtils::ToLower(
                util::path_util::GetExtension(absPath));
            if (asset::ClassifyAssetExtension(addedExt) != asset::AssetKind::Model) {
                (void)asset::AssetDatabase::GuidFromPath(absPath);
            }
        }

        // 追加・更新・リネームのどれで届いても、インポート済みの原本 (とその .meta) は自動再インポートの候補として拾う。実際に焼き直すかは fingerprint が決める。「上書き保存」が必ず Modified で届くとは限らず、DCC やエクスプローラーはテンポラリへ書いてから置き換える実装が多くその場合は Added / Renamed になる。Modified だけを見ていたので書き出し方によっては変更が黙って無視され、結局 Reimport を手で押す運用が残っていた。
        if (ev.type == AssetFileWatcher::EventType::Added    ||
            ev.type == AssetFileWatcher::EventType::Modified ||
            ev.type == AssetFileWatcher::EventType::Renamed) {
            m_importQueue.NotifyAssetTouched(absPath, std::chrono::steady_clock::now());
        }

        // .prefab の内容が変わったら、シーンに置いてあるインスタンスへ反映させる。アセットを直したのに配置済みの実体が古いままだとシーンとアセットの内容が黙って食い違う。反映の実行は EditorApp 側 (シーンを作り直すためパネル描画中に走らせられない) なので、ここでは対象パスを積むだけにする。自分の Apply / Prefab 保存で起きた変更は PrefabSerializer 側で弾かれる。
        if ((ev.type == AssetFileWatcher::EventType::Modified ||
             ev.type == AssetFileWatcher::EventType::Added) &&
            asset::ClassifyAssetPath(absPath) == asset::AssetKind::Prefab)
        {
            ctx.pendingPrefabReloads.push_back(absPath);
        }

        // 手書き / 外部ツール / AI が直したアセットを、実行中のキャッシュへ反映させる。.prefab とは分ける。プレファブはシーン内の実体を作り直す必要があり、こちらは AssetManager の中身を差し替えるだけで済む。処理の重さも失敗したときの影響範囲も違うので同じキューに混ぜない。
        std::string reloadPath = absPath;
        if (asset::ClassifyAssetPath(absPath) == asset::AssetKind::Meta) {
            const std::string sourcePath = absPath.substr(0, absPath.size() - 5);
            if (asset::IsVectorFieldPng(sourcePath)) {
                reloadPath = sourcePath;
            }
        }
        if ((ev.type == AssetFileWatcher::EventType::Modified ||
             ev.type == AssetFileWatcher::EventType::Added    ||
             ev.type == AssetFileWatcher::EventType::Renamed) &&
            IsHotReloadableAsset(reloadPath))
        {
            ctx.pendingAssetReloads.push_back(reloadPath);
        }

        // 開いているシーンがディスク上で書き換わった場合。判断 (未保存か / Play 中か) は EditorApp 側でやるので、ここでは候補として渡すだけにする。
        if ((ev.type == AssetFileWatcher::EventType::Modified ||
             ev.type == AssetFileWatcher::EventType::Added    ||
             ev.type == AssetFileWatcher::EventType::Renamed) &&
            asset::ClassifyAssetPath(absPath) == asset::AssetKind::Scene)
        {
            ctx.pendingSceneReloads.push_back(absPath);
        }
    }

    if (needsDirectoryRefresh) {
        // 表示中フォルダ自体が移動・削除された場合は Assets ルートへ戻す。
        if (!util::dir_util::IsDirectory(m_currentPath)) {
            m_currentPath = m_rootPath;
        }
        RefreshDirectory();
        // 他の枚も同じ変更を反映させる (監視しているのはこのパネルだけなので、 伝えないと 2 枚目以降は古い一覧のままになる)。
        ctx.requests.Post(request::RefreshAssetBrowser{});
    }

    // 書き込みが落ち着いた候補をインポートキューへ流す。ここから先は 手動 Import と同じ経路なので、進捗はいつもの EditorTaskOverlay に出る。
    m_importQueue.FlushScheduledReimports(std::chrono::steady_clock::now());

    // バッチの完了回収・進捗表示・開始は AssetImportQueue が行う。ここは終わったバッチの結果を一覧とサムネイルへ反映する。
    const ImportBatchResult batch = m_importQueue.Update();
    if (!batch.finished) {
        return;
    }
    for (const std::string& path : batch.completed) {
        m_thumbnails.Reset(path);
    }
    if (!batch.completed.empty()) {
        Toast::Success(std::to_string(batch.completed.size()) +
                       (batch.completed.size() == 1 ? " model imported" : " models imported"));
    }
    // 失敗は必ず見せる。自動化した以上、黙って落ちると「保存したのに反映されない」としか見えず、原因を追う手掛かりがどこにも残らない。
    if (batch.attempted > batch.completed.size()) {
        const size_t failed = batch.attempted - batch.completed.size();
        Toast::Error(std::to_string(failed) +
                     (failed == 1 ? " model failed to import" : " models failed to import"));
    }
    RefreshDirectory();
}

} // namespace fbzz::editor
