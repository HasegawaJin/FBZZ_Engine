/// @file    AssetManagerState.hpp
/// @brief   AssetManager が持つ静的状態を 1 つの構造体にまとめた内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Engine/Asset/AssetManager.hpp>
#include <string>
#include <unordered_set>

namespace fbzz::asset::detail {

/// @brief AssetManager の全状態。以前は static データメンバーと AssetManager.cpp のファイル static に散らばっていた。
/// @note Engine DLL の内部専用。公開 API (AssetManager) は GetAssetManagerState() 越しに読み書きする。
/// @note 型別ストア (AssetStore<T>)、インポーター登録、AssetStreamer / StreamedTextureResolver はここに含めず、Stage 1 ではプロセスグローバルのまま。
/// @note resources / engineBasePath / initialized / brokenRefReports は Init が設定し UnloadAll が畳む。basePath、generation 類、observer は従来どおりセッションを跨いで保持する。
struct AssetManagerState {
    renderer::ResourceManager* resources = nullptr; ///< アセットの GPU 資源作成に使う ResourceManager の非所有参照。
    std::string basePath = "Assets/"; ///< プロジェクトの相対アセット参照を展開する基準ディレクトリ。UnloadAll では消さない。
    std::string engineBasePath; ///< Engine 共通の相対アセット参照を展開する基準ディレクトリ。
    bool        initialized = false; ///< アセット索引と型別ロード経路を初期化済みか。
    /// @note 壊れた guid 参照は解決のたびに (= 毎フレーム) 通るため、同じ参照は 1 度だけ報告する。
    /// @note Console のリングバッファは 512 件しかなく、1 件が毎フレーム流れると他のログを押し出して「エラーが出ている」こと自体が見えなくなる。
    std::unordered_set<std::string> brokenRefReports; ///< 報告済みの壊れた参照。Init と UnloadAll で空にする。

    int flushGeneration = 0; ///< FlushFailed のたびに進む世代。失敗キャッシュを掃除した印。
    /// @brief 中身が変わるたびに進む。失敗キャッシュの掃除 (FlushFailed) とファイル変更による差し替え (ReloadPath) の両方で進める。
    int assetGeneration = 0; ///< アセットの中身が変わるたびに進む世代番号。派生キャッシュの再構築判定に使う。
    /// @note 定数初期化のメンバーだけで構成され、上位モジュールの静的初期化がどの順序で登録しても安全。
    VectorFieldObserver vectorFieldObserver; ///< 速度場アセットの寿命通知先。UnloadAll では消さない。
};

/// @brief AssetManager の状態への唯一の入口。初回呼び出しで生成され、静的初期化順に依存しない。
/// @return プロセス全体で共有される状態への参照。
[[nodiscard]] AssetManagerState& GetAssetManagerState() noexcept;

} // namespace fbzz::asset::detail
