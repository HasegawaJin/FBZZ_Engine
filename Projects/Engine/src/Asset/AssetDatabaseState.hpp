/// @file    AssetDatabaseState.hpp
/// @brief   AssetDatabase が持つ GUID 索引状態を 1 つの構造体にまとめた内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Engine/Asset/AssetDatabase.hpp>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::asset::detail {

/// @brief AssetDatabase の全状態を 1 か所にまとめた構造体。
/// @note Engine DLL の内部専用。公開 API (AssetDatabase) は GetAssetDatabaseState() 越しに読み書きする。
/// @note mutex を含むためコピー・ムーブ不可。再初期化は構造体の差し替えではなく、Init / Shutdown が各フィールドを個別に畳む。
/// @note Stage 1 ではプロセスに 1 つだけ。セッション単位の複数化は後続段階で扱う。
struct AssetDatabaseState {
    /// @note 双方向インデックス。キーは正規化 (小文字ドライブ + '/' 区切り) した絶対パス。
    std::unordered_map<std::string, std::string> guidToPath; ///< GUID (小文字) からプロジェクトアセットの絶対パスを引く索引。
    std::unordered_map<std::string, std::string> pathToGuid; ///< プロジェクトアセットの正規化絶対パスから GUID を引く索引。
    /// @brief 不変の Engine アセットはプロジェクトのインデックスと書き戻しファイルの対象外。
    std::unordered_map<std::string, std::string> sharedGuidToPath; ///< GUID から読み取り専用 Engine アセットの絶対パスを引く索引。
    std::unordered_map<std::string, std::string> sharedPathToGuid; ///< 読み取り専用 Engine アセットの絶対パスから GUID を引く索引。
    std::unordered_set<std::string> ambiguousSharedGuids; ///< Engine アセット内で複数ファイルが名乗っていて解決できない GUID の集合。
    /// @note リネーム直後に開いている Scene が旧パスを保持していても、保存時に GUID 化できるよう
    /// @note 旧パスを一時的に GUID へ解決する。新しいアセットが同じ場所へ作られたら消費する。
    std::unordered_map<std::string, std::string> movedPathAliases; ///< 移動・改名前の旧パスから GUID を引く一時エイリアス。
    std::mutex  mutex; ///< 索引の全フィールドを守る排他。Init は登録中ずっと保持する。
    uint64_t    revision = 0; ///< 索引が変わるたびに進む版番号。Shutdown を跨いでも巻き戻さない。
    uint64_t    unrelatedInsertions = 0; ///< 直接指定した .mesh の解決先に影響しない索引追加の累計。revision と同じ寿命。
    bool        initialized = false; ///< Init 済みで Shutdown 前か。
    std::string assetsRoot; ///< Init に渡された Assets ルート (末尾 '/' 付き正規化)。Shutdown では消さない。
    std::string sharedAssetsRoot; ///< 読み取り専用 Engine Assets ルート (末尾 '/' 付き正規化)。
    /// @note 索引が最後の書き出し以降に変わったか。FlushIndexFile が見る。
    bool        indexDirty = false; ///< 索引が最後の書き出し以降に変わったか。
    /// @note 先勝ちで弾いた重複の記録。修復ツールと通知バーが読む。
    std::vector<AssetDatabase::GuidConflict> conflicts; ///< 先勝ちで弾いた GUID 重複の記録。
};

/// @brief AssetDatabase の状態への唯一の入口。初回呼び出しで生成され、静的初期化順に依存しない。
/// @return プロセス全体で共有される状態への参照。
[[nodiscard]] AssetDatabaseState& GetAssetDatabaseState() noexcept;

/// @brief 直接指定した .mesh の探索先が変わり得る索引の版。GUID 参照では通常の Revision を使う。
[[nodiscard]] uint64_t DirectMeshPathRevision();

} // namespace fbzz::asset::detail
