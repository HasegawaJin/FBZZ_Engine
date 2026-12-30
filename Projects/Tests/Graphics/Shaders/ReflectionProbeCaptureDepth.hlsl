/// @file    ReflectionProbeCaptureDepth.hlsl
/// @brief   色の描画先を持たない影のアトラスを、一定の深度で埋める。
/// @author  Hasegawa Jin
/// @date    2026-12-30
float4 VSMain(uint vertex : SV_VertexID) : SV_Position
{
    return float4(vertex == 2u ? 3.0f : -1.0f, vertex == 1u ? 3.0f : -1.0f, 0.25f, 1);
}

void PSMain() {}
