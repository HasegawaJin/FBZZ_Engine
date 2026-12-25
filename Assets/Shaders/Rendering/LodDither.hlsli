/// @file LodDither.hlsli
/// @brief LOD 切り替えのディザクロスフェード
/// @author Hasegawa Jin
/// @date 2026-08-25
#ifndef LOD_DITHER_HLSLI
#define LOD_DITHER_HLSLI

#include "Common/AdvancedGraphicsConstants.hlsli"
#include "Common/Random.hlsli"

// LOD が入れ替わる間、旧レベルは画素の一部だけを残して消え、新レベルは
// 残りの画素だけを描いて現れる。2 つを足すと必ず画面が埋まるので穴が開かない。
// 中間状態のまだら模様は TAA が数フレームで溶かす。
//
// WHY アルファブレンドでないか: LOD の入れ替えは不透明パスの中で起きる。半透明にすると
//     描画順の管理と深度書き込みの制御が要り、ソートの都合で不透明の後ろへ回る。
//
// WHY Alpha-to-Coverage でないか: このエンジンは MSAA を使わない (全 RT が
//     SampleDesc.Count = 1)。サンプルが 1 枚では A2C は 2 値クリップに退化する。

/// @brief しきい値をフレームごとにずらす量 [0, 1)。TAA のジッターの番号から決め、ジッターの無いビューでは 0 のまま変わらない。
/// @note 横のジッターは Halton 列 (基数 2) の 8 個 (0.5, 0.25, 0.75, ..., 0.0625) を画素単位で ±0.5 へ寄せたもの (ViewPreparation.cpp)。
/// @note 8 等分の値をどれも 1 回ずつ通るので、どの画素も 8 フレームで同じ割合だけ残る。TAA は止まった画素を直近 8 相の平均で作る
/// @note (TAA.hlsl の ResolveCycle) ので、混ざったまま止まっていてもちらつかない。画面に固定した模様では、平均しても網目がそのまま残る。
/// @note ORDER は、番号 (左のジッターから順) ごとのずらす量。TAA は描いた絵をジッターの位置で双線形に読み直すので、画素の残るフレームの
/// @note ジッターが片側へ寄ると、平均しても網目が残る。並べ方をすべて比べ、止まった絵に残る網目と、混合の途中の揺れが最も小さい順にした。
/// @note ジッターの番号をそのまま使うのに比べて、どちらも約半分になる。
float FBZZ_LodDitherPhase()
{
    static const float ORDER[8] = { 6.0f, 4.0f, 3.0f, 5.0f, 0.0f, 2.0f, 1.0f, 7.0f };
    const float halton = taaJitterX * screenWidth * 0.5f + 0.5f;
    return ORDER[uint(halton * 8.0f + 0.25f) & 7u] * 0.125f;
}

void FBZZ_ClipLodDither(float threshold, float lodDither)
{
    clip(lodDither > 0.0f ? (lodDither - threshold) : (threshold + lodDither));
}

/// LOD 遷移中の画素を捨てる。ピクセルシェーダーの先頭で呼ぶ。
///   lodDither: ObjectConstants.objectParams.x。常駐描画では PSInput::lodFade (FBZZ_LOD_DITHER で受け取る)
///      0    — 遷移していない。全画素を残す
///      > 0  — 出現中。しきい値 lodDither 未満の画素だけ残す
///      < 0  — 退場中。しきい値 -lodDither 以上の画素だけ残す
///
/// 出現側と退場側で判定の向きが逆なのが肝。同じ向きにすると両者が同じ画素を
/// 描いて、残り半分がどちらにも描かれない穴になる。
void ApplyLodDither(float2 svPosition, float lodDither)
{
    if (lodDither == 0.0f)
        return;

    FBZZ_ClipLodDither(frac(InterleavedGradientNoise(svPosition) + FBZZ_LodDitherPhase()), lodDither);
}

/// 影の深度を描くパスの ApplyLodDither。しきい値をフレームで変えない。
/// 影はフレームをまたいで使い回すことがあり、模様を動かすと、描き直した瞬間だけ影の縁が動く。
void ApplyShadowLodDither(float2 svPosition, float lodDither)
{
    if (lodDither == 0.0f)
        return;

    FBZZ_ClipLodDither(InterleavedGradientNoise(svPosition), lodDither);
}

/// @brief この変種が ApplyLodDither へ渡す値。常駐描画は個体ごとの値を頂点シェーダーから、それ以外は物体の定数から受け取る。
#ifdef FBZZ_INSTANCE_LOD_FADE
#define FBZZ_LOD_DITHER(input) ((input).lodFade)
#else
#define FBZZ_LOD_DITHER(input) (objectParams.x)
#endif

#endif // LOD_DITHER_HLSLI
