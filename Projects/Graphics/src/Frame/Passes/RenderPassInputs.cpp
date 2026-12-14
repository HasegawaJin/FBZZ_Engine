/// @file    RenderPassInputs.cpp
/// @brief   パス文脈の不変シーン入力 (RenderPassInputs) の読み取りの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include <Graphics/Frame/Passes/Context/RenderPassInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>

namespace fbzz::renderer {

const RenderEnvironmentInput& RenderPassInputs::Environment() const
{
    // 環境 (空・雲・水中などの設定) の入力を返す。描画入力が無いときは、空の入力を返して呼び出し側が null を気にしなくてよいようにする。
    static const RenderEnvironmentInput empty;
    return renderInputs ? renderInputs->View().environment : empty;
}

} // namespace fbzz::renderer
