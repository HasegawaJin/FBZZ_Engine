/// @file    AssetTypeFilter.hpp
/// @brief   Asset Browser の種別フィルター (Scene / Material / Texture など) の定義と、種別・拡張子への対応。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace fbzz::editor {

/// @brief Asset Browser の種別フィルター。
/// @note Unreal の Filters と同じく複数タイプを同時に有効化できる。All は「絞り込みなし」を表す番兵で、
/// @note マスクのビットとしては使わない。
/// @note Skeleton は無い。.skel は ShouldDisplayEntry が生成物として隠すため、フィルタに出しても 0 件になる。
enum class AssetTypeFilter { All = 0, Scene, Material, Script, Texture, Audio, Mesh, Shader, Prefab,
                             Animation, Asset, InstanceSet, COUNT };

/// @brief フィルターの表示名。
/// @param[in] type 調べるフィルター。
/// @return フィルターチップとメニューに出す文字列。All と範囲外は "All"。
[[nodiscard]] const char* AssetTypeFilterLabel(AssetTypeFilter type);

/// @brief フィルターが拾うアセット種別の並びを返す (一覧の判定と索引の絞り込みが共有する表)。
/// @param[in] type 調べるフィルター。All と InstanceSet 以外の範囲外は空を返す。
/// @return 静的に確保した配列への view。呼び出し側は所有しない。InstanceSet は DataAsset だけを返す (中身での判定は MatchesAssetTypeFilter)。
[[nodiscard]] std::span<const asset::AssetKind> KindsOfAssetTypeFilter(AssetTypeFilter type);

/// @brief フィルター 1 つが拾う拡張子の列。
/// @param[in] type 調べるフィルター。
/// @return KindsOfAssetTypeFilter の各種別の拡張子 (小文字・ドット付き)。All は空。
/// @note 索引 (AssetSearch) へ渡して先に絞ると、全件を一覧項目にしてから捨てるより候補を大幅に減らせる。
[[nodiscard]] std::vector<std::string> ExtensionsForAssetTypeFilter(AssetTypeFilter type);

/// @brief 有効なフィルターすべての拡張子を連結する。
/// @param[in] mask bit N (N >= 1) = AssetTypeFilter N が有効なビット集合。0 は絞り込みなし。
/// @return 有効なフィルターの拡張子を、フィルターの宣言順に連結した列。mask が 0 なら空。重複は除かない。
[[nodiscard]] std::vector<std::string> ExtensionsForAssetTypeFilterMask(uint32_t mask);

/// @brief ファイル 1 件が、フィルター 1 つに当てはまるか。
/// @param[in] type          調べるフィルター。
/// @param[in] kind          ファイルの拡張子から引いたアセット種別。
/// @param[in] isInstanceSet ファイルの中身が InstanceSet か。InstanceSet フィルターだけが見る。
/// @param[in] path          ファイルのパス。InstanceSet フィルターは Assets/Terrain/Scatter/Painted/ 配下を除くために見る。
/// @return 当てはまれば true。KindsOfAssetTypeFilter が空のフィルター (All) は常に true。
[[nodiscard]] bool MatchesAssetTypeFilter(AssetTypeFilter type, asset::AssetKind kind, bool isInstanceSet,
                                          const std::string& path);

/// @brief ファイルの中身を先頭と末尾だけ読んで、InstanceSet か判定する。
/// @param[in] path ファイルの絶対パス。.terrainpaint と .meshinstances は中身を読まずに true。
/// @return トップレベルの type が InstanceSet なら true。読めない・空なら false。
/// @note 配置を全部読まないよう、先頭と末尾の 4 KiB だけを見る。ネイティブの書き出しは type を配列の前か末尾に置く。
[[nodiscard]] bool IsInstanceSetFile(const std::string& path);

} // namespace fbzz::editor
