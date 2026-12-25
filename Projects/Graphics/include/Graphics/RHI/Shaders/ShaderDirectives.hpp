/// @file    ShaderDirectives.hpp
/// @brief   HLSL の前処理の指示行だけを読み取り、ファイルが変わるまで使い回す。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#pragma once
#include <Graphics/Api.hpp>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::renderer::shader_dependency {

/// @brief HLSL 1 ファイルのうち、include を追うのに要る部分。
struct ShaderDirectives {
    /// @brief `#` で始まる 1 行。
    struct Line {
        std::string name; ///< 指示の名前 (include・define・if など)。
        std::string text; ///< 名前より後ろの文字列。前後の空白は含まない。
    };
    std::string key; ///< `..` やリンクを解いた、ファイルごとに 1 つの名前。循環と重複を見分けるのに使う。
    std::vector<Line> lines; ///< 書かれた順の指示行。
};

/// @brief HLSL の指示行を返す。前回から変わっていなければ、読み直さずに前回の結果を返す。
/// @param[in] sourcePath 読むファイル。
/// @param[in] writeTime 呼び出し側が調べた、今の更新時刻。
/// @return 指示行。ファイルを開けなければ nullptr。
/// @note 変わったかどうかは、更新時刻と大きさで見分ける。どのスレッドから呼んでもよい。
/// @note 標準の PBR は約 100 個、2 万行のファイルを include する。CSO を 1 つ確かめるたびに全行を読むと約 17 ms かかり、実行中に初めて使うシェーダーで画面が止まる。
[[nodiscard]] FBZZ_GRAPHICS_API std::shared_ptr<const ShaderDirectives> ReadShaderDirectives(
    const std::filesystem::path& sourcePath, std::filesystem::file_time_type writeTime);

} // namespace fbzz::renderer::shader_dependency
