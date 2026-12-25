/// @file    RuntimeWarmup.hpp
/// @brief   ゲームの途中で初めて使うプレハブとシェーダーを、プロジェクトの設定に従って先に読み込む。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#pragma once
#include <Engine/Api.hpp>

#include <filesystem>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::scene {

/// @brief プロジェクトの根から見た、先読みの設定ファイルの場所。
inline constexpr const char* RUNTIME_WARMUP_FILE = "Assets/Shaders/RuntimeWarmup.toml";

/// @brief 設定が挙げるプレハブ (メッシュと材質) とシェーダーを読み込む。個別の失敗は警告だけを残し、使うときに読み直す。
/// @param[in] resources 今回の実行で使うリソース管理先。
/// @param[in] manifest 設定ファイル。無ければ何もしない。
/// @note 描画を準備するスレッドで呼ぶ。
/// @note static_shader_metadata は使わない。シェーダーを書き換えながら試す Editor からも呼ぶため。
FBZZ_ENGINE_API void WarmRuntimeAssets(renderer::ResourceManager& resources, const std::filesystem::path& manifest);

}
