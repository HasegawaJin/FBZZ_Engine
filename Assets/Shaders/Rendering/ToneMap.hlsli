/// @file    ToneMap.hlsli
/// @brief   HDR → LDR トーンマッピング
/// @author  Hasegawa Jin
/// @date    2026-12-08
#ifndef TONEMAP_HLSLI
#define TONEMAP_HLSLI

#include "Common/Color.hlsli"

// =========================================================================
// ACES Filmic トーンマッピング
//   映画業界標準の色域変換。黒つぶれ・白飛びを抑えつつコントラストを強調する。
//   係数は Krzysztof Narkowicz の近似式 (2016) を使用。
// =========================================================================
float3 ToneMap_ACES(float3 hdr)
{
    const float a = 2.51f;
    const float b = 0.03f;
    const float c = 2.43f;
    const float d = 0.59f;
    const float e = 0.14f;
    return saturate((hdr * (a * hdr + b)) / (hdr * (c * hdr + d) + e));
}

// =========================================================================
// Reinhard トーンマッピング
//   シンプルで安定。ACES より彩度が落ちやすい。デバッグ用途に便利。
// =========================================================================
float3 ToneMap_Reinhard(float3 hdr)
{
    return hdr / (hdr + 1.0f);
}

// =========================================================================
// Khronos PBR Neutral トーンマッピング
//   基準となる色 (反射率の範囲の色) はほぼそのまま通し、明るい所だけを圧縮して白へ寄せる。
//   リバリーや看板の色を作った通りに見せたいときに使う。出力は表示用の線形値。
// @see https://github.com/KhronosGroup/ToneMapping/blob/main/PBR_Neutral/README.md Khronos PBR Neutral Tone Mapper
// =========================================================================
float3 ToneMap_PbrNeutral(float3 color)
{
    const float startCompression = 0.8f - 0.04f;
    const float desaturation = 0.15f;

    // 暗部のわずかな持ち上げを打ち消す。
    const float darkest = min(color.r, min(color.g, color.b));
    const float offset = darkest < 0.08f ? darkest - 6.25f * darkest * darkest : 0.04f;
    color -= offset;

    const float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression)
        return color;

    // 最も明るい成分を 1 へ漸近させ、圧縮した分だけ白へ寄せる。
    const float headroom = 1.0f - startCompression;
    const float newPeak = 1.0f - headroom * headroom / (peak + headroom - startCompression);
    color *= newPeak / peak;
    const float toWhite = 1.0f - 1.0f / (desaturation * (peak - newPeak) + 1.0f);
    return lerp(color, newPeak.xxx, toWhite);
}

// =========================================================================
// AgX トーンマッピング
//   入力を AgX の作業色空間へ写して対数で正規化し、S 字曲線を掛けてから戻す。
//   強い光が色相を保ったまま白へ抜け、テールランプやナイトレースの照明が黄色く転ばない。
//   曲線は 6 次多項式の近似。逆行列の後の値は 2.2 乗で符号化された表示値なので、線形へ戻して返す。
// @see https://github.com/sobotka/AgX AgX (Troy Sobotka)
// @see https://iolite-engine.com/blog_posts/minimal_agx_implementation Minimal AgX Implementation (Benjamin Wrensch)
// =========================================================================
float3 ToneMap_AgXContrast(float3 x)
{
    const float3 x2 = x * x;
    const float3 x4 = x2 * x2;
    return 15.5f * x4 * x2 - 40.14f * x4 * x + 31.96f * x4 - 6.868f * x2 * x + 0.4298f * x2 + 0.1191f * x - 0.00232f;
}

float3 ToneMap_AgX(float3 color)
{
    // GLSL の列優先 mat3 * v と同じ結果になるよう、行ベクトルを左から掛ける。
    const float3x3 toAgX = float3x3(
        0.842479062253094f, 0.0423282422610123f, 0.0423756549057051f,
        0.0784335999999992f, 0.878468636469772f, 0.0784336f,
        0.0792237451477643f, 0.0791661274605434f, 0.879142973793104f);
    const float3x3 fromAgX = float3x3(
        1.19687900512017f, -0.0528968517574562f, -0.0529716355144438f,
        -0.0980208811401368f, 1.15190312990417f, -0.0980434501171241f,
        -0.0990297440797205f, -0.0989611768448433f, 1.15107367264116f);
    const float minEv = -12.47393f;
    const float maxEv = 4.026069f;

    float3 encoded = mul(max(color, 1.0e-10f), toAgX);
    encoded = clamp(log2(encoded), minEv, maxEv);
    encoded = (encoded - minEv) / (maxEv - minEv);
    encoded = ToneMap_AgXContrast(encoded);
    encoded = mul(encoded, fromAgX);
    return pow(saturate(encoded), 2.2f);
}

// =========================================================================
// 内村式 (グランツーリスモ) トーンマッピング
//   暗部 (べき曲線)・中間の直線部・明部の肩 (指数で最大輝度へ漸近) を重みでつなぐ。
//   係数は講演の既定値 (最大輝度 1、コントラスト 1、直線部 0.22～0.62)。
// @see Uchimura (Polyphony Digital), "HDR theory and practice", CEDEC 2017 (講演資料の式と既定値)
// =========================================================================
float ToneMap_GranTurismoChannel(float x)
{
    const float maxBrightness = 1.0f;  // P
    const float contrast = 1.0f;       // a
    const float linearStart = 0.22f;   // m
    const float linearLength = 0.4f;   // l
    const float blackTightness = 1.33f; // c
    const float pedestal = 0.0f;       // b

    const float linearSpan = (maxBrightness - linearStart) * linearLength / contrast;
    const float shoulderStart = linearStart + linearSpan;
    const float shoulderValue = linearStart + contrast * linearSpan;
    const float shoulderRate = contrast * maxBrightness / (maxBrightness - shoulderValue);

    const float toe = linearStart * pow(max(x, 0.0f) / linearStart, blackTightness) + pedestal;
    const float linearPart = linearStart + contrast * (x - linearStart);
    const float shoulder = maxBrightness - (maxBrightness - shoulderValue) * exp(-shoulderRate * (x - shoulderStart) / maxBrightness);

    // 暗部は 0～m でなめらかに直線部へ移り、肩は直線部の終わりで切り替える。
    const float toeBlend = saturate(x / linearStart);
    const float toeWeight = 1.0f - toeBlend * toeBlend * (3.0f - 2.0f * toeBlend);
    const float shoulderWeight = x >= shoulderStart ? 1.0f : 0.0f;
    const float linearWeight = 1.0f - toeWeight - shoulderWeight;
    return toe * toeWeight + linearPart * linearWeight + shoulder * shoulderWeight;
}

float3 ToneMap_GranTurismo(float3 color)
{
    return float3(ToneMap_GranTurismoChannel(color.r), ToneMap_GranTurismoChannel(color.g), ToneMap_GranTurismoChannel(color.b));
}

/// @note C++ の renderer::ToneMapper と同じ並び。
static const int TONEMAPPER_ACES_NARKOWICZ = 0;
static const int TONEMAPPER_PBR_NEUTRAL = 1;
static const int TONEMAPPER_AGX = 2;
static const int TONEMAPPER_GRAN_TURISMO = 3;

/// @brief 露出を掛けた HDR を、選んだトーンマッパーで表示用の線形値 [0, 1] にする。
float3 ToneMapWith(float3 exposed, int toneMapper)
{
    [branch]
    if (toneMapper == TONEMAPPER_PBR_NEUTRAL)
        return saturate(ToneMap_PbrNeutral(exposed));
    [branch]
    if (toneMapper == TONEMAPPER_AGX)
        return ToneMap_AgX(exposed);
    [branch]
    if (toneMapper == TONEMAPPER_GRAN_TURISMO)
        return saturate(ToneMap_GranTurismo(exposed));
    return ToneMap_ACES(exposed);
}

/// @brief 露出 → 選んだトーンマッパー → sRGB ガンマ補正。toneMapper が既定 (0) なら FinalOutput と同じ。
float3 FinalOutputWith(float3 hdr, float exposure, int toneMapper)
{
    return LinearToSRGB(ToneMapWith(hdr * exposure, toneMapper));
}

// =========================================================================
// Exposure 適用 + ACES + Gamma 補正をまとめた最終出力関数
//   exposure : カメラ露出値 (1.0 = 等倍)
// =========================================================================
float3 FinalOutput(float3 hdr, float exposure)
{
    float3 exposed = hdr * exposure;
    float3 tonemapped = ToneMap_ACES(exposed);
    return LinearToSRGB(tonemapped);
}

#endif // TONEMAP_HLSLI