/// @file    StandaloneShaders.hpp
/// @brief   単体実行で指定されたシェーダーの起動時準備と終了時の解放。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once

#include <Engine/Api.hpp>
#include <filesystem>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::scene {

/// @brief プロジェクトの任意の起動設定を、描画を準備するスレッドで適用する。
/// @param[in] resources 今回の実行で使うリソース管理先。
/// @param[in] manifest 起動時に読む設定ファイル。
FBZZ_ENGINE_API void PrepareStandaloneShaders(renderer::ResourceManager& resources, const std::filesystem::path& manifest);

/// @brief 指定した実行環境で共有していたシェーダー判定を破棄する。
/// @param[in] resources 終了する実行環境のリソース管理先。
FBZZ_ENGINE_API void ReleaseStandaloneShaders(renderer::ResourceManager& resources);

namespace render_extraction_detail {

/// @brief 今回の単体実行に限り、ファイルの外部編集がないものとして判定結果を保持する。
/// @param[in] resources 判定結果を共有するリソース管理先。
void EnableStaticShaderMetadata(renderer::ResourceManager& resources);

}

}
