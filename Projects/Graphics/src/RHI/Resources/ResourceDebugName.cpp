/// @file    ResourceDebugName.cpp
/// @brief   GPU 資源の既定のデバッグ名の組み立て。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <Graphics/RHI/Resources/ResourceDebugName.hpp>

namespace fbzz::renderer {

std::string MakeResourceDebugName(std::string_view kind, std::string_view file, int line)
{
    // コンパイラーが渡すパスはフォルダーから始まる。一覧で読めるよう、ファイル名だけを残す。
    const std::size_t separator = file.find_last_of("/\\");
    if (separator != std::string_view::npos) {
        file.remove_prefix(separator + 1);
    }

    std::string name(kind);
    name += " (";
    name += file;
    name += ':';
    name += std::to_string(line);
    name += ')';
    return name;
}

} // namespace fbzz::renderer
