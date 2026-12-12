/// @file    RenderGraphAccess.hpp
/// @brief   描画パスが申告する資源アクセスの軽量な宣言型。
/// @author  Hasegawa Jin
/// @date    2026-10-30
#pragma once
#include <string>

namespace fbzz::renderer {

enum class RenderResourceUsage {
    Read,
    Write,
    ReadWrite
};

enum class RenderResourceAccessPurpose {
    UNSPECIFIED,
    BUILD_INPUT,
    AS_WRITE,
    TRACE_READ,
    SHADER_READ,
    /// 描画先の色の面だけをシェーダーが読む。深度の面は前のパスが残した使い方のまま (描画先として深度テストに使える)。
    COLOR_READ,
    /// 描画先の深度の面だけをシェーダーが読む。色の面は前のパスが残した使い方のまま。
    DEPTH_READ,
    UAV,
    /// 書き手が居なくても Plan を失敗させない読み (ブラックボードの任意読み)。書き手が有れば順序は守る。
    OPTIONAL_READ
};

struct RenderResourceAccess {
    std::string name;  ///< アクセスするリソース名。
    RenderResourceUsage usage = RenderResourceUsage::Read;  ///< 読み・書き・読み書きの別。
    RenderResourceAccessPurpose purpose = RenderResourceAccessPurpose::UNSPECIFIED;  ///< アクセスの目的。
};

} // namespace fbzz::renderer
