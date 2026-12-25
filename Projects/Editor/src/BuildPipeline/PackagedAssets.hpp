/// @file    PackagedAssets.hpp
/// @brief   Assets のどのファイルを配布物に入れるかの判定。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <filesystem>

namespace fbzz::editor {

/// @brief 配布物に入れないファイルか判定する。
/// @param[in] relative Assets/ からの相対パス。
/// @return 入れないなら true。
/// @note .hlsl / .hlsli を残すのは、ShaderDependencyTracker が本体または include 先を見失うと CSO を stale と判定し、実行時の再コンパイルへ落ちるため。.meta を残すのは、AssetDatabase の GUID 索引が .meta から作られ、落とすと guid: 参照がすべて切れるため。
/// @note 配布物の作成とアセット検査が同じ判定を使う。規則を分けると、配布しない作業ファイルを «使っていない素材» として挙げてしまう。
[[nodiscard]] bool IsEditorOnlyAsset(const std::filesystem::path& relative);

} // namespace fbzz::editor
