/// @file    UIInteraction.cpp
/// @brief   フォント計測・レイアウト・入力と通知の CPU 更新。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Engine/Scene/Systems/UI/UIInteraction.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Components/UI/UICanvasGroup.hpp>
#include <Engine/Scene/Components/UI/UIRect.hpp>
#include <Engine/Scene/Components/UI/UIImage.hpp>
#include <Engine/Scene/Components/UI/UIButton.hpp>
#include <Engine/Scene/Components/UI/UIText.hpp>
#include <Engine/Scene/Components/UI/UIControls.hpp>
#include <Engine/Scene/Components/UI/UILayoutGroup.hpp>
#include <Engine/Scene/Components/UI/UIElement.hpp>
#include <Engine/Scene/UI/UITheme.hpp>
#include <Engine/Asset/UI/UIThemeAsset.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/Utf8.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>
#include <Engine/Scene/UI/UIPointer.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Input/Gamepad.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/Geometry/Plane.hpp>
#include "UIRuntimeGeometry.hpp"
#include "UITextLayout.hpp"
#include "UIInputPolicy.hpp"
#include "../../../Input/GameInputConsumption.hpp"
#include <unordered_set>
namespace fbzz::scene {
using namespace ui_runtime_detail;
namespace {
/// @name UIButton 更新
bool UpdateButton(UIButton& button, const Rect& rect, math::Vector2 mouse, bool mousePressed)
{
    return ui_detail::UpdateButton(button, rect.pos, rect.size, mouse, mousePressed);
}
renderer::FontAtlas& GetOrLoadFontMetrics(const std::string& basePath,
                                        float rasterPixelHeight,
                                        UIInteractionContext& ctx)
{
    // 静的アトラスは焼く解像度を持たない (PNG が決め打ち) ので、解像度をキーへ混ぜると
    // 同じ PNG を段の数だけ読み込むだけになる。動的モードのときだけ分ける。
    const bool dynamicFont = renderer::FontAtlas::IsDynamicFontPath(basePath)
        || (basePath.starts_with("guid:")
            && renderer::FontAtlas::IsDynamicFontPath(ResolveUIFontBasePath(basePath)));
    const std::string key = dynamicFont
        ? basePath + '@' + std::to_string(static_cast<int>(rasterPixelHeight))
        : basePath;

    // キャッシュは指定されたパスで引く。解決結果でキーを作ると、同じ指定が
    // プロジェクト側と共有側で二重にロードされうる。
    auto it = ctx.fontMetricsCache.find(key);
    if (it != ctx.fontMetricsCache.end()) {
        return it->second;
    }

    renderer::FontAtlas& atlas = ctx.fontMetricsCache[key];
    const std::string resolved = ResolveUIFontBasePath(basePath);
    if (!atlas.LoadMetrics(resolved, rasterPixelHeight)) {
        FBZZ_LOG_ERROR("UISystem: failed to load FontAtlas [%s]\n  resolved: %s",
                       basePath.c_str(), resolved.c_str());
    }

    return atlas;
}
/// @note 実測サイズを返し、autoSize の結果を text へ書き戻す。
math::Vector2 ComputeTextLogicalSize(UIText& text,
                                     UIInteractionContext& ctx)
{
    const std::string& path = text.fontPath.empty() ? ctx.defaultFontPath : text.fontPath;
    renderer::FontAtlas& atlas =
        GetOrLoadFontMetrics(path, ResolveTextRasterPixelHeight(text.fontSize, ctx),
                           ctx);
    if (atlas.GetLineHeight() <= 0.0f) {
        return {};
    }

    // 動的フォントではこの文字列に必要なグリフをここで焼く。幅を測る前に登録が要る。
    // 静的フォントでは即 return する。
    atlas.PrepareTextMetrics(text.text);

    text.resolvedFontSize = text.autoSize
        ? SolveAutoFontSize(text, atlas, ctx.textLineScratch)
        : text.fontSize;

    LayoutTextLines(text, atlas, text.resolvedFontSize, ctx.textLineScratch);
    ApplyTextOverflow(text, ctx.textLineScratch);

    float maxW = 0.0f;
    for (const UITextLine& line : ctx.textLineScratch) {
        maxW = (std::max)(maxW, line.width);
    }

    // 折り返し幅を指定したら箱の幅もそれにする。「一番長い行」に縮めると、
    // 中央揃え・右揃えの基準が文言によって毎回変わる。
    const float width  = text.maxWidth > 0.0f ? text.maxWidth : maxW;
    const float lines  = TotalTextHeight(ctx.textLineScratch, text.lineSpacing);
    // 箱の高さを指定していれば、中身が短くても箱は縮まない。
    // 縦揃えも省略も「余りがある」ことを前提にしているので、ここで確定させる。
    const float height = text.maxHeight > 0.0f ? text.maxHeight : lines;
    return { width, height };
}

/// @pre go の親までが有効であること。降りるたびに、自身の有効フラグだけを確かめる。
void UpdateTextSizesRecursive(GameObject& go,
                              UIInteractionContext& ctx,
                               const asset::UIThemeStyle* theme)
{
    if (!go.activeSelf()) {
        return;
    }
    if (auto* text = go.GetComponent<UIText>(); text && text->enabled && !text->text.empty()) {
        math::Vector2 size;
        if (theme) {
            UIText working = *text;
            ApplyUIThemeToText(*theme, working);
            size = ComputeTextLogicalSize(working, ctx);
            text->resolvedFontSize = working.resolvedFontSize;
        } else {
            size = ComputeTextLogicalSize(*text, ctx);
        }
        // 実測サイズの置き場はここ。アンカー・ピボット・当たり判定・ギズモが読む。
        text->resolvedSize = size;
        // transform.scale へも書き戻す (後方互換の写し)。この行がある限り文字の
        // transform.scale はユーザーが設定できない。UISystem 内の読み手は全部
        // UIElementSize() 経由へ移したので外せるが、シーンやスクリプトが読んでいないか
        // 実機で確認できていないので残している。
        go.transform.scale.x = size.x;
        go.transform.scale.y = size.y;
    }
    for (int i = 0; i < go.GetChildCount(); ++i)
        if (GameObject* child = go.GetChild(i)) {
            UpdateTextSizesRecursive(*child, ctx, theme);
        }
}

void UITextSizeSystem(const std::vector<CanvasEntry>& canvases,
                      UIInteractionContext& ctx,
                      float viewportWidth,
                      float viewportHeight)
{
    for (const CanvasEntry& entry : canvases) {
        if (!entry.go->activeInHierarchy()) {
            continue;
        }
        // 描画と同じ解像度のアトラスを引く。寸法は段が違っても変わらないが、
        // 計測側が別のアトラスを触ると同じ字を 2 つの実体へ焼くことになる。
        ctx.textPixelScale =
            ResolveCanvasPixelScale(*entry.canvas, viewportWidth, viewportHeight);
        UpdateTextSizesRecursive(*entry.go, ctx, entry.theme ? &*entry.theme : nullptr);
    }
}
/// @name UI のレイアウトグループ
/// @note containerSize は go 自身の矩形。引数で受けるのは、Canvas が自分の矩形を持たず
/// @note UIElementSize(go) だと 1x1 の箱としてはみ出し警告を出し続けるため。
/// @note 揃えの余りをどれだけずらすかへ直す。
float LayoutAlignOffset(UILayoutAlign align, float slack)
{
    if (slack <= 0.0f) {
        return 0.0f;
    }
    if (align == UILayoutAlign::Center) {
        return slack * 0.5f;
    }
    if (align == UILayoutAlign::End) {
        return slack;
    }
    return 0.0f;
}

/// @note レイアウトが子のサイズを書き換えてよいか。文字を外すのは、UIText のサイズは
/// @note 実測が正で毎フレーム書き戻されるため (広げても次のフレームには戻る)。
bool LayoutCanResizeChild(GameObject& child)
{
    return !HasMeasuredUISize(child);
}

/// レイアウト 1 回ぶんの入力。
struct LayoutPass {
    GameObject& go; ///< レイアウトを持つ GameObject。
    const UILayoutGroup& layout; ///< 適用するレイアウト。
    const std::vector<int>& indices; ///< 並べる子の添字。
    std::vector<math::Vector2>& sizes; ///< 子の寸法。配った分だけ更新する。
    float innerW; ///< 余白を除いた幅。
    float innerH; ///< 余白を除いた高さ。
};

/// @brief 有効な子の添字を集める。reverseOrder なら逆順にする。
void CollectLayoutChildren(GameObject& go, const UILayoutGroup& layout, std::vector<int>& indices)
{
    const int count = go.GetChildCount();
    indices.clear();
    indices.reserve(count);
    for (int i = 0; i < count; ++i) {
        GameObject* child = go.GetChild(i);
        if (!child || !child->activeInHierarchy()) {
            continue;
        }
        indices.push_back(i);
    }
    if (layout.reverseOrder) {
        std::reverse(indices.begin(), indices.end());
    }
}

/// @brief マス目の大きさ。0 の軸は「その列で最も大きい子」ではなく最初の子に合わせる。
/// @note マス目が子ごとに変わると格子に見えなくなるため。
math::Vector2 ResolveGridCell(const UILayoutGroup& layout, const std::vector<math::Vector2>& sizes)
{
    math::Vector2 cell = layout.cellSize;
    if (cell.x <= 0.0f || cell.y <= 0.0f) {
        math::Vector2 largest{};
        for (const math::Vector2& size : sizes) {
            largest.x = (std::max)(largest.x, size.x);
            largest.y = (std::max)(largest.y, size.y);
        }
        if (cell.x <= 0.0f) {
            cell.x = largest.x;
        }
        if (cell.y <= 0.0f) {
            cell.y = largest.y;
        }
    }
    return cell;
}

/// @brief 格子配置。
void ApplyGridLayout(const LayoutPass& pass)
{
    const UILayoutGroup& layout = pass.layout;
    const std::vector<int>& indices = pass.indices;
    std::vector<math::Vector2>& sizes = pass.sizes;
    const math::Vector2 cell = ResolveGridCell(layout, sizes);

    int columns = layout.gridColumns;
    if (columns <= 0) {
        const float stride = cell.x + layout.spacing;
        columns = stride > 0.0f
            ? static_cast<int>((pass.innerW + layout.spacing) / stride) : 1;
    }
    columns = (std::max)(1, columns);

    const int rows = (static_cast<int>(indices.size()) + columns - 1) / columns;
    const float usedW = static_cast<float>(columns) * cell.x
                      + static_cast<float>(columns - 1) * layout.spacing;
    const float usedH = static_cast<float>(rows) * cell.y
                      + static_cast<float>(rows - 1) * layout.spacingCross;
    const float offsetX = LayoutAlignOffset(layout.alignMain,  pass.innerW - usedW);
    const float offsetY = LayoutAlignOffset(layout.alignCross, pass.innerH - usedH);

    for (std::size_t i = 0; i < indices.size(); ++i) {
        GameObject* child = pass.go.GetChild(indices[i]);
        const int column = static_cast<int>(i) % columns;
        const int row    = static_cast<int>(i) / columns;
        const math::Vector2 cellOrigin = {
            layout.paddingLeft + offsetX + static_cast<float>(column) * (cell.x + layout.spacing),
            layout.paddingTop  + offsetY + static_cast<float>(row)    * (cell.y + layout.spacingCross)
        };
        if (layout.expandChildren && LayoutCanResizeChild(*child)) {
            child->transform.scale.x = cell.x;
            child->transform.scale.y = cell.y;
            sizes[i] = cell;
        }
        // マスの中での寄せ。マスと子が同じ大きさなら 0 になる。
        child->transform.position.x =
            cellOrigin.x + LayoutAlignOffset(layout.alignCross, cell.x - sizes[i].x);
        child->transform.position.y =
            cellOrigin.y + LayoutAlignOffset(layout.alignCross, cell.y - sizes[i].y);
    }
}

/// @brief 余りを等分して配るときの 1 子あたりの量を返す。
/// @note 縮める方向へは配らない (縮めると文字が消えるので、溢れているという事実は警告で伝えるほうが直せる)。
float ComputeExpandShare(const LayoutPass& pass, float mainInner, float mainUsed)
{
    if (!pass.layout.expandChildren) {
        return 0.0f;
    }
    int resizable = 0;
    for (std::size_t i = 0; i < pass.indices.size(); ++i)
        if (LayoutCanResizeChild(*pass.go.GetChild(pass.indices[i]))) {
            ++resizable;
        }
    if (resizable > 0 && mainInner > mainUsed) {
        return (mainInner - mainUsed) / static_cast<float>(resizable);
    }
    return 0.0f;
}

/// @brief 横並びと縦並び。
/// @return 最後の子の次の送り位置 (spacing を含む)。
float ApplyLinearLayout(const LayoutPass& pass)
{
    const UILayoutGroup& layout = pass.layout;
    const std::vector<int>& indices = pass.indices;
    std::vector<math::Vector2>& sizes = pass.sizes;
    const bool horizontal = layout.axis == UILayoutAxis::Horizontal;
    const float mainInner  = horizontal ? pass.innerW : pass.innerH;
    const float crossInner = horizontal ? pass.innerH : pass.innerW;
    const float totalSpacing = layout.spacing * static_cast<float>(indices.size() - 1);

    float mainUsed = totalSpacing;
    for (const math::Vector2& size : sizes) {
        mainUsed += horizontal ? size.x : size.y;
    }

    const float share = ComputeExpandShare(pass, mainInner, mainUsed);

    // 余りを子へ配りきったなら、束としての余りは残らない = 揃えは効かない。
    const float mainSlack = share > 0.0f ? 0.0f : mainInner - mainUsed;
    const float cursorStart = (horizontal ? layout.paddingLeft : layout.paddingTop)
                            + LayoutAlignOffset(layout.alignMain, mainSlack);
    float cursor = cursorStart;

    for (std::size_t i = 0; i < indices.size(); ++i) {
        GameObject* child = pass.go.GetChild(indices[i]);
        auto& t = child->transform;
        const bool resizable = LayoutCanResizeChild(*child);

        if (share > 0.0f && resizable) {
            if (horizontal) {
                t.scale.x = sizes[i].x + share;
            }
            else {
                t.scale.y = sizes[i].y + share;
            }
            (horizontal ? sizes[i].x : sizes[i].y) += share;
        }
        if (layout.stretchCross && resizable && crossInner > 0.0f) {
            if (horizontal) {
                t.scale.y = crossInner;
                sizes[i].y = crossInner;
            } else {
                t.scale.x = crossInner;
                sizes[i].x = crossInner;
            }
        }

        const float crossSlack = crossInner - (horizontal ? sizes[i].y : sizes[i].x);
        const float crossPos = (horizontal ? layout.paddingTop : layout.paddingLeft)
                             + LayoutAlignOffset(layout.alignCross, crossSlack);
        if (horizontal) {
            t.position.x = cursor;
            t.position.y = crossPos;
            cursor += sizes[i].x + layout.spacing;
        } else {
            t.position.x = crossPos;
            t.position.y = cursor;
            cursor += sizes[i].y + layout.spacing;
        }
    }
    return cursor;
}

/// @brief paddingRight / paddingBottom がコンテナ末端として機能しているか検証し、はみ出していれば一度だけ警告する。
/// @note クリップが入った今でも、はみ出した中身は「切れて見えない」形で表に出る。
void WarnLayoutOverflow(const UILayoutGroup& layout, const math::Vector2& containerSize, float canvasScale,
                        const UILayoutGroup* authoredLayout, float cursor)
{
    static std::unordered_set<const UILayoutGroup*> s_warnedLayouts;
    const bool horizontal = layout.axis == UILayoutAxis::Horizontal;
    const float endPos  = cursor - layout.spacing;
    const bool overflow = horizontal
        ? (endPos > containerSize.x - layout.paddingRight)
        : (endPos > containerSize.y - layout.paddingBottom);

    if (overflow && !s_warnedLayouts.contains(authoredLayout)) {
        s_warnedLayouts.insert(authoredLayout);
        const float excess = horizontal
            ? (endPos - (containerSize.x - layout.paddingRight))
            : (endPos - (containerSize.y - layout.paddingBottom));
        FBZZ_LOG_WARN("UILayoutGroup: children overflow container by %.1f canvas-px (%.1f viewport-px, canvasScale=%.2f)",
                      excess, excess * canvasScale, canvasScale);
    }
}

void ApplyLayout(GameObject& go, const UILayoutGroup& layout,
                 const math::Vector2& containerSize, float canvasScale,
                 UIInteractionContext& ctx, const UILayoutGroup* authoredLayout)
{
    // 毎フレーム・レイアウトグループごとに確保しないよう作業領域を借りる。
    std::vector<int>& indices = ctx.layoutIndexScratch;
    CollectLayoutChildren(go, layout, indices);
    if (indices.empty()) {
        return;
    }

    // 寸法は先に全部集める。揃え・伸縮・Grid の折り返しは、どれも
    // 「全部の大きさが分かってから」でないと解けない。
    std::vector<math::Vector2>& sizes = ctx.layoutSizeScratch;
    sizes.clear();
    sizes.reserve(indices.size());
    for (int idx : indices) {
        // 送り幅は transform.scale ではなく要素サイズから取る。文字の scale は
        // 実測値の写しなので、書き戻しを外した瞬間にレイアウトだけ崩れる。
        sizes.push_back(UIElementSize(*go.GetChild(idx)));
    }

    const float innerW = containerSize.x - layout.paddingLeft - layout.paddingRight;
    const float innerH = containerSize.y - layout.paddingTop  - layout.paddingBottom;
    const LayoutPass pass{go, layout, indices, sizes, innerW, innerH};

    if (layout.axis == UILayoutAxis::Grid) {
        ApplyGridLayout(pass);
        return;
    }
    const float cursor = ApplyLinearLayout(pass);
    WarnLayoutOverflow(layout, containerSize, canvasScale, authoredLayout, cursor);
}

/// @note 子の外接矩形 (この要素のローカル座標) を測る。
/// @note 子のアンカーは親のサイズ ─ いま決めようとしている値 ─ に依存するので、
/// @note 循環を避けて「ローカル位置に素直に置かれている」ものとして測る。
math::Vector2 MeasureChildrenExtent(GameObject& go)
{
    math::Vector2 extent{};
    for (int i = 0; i < go.GetChildCount(); ++i) {
        GameObject* child = go.GetChild(i);
        if (!child || !child->activeInHierarchy()) {
            continue;
        }
        const math::Vector2 size = UIElementSize(*child);
        extent.x = (std::max)(extent.x, child->transform.position.x + size.x);
        extent.y = (std::max)(extent.y, child->transform.position.y + size.y);
    }
    return extent;
}

void ApplyContentSizeFitter(GameObject& go, const UIContentSizeFitter& fitter)
{
    const math::Vector2 extent = MeasureChildrenExtent(go);
    auto& scale = go.transform.scale;

    const auto fit = [](UISizeFitMode mode, float measured, float low, float high,
                        float current) {
        if (mode == UISizeFitMode::None) {
            return current;
        }
        float value = measured;
        if (low  > 0.0f) {
            value = (std::max)(value, low);
        }
        if (high > 0.0f) {
            value = (std::min)(value, high);
        }
        return value;
    };

    scale.x = fit(fitter.horizontalFit, extent.x + fitter.padding.x + fitter.padding.z,
                  fitter.minSize.x, fitter.maxSize.x, scale.x);
    scale.y = fit(fitter.verticalFit, extent.y + fitter.padding.y + fitter.padding.w,
                  fitter.minSize.y, fitter.maxSize.y, scale.y);
}

/// @pre go の親までが有効であること。降りるたびに、自身の有効フラグだけを確かめる。
void ApplyUILayoutRecursive(GameObject& go, const math::Vector2& containerSize,
                            float canvasScale, UIInteractionContext& ctx,
                            const asset::UIThemeStyle* theme)
{
    if (!go.activeSelf()) {
        return;
    }

    // 並べるのは降りる前。子のローカル位置が決まっていないと、
    // その子がさらに持つレイアウトの容器サイズも決まらない。
    if (auto* layout = go.GetComponent<UILayoutGroup>(); layout && layout->enabled) {
        if (theme) {
            UILayoutGroup working = *layout;
            ApplyUIThemeToLayout(*theme, working);
            ApplyLayout(go, working, containerSize, canvasScale, ctx, layout);
        } else {
            ApplyLayout(go, *layout, containerSize, canvasScale, ctx, layout);
        }
    }

    for (int i = 0; i < go.GetChildCount(); ++i) {
        if (GameObject* child = go.GetChild(i)) {
            ApplyUILayoutRecursive(*child, UIElementSize(*child), canvasScale, ctx, theme);
        }
    }

    // 縮むのは帰りがけ。中身が全部片付いてからでないと外接矩形が出ない。
    if (auto* fitter = go.GetComponent<UIContentSizeFitter>(); fitter && fitter->enabled) {
        ApplyContentSizeFitter(go, *fitter);
    }
}
/// @brief 改行と削除以外の入力バイトを、入力欄の内容種別に応じて許可する。
bool AcceptsInputByte(const UIInputField& field, char inputByte)
{
    switch (field.contentType) {
    case UIInputContentType::Standard:
    case UIInputContentType::Password:
        return true;
    case UIInputContentType::Integer:
    case UIInputContentType::Decimal:
        break;
    default:
        return false;
    }

    const bool asciiDigit = inputByte >= '0' && inputByte <= '9';
    const bool leadingMinus = inputByte == '-' && field.text.empty();
    if (asciiDigit || leadingMinus) {
        return true;
    }
    return field.contentType == UIInputContentType::Decimal && inputByte == '.'
        && field.text.find('.') == std::string::npos;
}

/// 1 要素の入力処理に引き継ぐ、親から受け取る状態。
struct UIEventScope {
    UITransform2D parentTransform; ///< 親の解決済み変換。
    math::Vector2 mouse; ///< ポインターの Canvas 空間の位置。
    bool mousePressed = false; ///< ポインターを押しているか。
    bool inputAvailable = true; ///< この要素が入力を受けられるか (前面の要素が消費していないか)。
    bool applySelfTransform = true; ///< 自身の変換を親へ合成するか。Canvas ルートは false。
    std::size_t depth = 0; ///< 階層の深さ。子の一覧の作業領域を選ぶ。
    bool groupInteractable = true; ///< 上位の UICanvasGroup が入力を許しているか。
    bool groupBlocksRaycasts = true; ///< false の群は、当たっても「吸わない」(背後へ通す)。
};

/// 1 要素の widget が共有する入力。
struct WidgetInput {
    UIInteractionContext& ctx; ///< UI の作業領域と入力の状態。
    GameObject& go; ///< widget を持つ GameObject。
    Rect rect; ///< 解決済みの矩形 (Canvas 空間)。
    math::Vector2 mouse; ///< ポインターの Canvas 空間の位置。
    bool mousePressed; ///< ポインターを押しているか。
    bool hit; ///< ポインターが矩形の内側か。
    bool canReceive; ///< この要素が入力を受けられるか。
};

/// @brief 点が矩形の内側 (境界を含む) か。
bool PointInRect(const math::Vector2& point, const Rect& rect)
{
    return point.x >= rect.pos.x
        && point.x <= rect.pos.x + rect.size.x
        && point.y >= rect.pos.y
        && point.y <= rect.pos.y + rect.size.y;
}

/// @brief UICanvasGroup があれば、入力を許すか・吸うかの状態へ反映する。
void ApplyCanvasGroupState(GameObject& go, bool& groupInteractable, bool& groupBlocksRaycasts)
{
    const auto* group = go.GetComponent<UICanvasGroup>();
    if (!(group && group->enabled)) {
        return;
    }
    if (group->ignoreParentGroups) {
        groupInteractable   = group->interactable;
        groupBlocksRaycasts = group->blocksRaycasts;
    } else {
        groupInteractable   = groupInteractable   && group->interactable;
        groupBlocksRaycasts = groupBlocksRaycasts && group->blocksRaycasts;
    }
}

/// @brief 子へ渡す変換を作る。
/// @note 子のアンカーは「この要素の矩形」に対する割合。Canvas 自身は矩形を持たないので、
/// 呼び出し元が入れた寸法をそのまま渡す。上書きすると transform.scale (既定 1,1) が
/// 親サイズになり、直下の子のアンカーが常に潰れる。
UITransform2D MakeChildTransform(GameObject& go, const UITransform2D& resolved,
                                 const Rect& selfRect, bool applySelfTransform)
{
    UITransform2D childTransform = resolved;
    if (applySelfTransform) {
        childTransform.parentSize = selfRect.size;
    }
    if (const auto* scroll = go.GetComponent<UIScrollView>(); scroll && scroll->enabled) {
        childTransform.position -= RotateUIVector(scroll->scrollPosition, resolved.rotationZ);
    }
    return childTransform;
}

/// @brief UIButton を更新する。面積の無い矩形ではヒット判定せず状態を初期化する。
/// @return ボタンが入力を消費したか。
/// @note UIImage の有無に関わらず、解決した矩形に面積があればヒット判定する
/// (UIText や子要素だけで構成されるボタンのため)。
/// 判定に使う矩形は selfRect。scale で決めると「見えているのに押せない」が出る。
bool UpdateButtonWidget(UIButton& button, const Rect& selfRect, const UIEventScope& scope,
                        bool inputAvailable, bool consumed)
{
    if (selfRect.size.x > 0.0f && selfRect.size.y > 0.0f) {
        const math::Vector2 effectiveMouse = inputAvailable && !consumed
            ? scope.mouse
            : math::Vector2{ -1.0e30f, -1.0e30f };
        return UpdateButton(button, selfRect, effectiveMouse, scope.mousePressed);
    }
    button.onClick          = false;
    button.onEnter          = false;
    button.onExit           = false;
    button.state            = UIButtonState::NORMAL;
    button.wasPressedOnThis = false;
    button.lastMouseState   = scope.mousePressed;
    return false;
}

/// @brief Slider: 押した瞬間にドラッグを始め、押している間はマウス位置から値を決める。
bool UpdateSliderWidget(const WidgetInput& w, UISlider& slider)
{
    bool consumed = false;
    slider.onValueChanged = false;
    const bool justPressed = w.mousePressed && !slider.runtimeLastMouse;
    if (slider.enabled && slider.interactable && w.canReceive && justPressed && w.hit) {
        slider.runtimeDragging = true;
    }
    if (!w.mousePressed) {
        slider.runtimeDragging = false;
    }
    if (slider.runtimeDragging) {
        const float axisSize = slider.vertical ? w.rect.size.y : w.rect.size.x;
        const float axisPosition = slider.vertical
            ? w.mouse.y - w.rect.pos.y
            : w.mouse.x - w.rect.pos.x;
        float normalized = axisSize > 0.0f
            ? std::clamp(axisPosition / axisSize, 0.0f, 1.0f) : 0.0f;
        if (slider.vertical) {
            normalized = 1.0f - normalized;
        }
        float next = slider.minimum + (slider.maximum - slider.minimum) * normalized;
        if (slider.wholeNumbers) {
            next = std::round(next);
        }
        next = std::clamp(next, (std::min)(slider.minimum, slider.maximum),
                          (std::max)(slider.minimum, slider.maximum));
        slider.onValueChanged = next != slider.value;
        slider.value = next;
        if (auto* sliderImage = w.go.GetComponent<UIImage>()) {
            const float range = slider.maximum - slider.minimum;
            sliderImage->fillAmount = std::abs(range) > 0.000001f
                ? std::clamp((slider.value - slider.minimum) / range, 0.0f, 1.0f)
                : 0.0f;
            sliderImage->fillOrigin = slider.vertical
                ? UIImageFillOrigin::Bottom : UIImageFillOrigin::Left;
        }
        consumed = true;
    }
    slider.runtimeLastMouse = w.mousePressed;
    return consumed;
}

/// @brief Toggle: 押下と解放から、値の切り替えを判定する。
bool UpdateToggleWidget(const WidgetInput& w, UIToggle& toggle)
{
    bool consumed = false;
    toggle.onValueChanged = false;
    const bool justPressed = w.mousePressed && !toggle.runtimeLastMouse;
    const bool justReleased = !w.mousePressed && toggle.runtimeLastMouse;
    if (toggle.enabled && toggle.interactable && w.canReceive && justPressed && w.hit) {
        toggle.runtimePressedHere = true;
    }
    if (justReleased) {
        if (toggle.runtimePressedHere && w.hit) {
            toggle.isOn = !toggle.isOn;
            toggle.onValueChanged = true;
            consumed = true;
        }
        toggle.runtimePressedHere = false;
    }
    toggle.runtimeLastMouse = w.mousePressed;
    return consumed;
}

/// @brief ScrollView: ホイールによるスクロール。
bool UpdateScrollWidget(const WidgetInput& w, UIScrollView& scroll)
{
    scroll.onValueChanged = false;
    const float wheel = w.ctx.gameplayInput ? input::input_detail::GameInputAccess::MouseScrollDelta()
        : input::Input::MouseScrollDelta();
    if (!(scroll.enabled && w.canReceive && w.hit && wheel != 0.0f)) {
        return false;
    }
    if (scroll.vertical) {
        scroll.scrollPosition.y -= wheel * scroll.sensitivity;
    }
    if (scroll.horizontal) {
        scroll.scrollPosition.x -= wheel * scroll.sensitivity;
    }
    scroll.scrollPosition.x = std::clamp(scroll.scrollPosition.x, 0.0f,
        (std::max)(0.0f, scroll.contentSize.x - w.rect.size.x));
    scroll.scrollPosition.y = std::clamp(scroll.scrollPosition.y, 0.0f,
        (std::max)(0.0f, scroll.contentSize.y - w.rect.size.y));
    scroll.onValueChanged = true;
    return true;
}

/// @brief 入力欄へ 1 バイトの入力を反映する (削除・改行・送信・通常の文字)。
void ApplyInputFieldByte(UIInputField& field, char character)
{
    if (character == '\b') {
        if (!field.text.empty()) {
            size_t characterStart = field.text.size() - 1;
            while (characterStart > 0
                   && (static_cast<unsigned char>(field.text[characterStart]) & 0xC0u) == 0x80u) {
                --characterStart;
            }
            field.text.erase(characterStart);
            field.onValueChanged = true;
        }
        return;
    }
    if (character == '\r' || character == '\n') {
        if (field.multiline) {
            field.text.push_back('\n');
            field.onValueChanged = true;
        } else {
            field.onSubmit = true;
            field.focused = false;
        }
        return;
    }
    if (!AcceptsInputByte(field, character)) {
        return;
    }

    // 既存の入力上限は UTF-8 のバイト数。削除・改行・送信には適用しない。
    if (field.characterLimit > 0 && static_cast<int>(field.text.size()) >= field.characterLimit) {
        return;
    }
    field.text.push_back(character);
    field.onValueChanged = true;
}

/// @brief InputField: フォーカスと文字入力。表示用の UIText も更新する。
bool UpdateInputFieldWidget(const WidgetInput& w, UIInputField& field)
{
    bool consumed = false;
    field.onValueChanged = false;
    field.onSubmit = false;
    if (w.mousePressed && w.canReceive) {
        field.focused = w.hit;
    }
    if (field.enabled && field.interactable && field.focused) {
        const auto text = w.ctx.gameplayInput ? input::input_detail::GameInputAccess::TextInput() : input::Input::TextInput();
        for (const char character : text) {
            ApplyInputFieldByte(field, character);
        }
        field.caretPosition = field.text.size();
        consumed = w.hit;
    }
    if (auto* inputText = w.go.GetComponent<UIText>()) {
        if (field.text.empty()) {
            inputText->text = field.placeholder;
        } else if (field.contentType == UIInputContentType::Password) {
            inputText->text.assign(field.text.size(), '*');
        } else {
            inputText->text = field.text;
        }
    }
    return consumed;
}

/// @brief UIEventTrigger: ポインターの動きをイベントへ変換する。
bool UpdateEventTriggerWidget(const WidgetInput& w, UIEventTrigger& trigger)
{
    trigger.pointerEnter = trigger.pointerExit = false;
    trigger.pointerDown = trigger.pointerUp = trigger.pointerClick = false;
    trigger.beginDrag = trigger.drag = trigger.endDrag = false;
    trigger.pointerPosition = w.mouse;
    trigger.dragDelta = w.mouse - trigger.runtimeLastPointer;
    const bool currentHit = trigger.enabled && w.canReceive && w.hit;
    trigger.pointerEnter = currentHit && !trigger.runtimeHovered;
    trigger.pointerExit = !currentHit && trigger.runtimeHovered;
    trigger.pointerDown = currentHit && w.mousePressed && !trigger.runtimeLastMouse;
    trigger.pointerUp = !w.mousePressed && trigger.runtimeLastMouse
        && trigger.runtimePressedHere;
    if (trigger.pointerDown) {
        trigger.runtimePressedHere = true;
        trigger.beginDrag = true;
    }
    trigger.drag = trigger.runtimePressedHere && w.mousePressed
        && trigger.dragDelta != math::Vector2::ZERO;
    if (trigger.pointerUp) {
        trigger.pointerClick = currentHit;
        trigger.endDrag = true;
        trigger.runtimePressedHere = false;
    }
    trigger.runtimeHovered = currentHit;
    trigger.runtimeLastMouse = w.mousePressed;
    trigger.runtimeLastPointer = w.mouse;
    return trigger.pointerDown || trigger.drag;
}

/// @brief 落とし先: 走査は最前面から降りてくるので、最初に当たった受け皿がいちばん手前。
void UpdateDropTargetWidget(const WidgetInput& w, UIDropTarget& target)
{
    target.received = false;
    target.hovered  = false;
    if (target.enabled && w.hit && w.ctx.dragFrame.hoveredTarget == nullptr
        && &w.go != w.ctx.dragFrame.activeSource) {
        w.ctx.dragFrame.hoveredTarget = &w.go;
    }
}

/// @brief 掴んで運ぶ。
bool UpdateDragSourceWidget(const WidgetInput& w, UIDragSource& drag)
{
    bool consumed = false;
    GameObject& go = w.go;
    drag.dropped = false;
    drag.droppedOn = {};
    const bool justPressed  = w.mousePressed && !drag.runtimeLastMouse;
    const bool justReleased = !w.mousePressed && drag.runtimeLastMouse;

    if (drag.enabled && w.canReceive && justPressed && w.hit) {
        drag.dragging = true;
        drag.originPosition = { go.transform.position.x, go.transform.position.y };
        // 掴んだ点と要素の左上のずれ。これを保たないと、掴んだ瞬間に
        // 要素がポインターへ吸い付いて飛ぶ。
        drag.grabOffset = { w.mouse.x - w.rect.pos.x,
                            w.mouse.y - w.rect.pos.y };
        consumed = true;
    }

    if (drag.dragging) {
        w.ctx.dragFrame.activeSource = &go;
        if (drag.moveWithPointer) {
            // rect は親の矩形とアンカーを解いた結果なので、その差分だけ動かす。
            // ローカル位置へ直接代入すると、アンカーを付けた要素が飛ぶ。
            const math::Vector2 desired = { w.mouse.x - drag.grabOffset.x,
                                            w.mouse.y - drag.grabOffset.y };
            go.transform.position.x += desired.x - w.rect.pos.x;
            go.transform.position.y += desired.y - w.rect.pos.y;
        }
        consumed = true;
        if (justReleased) {
            drag.dragging = false;
            // 落とし先の確定は階層を見終わってから (受け皿がまだ来ていない可能性)。
            w.ctx.dragFrame.releasedSource = &w.go;
        }
    }
    drag.runtimeLastMouse = w.mousePressed;
    return consumed;
}

/// @brief 矩形に入ったかを判定してから、widget を種類ごとに反応させる。
/// @return widget が入力を消費したか。
bool UpdateWidgets(const WidgetInput& w)
{
    GameObject& go = w.go;
    bool consumed = false;
    if (auto* slider = go.GetComponent<UISlider>()) {
        consumed |= UpdateSliderWidget(w, *slider);
    }
    if (auto* toggle = go.GetComponent<UIToggle>()) {
        consumed |= UpdateToggleWidget(w, *toggle);
    }
    if (auto* scroll = go.GetComponent<UIScrollView>()) {
        consumed |= UpdateScrollWidget(w, *scroll);
    }
    if (auto* field = go.GetComponent<UIInputField>()) {
        consumed |= UpdateInputFieldWidget(w, *field);
    }
    if (auto* trigger = go.GetComponent<UIEventTrigger>()) {
        consumed |= UpdateEventTriggerWidget(w, *trigger);
    }
    if (auto* target = go.GetComponent<UIDropTarget>()) {
        UpdateDropTargetWidget(w, *target);
    }
    if (auto* drag = go.GetComponent<UIDragSource>()) {
        consumed |= UpdateDragSourceWidget(w, *drag);
    }
    return consumed;
}

/// @name UIButton イベント処理
bool ProcessUIEventsRecursive(GameObject& go, UIInteractionContext& ctx, const UIEventScope& scope)
{
    if (!go.activeInHierarchy()) {
        return false;
    }

    bool groupInteractable   = scope.groupInteractable;
    bool groupBlocksRaycasts = scope.groupBlocksRaycasts;
    ApplyCanvasGroupState(go, groupInteractable, groupBlocksRaycasts);
    // 触れない群は配下ごと入力の対象から外す。走査自体は続ける ─ ドラッグ中の
    // 位置追従など、入力を受けない要素にも毎フレーム更新したい状態がある。
    const bool inputAvailable = scope.inputAvailable && groupInteractable;

    const UITransform2D resolved = scope.applySelfTransform
        ? ComposeUITransform(scope.parentTransform, go.transform, scope.parentTransform.parentSize)
        : scope.parentTransform;

    const Rect selfRect = RectFromTransform(go, resolved);
    const bool insideSelf = PointInRect(scope.mouse, selfRect);
    bool childrenInputAvailable = inputAvailable;
    // Mask も Scroll View も、枠の外に出た中身は触れない。描画のクリップと同じ条件に
    // しないと、スクロールした先の項目を「見えないまま」踏むことになる。
    if (ElementClipsChildren(go) && !insideSelf) {
        childrenInputAvailable = false;
    }
    const UITransform2D childTransform = MakeChildTransform(go, resolved, selfRect, scope.applySelfTransform);

    // 描画順の逆から入力を解決し、重なった UI では最前面の要素だけがポインターを受け取る。
    bool consumed = false;
    std::vector<GameObject*>& children = AcquireChildScratch(ctx, scope.depth);
    SortUIChildren(go, children);
    for (auto it = children.rbegin(); it != children.rend(); ++it) {
        const UIEventScope childScope{childTransform, scope.mouse, scope.mousePressed,
            childrenInputAvailable && !consumed, true, scope.depth + 1,
            groupInteractable, groupBlocksRaycasts};
        consumed |= ProcessUIEventsRecursive(**it, ctx, childScope);
    }

    if (auto* button = go.GetComponent<UIButton>()) {
        const bool buttonConsumed = UpdateButtonWidget(*button, selfRect, scope, inputAvailable, consumed);
        consumed |= buttonConsumed;
    }

    // ここから先の widget は、矩形に入ったかどうかを判定してから、種類ごとに反応させる。
    const Rect rect = RectFromTransform(go, resolved);
    const WidgetInput widgetInput{ctx, go, rect, scope.mouse, scope.mousePressed,
        PointInRect(scope.mouse, rect), inputAvailable && !consumed};
    consumed |= UpdateWidgets(widgetInput);

    // 素通しの群は「当たったが吸わない」。背後の要素へ判定を渡す。
    if (!groupBlocksRaycasts) {
        return false;
    }
    return consumed;
}

/// ポインター判定へ親から引き継ぐ状態。
struct UIHitScope {
    bool applyTransform = true; ///< 自身の変換を親へ合成するか。Canvas ルートは false。
    bool interactable = true; ///< 上位の UICanvasGroup が入力を許しているか。
    bool blocks = true; ///< 上位の UICanvasGroup が当たりを吸うか。
};

/// @brief 入力を受ける widget (有効で操作可能なもの) を持っているか。
bool HasPointerReceiver(GameObject& go)
{
    if (const auto* control = go.GetComponent<UIButton>(); control && control->enabled && control->isInteractable) {
        return true;
    }
    if (const auto* control = go.GetComponent<UISlider>(); control && control->enabled && control->interactable) {
        return true;
    }
    if (const auto* control = go.GetComponent<UIToggle>(); control && control->enabled && control->interactable) {
        return true;
    }
    if (const auto* control = go.GetComponent<UIInputField>(); control && control->enabled && control->interactable) {
        return true;
    }
    if (const auto* control = go.GetComponent<UIScrollView>(); control && control->enabled) {
        return true;
    }
    if (const auto* control = go.GetComponent<UIEventTrigger>(); control && control->enabled) {
        return true;
    }
    if (const auto* control = go.GetComponent<UIDragSource>(); control && control->enabled) {
        return true;
    }
    const auto* dropTarget = go.GetComponent<UIDropTarget>();
    return dropTarget && dropTarget->enabled;
}

bool HitUIElement(GameObject& go, const UITransform2D& parent, math::Vector2 pointer, UIHitScope scope = {})
{
    if (!go.activeInHierarchy()) {
        return false;
    }
    bool interactable = scope.interactable;
    bool blocks = scope.blocks;
    if (const auto* group = go.GetComponent<UICanvasGroup>(); group && group->enabled) {
        interactable = group->interactable && (group->ignoreParentGroups || interactable);
        blocks = group->blocksRaycasts && (group->ignoreParentGroups || blocks);
    }
    const auto resolved = scope.applyTransform
        ? ComposeUITransform(parent, go.transform, parent.parentSize) : parent;
    const Rect rect = RectFromTransform(go, resolved);
    const bool hit = rect.size.x > 0.0f && rect.size.y > 0.0f && PointInRect(pointer, rect);
    const auto childTransform = MakeChildTransform(go, resolved, rect, scope.applyTransform);
    if (!ElementClipsChildren(go) || hit) {
        for (int index = 0; index < go.GetChildCount(); ++index)
            if (auto* child = go.GetChild(index);
                child && HitUIElement(*child, childTransform, pointer, UIHitScope{true, interactable, blocks})) {
                return true;
            }
    }
    if (!hit || !interactable || !blocks) {
        return false;
    }
    return HasPointerReceiver(go);
}

bool ResolveCanvasPhysicalPointer(GameObject& go, const UICanvas& canvas, const UIInputView& view,
    math::Vector2& pointer)
{
    const float viewportWidth = (std::max)(1.0f, view.width);
    const float viewportHeight = (std::max)(1.0f, view.height);
    if (IsScreenSpaceRenderMode(canvas.renderMode)) {
        float width = 1.0f, height = 1.0f;
        ResolveScreenSpaceCanvasArea(canvas, viewportWidth, viewportHeight, width, height);
        pointer = {view.pointer.x * width / viewportWidth, view.pointer.y * height / viewportHeight};
        return true;
    }
    const auto ray = math::Ray::FromNDC(view.pointer.x / viewportWidth * 2.0f - 1.0f,
        1.0f - view.pointer.y / viewportHeight * 2.0f, view.cameraPosition,
        math::Matrix4::Inverse(view.viewProjection));
    const auto rotation = canvas.faceCamera ? view.cameraRotation : go.transform.worldRotation;
    const auto position = go.transform.worldPosition - rotation * math::Vector3::FORWARD * canvas.surfaceOffset;
    const auto world = math::Matrix4::TRS(position, rotation, math::Vector3::ONE);
    const auto plane = math::Plane::FromNormalAndPoint({world.m[0][2], world.m[1][2], world.m[2][2]}, position);
    float distance = 0.0f;
    if (canvas.worldScale <= 0.0f || !ray.IntersectPlane(plane, distance) || distance < 0.0f) {
        return false;
    }
    const auto hit = ray.At(distance);
    const auto local = MulMV(math::Matrix4::Inverse(world), {hit.x, hit.y, hit.z, 1.0f});
    pointer = {local.x / canvas.worldScale + canvas.canvasWidth * 0.5f,
        -local.y / canvas.worldScale + canvas.canvasHeight * 0.5f};
    return true;
}

/// @note ドラッグの後始末。走査が終わって初めて「どこへ落ちたか」が確定する。
void ResolveUIDrop(UIInteractionContext& ctx)
{
    GameObject* source = ctx.dragFrame.releasedSource;
    if (!source) {
        return;
    }
    auto* drag = source->GetComponent<UIDragSource>();
    if (!drag) {
        return;
    }

    GameObject* target = ctx.dragFrame.hoveredTarget;
    UIDropTarget* drop = target ? target->GetComponent<UIDropTarget>() : nullptr;
    // 種類が合わない受け皿は無かったことにする。accepts が空なら何でも受ける。
    if (drop && !drop->accepts.empty() && drop->accepts != drag->payload) {
        drop   = nullptr;
        target = nullptr;
    }

    drag->dropped = true;
    if (drop) {
        drag->droppedOn        = { target->GetID() };
        drop->received         = true;
        drop->receivedFrom     = { source->GetID() };
        drop->receivedPayload  = drag->payload;
    } else if (drag->returnOnDrop) {
        source->transform.position.x = drag->originPosition.x;
        source->transform.position.y = drag->originPosition.y;
    }

}
/// @name サブシステム
void UILayoutSystem(const std::vector<CanvasEntry>& canvases, UIInteractionContext& ctx,
                    float viewportWidth, float viewportHeight)
{
    for (const CanvasEntry& entry : canvases) {
        if (!entry.go->activeInHierarchy()) {
            continue;
        }
        const float scale = ResolveCanvasScale(*entry.canvas, viewportWidth, viewportHeight);
        // 並べる基準はセーフエリアの内側。Canvas 直付けの Layout Group が
        // 余白を無視して端まで詰めると、避けたはずの領域へ戻ってしまう。
        ApplyUILayoutRecursive(
            *entry.go,
            BuildCanvasRootTransform(*entry.canvas, viewportWidth, viewportHeight).parentSize,
            scale, ctx, entry.theme ? &*entry.theme : nullptr);
    }
}

/// @name フォーカス移動
/// @note 移動先の候補 1 件。矩形は Canvas 空間。
using UINavCandidate = UIInteractionContext::NavigationCandidate;

/// @note Canvas 配下から、フォーカスを置ける要素を矩形つきで集める。
/// @note 矩形は入力処理と同じ式で出す。別に計算すると、アンカーやレイアウトが絡んだ画面で
/// @note だけ「隣に見えるのに飛ばない」が出る。
void CollectNavCandidates(GameObject& go, const UITransform2D& parentTransform,
                          bool applySelfTransform, bool groupInteractable,
                          std::vector<UINavCandidate>& out)
{
    if (!go.activeInHierarchy()) {
        return;
    }

    if (const auto* group = go.GetComponent<UICanvasGroup>(); group && group->enabled) {
        groupInteractable = group->ignoreParentGroups
            ? group->interactable
            : (groupInteractable && group->interactable);
    }

    const UITransform2D resolved = applySelfTransform
        ? ComposeUITransform(parentTransform, go.transform, parentTransform.parentSize)
        : parentTransform;
    const Rect selfRect = RectFromTransform(go, resolved);

    if (groupInteractable) {
        if (auto* nav = go.GetComponent<UINavigation>();
            nav && nav->enabled && selfRect.size.x > 0.0f && selfRect.size.y > 0.0f) {
            out.push_back({ &go, nav, selfRect.pos, selfRect.size });
        }
    }

    UITransform2D childTransform = resolved;
    if (applySelfTransform) {
        childTransform.parentSize = selfRect.size;
    }
    if (const auto* scroll = go.GetComponent<UIScrollView>(); scroll && scroll->enabled) {
        childTransform.position -= RotateUIVector(scroll->scrollPosition, resolved.rotationZ);
    }

    for (int i = 0; i < go.GetChildCount(); ++i)
        if (GameObject* child = go.GetChild(i)) {
            CollectNavCandidates(*child, childTransform, true, groupInteractable, out);
        }
}

/// @note 方向 dir (単位ベクトル) にいちばん近い候補。無ければ nullptr。
/// @note 距離だけで選ぶと斜め後ろの近い項目が勝ち、下キーで上へ戻ることが起きる。
/// @note 進行方向の成分が横ずれを上回るものだけを候補にする。
const UINavCandidate* FindNearestInDirection(const std::vector<UINavCandidate>& candidates,
                                             const UINavCandidate& from, const math::Vector2& dir,
                                             const GameObject* exclude)
{
    const math::Vector2 origin = { from.rectPosition.x + from.rectSize.x * 0.5f,
                                   from.rectPosition.y + from.rectSize.y * 0.5f };
    const UINavCandidate* best = nullptr;
    float bestScore = 0.0f;

    for (const UINavCandidate& candidate : candidates) {
        if (candidate.go == exclude) {
            continue;
        }
        const math::Vector2 center = { candidate.rectPosition.x + candidate.rectSize.x * 0.5f,
                                       candidate.rectPosition.y + candidate.rectSize.y * 0.5f };
        const math::Vector2 delta = { center.x - origin.x, center.y - origin.y };
        const float along  = delta.x * dir.x + delta.y * dir.y;
        // 進みたい向きの逆
        if (along <= 0.0f) {
            continue;
        }
        const float lateral = std::fabs(delta.x * dir.y - delta.y * dir.x);
        // 45 度より外は「その方向」ではない
        if (lateral > along) {
            continue;
        }

        // 横ずれを重く見る。同じ距離なら真っ直ぐ並んでいるほうを選ぶ。
        const float score = along + lateral * 2.0f;
        if (!best || score < bestScore) {
            best = &candidate;
            bestScore = score;
        }
    }
    return best;
}

/// @note いま倒されている方向。倒していなければゼロ。
math::Vector2 ReadNavigationDirection(bool gameplayInput)
{
    const auto keyHeld = [gameplayInput](input::KeyCode key) {
        return gameplayInput ? input::input_detail::GameInputAccess::KeyHeld(key) : input::Input::KeyHeld(key);
    };
    const auto padButton = [gameplayInput](input::GamepadButton button, int pad) {
        return gameplayInput ? input::input_detail::GameInputAccess::PadButtonHeld(button, pad) : input::Gamepad::ButtonHeld(button, pad);
    };
    const auto padAxis = [gameplayInput](input::GamepadAxis axis, int pad) {
        return gameplayInput ? input::input_detail::GameInputAccess::PadAxis(axis, pad) : input::Gamepad::Axis(axis, pad);
    };
    math::Vector2 dir{};
    if (keyHeld(input::KeyCode::LEFT)) {
        dir.x -= 1.0f;
    }
    if (keyHeld(input::KeyCode::RIGHT)) {
        dir.x += 1.0f;
    }
    if (keyHeld(input::KeyCode::UP)) {
        dir.y -= 1.0f;
    }
    if (keyHeld(input::KeyCode::DOWN)) {
        dir.y += 1.0f;
    }

    const int pad = input::Gamepad::GetFirstConnectedPad();
    if (pad >= 0) {
        if (padButton(input::GamepadButton::DPAD_LEFT,  pad)) {
            dir.x -= 1.0f;
        }
        if (padButton(input::GamepadButton::DPAD_RIGHT, pad)) {
            dir.x += 1.0f;
        }
        if (padButton(input::GamepadButton::DPAD_UP,    pad)) {
            dir.y -= 1.0f;
        }
        if (padButton(input::GamepadButton::DPAD_DOWN,  pad)) {
            dir.y += 1.0f;
        }
        // スティックは倒し込みで初めて 1 方向として扱う。
        // 生値は静止時も 0 にならないので、デッドゾーンが無いとフォーカスが流れ続ける。
        constexpr float kStickThreshold = 0.6f;
        const float sx = padAxis(input::GamepadAxis::LEFT_STICK_X, pad);
        const float sy = padAxis(input::GamepadAxis::LEFT_STICK_Y, pad);
        if (sx < -kStickThreshold) {
            dir.x -= 1.0f;
        }
        if (sx >  kStickThreshold) {
            dir.x += 1.0f;
        }
        // スティックの +Y は上、Canvas の +Y は下
        if (sy >  kStickThreshold) {
            dir.y -= 1.0f;
        }
        if (sy < -kStickThreshold) {
            dir.y += 1.0f;
        }
    }

    // 斜めは扱わない。UI は縦横の格子で並んでいるので、斜めを許すと
    // 「どちらへ行きたかったのか」が入力から決まらない。
    if (std::fabs(dir.x) > std::fabs(dir.y)) {
        return { dir.x > 0.0f ? 1.0f : -1.0f, 0.0f };
    }
    if (std::fabs(dir.y) > 0.0f) {
        return { 0.0f, dir.y > 0.0f ? 1.0f : -1.0f };
    }
    return {};
}

bool ReadNavigationSubmit(bool gameplayInput)
{
    if (gameplayInput) {
        if (input::input_detail::GameInputAccess::KeyHeld(input::KeyCode::ENTER)
            || input::input_detail::GameInputAccess::KeyHeld(input::KeyCode::SPACE)) {
            return true;
        }
        const int gamePad = input::Gamepad::GetFirstConnectedPad();
        return gamePad >= 0 && input::input_detail::GameInputAccess::PadButtonHeld(input::GamepadButton::A, gamePad);
    }
    if (input::Input::KeyHeld(input::KeyCode::ENTER)) {
        return true;
    }
    if (input::Input::KeyHeld(input::KeyCode::SPACE)) {
        return true;
    }
    const int pad = input::Gamepad::GetFirstConnectedPad();
    return pad >= 0 && input::Gamepad::ButtonHeld(input::GamepadButton::A, pad);
}

/// フォーカス更新の入力。
struct NavigationInput {
    Scene& scene; ///< 対象の Scene。
    UICanvas& canvas; ///< フォーカスを持つ Canvas。
    GameObject& canvasGO; ///< Canvas の GameObject。
    const UITransform2D& canvasRoot; ///< Canvas ルートの変換。
    float unscaledDeltaTime; ///< TimeScale 未適用のフレーム秒。
};

/// フォーカスが決めたポインターの位置と押下。
struct NavigationPointer {
    math::Vector2 position{}; ///< Canvas 空間の位置。
    bool pressed = false; ///< 決定入力を押しているか。
};

/// @brief ナビゲーション入力を読める状態か。ゲーム入力が読めないときは、注入された入力があるときだけ読む。
bool CanReadNavigationInput(bool gameplayInput)
{
    if (!(gameplayInput && !core::Cursor::CanReadGameInput())) {
        return true;
    }
    bool injectedNavigation = false;
    for (const auto key : {input::KeyCode::LEFT, input::KeyCode::RIGHT, input::KeyCode::UP,
                          input::KeyCode::DOWN, input::KeyCode::ENTER, input::KeyCode::SPACE}) {
        injectedNavigation |= input::input_detail::GameInputAccess::InjectedKeyPending(key);
    }
    return injectedNavigation;
}

/// @brief いまのフォーカスの候補を返す。消えていたら selectOnStart の候補、無ければ先頭を選び直す。
const UINavCandidate* ResolveFocusedCandidate(UICanvas& canvas, const std::vector<UINavCandidate>& scratch)
{
    for (const UINavCandidate& candidate : scratch)
        if (candidate.go->GetID() == canvas.focusedObject.id) {
            return &candidate;
        }

    const UINavCandidate* current = nullptr;
    for (const UINavCandidate& candidate : scratch)
        if (candidate.nav->selectOnStart) {
            current = &candidate;
            break;
        }
    if (!current) {
        current = &scratch.front();
    }
    canvas.focusedObject = { current->go->GetID() };
    return current;
}

/// @brief 方向入力の繰り返し。倒し始めは即座に、以降は間隔をあけて 1 段ずつ。
/// @return 今フレームにフォーカスを 1 段動かすなら true。
bool AdvanceNavigationRepeat(UIInteractionContext& ctx, const UICanvas& canvas,
                             const math::Vector2& dir, float unscaledDeltaTime)
{
    if (dir.x == 0.0f && dir.y == 0.0f) {
        ctx.navHeldDirection = {};
        ctx.navRepeatTimer   = 0.0f;
        return false;
    }
    if (dir.x != ctx.navHeldDirection.x || dir.y != ctx.navHeldDirection.y) {
        ctx.navHeldDirection = dir;
        ctx.navRepeatTimer   = canvas.navigationRepeatDelay;
        return true;
    }
    // 未スケールの時間を使う。ポーズ中のメニューは timeScale = 0 で動くため、
    // スケール済みの刻みだと方向キーの連続入力が止まる。
    ctx.navRepeatTimer -= unscaledDeltaTime;
    if (ctx.navRepeatTimer <= 0.0f) {
        ctx.navRepeatTimer = canvas.navigationRepeatInterval;
        return true;
    }
    return false;
}

/// @brief 現在のフォーカスから方向 dir へ 1 段動かした先の候補を返す。動かせなければ nullptr。
const UINavCandidate* FindNextFocus(Scene& scene, const std::vector<UINavCandidate>& scratch,
                                    const UINavCandidate& current, const math::Vector2& dir)
{
    const UINavigation& nav = *current.nav;
    GameObject* explicitNext = nullptr;
    if (nav.mode == UINavigationMode::Explicit) {
        const EntityRef& link = dir.x < 0.0f ? nav.left
                              : dir.x > 0.0f ? nav.right
                              : dir.y < 0.0f ? nav.up
                                             : nav.down;
        explicitNext = link.Resolve(scene);
    }
    if (nav.mode == UINavigationMode::None) {
        return nullptr;
    }
    if (explicitNext) {
        for (const UINavCandidate& candidate : scratch)
            if (candidate.go == explicitNext) {
                return &candidate;
            }
        return nullptr;
    }
    if (nav.mode == UINavigationMode::Automatic) {
        return FindNearestInDirection(scratch, current, dir, current.go);
    }
    return nullptr;
}

/// @note フォーカスを更新し、決まった位置へポインターを移す。
/// @note 動かしたら true (呼び出し側はこのフレームのポインターをフォーカスへ寄せる)。
/// @param[in] in.unscaledDeltaTime TimeScale 未適用のフレーム秒。方向入力の繰り返し間隔を進める。
bool UINavigationSystem(const NavigationInput& in, UIInteractionContext& ctx, NavigationPointer& pointer)
{
    const bool gameplayInput = ctx.gameplayInput;
    if (!CanReadNavigationInput(gameplayInput)) {
        return false;
    }
    std::vector<UINavCandidate>& scratch = ctx.navigationScratch;
    scratch.clear();
    CollectNavCandidates(in.canvasGO, in.canvasRoot, false, true, scratch);
    for (UINavCandidate& candidate : scratch) {
        candidate.nav->focused = false;
    }
    if (scratch.empty()) {
        return false;
    }

    // いまのフォーカス。消えていたら選び直す。
    const UINavCandidate* current = ResolveFocusedCandidate(in.canvas, scratch);

    const math::Vector2 dir = ReadNavigationDirection(gameplayInput);
    if (AdvanceNavigationRepeat(ctx, in.canvas, dir, in.unscaledDeltaTime)) {
        if (const UINavCandidate* next = FindNextFocus(in.scene, scratch, *current, dir)) {
            current = next;
            in.canvas.focusedObject = { next->go->GetID() };
        }
    }

    current->nav->focused = true;

    // ポインターをフォーカスの中心へ置く。ここから先は既存のウィジェットが
    // マウスと同じように反応する (理由は UIPointer.hpp を参照)。
    // 組み込みナビゲーションの状態はこのパスに限り、仮想入力の所有はスクリプトが設定した UIPointer にだけ残す。
    pointer.position = { current->rectPosition.x + current->rectSize.x * 0.5f,
                         current->rectPosition.y + current->rectSize.y * 0.5f };
    pointer.pressed = ReadNavigationSubmit(gameplayInput);
    return true;
}

/// @brief go が Control を持っていれば、その押下・ドラッグなどの途中状態を打ち切る。
template<class... Controls>
void CancelInteractionsOf(GameObject& go)
{
    const auto cancel = [](auto* control) {
        if (control) {
            ui_detail::CancelInteraction(*control);
        }
    };
    (cancel(go.GetComponent<Controls>()), ...);
}

void CancelUIInteractionsRecursive(GameObject& go)
{
    CancelInteractionsOf<UIButton, UISlider, UIToggle, UIScrollView, UIInputField, UINavigation,
                         UIEventTrigger, UIDragSource, UIDropTarget>(go);
    for (int child = 0; child < go.GetChildCount(); ++child)
        if (auto* next = go.GetChild(child)) {
            CancelUIInteractionsRecursive(*next);
        }
}

/// UIEventSystem の入力。
struct UIEventInput {
    float viewportWidth = 0.0f; ///< ビューポートの幅。
    float viewportHeight = 0.0f; ///< ビューポートの高さ。
    math::Vector2 rawMouseInViewport; ///< ビューポート空間のポインター位置。
    bool mousePressed = false; ///< ポインターを押しているか。
    math::Matrix4 viewProjection; ///< カメラのビュー射影行列。
    math::Vector3 cameraWorldPos; ///< カメラのワールド位置。
    math::Quaternion cameraWorldRot; ///< カメラのワールド回転。
    UIRenderTargetView targetView = UIRenderTargetView::GameViewport; ///< 描画対象のビュー。
    float unscaledDeltaTime = 0.0f; ///< TimeScale 未適用のフレーム秒。
};

/// 方向入力のフォーカスが差し替えたポインター。
struct NavigationOverride {
    bool active = false; ///< 差し替えが有効か。
    NavigationPointer pointer; ///< 差し替え後のポインター。
};

/// @brief ゲーム入力の版が変わっていたら進行中の操作を打ち切り、入力のポインター状態をゲーム入力へ差し替える。
void BeginGameplayInputFrame(const std::vector<CanvasEntry>& canvases, UIInteractionContext& ctx, UIEventInput& input)
{
    const auto revision = input::input_detail::GameInputAccess::InteractionRevision();
    if (ctx.inputInteractionRevision != revision) {
        for (const auto& entry : canvases) {
            CancelUIInteractionsRecursive(*entry.go);
        }
        ctx.inputInteractionRevision = revision;
        ctx.navHeldDirection = {};
        ctx.navRepeatTimer = 0.0f;
    }
    input.rawMouseInViewport = ui_detail::ResolvePointerPosition(input.rawMouseInViewport,
        input::input_detail::GameInputAccess::PointerAvailable());
    input.mousePressed = input::input_detail::GameInputAccess::PointerPressed(input.mousePressed);
}

/// @brief ナビゲーションはポインターを差し替えるので、当たり判定より先に解く。
/// @note 既に差し替えが宣言されていれば手を出さない (ゲーム内カーソルを持つ画面が優先)。
/// フォーカスは画面に 1 つ。最初に受け持った Canvas が持つ。
NavigationOverride ResolveNavigationOverride(Scene& scene, const std::vector<CanvasEntry>& canvases,
                                             UIInteractionContext& ctx, const UIEventInput& input)
{
    NavigationOverride result;
    if (UIPointer::IsActive()) {
        return result;
    }
    for (const CanvasEntry& entry : canvases) {
        if (!entry.canvas->navigationEnabled) {
            continue;
        }
        if (!ShouldRenderCanvas(*entry.canvas, input.targetView, ctx.sceneDepthAvailable)) {
            continue;
        }
        const UITransform2D canvasRoot =
            BuildCanvasRootTransform(*entry.canvas, input.viewportWidth, input.viewportHeight);
        const NavigationInput navInput{scene, *entry.canvas, *entry.go, canvasRoot, input.unscaledDeltaTime};
        if (UINavigationSystem(navInput, ctx, result.pointer)) {
            result.active = true;
            break;
        }
    }
    return result;
}

/// @brief ポインターの出どころを選ぶ。ゲーム内カーソルがあればそれ、無ければナビゲーション、無ければマウス。
/// @note 判定は「Canvas 空間の座標 1 つと押下状態」だけで決まるので、入口を 1 つに絞れば
/// マウスとパッドの両対応をウィジェット側に書かずに済む (UIPointer.hpp)。
NavigationPointer ChoosePointer(const math::Vector2& mouse, bool mousePressed, const NavigationOverride& nav)
{
    if (UIPointer::IsActive()) {
        return {UIPointer::Position(), UIPointer::Pressed()};
    }
    if (nav.active) {
        return nav.pointer;
    }
    return {mouse, mousePressed};
}

/// @brief Canvas 1 枚の入力を処理する。ポインターを Canvas 空間へ直せない Canvas は何もしない。
/// @return この Canvas が入力を消費したか。
bool ProcessCanvasEvents(const CanvasEntry& entry, UIInteractionContext& ctx, const UIEventInput& input,
                         const NavigationOverride& nav, bool inputConsumed)
{
    // Canvas 直下の子から見た「親」は Canvas そのもの。
    // ここを 0 のままにするとアンカーが常に左上へ潰れる。
    const UITransform2D canvasRoot =
        BuildCanvasRootTransform(*entry.canvas, input.viewportWidth, input.viewportHeight);

    // WorldSpace ヒット判定: スクリーン座標→ワールドレイ→キャンバスピクセル
    if (!IsScreenSpaceRenderMode(entry.canvas->renderMode)
        && ctx.gameplayInput && !input::input_detail::GameInputAccess::PointerAvailable()
        && (UIPointer::IsActive() || nav.active)) {
        const NavigationPointer chosen = ChoosePointer({}, false, nav);
        entry.canvas->resolvedMousePosition = {-1.0e30f, -1.0e30f};
        return ProcessUIEventsRecursive(*entry.go, ctx,
            UIEventScope{canvasRoot, chosen.position, chosen.pressed, !inputConsumed, false});
    }

    // スクリーン空間のキャンバス（オーバーレイまたはカメラ投影）。
    // BuildCanvasRuntimeState を呼ばず直接計算する (cameraWorldRot 不要)
    const UIInputView inputView{input.viewportWidth, input.viewportHeight, input.rawMouseInViewport,
        input.viewProjection, input.cameraWorldPos, input.cameraWorldRot};
    math::Vector2 mouseInCanvas;
    if (!ResolveCanvasPhysicalPointer(*entry.go, *entry.canvas, inputView, mouseInCanvas)) {
        return false;
    }
    const NavigationPointer chosen = ChoosePointer(mouseInCanvas, input.mousePressed, nav);

    // ここへ残すのは常に「OS のマウスを Canvas 空間へ直した値」。差し替え後の値を
    // 返すと、カーソルを動かす側が自分の出力を読み直してマウスで動かせなくなる。
    // 式は renderMode / Canvas Scaler / viewport 寸法で決まるので、スクリプト側で
    // 書き直させると viewport ≠ ウィンドウの場面でだけ静かにずれる。
    entry.canvas->resolvedMousePosition = mouseInCanvas;
    return ProcessUIEventsRecursive(*entry.go, ctx,
        UIEventScope{canvasRoot, chosen.position, chosen.pressed, !inputConsumed, false});
}

void UIEventSystem(Scene& scene, const std::vector<CanvasEntry>& canvases, UIInteractionContext& ctx,
                   UIEventInput input)
{
    // ドラッグの持ち越しはフレームごとに作り直す。
    // 前フレームの受け皿が残っていると、離した瞬間に古い相手へ落ちる。
    ctx.dragFrame = {};
    if (ctx.gameplayInput) {
        BeginGameplayInputFrame(canvases, ctx, input);
    }
    const NavigationOverride nav = ResolveNavigationOverride(scene, canvases, ctx, input);

    // Canvas 間でも描画順の逆から入力を解決し、最前面で消費された入力を背面へ渡さない。
    if (ctx.gameplayInput && !input::input_detail::GameInputAccess::PointerAvailable()
        && !UIPointer::IsActive() && !nav.active) {
        for (const auto& entry : canvases) {
            CancelUIInteractionsRecursive(*entry.go);
        }
        return;
    }
    bool inputConsumed = false;
    for (auto canvasIt = canvases.rbegin(); canvasIt != canvases.rend(); ++canvasIt) {
        const CanvasEntry& entry = *canvasIt;
        if (!ShouldRenderCanvas(*entry.canvas, input.targetView, ctx.sceneDepthAvailable)) {
            CancelUIInteractionsRecursive(*entry.go);
            continue;
        }
        inputConsumed |= ProcessCanvasEvents(entry, ctx, input, nav, inputConsumed);
    }

    // 落とし先が決まるのは全 Canvas を見終わったあと。
    ResolveUIDrop(ctx);
}

}
math::Vector2 GetCanvasRectSize(const UICanvas& canvas, float viewportWidth, float viewportHeight)
{
    return ResolveCanvasRectSize(canvas, viewportWidth, viewportHeight);
}
bool UIPointerOverUI(Scene& scene, const UIInputView& view)
{
    if (!std::isfinite(view.width) || !std::isfinite(view.height) || view.width <= 0.0f || view.height <= 0.0f) {
        return false;
    }
    const bool overridden = UIPointer::IsActive();
    if (!overridden && (view.gameplayInput && !input::input_detail::GameInputAccess::PointerAvailable()
        || !std::isfinite(view.pointer.x) || !std::isfinite(view.pointer.y)
        || view.pointer.x < 0.0f || view.pointer.y < 0.0f
        || view.pointer.x > view.width || view.pointer.y > view.height)) {
        return false;
    }
    for (const auto id : ui_detail::CollectCanvasEntities(scene)) {
        auto* canvas = scene.GetComponent<UICanvas>(id);
        auto* object = scene.GetGameObject(id);
        if (!canvas || !object || !ShouldRenderCanvas(*canvas, UIRenderTargetView::GameViewport, view.sceneDepthAvailable)) {
            continue;
        }
        math::Vector2 pointer;
        if (overridden) {
            pointer = UIPointer::Position();
        } else if (!ResolveCanvasPhysicalPointer(*object, *canvas, view, pointer)) {
            continue;
        }
        if (HitUIElement(*object, BuildCanvasRootTransform(*canvas, view.width, view.height), pointer, UIHitScope{false})) {
            return true;
        }
    }
    return false;
}

std::size_t UITextVisibleLength(const std::string& text, bool richText)
{
    UIRichTextState style{};
    std::size_t count = 0;
    std::size_t offset = 0;
    std::size_t begin  = 0;
    // fontSize は `<size>` の解釈にしか使わない。文字数には影響しないので 1 でよい。
    while (NextRichGlyph(text, offset, richText, 1.0f, style, begin) != 0) {
        ++count;
    }
    return count;
}

void UpdateUILayout(Scene& scene, UIInteractionContext& context, float width, float height)
{
    const int generation = asset::AssetManager::GetAssetGeneration();
    if (context.cachedMetricsGeneration != generation) {
        context.fontMetricsCache.clear();
        context.cachedMetricsGeneration = generation;
    }
    std::vector<CanvasEntry> canvases;
    CollectCanvases(scene, canvases);
    UITextSizeSystem(canvases, context, width, height);
    UILayoutSystem(canvases, context, width, height);
}
void UpdateUIInteraction(Scene& scene, UIInteractionContext& context, const UIInputView& view, bool pressed)
{
    if (!std::isfinite(view.width) || !std::isfinite(view.height) || view.width <= 0.0f || view.height <= 0.0f) {
        return;
    }
    const auto generation = scene.GetRenderSceneGeneration();
    if (context.sceneGeneration != generation) {
        context.sceneGeneration = generation;
        context.lastInputFrame = ~std::uint64_t{0};
        context.navHeldDirection = {};
        context.navRepeatTimer = 0.0f;
        context.inputInteractionRevision = ~std::uint64_t{0};
        context.dragFrame = {};
    }
    context.sceneDepthAvailable = view.sceneDepthAvailable;
    if (!view.sceneDepthAvailable) {
        std::vector<CanvasEntry> canvases;
        CollectCanvases(scene, canvases);
        for (const auto& entry : canvases)
            if (!ShouldRenderCanvas(*entry.canvas, UIRenderTargetView::GameViewport, false)) {
                CancelUIInteractionsRecursive(*entry.go);
            }
    }
    if (context.lastInputFrame == view.frameCount) {
        return;
    }
    context.lastInputFrame = view.frameCount;
    context.gameplayInput = view.gameplayInput;
    UpdateUILayout(scene, context, view.width, view.height);
    std::vector<CanvasEntry> canvases;
    CollectCanvases(scene, canvases);
    UIEventSystem(scene, canvases, context,
        {view.width, view.height, view.pointer, pressed, view.viewProjection, view.cameraPosition,
         view.cameraRotation, UIRenderTargetView::GameViewport, view.unscaledDeltaTime});
}
}
