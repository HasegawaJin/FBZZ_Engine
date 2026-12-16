/// @file    UITextGradient.hlsl
/// @brief   文字へグラデーションと縁取りを適用する。
/// @author  Hasegawa Jin
/// @date    2026-08-23

/// @note Material/UITextGradient.hlsl | UI
/// @note 文字にグラデーションと縁取りを乗せるテキストマテリアル。

/// @note 前提 (組み込みの UIText.hlsl と同じ):
/// @note t0 はフォントアトラスで、`.r` がカバレッジ。SDF ではないので
/// @note 距離場前提のしきい値処理をしてはいけない。

/// @note 制約: g_Rect は 0 が渡る (1 ドローに複数グリフを詰めるため矩形が定まらない)。
/// @note グラデーションはグリフ内の UV ではなくアトラス UV 基準になるため、
/// @note 縦方向のグラデーションだけが意図どおりに出る。
#include "UI/UICommon.hlsli"
#include "UI/UIShading.hlsli"

cbuffer MaterialConstants : register(CB_MATERIAL)
{
    float4 topColor;        ///< @note 文字の上端の色              offset  0
    float4 bottomColor;     ///< @note 文字の下端の色              offset 16
    float4 outlineColor;    ///< @note 縁取りの色                  offset 32
    float  outlineWidth;    ///< @note 縁取りの太さ (画面 px)      offset 48
    float  gradientPower;   ///< @note 上下の寄り (1 = 線形)       offset 52
    float  _pad0;           ///< @note offset 56
    float  _pad1;           ///< @note offset 60
};

UIPixelInput VSMain(UIVertexInput input)
{
    return UIAtlasVertexMain(input);
}

float4 PSMain(UIPixelInput input) : SV_TARGET
{
    float coverage = g_Texture.Sample(g_Sampler, input.uv).r;

    /// @note 組み込みと同じく、傾斜を画面 1 ピクセル幅へ正規化してから閾値を取る。
    /// @note ここを smoothstep の固定幅にすると、拡大時に縁が階段状になる。
    float width = UITextFieldWidth(input.uv, coverage);
    float alpha = saturate((coverage - 0.5f) / width + 0.5f);

    /// @note 縁取り: 本体より外側の、カバレッジがまだ立っている帯。
    /// @note カバレッジを 2 段のしきい値で切るか: アトラスは 1 テクセル幅の傾斜しか
    /// @note 持たないので、太い縁は作れない。outlineWidth は「傾斜のどこで切るか」で、
    /// @note 画面上の実寸としては 1px 前後が上限になる。それ以上が要るなら
    /// @note アトラス生成側で膨張させたページを別スロットへ持つこと。
    float outlineAlpha = 0.0f;
    if (outlineWidth > 0.0f && outlineColor.a > 0.0f) {
        float outer = saturate((coverage - 0.5f) / width + 0.5f + outlineWidth);
        outlineAlpha = saturate(outer - alpha);
    }

    float t = saturate(pow(saturate(input.uv.y), max(gradientPower, 1e-3f)));
    float3 body = lerp(topColor.rgb, bottomColor.rgb, t);

    float4 result = float4(body, topColor.a * alpha);
    if (outlineAlpha > 0.0f) {
        float4 outline = float4(outlineColor.rgb, outlineColor.a * outlineAlpha);
        result = UI_Over(result, outline);
    }
    result *= UITint(input);

    clip(result.a - 0.002f);
    return result;
}
