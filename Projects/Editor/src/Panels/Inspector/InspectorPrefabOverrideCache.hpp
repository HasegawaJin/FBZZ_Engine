/// @file    InspectorPrefabOverrideCache.hpp
/// @brief   Inspector の Prefab Overrides ボタンが保持する差分一覧のキャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Editor/Prefab/PrefabOverrides.hpp>
#include <cstddef>
#include <string>

namespace fbzz::editor {

/// 選択中 Prefab インスタンスの差分一覧と、その鮮度判定用の鍵。InspectorPanel が所有し、パネルを作り直すと破棄される。
struct InspectorPrefabOverrideCache {
    std::string       guid;                                          ///< 差分を取ったインスタンスの GUID。
    std::string       sourceSnapshot;                                ///< 差分を取った時点の Prefab 元スナップショット。
    std::size_t       undoRevision = static_cast<std::size_t>(-1);   ///< 差分を取った時点の Undo リビジョン。
    PrefabOverrideSet set;                                           ///< 取得済みの差分。
    bool              valid = false;                                 ///< set が有効な取得結果か。
};

} // namespace fbzz::editor
