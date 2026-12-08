/// @file    AppearanceFields.hlsli
/// @brief   固定の Fiber 先頭部の後ろへ足す、プロジェクト固有の型付きパラメータ。
/// @author  Hasegawa Jin
/// @date    2026-10-24
    float4 accentColor;
    float patternScale;
    float patternStrength;
    uint colorBands;
    bool enablePattern;
    FBZZ_MATERIAL_TEX_ALBEDO
    float3 _appearancePadding;
