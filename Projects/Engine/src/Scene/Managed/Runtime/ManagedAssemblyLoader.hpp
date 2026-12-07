/// @file    ManagedAssemblyLoader.hpp
/// @brief   Host への接続とゲームアセンブリの世代・型カタログを持つマネージドランタイムの非公開状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct HINSTANCE__;

namespace fbzz::scene {

/// @brief 1 世代のアセンブリが宣言する Script 型の情報。確定済み (applied) と候補 (candidate) と保持世代の記録で同じ形を使う。
struct ManagedGenerationCatalog {
    std::vector<std::string> types; ///< 確定した型キー。候補の型一覧は LoadCandidate の出力引数で渡すので、候補側では空のまま。
    std::unordered_map<std::string, bool> executeAlways; ///< 型キーごとの、編集中も Update を実行するか。
    std::unordered_map<std::string, std::string> sourceNames; ///< 型キーごとの C# 側のクラス名。
    std::unordered_map<std::string, std::string> sources; ///< 型キーごとのソース位置の JSON。
    std::unordered_map<std::string, std::string> schemas; ///< 型キーごとの、受動的な既定値を含むスキーマの JSON。
    std::unordered_map<std::string, int> executionOrders; ///< 型キーごとの実行順。
    std::unordered_map<std::string, std::vector<std::string>> requiredComponents; ///< 型キーごとの必須 Component 名。
    std::unordered_map<std::string, uint32_t> gizmoCallbacks; ///< 未登録型は metadata 非対応の Host として従来の draw query を行う。値 0 は両 callback の不在を表す。
    std::unordered_map<std::string, uint32_t> lifecycleCallbacks; ///< 対応印のない旧 Host は登録せず、不在 mask と未知の情報を区別する。
    std::filesystem::path assemblyPath; ///< この世代を読み込んだアセンブリの絶対パス。保持世代の複製に使う。
    bool internalMode = false; ///< 内部用 (cs-internal) として読み込んだか。

    /// @brief 型キーごとの表を空にする。`types`・`assemblyPath`・`internalMode` は変更しない。
    void ClearTables()
    {
        executeAlways.clear();
        sourceNames.clear();
        sources.clear();
        schemas.clear();
        executionOrders.clear();
        requiredComponents.clear();
        gizmoCallbacks.clear();
        lifecycleCallbacks.clear();
    }
};

/// @brief Host の接続、世代番号、型カタログ、保持世代 (lease)、退役待ちの世代を持つ。
/// @note Editor のメインスレッドだけが触る。Host を呼ぶ手順 (LoadCandidate/Publish/Retire) は ManagedScriptRuntime が行う。
struct ManagedAssemblyLoader {
    HINSTANCE__* hostModule = nullptr; ///< 読み込んだ Host DLL。
    std::filesystem::path hostDirectory; ///< Host を読み込んだフォルダー。
    ManagedBridgeDispatch dispatch = nullptr; ///< Host の Dispatch 関数。未初期化は nullptr。
    std::thread::id mainThread = std::this_thread::get_id(); ///< Host を呼べる唯一のスレッド。
    uint64_t generation = 0; ///< 現在確定している世代。0 は未読み込み。
    uint64_t nextGeneration = 1; ///< 次に候補へ振る世代番号。
    bool collectionPending = false; ///< 直近の候補読み込みが旧世代の GC 完了待ちで拒否されたか。
    ManagedGenerationCatalog applied; ///< 確定済みの型カタログ。
    ManagedGenerationCatalog candidate; ///< 読み込み済みで未確定の候補の型カタログ。
    std::unordered_map<uint64_t, ManagedGenerationCatalog> generationMetadata; ///< 世代ごとの型カタログの記録。保持世代の再有効化と Play 用の複製に使う。
    std::unordered_map<uint64_t, uint32_t> generationLeases; ///< 世代ごとの native 側 lease 数。
    std::unordered_set<uint64_t> deferredRetirements; ///< Scene 外の Undo/preview 個体も所有するため、最後の Adapter の解放まで旧世代の退役を遅らせる。

    /// @brief 候補を確定済みへ移し、世代の記録を更新する。
    /// @param[in] newGeneration 確定する世代。
    /// @param[in] types 確定する型キーの一覧。
    void CommitCandidate(uint64_t newGeneration, const std::vector<std::string>& types)
    {
        generation = newGeneration;
        applied = candidate;
        applied.types = types;
        generationMetadata.insert_or_assign(newGeneration, applied);
    }
};

}
