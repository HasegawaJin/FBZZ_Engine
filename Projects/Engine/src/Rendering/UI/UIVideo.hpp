/// @file    UIVideo.hpp
/// @brief   UI 画像の動画フレームを取得し、ビューの寿命に合わせて破棄する。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#pragma once
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <string>

namespace fbzz::renderer { class ResourceManager; }
namespace fbzz::scene {
struct UISystemContext;

void BeginUIVideoFrame(UISystemContext& context, uint64_t sceneGeneration, bool playing);
void EndUIVideoFrame(UISystemContext& context);
[[nodiscard]] renderer::ResourceHandle<renderer::TextureTag> ResolveUIVideoFrame(
    UISystemContext& context, renderer::ResourceManager& resources, const std::string& path);
} // namespace fbzz::scene
