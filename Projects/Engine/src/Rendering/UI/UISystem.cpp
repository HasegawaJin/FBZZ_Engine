/// @file    UISystem.cpp
/// @brief   CPU で確定した UI 矩形の GPU 描画と互換呼び出しの接続。
/// @author  Hasegawa Jin
/// @date    2026-05-23

#include "UIRendering.hpp"
#include "UIVideo.hpp"
#include "../../Scene/Systems/UI/UIRuntimeGeometry.hpp"

#include <Graphics/Frame/View/Camera.hpp>
#include <algorithm>
#include <vector>

namespace fbzz::scene {
namespace {

using namespace ui_runtime_detail;
using namespace ui_render_detail;

struct CanvasRuntimeState {
    math::Matrix4 canvasToClip = math::Matrix4::Identity();
    renderer::ResourceHandle<renderer::PipelineStateTag> pipelineState;
    renderer::RenderLayer layer = renderer::RenderLayer::OVERLAY_LAYER;
};

void BeginUIFrame(UISystemContext& context)
{
    // 呼び出しごとにクリップ階層を空の状態から始める。
    context.clipPlanes.clear();
}

CanvasRuntimeState BuildCanvasRuntimeState(const UICanvas& canvas,
                                           const GameObject& canvasObject,
                                           const UIRenderView& view,
                                           const UISystemContext& context)
{
    CanvasRuntimeState state{};

    // ワールド空間のキャンバス。
    if (canvas.renderMode == UIRenderMode::WorldSpace) {
        const float worldUnitsPerPixel = canvas.worldScale;

        math::Matrix4 pixelToLocal = math::Matrix4::Identity();
        pixelToLocal.m[0][0] =  worldUnitsPerPixel;
        pixelToLocal.m[1][1] = -worldUnitsPerPixel;
        pixelToLocal.m[0][3] = -canvas.canvasWidth  * 0.5f * worldUnitsPerPixel;
        pixelToLocal.m[1][3] =  canvas.canvasHeight * 0.5f * worldUnitsPerPixel;

        // Canvas が子 GO に置かれることがあるので worldPosition を使う。
        // faceCamera は向きだけカメラ姿勢で上書きする (位置は追従したまま正対する)。
        const math::Quaternion canvasRotation =
            canvas.faceCamera ? view.cameraWorldRot : canvasObject.transform.worldRotation;
        const math::Matrix4 worldMatrix = math::Matrix4::TRS(
            canvasObject.transform.worldPosition - canvasRotation * math::Vector3::FORWARD * canvas.surfaceOffset,
            canvasRotation,
            math::Vector3::ONE
        );

        state.canvasToClip = view.viewProjection * worldMatrix * pixelToLocal;
        state.pipelineState = canvas.depthMode == UICanvasDepthMode::ALWAYS_ON_TOP ? context.pso : context.worldPso;
        state.layer = renderer::RenderLayer::TRANSPARENT_LAYER;
        return state;
    }

    // 指定カメラへ投影するスクリーン空間のキャンバス。
    if (canvas.renderMode == UIRenderMode::ScreenSpaceCamera) {
        // Canvas をカメラ前方 planeDistance に置いてカメラ向きで固定する。
        // Overlay と同じスクリーン UI に深度テストを足す用途。マウス座標系は Overlay と同じ。
        const float worldUnitsPerPixel = canvas.worldScale;

        math::Matrix4 pixelToLocal = math::Matrix4::Identity();
        pixelToLocal.m[0][0] =  worldUnitsPerPixel;
        pixelToLocal.m[1][1] = -worldUnitsPerPixel;
        pixelToLocal.m[0][3] = -canvas.canvasWidth  * 0.5f * worldUnitsPerPixel;
        pixelToLocal.m[1][3] =  canvas.canvasHeight * 0.5f * worldUnitsPerPixel;

        // カメラ前方ベクトル: worldRot * (0, 0, 1)
        const math::Vector3 cameraForward = view.cameraWorldRot * math::Vector3{ 0.0f, 0.0f, 1.0f };
        const math::Vector3 canvasWorldPosition = view.cameraWorldPos + cameraForward * (canvas.planeDistance - canvas.surfaceOffset);
        const math::Matrix4 worldMatrix = math::Matrix4::TRS(
            canvasWorldPosition, view.cameraWorldRot, math::Vector3::ONE);

        state.canvasToClip = view.viewProjection * worldMatrix * pixelToLocal;
        // 深度テストあり (3D オブジェクトに遮蔽可)
        state.pipelineState = canvas.depthMode == UICanvasDepthMode::ALWAYS_ON_TOP ? context.pso : context.worldPso;
        state.layer = renderer::RenderLayer::TRANSPARENT_LAYER;
        return state;
    }

    // ScreenSpaceOverlay (デフォルト)
    float visibleCanvasWidth = 1.0f;
    float visibleCanvasHeight = 1.0f;
    ResolveScreenSpaceCanvasArea(canvas, view.viewportWidth, view.viewportHeight,
                                 visibleCanvasWidth, visibleCanvasHeight);

    state.canvasToClip = math::Matrix4::Orthographic(
        0.0f, visibleCanvasWidth,
        visibleCanvasHeight, 0.0f,
        0.0f, 1.0f);
    state.pipelineState = context.pso;
    state.layer = renderer::RenderLayer::OVERLAY_LAYER;
    return state;
}

/// @name デバッグ表示
/// @note 矩形・アンカー・ピボットを白テクスチャの細い四角で重ねる。
/// @note 描くのは RectFromTransform が返した矩形そのもの。別に計算した図だと、ずれたときに
/// @note 「表示のバグ」なのか「判定のバグ」なのか分からない。
void SubmitDebugRect(const CanvasDrawContext& draw,
                     const math::Vector2& position,
                     const math::Vector2& size,
                     const math::Vector4& color,
                     float thickness)
{
    const auto drawEdge = [&](float left, float top, float width, float height) {
        if (width <= 0.0f || height <= 0.0f) {
            return;
        }
        SubmitSolidQuad(draw, { left, top }, { width, height }, color);
    };
    drawEdge(position.x, position.y, size.x, thickness);
    drawEdge(position.x, position.y + size.y - thickness, size.x, thickness);
    drawEdge(position.x, position.y, thickness, size.y);
    drawEdge(position.x + size.x - thickness, position.y, thickness, size.y);
}

void SubmitDebugMarker(const CanvasDrawContext& draw,
                       const math::Vector2& point,
                       const math::Vector4& color,
                       float radius)
{
    SubmitSolidQuad(draw, { point.x - radius, point.y - radius }, { radius * 2.0f, radius * 2.0f }, color);
}

/// @name レンダリング
/// @note 選択中の要素の矩形を、選択マスクへ白で塗る。
/// @note sortOrder を無視するのは、マスクが被覆だけを表すので重なりの前後が結果に出ないため。
/// @note 絵ではなく矩形を塗るのは、アルファでシルエットを取ると暗い絵や絵を持たない
/// @note Mask / Scroll View がマスクに出ないため。
void SubmitSelectionMaskRecursive(GameObject& element,
                                  const UITransform2D& parentTransform,
                                  const CanvasDrawContext& draw,
                                  const std::function<bool(GameObject&)>& isSelected,
                                  bool applySelfTransform)
{
    if (!element.activeInHierarchy()) {
        return;
    }

    const UITransform2D elementTransform = applySelfTransform
        ? ComposeUITransform(parentTransform, element.transform, parentTransform.parentSize)
        : parentTransform;
    const Rect rect = RectFromTransform(element, elementTransform);

    // Canvas 自身 (applySelfTransform == false) は塗らない。選ぶと画面全体が
    // 囲われるだけで、どの要素を見ているのか分からなくなる。
    if (applySelfTransform && rect.size.x > 0.0f && rect.size.y > 0.0f && isSelected(element)) {
        SubmitSolidQuad(draw, rect.pos, rect.size, { 1.0f, 1.0f, 1.0f, 1.0f }, elementTransform.rotationZ);
    }

    UITransform2D childTransform = elementTransform;
    // Canvas ルートでは上書きしない (ProcessUIEventsRecursive と同じ理由)。
    if (applySelfTransform) {
        childTransform.parentSize = rect.size;
    }
    if (const auto* scroll = element.GetComponent<UIScrollView>(); scroll && scroll->enabled) {
        childTransform.position -= RotateUIVector(scroll->scrollPosition, elementTransform.rotationZ);
    }

    for (int childIndex = 0; childIndex < element.GetChildCount(); ++childIndex) {
        if (GameObject* child = element.GetChild(childIndex)) {
            SubmitSelectionMaskRecursive(*child, childTransform, draw, isSelected, true);
        }
    }
}

/// @brief 再帰描画が全要素で共有する、描画先と Canvas のテーマ。
struct CanvasPaint {
    const CanvasDrawContext& draw; ///< 描画先のデバイス・資源・行列。
    const asset::UIThemeStyle* theme; ///< Canvas のテーマ。無ければ null。
};

/// @brief 群の透明度を掛け合わせる。入れ子のフェードが互いを打ち消さないため、既定は乗算。
float CombineGroupOpacity(GameObject& element, float groupOpacity)
{
    const auto* group = element.GetComponent<UICanvasGroup>();
    if (!group || !group->enabled) {
        return groupOpacity;
    }
    return group->ignoreParentGroups
        ? std::clamp(group->alpha, 0.0f, 1.0f)
        : groupOpacity * std::clamp(group->alpha, 0.0f, 1.0f);
}

/// @brief 押下中のボタン全体を右下へ沈ませる。
/// @note pressedColor だけだと暗い背景との乗算後に差が小さく、入力が UIButton まで届いたのかを画面で判別できない。
void ApplyPressedVisualOffset(const UIButton* button, UITransform2D& elementTransform)
{
    if (button && button->enabled && button->isInteractable
        && button->state == UIButtonState::PRESSED) {
        constexpr math::Vector2 PRESSED_VISUAL_OFFSET = { 2.0f, 2.0f };
        elementTransform.position += RotateUIVector(PRESSED_VISUAL_OFFSET, elementTransform.rotationZ);
    }
}

/// @brief 判定に使っているのと同じ矩形とピボットを重ねる。図と判定を別に計算しない。
void DrawElementDebugOverlay(const CanvasDrawContext& draw, GameObject& element, const UITransform2D& elementTransform)
{
    if (!draw.context.showRects) {
        return;
    }
    const Rect debugRect = RectFromTransform(element, elementTransform);
    if (debugRect.size.x <= 0.0f || debugRect.size.y <= 0.0f) {
        return;
    }
    const UIAnchor anchoring = UIElementAnchoring(element);
    SubmitDebugRect(draw,
                    debugRect.pos, debugRect.size,
                    { 0.0f, 0.85f, 1.0f, 0.55f }, 1.0f);
    // ピボット (自分のどこが基準点に合っているか)。Editor のギズモと同じ桃色。
    // アンカーは親の矩形も一緒に見えていないと意味を持たないので実行時は描かない。
    // 実行時に知りたいのは「判定に使われている矩形はどこか」だけ。
    SubmitDebugMarker(draw,
                      { debugRect.pos.x + debugRect.size.x * anchoring.pivot.x,
                        debugRect.pos.y + debugRect.size.y * anchoring.pivot.y },
                      { 1.0f, 0.47f, 0.78f, 0.9f }, 3.0f);
}

/// @brief 子へ渡す配置を作る。子のアンカーは「この要素の矩形」に対する割合になり、スクロール分だけ位置をずらす。
UITransform2D MakeChildTransform(GameObject& element, const UITransform2D& elementTransform, bool applySelfTransform)
{
    UITransform2D childTransform = elementTransform;
    // Canvas ルートでは上書きしない (ProcessUIEventsRecursive と同じ理由)。
    if (applySelfTransform) {
        childTransform.parentSize = RectFromTransform(element, elementTransform).size;
    }
    if (const auto* scroll = element.GetComponent<UIScrollView>(); scroll && scroll->enabled) {
        childTransform.position -= RotateUIVector(scroll->scrollPosition, elementTransform.rotationZ);
    }
    return childTransform;
}

/// @brief Mask / Scroll View の矩形で、ここから下の描画を切る。積んだクリップ面の数を返す。
/// @note 自分自身は切らない (枠の絵を切ると縁が半分消える)。切るのは子孫だけ。
std::size_t PushElementClip(GameObject& element, const UITransform2D& elementTransform,
    bool applySelfTransform, UISystemContext& context)
{
    if (!applySelfTransform || !ElementClipsChildren(element)) {
        return 0;
    }
    const Rect clipRect = RectFromTransform(element, elementTransform);
    if (clipRect.size.x <= 0.0f || clipRect.size.y <= 0.0f) {
        return 0;
    }
    return PushClipRect(context.clipPlanes, clipRect, elementTransform.rotationZ);
}

/// @param[in] groupOpacity 上位の UICanvasGroup を掛け合わせた透明度。
void RenderCanvasRecursive(GameObject& element,
                           const UITransform2D& parentTransform,
                           const CanvasPaint& paint,
                           bool applySelfTransform,
                           std::size_t depth,
                           float groupOpacity)
{
    if (!element.activeInHierarchy()) {
        return;
    }
    const CanvasDrawContext& draw = paint.draw;
    auto& context = draw.context;

    groupOpacity = CombineGroupOpacity(element, groupOpacity);
    // 完全に透明なら以下は 1 枚も出ない。子孫ごと降りずに済ませる。
    if (groupOpacity <= 0.0f) {
        return;
    }

    UITransform2D elementTransform = applySelfTransform
        ? ComposeUITransform(parentTransform, element.transform, parentTransform.parentSize)
        : parentTransform;
    auto* image  = element.GetComponent<UIImage>();
    auto* button = element.GetComponent<UIButton>();
    auto* text   = element.GetComponent<UIText>();

    ApplyPressedVisualOffset(button, elementTransform);
    if (image && image->enabled) {
        DrawImageElement(draw, { element, *image, button, elementTransform, groupOpacity, paint.theme });
    }
    if (text && text->enabled) {
        DrawTextElement(draw, *text, elementTransform, groupOpacity, paint.theme);
    }
    DrawElementDebugOverlay(draw, element, elementTransform);

    const UITransform2D childTransform = MakeChildTransform(element, elementTransform, applySelfTransform);
    const std::size_t pushedPlaneCount = PushElementClip(element, elementTransform, applySelfTransform, context);

    // 参照で受ける。この並びは子の再帰処理が終わるまで読み続けるので、深さごとの
    // 領域を借りたまま降りる。コピーすると確保が戻ってくる。
    std::vector<GameObject*>& children = AcquireChildScratch(context, depth);
    SortUIChildren(element, children);
    for (GameObject* child : children) {
        RenderCanvasRecursive(*child, childTransform, paint, true, depth + 1, groupOpacity);
    }

    context.clipPlanes.resize(context.clipPlanes.size() - pushedPlaneCount);
}

void DrawCanvases(const std::vector<CanvasEntry>& canvases,
                    renderer::IRenderContext& renderer,
                    renderer::ResourceManager& resources,
                    UISystemContext& context,
                    const UIRenderView& view)
{
    for (const CanvasEntry& entry : canvases) {
        if (!ShouldRenderCanvas(*entry.canvas, view.targetView, context.sceneDepthAvailable)) {
            continue;
        }

        const CanvasRuntimeState state = BuildCanvasRuntimeState(*entry.canvas, *entry.go, view, context);
        context.textPixelScale =
            ResolveCanvasPixelScale(*entry.canvas, view.viewportWidth, view.viewportHeight);
        const UITransform2D canvasRoot =
            BuildCanvasRootTransform(*entry.canvas, view.viewportWidth, view.viewportHeight);
        const math::Matrix4 renderCanvasToClip = context.reversedDepth
            ? renderer::ReverseClipDepth(state.canvasToClip) : state.canvasToClip;
        const CanvasDrawContext draw{ renderer, resources, context, renderCanvasToClip, state.pipelineState, state.layer };
        RenderCanvasRecursive(*entry.go, canvasRoot, { draw, entry.theme ? &*entry.theme : nullptr }, false, 0, 1.0f);
    }
}

} // namespace

void UISystem(Scene& scene,
              renderer::IRenderContext& renderer,
              renderer::ResourceManager& resources,
              UISystemContext& context,
              const UIRenderView& view,
              const UIFrameInput& input)
{
    if (view.targetView == UIRenderTargetView::GameViewport) {
        UpdateUIInteraction(scene, context, {view.viewportWidth, view.viewportHeight, input.mouseInViewport,
            view.viewProjection, view.cameraWorldPos, view.cameraWorldRot, context.gameplayInput, context.sceneDepthAvailable,
            input.frameCount, input.unscaledDeltaTime}, input.mousePressed);
    } else {
        UpdateUILayout(scene, context, view.viewportWidth, view.viewportHeight);
    }
    PrepareUIResources(context, resources);
    BeginUIFrame(context);

    if (!context.shader.IsValid() || !context.constants.IsValid() ||
        !context.pso.IsValid() || !context.worldPso.IsValid() || !context.whiteTexture.IsValid()) {
        return;
    }

    std::vector<CanvasEntry> canvases;
    CollectCanvases(scene, canvases);

    BeginUIVideoFrame(context, scene.GetRenderSceneGeneration(),
        view.targetView == UIRenderTargetView::GameViewport && context.gameplayInput);
    DrawCanvases(canvases, renderer, resources, context, view);
    EndUIVideoFrame(context);
}

void UISelectionMaskSystem(Scene& scene,
                           renderer::IRenderContext& renderer,
                           renderer::ResourceManager& resources,
                           UISystemContext& context,
                           const UIRenderView& view,
                           const std::function<bool(GameObject&)>& isSelected)
{
    if (!isSelected) {
        return;
    }

    PrepareUIResources(context, resources);
    BeginUIFrame(context);

    if (!context.shader.IsValid() || !context.constants.IsValid() ||
        !context.selectionMaskPso.IsValid() || !context.whiteTexture.IsValid()) {
        return;
    }

    // レイアウトはまだ本描画の前なので、この時点の transform で解く。
    // UILayoutGroup も UIText の実測も前フレームぶんが載っており、1 フレーム古い矩形に
    // なるのは動いている最中だけ。
    std::vector<CanvasEntry> canvases;
    CollectCanvases(scene, canvases);

    for (const CanvasEntry& entry : canvases) {
        if (!ShouldRenderCanvas(*entry.canvas, view.targetView)) {
            continue;
        }

        const CanvasRuntimeState state = BuildCanvasRuntimeState(*entry.canvas, *entry.go, view, context);

        const UITransform2D canvasRoot =
            BuildCanvasRootTransform(*entry.canvas, view.viewportWidth, view.viewportHeight);
        // 選択マスク RT は Reversed-Z。スクリーン空間 (z=0) は最手前の 1 へ、
        // ワールド空間はカメラの GPU 射影と同じ深度へ移る。
        const math::Matrix4 canvasToClip = renderer::ReverseClipDepth(state.canvasToClip);
        const CanvasDrawContext draw{ renderer, resources, context, canvasToClip, context.selectionMaskPso, state.layer };
        SubmitSelectionMaskRecursive(*entry.go, canvasRoot, draw, isSelected, false);
    }
}

} // namespace fbzz::scene
