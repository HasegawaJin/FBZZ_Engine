/// @file    WaterfallFluidBake.hpp
/// @brief   接続された滝の Bake の進捗と Editor 操作。
/// @author  Hasegawa Jin
/// @date    2026-11-11
#pragma once
#include <string>
#include <string_view>

namespace fbzz::editor {
struct EditorContext;
class OperatorRegistry;

void RegisterWaterfallFluidOperators(OperatorRegistry& registry);
void PollWaterfallFluidBake(EditorContext& ctx);
[[nodiscard]] std::string WaterfallFluidBakeStatus(std::string_view node);
} // namespace fbzz::editor
