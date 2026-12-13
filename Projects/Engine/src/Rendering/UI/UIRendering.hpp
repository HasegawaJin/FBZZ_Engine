/// @file    UIRendering.hpp
/// @brief   UI の描画処理が共有する Canvas 状態と内部インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#pragma once

#include <Engine/Rendering/UI/UISystem.hpp>
#include <Graphics/RHI/Commands/RenderLayer.hpp>
#include <cstddef>

namespace fbzz::asset { struct UIThemeStyle; }
namespace fbzz::renderer { struct DrawCall; }

namespace fbzz::scene {
struct UIButton;
struct UIImage;
struct UIText;

namespace ui_runtime_detail {
struct Rect;
struct UITransform2D;
}

namespace ui_render_detail {

/// @brief 画像と短い文字列が同じ貸出列を再利用できる容量。通常の四角形なら 21 文字分。
inline constexpr uint32_t SMALL_UI_VERTEX_CAPACITY = 128;

struct CanvasDrawContext {
    renderer::IRenderContext& device;
    renderer::ResourceManager& resources;
    UISystemContext& context;
    const math::Matrix4& canvasToClip;
    renderer::ResourceHandle<renderer::PipelineStateTag> pipelineState;
    renderer::RenderLayer layer;
};

/// @note マスクの半平面と 180 度以下の扇形は、同じ凸多角形クリップを使う。
inline constexpr int MAX_CLIP_POLYGON_VERTICES = 32;

struct ClipVertex {
    math::Vector2 position;
    math::Vector2 uv;
    math::Vector4 color{ 1.0f, 1.0f, 1.0f, 1.0f };
};

/// @note dot(position - point, normal) >= 0 側を残す。入出力の頂点は同じ座標系で扱う。
int ClipHalfPlane(const ClipVertex* input, int vertexCount, const math::Vector2& point,
    const math::Vector2& normal, ClipVertex* output, int outputCapacity);
/// @note 頂点は Canvas 空間。描画側の Mask / Scroll View の全半平面を適用する。
int ClipPolygonToPlanes(const std::vector<UIClipPlane>& planes, const ClipVertex* input,
    int vertexCount, ClipVertex* output, int outputCapacity);
/// @return スタックへ積んだ面の数。呼び出し側が子孫の描画後に取り除く。
std::size_t PushClipRect(std::vector<UIClipPlane>& planes, const ui_runtime_detail::Rect& rect, float rotationZ);

void PrepareUIResources(UISystemContext& context, renderer::ResourceManager& resources);
UIMaterialBinding* ResolveUIMaterial(UISystemContext& context, renderer::ResourceManager& resources,
    const std::string& materialPath);
/// @note テキストは firstTextureSlot = 1 を渡し、スロット 0 をフォントアトラス用に確保する。
void BindUIMaterial(const CanvasDrawContext& draw, const UIMaterialBinding& binding,
    renderer::DrawCall& drawCall, std::size_t firstTextureSlot);
void ApplyUIMaterialOverrides(renderer::ResourceManager& resources, UIMaterialBinding& binding,
    const UIImage& image, renderer::DrawCall& drawCall);
renderer::FontAtlas& GetOrLoadFontAtlas(const std::string& basePath, float rasterPixelHeight,
    UISystemContext& context, renderer::ResourceManager& resources);

/// @brief 画像 1 枚の描画に要る、要素・画像・ボタン・配置・透明度・テーマ。
struct ImageElementRequest {
    GameObject& element; ///< 画像を持つ要素。矩形の解決とボタンの操作状態の参照に使う。
    UIImage& image; ///< 描く画像。ボタンの状態別スプライトと解決済みテクスチャをここへ反映する。
    const UIButton* button; ///< 同じ要素の UIButton。無ければ null。
    const ui_runtime_detail::UITransform2D& transform; ///< 要素の配置 (押下中の沈みを反映済み)。
    float groupOpacity; ///< 上位の UICanvasGroup を掛け合わせた透明度。
    const asset::UIThemeStyle* theme; ///< Canvas のテーマ。無ければ null。
};

void DrawImageElement(const CanvasDrawContext& draw, const ImageElementRequest& request);
void SubmitSolidQuad(const CanvasDrawContext& draw, const math::Vector2& position, const math::Vector2& size,
    const math::Vector4& color, float rotationZ = 0.0f);
void DrawTextElement(const CanvasDrawContext& draw, const UIText& text,
    const ui_runtime_detail::UITransform2D& transform, float groupOpacity, const asset::UIThemeStyle* theme);

} // namespace ui_render_detail
} // namespace fbzz::scene
