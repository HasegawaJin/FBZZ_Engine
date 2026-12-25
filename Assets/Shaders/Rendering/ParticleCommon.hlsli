/// @file    ParticleCommon.hlsli
/// @brief   パーティクル描画シェーダーが共有する定数・頂点レイアウト・ビルボード展開
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note effectsFlags のビット・b11 の cbuffer・ParticleVSIn・ビルボード展開は、
/// @note 以前 Particle.hlsl / ParticleGPU.hlsl / ParticleGpuMesh.hlsl /
/// @note ParticleSelfShadowDensity.hlsl / ParticleOverdraw.hlsl /
/// @note SelectionMaskParticle.hlsl / SelectionMaskParticleGPU.hlsl の
/// @note 7 ファイルへ別々に書き写されていた。29 個の cbuffer メンバーを 1 つ足すたびに
/// @note 7 か所 × 4 アセットツリー = 28 か所を見比べることになり、片方だけ直すと
/// @note 「CPU では効くが GPU では効かない」形で静かに壊れる。定義をここへ集約する。
/// @note C++ 側は Graphics/Frame/Constants/ParticleConstantsCB.hpp の ParticleRenderCB / ParticleVertex が正本。

#ifndef FBZZ_PARTICLE_COMMON_INCLUDED
#define FBZZ_PARTICLE_COMMON_INCLUDED

/// @note パーティクルは b2 を材質へ明け渡すため、Constants.hlsli の汎用 PBR MaterialConstants は
/// @note 使わない。材質パラメータを持つシェーダーは自分で
/// @note `cbuffer MaterialConstants : register(CB_MATERIAL)` を宣言する。
///
/// @note そのため **このヘッダーは Common/Constants.hlsli より先に include すること**。
/// @note 逆順にすると Constants.hlsli のインクルードガードが先に立ち、この定義が間に合わない。
#ifndef FBZZ_MATERIAL_CONSTANTS
#define FBZZ_MATERIAL_CONSTANTS
#endif

#include "Common/Binding.hlsli"
#include "Common/Color.hlsli"
#include "Common/Constants.hlsli"
#include "Platform/Backend.hlsli"
#include "Rendering/Mask.hlsli"
#include "Rendering/ParticleNoise.hlsli"

/// @note ── effectsFlags のビット割り当て ──
#define FBZZ_PFX_DISTORTION     1u   /// @note 背景を屈折させる (熱歪み)
#define FBZZ_PFX_SIX_WAY        2u   /// @note 疑似法線による lit smoke
#define FBZZ_PFX_MOTION_VECTOR  4u   /// @note フリップブックの motion vector ブレンド
#define FBZZ_PFX_RECEIVE_SHADOW 8u   /// @note シャドウマップを受ける
#define FBZZ_PFX_VOLUMETRIC     16u  /// @note ビルボード内レイマーチ
/// @note 事前乗算アルファで描かれている。RGB が既に alpha 込みの値であることを示す。
/// @note ソフトパーティクルの fade を alpha だけに掛けると RGB が減らず白い縁が残る。
/// @note PS 側で RGB にも同じ係数を掛けるために要る。
#define FBZZ_PFX_PREMULTIPLIED  32u
/// @note albedo テクスチャが sRGB でエンコードされている (.meta の srgb)。
/// @note このエンジンは _SRGB フォーマットの SRV を作らず、「シェーダーが自分で
/// @note SRGBToLinear する」規約で統一されている (PBR.hlsl / GBuffer.hlsl / Terrain 等)。
/// @note 素材はすべて sRGB とは限らない (ProceduralVFXTextures はリニアで焼く) ので
/// @note フラグで切り替える。
#define FBZZ_PFX_SRGB_TEXTURE   64u
/// @note 歪み専用ノーマルマップ (t1) がバインドされている。無い場合は albedo の RG を使う。
#define FBZZ_PFX_DISTORTION_MAP 128u
/// @note bit8-10 は下のアルファの取り出し方が使うので、以降の機能ビットは bit11 から。
#define FBZZ_PFX_PUNCTUAL       2048u  /// @note 点光源 (クラスタ) を粒子の中心で受ける
#define FBZZ_PFX_SIX_WAY_MAPS   4096u  // 6 方向ライトマップ (t0 = Positive / t3 = Negative)
#define FBZZ_PFX_ADDITIVE       8192u  /// @note 加算合成 (霧の補正と TAA の反応マスクが合成式を知る必要がある)
#define FBZZ_PFX_SIX_WAY_COLOR_MAPS 16384u // six-way 色相 / emission atlas (t10 / t11)
/// @note 影・屈折・煙の陰影など、計算の重い機能の一覧。どれも使わない粒子は、軽い版のシェーダーで描く。
/// @note C++ 側の kParticleFxHeavyFeatures と一致させること。
#define FBZZ_PFX_HEAVY_FEATURES (FBZZ_PFX_DISTORTION | FBZZ_PFX_SIX_WAY | FBZZ_PFX_MOTION_VECTOR | FBZZ_PFX_RECEIVE_SHADOW | FBZZ_PFX_VOLUMETRIC | FBZZ_PFX_DISTORTION_MAP | FBZZ_PFX_SIX_WAY_MAPS | FBZZ_PFX_SIX_WAY_COLOR_MAPS)

/// @note アルファの取り出し方は effectsFlags の bit8-10 (3 ビット) に格納する。
/// @note 値は Rendering/Mask.hlsli の FBZZ_MASK_* をそのまま使う。
/// @note パーティクルだけ別の番号体系にすると、同じ「黒背景素材」の指定が
/// @note マテリアルとパーティクルで違う値になり、両方を触る人が必ず取り違える。
#define FBZZ_PALPHA_SHIFT 8u
#define FBZZ_PALPHA_MASK  7u

/// @note ── エンジンが毎ドロー埋める定数 ──
///
/// @note Graphics/Frame/Constants/ParticleConstantsCB.hpp の
/// @note ParticleRenderCB と 1 バイトも違わずに一致させること
/// @note (static_assert(sizeof(ParticleRenderCB) == 144) がある)。
///
/// @note b2 (CB_MATERIAL) ではないか:
/// @note シェーダーリフレクションは cbuffer 名 "MaterialConstants" を b2 に探す
/// @note (DX11Shader/DX12Shader::BuildDescriptor)。ここを占有すると .mat の [params] を
/// @note 1 つも束縛できず、パーティクルだけマテリアルを持てない例外になる。
/// @note b2 は材質へ明け渡し、エンジンの値は CB_PARTICLE (b11) へ逃がす。
/// @note Decal (CB_DECAL) / UI がすでに同じ判断をしている。
cbuffer ParticleRenderConstants : register(CB_PARTICLE)
{
    uint  gRenderMode;
    float gStretchedVelocityScale;
    float gStretchedLengthScale;
    float gSoftParticleFadeDistance;
    uint  gSoftParticles;
    uint  gMaxParticles;
    uint  gEffectsFlags;
    float gDistortionStrength;
    float gLightingStrength;
    float gEmissiveScale;
    float gMotionVectorStrength;
    /// @note 描画先の解像度。PostProcConstants の screenSize はパーティクル描画では
    /// @note バインドされないため、歪みの画面 UV はこちらを使う。
    float gScreenWidth;
    float gScreenHeight;
    /// @note ビルボードの軸ごとサイズ倍率 (縦に伸びる炎・平たい衝撃波などの非等方形状用)
    float gSizeAxisScaleX;
    float gSizeAxisScaleY;
    /// @note 受け影の強さ [0,1]。0 で無効 (影サンプリング自体をスキップ)。
    float gShadowStrength;
    /// @note ボリュメトリック煙 (gEffectsFlags bit4)
    uint  gVolumetricSteps;
    float gVolumetricDensity;
    float gVolumetricAnisotropy;
    float gVolumetricNoiseScale;
    /// @note GPU 経路 (ParticleGPU.hlsl) 専用。
    uint  gGpuSortEnabled;
    /// @note 自己影の消衰係数。0 で無効。密度バッファ (t9) は Particle パスが用意する。
    float gSelfShadowStrength;
    /// @note 煙の散乱 (FBZZ_PFX_SIX_WAY 有効時)。巻き込み拡散と逆光透過。
    float gSmokeWrap;
    float gSmokeTransmission;
    /// @note float4 はレジスタを跨げないため、ここまでで 16 バイト境界 (offset 96) に揃えてある。
    /// @note 順序を入れ替えると C++ の ParticleRenderCB と黙ってずれる。
    float4 gTintColor;             /// @note .mat の [params] albedo (リニア済み)
    float gSmokeBackScatterPower;
    float gDistortionChromatic;    /// @note 歪みの色収差量 [画面 UV]
    /// @note カメラ距離フェード [ワールド単位]。near より近い粒子を薄くする。
    /// @note near >= far (既定の 0 / 0 を含む) は «この素材は距離フェードを使わない» の意味。
    float gCameraFadeNear;
    float gCameraFadeFar;
    float4 gSixWayEmission;        /// @note rgb = 6-way マップの発光色 (リニア HDR)
};

/// @note 軽い版のシェーダーは、include より前に FBZZ_PARTICLE_EXCLUDED_FEATURES へ外す機能を並べる。
/// @note 並べた機能は «使っていない» と読めるので、その計算がコンパイルで消える。
/// @note 残しておくと、1 度も通らない計算のために GPU の作業領域が増え、粒子が重なるほど遅くなる。
#ifdef FBZZ_PARTICLE_EXCLUDED_FEATURES
#define gEffectsFlags (gEffectsFlags & ~(FBZZ_PARTICLE_EXCLUDED_FEATURES))
#endif

/// @note ── 頂点入力 ──
/// @note Graphics/Frame/Constants/ParticleConstantsCB.hpp の ParticleVertex が正本 (static_assert(sizeof == 92))。
/// @note カスタムシェーダーは semantics / index / 順序をここと完全に一致させること。
struct ParticleVSIn
{
    float3 center     : POSITION;   /// @note ワールド空間パーティクル中心
    float2 uv         : TEXCOORD0;  /// @note クワッドコーナー UV [0,1]
    float4 color      : COLOR;      /// @note RGBA (alpha = フェード乗数)
    float  size       : TEXCOORD1;  /// @note ビルボードの一辺サイズ (ワールド単位)
    float  rotation   : TEXCOORD2;
    float4 uvRect     : TEXCOORD3;  /// @note xy=min, zw=max
    float3 velocity   : TEXCOORD4;
    float4 nextUvRect : TEXCOORD5;
    float  spriteBlend : TEXCOORD6;
};

/// @note ── VS → PS ──
struct ParticlePSIn
{
    float4 svPosition : SV_POSITION;
    float2 uv         : TEXCOORD0;
    float2 localUv    : TEXCOORD1;
    float2 nextUv     : TEXCOORD2;
    float  spriteBlend : TEXCOORD3;
    /// @note 受け影のシャドウマップ投影に使うワールド座標。
    float3 worldPos   : TEXCOORD4;
    /// @note ボリュメトリック煙のレイマーチ用: 粒子中心と半径 (ワールド単位)。
    float3 center     : TEXCOORD5;
    float  radius     : TEXCOORD6;
    float4 color      : COLOR;
};

/// @note ── ビルボード展開 ──
/// @note CPU シミュレーションが積んだ頂点を、カメラ (自己影パスでは光源) へ正対する板へ広げる。
///
/// @note 1 本にまとめるか: 通常描画・自己影・オーバードロー計測・選択マスクは
/// @note «同じ形» を描かないと意味を持たない。マスクが 1px でもずれれば輪郭が本体から
/// @note 浮き、計測がずれれば «実際とは違う形» のコストを測ることになる。
ParticlePSIn ParticleBillboardVS(ParticleVSIn v)
{
    /// @note row-major view 行列の列 0, 1 = カメラ空間 X / Y 軸のワールド向き
    float3 right = float3(view[0][0], view[1][0], view[2][0]);
    float3 up    = float3(view[0][1], view[1][1], view[2][1]);
    float lengthScale = 1.0f;
    if (gRenderMode == 1)
    {
        float speed = length(v.velocity);
        if (speed > 1.0e-4f)
        {
            up = v.velocity / speed;
            float3 viewDir = normalize(cameraPos - v.center);
            right = normalize(cross(up, viewDir));
            lengthScale = max(gStretchedLengthScale + speed * gStretchedVelocityScale, 0.0f);
        }
    }
    else if (gRenderMode == 2)
    {
        right = float3(1.0f, 0.0f, 0.0f);
        up = float3(0.0f, 0.0f, 1.0f);
    }
    else if (gRenderMode == 3)
    {
        up = float3(0.0f, 1.0f, 0.0f);
        float3 viewDir = normalize(cameraPos - v.center);
        right = normalize(cross(up, viewDir));
    }

    /// @note UV [0,1] → corner オフセット [-1, +1]。
    /// @note y を反転するか: uvRect.y はスプライト行の «上端» で、テクスチャの V は下向きに増える。
    /// @note つまり uv.y = 0 は絵の上端なので、画面でも up の正側 (上) へ置かなければならない。
    /// @note 反転を入れないと CPU 経路だけスプライトが上下逆に貼られ、GPU 経路 (QUAD_CORNERS が
    /// @note +Y から始まる) と絵が食い違う。方向を持つ素材とフリップブックで実害が出る。
    float2 corner   = float2(v.uv.x * 2.0f - 1.0f, 1.0f - v.uv.y * 2.0f);
    float  s = sin(v.rotation);
    float  c = cos(v.rotation);
    corner = float2(corner.x * c - corner.y * s, corner.x * s + corner.y * c);
    /// @note 軸ごとの倍率は回転の後に掛ける。先に掛けると回転で縦横比が混ざり、
    /// @note 「回しても細長いまま」という直感的な挙動にならない。
    float3 worldPos = v.center
                    + right * corner.x * v.size * 0.5f * gSizeAxisScaleX
                    + up    * corner.y * v.size * 0.5f * gSizeAxisScaleY * lengthScale;

    ParticlePSIn o;
    o.svPosition = mul(float4(worldPos, 1.0f), viewProjection);
    o.uv         = lerp(v.uvRect.xy, v.uvRect.zw, v.uv);
    o.localUv    = v.uv;
    o.nextUv     = lerp(v.nextUvRect.xy, v.nextUvRect.zw, v.uv);
    o.spriteBlend = v.spriteBlend;
    o.worldPos   = worldPos;
    o.center     = v.center;
    /// @note 非等方スケールが掛かっていても球として扱うため、大きい方の半径を使う
    /// @note (小さい方に合わせると縁が矩形からはみ出して切れて見える)。
    o.radius     = v.size * 0.5f * max(gSizeAxisScaleX, gSizeAxisScaleY);
    o.color      = v.color;
    return o;
}

#ifdef FBZZ_PARTICLE_CPU_INSTANCES
#include "Common/BindlessIndices.hlsli"

/// @note Graphics/Frame/RenderData/Effects/ParticleDrawTypes.hpp と同じ 84 B。UV の角だけは頂点 ID から求める。
struct ParticleBillboardInstance
{
    float3 center;
    float size;
    float3 velocity;
    float rotation;
    float4 color;
    float4 uvRect;
    float4 nextUvRect;
    float spriteBlend;
};

FBZZ_VS_SBUFFER(ParticleBillboardInstance, gCpuParticleInstances, VS_SB_BUFFER0_SLOT);

ParticlePSIn ParticleCpuInstanceVS(uint vertexId)
{
    // インデックスバッファは 0,1,2 / 1,3,2 の順で、従来の頂点と同じ四隅を参照する。
    ParticleBillboardInstance instance = gCpuParticleInstances[vertexId >> 2u];
    ParticleVSIn vertex;
    vertex.center = instance.center;
    vertex.uv = float2(vertexId & 1u, (vertexId >> 1u) & 1u);
    vertex.color = instance.color;
    vertex.size = instance.size;
    vertex.rotation = instance.rotation;
    vertex.uvRect = instance.uvRect;
    vertex.velocity = instance.velocity;
    vertex.nextUvRect = instance.nextUvRect;
    vertex.spriteBlend = instance.spriteBlend;
    return ParticleBillboardVS(vertex);
}
#endif

/// @note ── カメラ距離フェード ──
/// @note カメラに寄った粒子を薄くする。煙へ突っ込んだときに 1 枚の板で画面全体が埋まるのを防ぐ。
/// @note 引数はソフトパーティクルが使うのと同じ «線形化した粒子の深度» (= カメラからの距離)。
///
/// @note 無効を «差の eps ガード» に任せないか:
/// @note near >= far のまま割ると、eps で割った値が飽和して «near で 0 と 1 が入れ替わる
/// @note 硬いカットオフ» になる。far を入れ忘れた .mat が «近くの粒子だけ消える» 形で
/// @note 静かに壊れるので、near >= far は «この素材は距離フェードを使わない» と読む
/// @note (既定の 0 / 0 もここに落ちるため、既存の .mat の見た目は変わらない)。
float ParticleCameraFade(float particleViewDepth)
{
    if (gCameraFadeNear >= gCameraFadeFar) return 1.0f;
    return saturate((particleViewDepth - gCameraFadeNear)
                    / max(gCameraFadeFar - gCameraFadeNear, 1.0e-4f));
}

/// @note パーティクル素材からアルファを取り出す。RGB は色としてそのまま残す。
/// @note (輝度をアルファにする素材でも、RGB は炎や煙の色として意味を持つため)
float4 ResolveParticleTexel(float4 texel, uint effectsFlags)
{
    const uint channel = (effectsFlags >> FBZZ_PALPHA_SHIFT) & FBZZ_PALPHA_MASK;
    /// @note 通常のアルファ素材は無加工で返す (saturate も掛けず、既存の見た目を厳密に保つ)。
    if (channel == FBZZ_MASK_ALPHA) return texel;
    return ApplyMaskToAlpha(texel, channel);
}

/// @note アルファ解決に加えて RGB をリニアへ揃える。描画に使う色は必ずこちらを通すこと。
/// @note アルファ抽出は「エンコードされたまま」の値で行う。輝度をアルファに使う素材は
/// @note 見た目の明るさ (= sRGB 値) を基準に作られているため、先にリニア化すると
/// @note 中間調のアルファだけが落ちて抜けが変わってしまう。
float4 ResolveParticleAlbedo(float4 texel, uint effectsFlags)
{
    float4 resolved = ResolveParticleTexel(texel, effectsFlags);
    if ((effectsFlags & FBZZ_PFX_SRGB_TEXTURE) != 0u) resolved.rgb = SRGBToLinear(resolved.rgb);
    return resolved;
}

/// @note フリップブックの 2 コマを Motion Vector で寄せてから混ぜる。CPU / GPU 経路の PS が共有する。
/// @note currentUv は «寄せた後の現コマの UV» で、歪みマップの参照に使う。
/// @note 先に解決してから lerp するか: 合成後の輝度をマスクにするとコマの重なりだけ濃くなる。
/// @note リニア化も混合前 (混合はリニア空間で行う)。
/// @note 符号は FlipbookMotionVectorEncoding.hpp の規約 (保存値 m = −d/S)。
float4 SampleParticleFlipbook(Texture2D albedo, Texture2D motionVectors, SamplerState samp,
                              float2 uv, float2 nextUv, float blend, uint effectsFlags,
                              out float2 currentUv)
{
    currentUv = uv;
    if ((effectsFlags & FBZZ_PFX_MOTION_VECTOR) != 0u)
    {
        const float2 motion = motionVectors.Sample(samp, uv).rg * 2.0f - 1.0f;
        currentUv += motion * (blend * gMotionVectorStrength);
        nextUv    -= motion * ((1.0f - blend) * gMotionVectorStrength);
    }
    const float4 current = ResolveParticleAlbedo(albedo.Sample(samp, currentUv), effectsFlags);
    if (blend <= 0.0f) return current;
    return lerp(current, ResolveParticleAlbedo(albedo.Sample(samp, nextUv), effectsFlags),
                saturate(blend));
}

/// @brief sRGB 色アトラスをリニア化し、Motion Vector とフレーム補間を適用する。
float4 SampleParticleFlipbookColor(Texture2D colorAtlas, Texture2D motionVectors, SamplerState samp,
                                   float2 uv, float2 nextUv, float blend, uint effectsFlags,
                                   out float2 currentUv)
{
    currentUv = uv;
    if ((effectsFlags & FBZZ_PFX_MOTION_VECTOR) != 0u)
    {
        const float2 motion = motionVectors.Sample(samp, uv).rg * 2.0f - 1.0f;
        currentUv += motion * (blend * gMotionVectorStrength);
        nextUv    -= motion * ((1.0f - blend) * gMotionVectorStrength);
    }
    float4 current = colorAtlas.Sample(samp, currentUv);
    current.rgb = SRGBToLinear(current.rgb);
    if (blend <= 0.0f) return current;
    float4 next = colorAtlas.Sample(samp, nextUv);
    next.rgb = SRGBToLinear(next.rgb);
    return lerp(current, next, saturate(blend));
}

/// @note ── 6 方向ライトマップ (Six-way lighting) ──
/// @note 規約は Engine/Asset/VFX/SixWayLighting.hpp (C++ の写しとテストがある)。
/// @note Positive = (右, 上, 奥, α) / Negative = (左, 下, 手前, 発光マスク)
/// @note L は «テクスチャの軸» で表した光源への向き (x = 右, y = 上, z = 奥)。
/// @note 重みは各成分の 2 乗 (単位ベクトルなら 6 つの和が 1)。
float SixWayResponse(float3 positive, float3 negative, float3 L)
{
    const float3 p = max(L, 0.0f);
    const float3 n = min(L, 0.0f);
    return dot(p * p, positive) + dot(n * n, negative);
}

/// @note 全方向から一様に来る光 (環境光) への応答。6 方向の平均。
float SixWayAmbient(float3 positive, float3 negative)
{
    return (dot(positive, 1.0f) + dot(negative, 1.0f)) / 6.0f;
}

/// @note テクスチャの右 (+u) と上 (-v) がワールドのどちらを向いているか。
/// @note 微分から取るか: 回転・伸長・水平などの全描画モードを 1 つの式で扱える。軸を補間子で
/// @note 渡すと ParticlePSIn が太り、自前の VS を持つカスタムシェーダーが全部書き直しになる。
/// @note 板は平面なので三角形の中で微分は一定 (近似ではない)。
void ParticleTextureAxes(float3 worldPos, float2 localUv, float3 fallbackRight, float3 fallbackUp,
                         out float3 right, out float3 up)
{
    right = fallbackRight;
    up    = fallbackUp;
    const float3 dpx = ddx(worldPos);
    const float3 dpy = ddy(worldPos);
    const float2 dux = ddx(localUv);
    const float2 duy = ddy(localUv);
    const float det = dux.x * duy.y - dux.y * duy.x;
    if (abs(det) < 1.0e-12f) return;
    const float3 dpdu = (dpx * duy.y - dpy * dux.y) / det;
    const float3 dpdv = (dpy * dux.x - dpx * duy.x) / det;
    const float lengthU = length(dpdu);
    const float lengthV = length(dpdv);
    if (lengthU < 1.0e-8f || lengthV < 1.0e-8f) return;
    right = dpdu / lengthU;
    up    = -dpdv / lengthV;   /// @note 画像の v は下向き
}

/// @note ── ボリュメトリック煙 ──
/// @note ビルボードの矩形内で、粒子中心の球状密度場をレイマーチするための道具。
/// @note 板ポリゴンにテクスチャを貼るだけでは、カメラが回り込んだときに
/// @note 「紙が回った」ように見える。視線方向へ積分すると厚みが出て、
/// @note 逆光での前方散乱 (縁が光る) も表現できる。
/// @note CPU 経路と GPU 経路で式が 1 文字でも違うと «モードを変えると煙が変わる» ので共有する。

/// @note Henyey-Greenstein 位相関数。g>0 で前方散乱が強くなる。
float HenyeyGreenstein(float cosTheta, float g)
{
    float gg = g * g;
    float denom = 1.0f + gg - 2.0f * g * cosTheta;
    return (1.0f - gg) / (4.0f * 3.14159265f * max(pow(abs(denom), 1.5f), 1.0e-4f));
}

/// @note 球内の密度。中心ほど濃く、外周でゼロへ落ちる。ノイズで塊感を与える。
float VolumetricDensityAt(float3 samplePos, float3 center, float radius)
{
    float3 offset = (samplePos - center) / max(radius, 1.0e-4f);
    float  r = length(offset);
    if (r >= 1.0f) return 0.0f;
    /// @note 外周へ向かって滑らかに 0 へ。二乗で中心に密度を寄せる。
    float falloff = 1.0f - r;
    falloff *= falloff;
    /// @note ノイズはワールド座標基準。粒子が動いても模様が張り付いて見えないよう
    /// @note 中心からの相対位置ではなくワールド位置でサンプルする。
    float noise = FbmNoise3D(samplePos * gVolumetricNoiseScale, 3);
    return saturate(falloff * (0.6f + 0.8f * noise));
}

/// @note ── 煙の散乱 ──
/// @note 巻き込み拡散: 光を透かす媒質では明暗の境界が N·L=0 で切れない。
/// @note 素の saturate(N·L) は不透明な球の陰影で、煙に使うと陰側が硬く真っ黒に落ちる。
float ParticleWrappedDiffuse(float ndotl, float wrap)
{
    return saturate((ndotl + wrap) / (1.0f + wrap));
}

/// @note 前方散乱による逆光透過。視線と光の向きが揃うほど強い。
/// @note Mie 散乱の位相関数は前方に鋭く尖る。煙が「向こう側の光で縁から光る」のはこれで、
/// @note この項が無いと炎が煙の背後にあっても煙は暗いままになる。
float ParticleBackScatter(float3 viewDir, float3 lightDirection, float power, float strength)
{
    if (strength <= 0.0f) return 0.0f;
    return pow(saturate(dot(-viewDir, lightDirection)), max(power, 0.1f)) * strength;
}

#endif
