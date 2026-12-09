/// @file    UIRect.hpp
/// @brief   UI 要素の矩形・アンカー・ピボットの定義と、その解決規則
/// @author  Hasegawa Jin
/// @date    2026-08-22

/// @note 1 ファイルに集約: position の意味が UIImage (左上基準) と UIText (align 依存) で
/// @note 食い違い、合成式も UISystem.cpp と Editor 側で二重化していた。
/// @note アンカー (親のどこを基準にするか) とピボット (自分のどこを合わせるか) は別の問いで、
/// @note 分けないと「右下基準で右下合わせ」以外の配置 (右下から 20px 内側等) ができない。
#pragma once

#include <Engine/Reflection/Reflection.hpp>
#include <cmath>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>

namespace fbzz::scene {

/// @param[in] angle Canvas の回転角 [rad]。
[[nodiscard]] inline math::Vector2 RotateUIVector(const math::Vector2& v, float angle)
{
    const float c = std::cosf(angle);
    const float s = std::sinf(angle);
    return { v.x * c - v.y * s, v.x * s + v.y * c };
}

/// @note Quaternion の入力値を直接使い、既存 UI の Z 回転抽出式を保つ。
[[nodiscard]] inline float ExtractUIZRotation(const math::Quaternion& q)
{
    return std::atan2f(2.0f * (q.w * q.z + q.x * q.y),
                       1.0f - 2.0f * (q.y * q.y + q.z * q.z));
}

/// @note UI 要素の矩形 (Canvas 空間、原点は左上・y は下向き)。
struct UIRect {
    math::Vector2 position = math::Vector2::ZERO; ///< 左上
    math::Vector2 size     = math::Vector2::ZERO; ///< UI のレイアウトに使う矩形の幅と高さ。

    /// @brief 矩形の中心を返す。
    [[nodiscard]] math::Vector2 Center() const
    {
        return { position.x + size.x * 0.5f, position.y + size.y * 0.5f };
    }
    /// @note 正規化座標 (0,0)=左上 〜 (1,1)=右下 の点を返す。
    [[nodiscard]] math::Vector2 PointAt(const math::Vector2& normalized) const
    {
        return { position.x + size.x * normalized.x, position.y + size.y * normalized.y };
    }
    /// @brief 点が矩形の内側にあるか返す。境界を含む。
    /// @param[in] point 調べる点。
    [[nodiscard]] bool Contains(const math::Vector2& point) const
    {
        return point.x >= position.x && point.x <= position.x + size.x
            && point.y >= position.y && point.y <= position.y + size.y;
    }
};

/// @note 親の矩形内の基準点と、自分の矩形内の合わせ点。どちらも 0..1 の正規化座標。
/// @note 既定 (0,0)/(0,0) は旧 UIImage の挙動と一致し既存シーンは動かない。ストレッチは
/// @note axis ごとの bool で持つ (anchorMax==anchor 判定だと anchorMax 未保存の旧シーンが壊れる)。
struct UIAnchor {
    math::Vector2 anchor = math::Vector2::ZERO; ///< 親のどこを基準にするか (ストレッチ時は下限)
    math::Vector2 pivot  = math::Vector2::ZERO; ///< 自分のどこをその点へ合わせるか

    /// @note ストレッチする軸。true にすると、その軸のサイズは自分の scale ではなく
    /// @note 「anchor 〜 anchorMax が親の上で占める幅」から決まる。
    bool stretchX = false; ///< 左右アンカーの間隔に合わせて矩形の幅を伸縮するかどうか。
    bool stretchY = false; ///< 上下アンカーの間隔に合わせて矩形の高さを伸縮するかどうか。
    math::Vector2 anchorMax = math::Vector2::ONE; ///< ストレッチ時の上限アンカー。stretch していない軸では読まない。
    /// @note ストレッチ時の上限側の余白 (Canvas ピクセル)。下限側は transform.position が担う。
    /// @note 無いと画面幅いっぱいの帯しか作れず、「左右 40px を空けた帯」等が表現できない。
    math::Vector2 offsetMax = math::Vector2::ZERO; ///< 右下アンカーの基準位置から矩形の右下端までのオフセット。

    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("anchor", anchor);
        r.Tooltip("What of the parent to use as the reference. (0,0)=top-left (0.5,0.5)=center (1,1)=bottom-right."
                  "The positional relationship is kept even when the Canvas resolution changes."
                  "On a stretched axis this becomes the lower-bound anchor");
        r.Field("pivot", pivot);
        r.Tooltip("What of itself to align to the reference point. (0,0)=top-left (0.5,0.5)=center."
                  "Also the center of rotation and scaling. Not used on a stretched axis");
        r.Field("stretchX", stretchX);
        r.Tooltip("Makes the width follow the parent. The width is determined not by scale.x but by "
                  "the range anchor.x to anchorMax.x");
        r.Field("stretchY", stretchY);
        r.Tooltip("Makes the height follow the parent");
        r.FieldIf("anchorMax", anchorMax, stretchX || stretchY,
                  "Upper-bound anchor of the stretch. (1,1) reaches the parent's bottom-right");
        r.FieldIf("offsetMax", offsetMax, stretchX || stretchY,
                  "Margin on the upper side (px). The margin on the lower side is handled by position");
    }
};

/// @note 最終的な矩形を求める。UISystem と Editor はどちらもこれだけを使うこと。
/// @note 点アンカー   … 左上 = 親サイズ × anchor + ローカル位置 - 自分のサイズ × pivot
/// @note ストレッチ軸 … 下限 = 親サイズ × anchor    + ローカル位置
/// @note 上限 = 親サイズ × anchorMax - offsetMax
/// @param[in] parentSize 親要素の矩形サイズ。直下が Canvas なら Canvas の寸法。
/// @param[in] localPosition transform.position.xy (基準点からのずれ / 下限側の余白)
/// @param[in] size この要素の矩形サイズ。ストレッチする軸では使わない。
[[nodiscard]] inline UIRect ResolveUIRect(const math::Vector2& parentSize,
                                          const math::Vector2& localPosition,
                                          const math::Vector2& size,
                                          const UIAnchor& anchoring)
{
    // 軸ごとに独立して解く。片方だけストレッチする構成 (画面幅の帯・縦の仕切り) が
    // 実用上いちばん多く、両軸を 1 つの式へ押し込めない。
    const auto axis = [](float parent, float local, float extent, float anchorLow,
                         float anchorHigh, float offsetHigh, float pivot,
                         bool stretch, float& outPosition, float& outSize) {
        if (!stretch) {
            outSize     = extent;
            outPosition = parent * anchorLow + local - extent * pivot;
            return;
        }
        const float low  = parent * anchorLow + local;
        const float high = parent * anchorHigh - offsetHigh;
        outPosition = low;
        // 余白どうしが行き違っても矩形を裏返さない。裏返ると当たり判定が
        // 「どこにも当たらない」ではなく「常に当たる」側へ倒れることがある。
        outSize = high > low ? high - low : 0.0f;
    };

    UIRect rect{};
    axis(parentSize.x, localPosition.x, size.x, anchoring.anchor.x, anchoring.anchorMax.x,
         anchoring.offsetMax.x, anchoring.pivot.x, anchoring.stretchX,
         rect.position.x, rect.size.x);
    axis(parentSize.y, localPosition.y, size.y, anchoring.anchor.y, anchoring.anchorMax.y,
         anchoring.offsetMax.y, anchoring.pivot.y, anchoring.stretchY,
         rect.position.y, rect.size.y);
    return rect;
}

}
