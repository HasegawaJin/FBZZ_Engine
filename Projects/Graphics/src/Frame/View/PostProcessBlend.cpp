/// @file    PostProcessBlend.cpp
/// @brief   ボリューム合成プリミティブと、解決結果の描画設定への流し込み。
/// @author  Hasegawa Jin
/// @date    2026-08-12
/// @note ポストプロセスのボリューム (場所ごとの設定領域) の合成の部品。複数のボリュームの設定を重みに応じて混ぜるときに使う。
/// @note t は 0 〜 1 の混ぜ具合 (重み)。
#include <Graphics/Frame/View/PostProcessBlend.hpp>
#include <algorithm>

namespace fbzz::renderer {


float BlendFloat(float a, float b, float t)
{
    // 実数の線形補間。t = 0 で a、t = 1 で b、その間は直線的に混ぜる。

    // 両端は計算せずに a / b をそのまま返す (誤差で端の値がずれないようにするため)。

    if (t <= 0.0f) {
        return a;
    }
    if (t >= 1.0f) {
        return b;
    }
    return a + (b - a) * t;
}

bool BlendBool(bool a, bool b, float t)
{
    // on/off は混ぜられないので、重みが半分以上なら b、未満なら a にする (途中で切り替わる)。
    return t >= 0.5f ? b : a;
}

int BlendInt(int a, int b, float t)
{
    // 整数 (モードの選択など) も途中の値が意味を持たないので、BlendBool と同じく 0.5 を境に切り替える。
    return t >= 0.5f ? b : a;
}

void BlendColor3(const float (&a)[3], const float (&b)[3], float t, float (&out)[3])
{
    // RGB の 3 成分を、それぞれ線形補間する。
    for (int i = 0; i < 3; ++i) {
        out[i] = BlendFloat(a[i], b[i], t);
    }
}

void ApplyVolumeSettings(const VolumeSettings& volume, RenderSettings& out)
{
    // 合成し終えたボリュームの設定を、描画が読む RenderSettings に流し込む。1 フレームの描画の前 (設定の解決後) に呼ばれる。

    // 機能ごとの設定をそのまま上書きする。
    out.postProcess      = volume.post;
    out.ssr              = volume.ssr;
    out.gtao             = volume.gtao;
    out.contactShadow    = volume.contactShadow;
    out.taa              = volume.taa;
    out.motionBlur       = volume.motionBlur;
    out.volumetricLight  = volume.volumetricLight;
    // グリッド寸法だけは RenderSettings 側の値を残す。Volume 側は寸法を持たず、
    // ブレンドすると解像度が毎フレーム変わってボリュームの再確保が走るため、
    // 中身だけ差し替えて寸法は据え置く。
    // froxel fog は視錐台を格子 (froxel) に区切るボリューム状の霧で、格子の細かさ (gridX/Y/Z) は GPU のテクスチャ寸法に直結する。
    {
        const uint32_t gx = out.froxelFog.gridX;
        const uint32_t gy = out.froxelFog.gridY;
        const uint32_t gz = out.froxelFog.gridZ;
        out.froxelFog       = volume.froxelFog;
        out.froxelFog.gridX = gx;
        out.froxelFog.gridY = gy;
        out.froxelFog.gridZ = gz;
    }
    // 残りの機能の設定を上書きする。
    out.autoExposure     = volume.autoExposure;
    out.lensFlare        = volume.lensFlare;
    out.lutColorGrading  = volume.lutColorGrading;

    // 別々のボリュームが別々のスロットを ON にすると、合成結果として
    // FXAA+TAA / SSAO+GTAO が同時に立ちうる。描画へ渡す直前に、
    // TOML・Inspector と同じ排他規則へ寄せる。
    (void)out.NormalizeExclusivePipelineSlots();
}

float PostProcessVolumeDistanceWeight(float distance, float radius, float blendDistance)
{
    // ボリュームの影響の強さ (0 〜 1) を、カメラまでの距離から求める。中心付近は 1 (全面適用)、半径の縁で 0 になり、その間をなめらかにつなぐ。
    // radius: ボリュームの半径。blendDistance: 縁から内側へ向かってフェードさせる幅。

    // 半径が無い、または範囲の外なら影響なし。
    if (radius <= 0.0f) {
        return 0.0f;
    }
    if (distance >= radius) {
        return 0.0f;
    }

    // blendDistance が半径以上だと内側の「完全適用域」が消える。
    // その場合は中心で 1、境界で 0 の単純な線形降下にする。
    // フェード幅を 0 〜 radius に収める。solidRadius までは重み 1 の完全適用域。
    const float fade = std::clamp(blendDistance, 0.0f, radius);
    const float solidRadius = radius - fade;
    // 完全適用域の内側では常に 1。
    if (distance <= solidRadius) {
        return 1.0f;
    }
    // フェード幅が 0 なら縁で急に切れる設定。範囲内なので 1 のまま (0 除算も避ける)。
    if (fade <= 0.0f) {
        return 1.0f;
    }
    // 境界までに残った距離がフェード幅の半分なら、効果も半分にする。内側の完全適用域との境目では重みが 1 になる。
    return std::clamp((radius - distance) / fade, 0.0f, 1.0f);
}

} // namespace fbzz::renderer
