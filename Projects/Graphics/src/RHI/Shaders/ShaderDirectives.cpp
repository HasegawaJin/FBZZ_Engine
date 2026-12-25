/// @file    ShaderDirectives.cpp
/// @brief   HLSL の指示行の読み取りと、読み取った結果の控え。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include <Graphics/RHI/Shaders/ShaderDirectives.hpp>
#include <Graphics/RHI/Shaders/ShaderDependencyTracker.hpp>

#include <cstdint>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace fbzz::renderer::shader_dependency {
namespace {

/// @brief 1 ファイル分の控えと、読んだときのファイルの状態。
struct RememberedFile {
    std::filesystem::file_time_type writeTime; ///< 読んだときの更新時刻。
    std::uintmax_t size = 0; ///< 読んだときの大きさ [byte]。
    std::shared_ptr<const ShaderDirectives> directives; ///< 読み取った指示行。
};

/// @brief 読んだことのあるファイルの控え。メインスレッドと描画スレッドの両方がシェーダーを読み込む。
struct RememberedFiles {
    std::mutex mutex; ///< files を守る。
    std::unordered_map<std::wstring, RememberedFile> files; ///< 呼び出し側が渡したパスから引く控え。
};

RememberedFiles& Remembered()
{
    static RememberedFiles remembered;
    return remembered;
}

} // namespace

std::shared_ptr<const ShaderDirectives> ReadShaderDirectives(
    const std::filesystem::path& sourcePath, const std::filesystem::file_time_type writeTime)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(sourcePath, error);
    if (error) {
        return nullptr;
    }

    // 更新時刻も大きさも同じなら、前回の結果を使う。
    auto& remembered = Remembered();
    const std::scoped_lock lock(remembered.mutex);
    const auto found = remembered.files.find(sourcePath.native());
    if (found != remembered.files.end() && found->second.writeTime == writeTime && found->second.size == size) {
        return found->second.directives;
    }

    // 初めて読むか、変わったファイルだけを開いて、`#` で始まる行を取り出す。
    std::ifstream source(sourcePath);
    if (!source.is_open()) {
        return nullptr;
    }
    auto directives = std::make_shared<ShaderDirectives>();
    const auto canonical = std::filesystem::weakly_canonical(sourcePath, error);
    directives->key = (error ? sourcePath.lexically_normal() : canonical).generic_string();
    std::string line;
    while (std::getline(source, line)) {
        std::string_view text = detail::Trim(line);
        if (text.empty() || text.front() != '#') {
            continue;
        }
        text.remove_prefix(1);
        const auto name = detail::TakeIdentifier(text);
        directives->lines.push_back({std::string(name), std::string(detail::Trim(text))});
    }
    remembered.files.insert_or_assign(sourcePath.native(), RememberedFile{writeTime, size, directives});
    return directives;
}

} // namespace fbzz::renderer::shader_dependency
