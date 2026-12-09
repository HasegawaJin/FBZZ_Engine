/// @file    WorldPartitionManifest.hpp
/// @brief   検証とバージョン管理を伴うワールドセルの内容と依存関係の保存。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/World/WorldCell.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::scene {

/// @brief セルが依存するアセット 1 件。
struct WorldPartitionDependency {
    std::string typeName; ///< 依存先の型名。
    std::string reference; ///< 依存先の参照 (アセットのパスまたは ID)。
    /// @brief 型名と参照の組どうしを比較する。
    bool operator==(const WorldPartitionDependency&) const = default;
};

/// @brief マニフェスト上のセル 1 つ。
struct WorldPartitionCell {
    WorldCellId id; ///< セルの座標。
    WorldCellBounds bounds; ///< セルの XZ 範囲を含む境界 (ワールド空間 [m])。
    uint64_t revision = 1; ///< セルの内容の版番号。1 以上。
    std::string nearPath; ///< プロジェクトルートから解決する、正規化済みの Assets/... 相対パス。
    std::string hlodPath; ///< 空の場合、このセルには遠距離表現がない。
    std::vector<WorldPartitionDependency> dependencies; ///< このセルが読み込み時に必要とするアセット。
};

/// @brief ワールドをセルへ分割した構成の一覧 (マニフェスト)。
struct WorldPartitionManifest {
    WorldCellGrid grid; ///< セル格子。
    uint64_t revision = 1; ///< マニフェストの版番号。1 以上。
    std::vector<WorldPartitionCell> cells; ///< セルの一覧。
    std::vector<std::string> sourceInstanceIds; ///< 制作時の元階層の ID。常駐セルの公開前に退役するのは Play の複製内だけ。
};

/// @note 形状の境界は所属セルの外まで広がり得る。XZ の所属は格子と ID で決まる。
[[nodiscard]] FBZZ_ENGINE_API bool ValidateWorldPartitionManifest(
    const WorldPartitionManifest& manifest, std::string& diagnostic);
/// @return 失敗時は out を変更しない。uint64 の版は十進数の TOML 文字列として保持する。
[[nodiscard]] FBZZ_ENGINE_API bool SerializeWorldPartitionManifest(
    const WorldPartitionManifest& manifest, std::string& out, std::string& diagnostic);
/// @return 未対応の版、不正なパス、重複セル、不正範囲の場合は out を変更しない。
[[nodiscard]] FBZZ_ENGINE_API bool DeserializeWorldPartitionManifest(
    std::string_view text, WorldPartitionManifest& out, std::string& diagnostic);
/// @brief ファイルからマニフェストを読み込む。
/// @param[in] path マニフェストのパス。
/// @param[out] out 読み込んだマニフェスト。失敗時は未変更。
/// @param[out] diagnostic 失敗の理由。
/// @return 読み込めて検証を通れば true。
[[nodiscard]] FBZZ_ENGINE_API bool LoadWorldPartitionManifest(
    std::string_view path, WorldPartitionManifest& out, std::string& diagnostic);
/// @note アトミックな置き換えにより、検証や書き込みに失敗しても保存済みのマニフェストが残る。
[[nodiscard]] FBZZ_ENGINE_API bool SaveWorldPartitionManifest(
    std::string_view path, const WorldPartitionManifest& manifest, std::string& diagnostic);

}
