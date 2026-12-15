/// @file    EngineAssetPath.hpp
/// @brief   SDK が提供する Engine アセットの探索と相対パス解決。
/// @author  Hasegawa Jin
/// @date    2026-09-02
#pragma once
#include <Engine/Api.hpp>
#include <filesystem>

namespace fbzz::util {

/// @note Structured は配布先の Data/Content/EngineAssets、開発時は SDK 等が提供する Engine アセットのルート。
/// @note 見つからない場合は空パスを返す。プロセス内で一度だけ解決する。
FBZZ_ENGINE_API const std::filesystem::path& EngineAssetRoot();

/// @note "Assets/..." 相対パスを実ファイルへ解決する。
/// @note カレントディレクトリ、Structured 以外ではその祖先、最後に EngineAssetRoot() を順に探索し、
/// @note どこにも実体が無ければ requested をそのまま返す。
[[nodiscard]] FBZZ_ENGINE_API std::filesystem::path ResolveEngineAssetPath(const std::filesystem::path& requested);

} // namespace fbzz::util
