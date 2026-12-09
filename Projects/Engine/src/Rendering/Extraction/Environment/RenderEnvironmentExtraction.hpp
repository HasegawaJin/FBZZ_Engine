/// @file    RenderEnvironmentExtraction.hpp
/// @brief   環境描画の水中設定と雲の抽出。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Graphics/Frame/View/Lighting/RenderEnvironment.hpp>

namespace fbzz::scene { struct RenderViewInputs; }

namespace fbzz::scene::environment_extraction_detail {

renderer::RenderUnderwaterInput EvaluateUnderwaterInfo(const RenderViewInputs& context);
renderer::RenderCausticsInput FindCausticsSource(RenderViewInputs& context);
void ExtractCloud(RenderViewInputs& context, renderer::RenderEnvironmentInput& environment);

} // namespace fbzz::scene::environment_extraction_detail
