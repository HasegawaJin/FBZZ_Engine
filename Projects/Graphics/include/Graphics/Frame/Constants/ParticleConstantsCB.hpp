/// @file    ParticleConstantsCB.hpp
/// @brief   パーティクルの定数バッファ・頂点・GPU シミュレーション入力 (GpuParticleEmitterCB・ParticleRenderCB)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <cstdint>


namespace fbzz::renderer {


/// @note GPU パーティクル CS が参照する流れ 1 本分 (96 bytes)。
/// @note LAYOUT: ParticleGpuSim.cs.hlsl の GpuFlowField と完全に一致させること。
/// @note 定数バッファでなく StructuredBuffer にするのは、cbuffer は固定長で
/// @note あふれた流れを黙って捨てるしかないため。SRV なら上限が消え、焼いた場のため
/// @note 太らせても b0 のオフセット (末尾追加のみが規約) は動かない。
struct GpuFlowField {
    math::Vector4 posRadius;     ///< xyz=ワールド位置, w=影響半径 (<=0 で無限)
    math::Vector4 dirStrength;   ///< xyz=流向/渦軸 (ワールド・正規化済み), w=流速 [m/s]
    math::Vector4 params;        ///< x=種類(FlowFieldType), y=falloffPower,
                                 /// @note z=noiseFrequency, w=noiseSpeed
    /// @name Baked 型のときだけ使う
    /// @{
    math::Vector4 fieldRotation; ///< ワールド → 場のローカルへ戻す逆回転 (xyzw = クォータニオン)
    math::Vector4 fieldExtents;  ///< xyz=ワールド半径 [m], w=予約 (旧 tightness)
    math::Vector4 fieldTile;     ///< x=アトラスのタイル番号 (<0 で無効), y=maxMagnitude, zw=予約
    /// @}
};

static_assert(sizeof(GpuFlowField) == 96,
    "GpuFlowField must match ParticleGpuSim.cs.hlsl (96 bytes)");

/// @note GPU パーティクル CS 用定数バッファ (b0) — 688 bytes, 16-byte aligned
struct GpuParticleEmitterCB {
    math::Vector3 emitterPos; ///< 粒子を放出するエミッターのワールド位置。
    float         deltaTime; ///< この粒子シミュレーションを進める秒数。
    math::Vector3 gravity;        ///< ParticleEmitterSettings::gravity [m/s^2]
    uint32_t      maxParticles; ///< GPU 粒子プールで処理できる粒子数の上限。
    math::Vector4 colorStart; ///< 粒子の生成直後に適用する色。
    math::Vector4 colorEnd; ///< 粒子の寿命の終端に適用する色。
    uint32_t      spawnCount;       ///< 今フレームのスポーン数
    uint32_t      spawnOffset;      ///< リングバッファ書き込み先頭インデックス
    float         colorCurvePower;  ///< CPU と一致: pow(t, colorCurvePower)
    /// @note 旧 velocityDamping と同じ枠・同じ単位 [1/s]。流れへ寄る速さになった。
    float         flowCoupling;
    float         sizeStart; ///< 粒子生成時の大きさ。
    float         sizeEnd; ///< 粒子の寿命の終端での大きさ。
    float         sizeCurvePower; ///< 開始サイズと終了サイズの補間に使う指数。
    float         pad0; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    uint32_t      spriteColumns; ///< フリップブックを横に分割する列数。
    uint32_t      spriteRows; ///< フリップブックを縦に分割する行数。
    uint32_t      spriteStartFrame; ///< スプライトシート上で再生を始めるコマ番号。
    uint32_t      spriteEndFrame; ///< スプライトシート上で再生を終えるコマ番号。
    /// @name ノイズモジュール + 流れ (末尾追加で既存オフセットを変えない)
    /// @{
    float         time;             ///< カールノイズのスクロールに使う経過時間
    float         noiseStrength;    ///< エミッター固有乱流の強さ (0 で無効)
    float         noiseFrequency; ///< 粒子の移動を乱すノイズの空間周波数。
    float         noiseSpeed; ///< 粒子の移動を乱すノイズ場が時間とともに変化する速さ。
    uint32_t      flowFieldCount;   ///< gParticleForces (SRV) の有効本数
    uint32_t      flipbookMode; ///< 粒子の経過時間から表示コマを選ぶ方式。
    float         flipbookFramesPerSecond; ///< 時間指定で再生する場合の毎秒のコマ数。
    float         pad1; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    /// @note 流れは StructuredBuffer へ移った (2026-09-11)。枠は詰めず空けたまま残す。
    /// @note この配列は b0 の途中にあり、消すと後続の全オフセットがずれて HLSL 側の
    /// @note gViewProjection 以降が丸ごと別の値を読む。CB は «末尾追加のみ» が規約なので、
    /// @note 384 バイトの無駄よりレイアウトが動かないことを優先する。
    math::Vector4 reservedFlowFields[24];
    math::Vector4 curveFlags;       ///< x=size, y=velocity, z=gradient, w=frameBlend
    math::Vector4 sizeCurveKeys01;  ///< time0,value0,time1,value1
    math::Vector4 sizeCurveKeys23; ///< 大きさの変化カーブ。キー 2 と 3 の時刻・値を順に格納する。
    math::Vector4 velocityCurveKeys01; ///< 速度の変化カーブ。キー 0 と 1 の時刻・値を順に格納する。
    math::Vector4 velocityCurveKeys23; ///< 速度の変化カーブ。キー 2 と 3 の時刻・値を順に格納する。
    math::Vector4 gradientTimes; ///< 粒子色のグラデーションの先頭 4 キーの時刻。
    math::Vector4 gradientColors[4]; ///< 先頭 4 キーの色。gradientTimes と同じ順で格納する。
    math::Matrix4 viewProjection; ///< ワールド座標をこのビューのクリップ座標に変換する行列。
    float         screenWidth; ///< 深度衝突で参照する画面の幅（画素）。
    float         screenHeight; ///< 深度衝突で参照する画面の高さ（画素）。
    float         depthThickness; ///< 深度画像の面と粒子の衝突を認める厚み。
    float         depthBounciness; ///< 深度衝突で反射した粒子の跳ね返りの強さ。
    uint32_t      depthCollision; ///< シーンの深度を粒子の衝突判定に使うか。
    uint32_t      depthResponse; ///< 深度で衝突を検出した後の粒子の応答方式。
    float         depthDamping; ///< 深度衝突時に粒子の速さを減衰させる量。
    float         depthPad; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    /// @}
    /// @name over-lifetime モジュール追加分 (末尾追加で既存オフセットを変えない)
    /// @{
    /// @note 既存 curveFlags が埋まっているため 2 本目のフラグ束を持つ。
    math::Vector4 curveFlags2;          ///< x=rotation, y=drag, z/w=予約
    math::Vector4 rotationCurveKeys01;  ///< time0,value0,time1,value1
    math::Vector4 rotationCurveKeys23; ///< 回転の変化カーブ。キー 2 と 3 の時刻・値を順に格納する。
    math::Vector4 dragCurveKeys01; ///< 抵抗の変化カーブ。キー 0 と 1 の時刻・値を順に格納する。
    math::Vector4 dragCurveKeys23; ///< 抵抗の変化カーブ。キー 2 と 3 の時刻・値を順に格納する。
    math::Vector3 orbitalAxis;          ///< 正規化済み
    float         orbitalVelocity; ///< 軌道軸の周囲で粒子を回転させる速度。
    float         radialVelocity; ///< エミッター中心から半径方向に加える速度。
    /// @note bit0 = spriteRandomStartFrame / bit1 = spriteRandomRow
    uint32_t      spriteRandomFlags;
    float         velocityPad0; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    float         velocityPad1; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    /// @}
    /// @name カーブ 8 キー化の追加分
    /// @{
    /// @note 既存の *Keys01/23 はオフセットを変えずキー 4〜7 を末尾へ足す。
    /// @note CB は「末尾追加のみ」が規約 (途中へ挿すと HLSL 側の全オフセットがずれる)。
    math::Vector4 sizeCurveKeys45; ///< 大きさの変化カーブ。キー 4 と 5 の時刻・値を順に格納する。
    math::Vector4 sizeCurveKeys67; ///< 大きさの変化カーブ。キー 6 と 7 の時刻・値を順に格納する。
    math::Vector4 velocityCurveKeys45; ///< 速度の変化カーブ。キー 4 と 5 の時刻・値を順に格納する。
    math::Vector4 velocityCurveKeys67; ///< 速度の変化カーブ。キー 6 と 7 の時刻・値を順に格納する。
    math::Vector4 rotationCurveKeys45; ///< 回転の変化カーブ。キー 4 と 5 の時刻・値を順に格納する。
    math::Vector4 rotationCurveKeys67; ///< 回転の変化カーブ。キー 6 と 7 の時刻・値を順に格納する。
    math::Vector4 dragCurveKeys45; ///< 抵抗の変化カーブ。キー 4 と 5 の時刻・値を順に格納する。
    math::Vector4 dragCurveKeys67; ///< 抵抗の変化カーブ。キー 6 と 7 の時刻・値を順に格納する。
    math::Vector4 gradientTimes47; ///< 粒子色のグラデーションのキー 4～7 の時刻。
    math::Vector4 gradientColors47[4]; ///< 粒子色のグラデーションのキー 4～7 の色。
    /// @note 実キー数。4 キー固定だった頃は不要だったが、8 キー化で「どこまでが有効か」を
    /// @note GPU 側も知らないと、末尾のダミーキーを踏んで CPU と違う値を返す。
    math::Vector4 curveKeyCounts;   ///< x=size, y=velocity, z=rotation, w=drag
    /// @note 補間モード (0=Linear, 1=Step, 2=Smooth)。CPU の ApplyCurveInterpolation と対。
    math::Vector4 curveModes;       ///< x=size, y=velocity, z=rotation, w=drag
    math::Vector4 gradientMeta;     ///< x=キー数, y=補間モード, z/w=予約
    /// @}
};
/// @note 内訳: 従来 784 に over-lifetime 追加 112 (float4×5=80、orbitalAxis 12+orbitalVelocity 4=16、radialVelocity 4
/// @note spriteRandomFlags 4、pad 4×2=16) とカーブ 8 キー化 256 (float4×16: curve 4 本×2、gradient 1、色 4、meta 3) を足す。
static_assert(sizeof(GpuParticleEmitterCB) == 1152,
    "GpuParticleEmitterCB must match GpuEmitterCB in ParticleGpuSim.cs.hlsl (1152 bytes)");

/// @note パーティクルビルボード頂点。Particle.hlsl の ParticleVSIn と一致させること。
struct ParticleVertex {
    float center[3];  ///< POSITION   12 bytes
    float uv[2];      ///< TEXCOORD0   8 bytes
    float color[4];   ///< COLOR       16 bytes
    float size;       ///< TEXCOORD1    4 bytes
    float rotation;   ///< TEXCOORD2    4 bytes
    float uvRect[4];  ///< TEXCOORD3   16 bytes
    float velocity[3];///< TEXCOORD4   12 bytes
    float nextUvRect[4]; ///< TEXCOORD5 16 bytes
    float spriteBlend;   ///< TEXCOORD6  4 bytes
};                       ///< 92 bytes
static_assert(sizeof(ParticleVertex) == 92, "ParticleVertex must match ParticleVSIn (92 bytes)");

/// @note ParticleRenderCB::effectsFlags のビット割り当て。
/// @note LAYOUT: Assets/Shaders/Rendering/ParticleCommon.hlsli の FBZZ_PFX_* / FBZZ_PALPHA_* と
/// @note 完全に一致させること。片方だけ変えると該当機能が黙って効かなくなる。
inline constexpr std::uint32_t kParticleFxDistortion    = 1u;
inline constexpr std::uint32_t kParticleFxSixWay        = 2u;
inline constexpr std::uint32_t kParticleFxMotionVector  = 4u;
inline constexpr std::uint32_t kParticleFxReceiveShadow = 8u;
inline constexpr std::uint32_t kParticleFxVolumetric    = 16u;
/// @note 事前乗算アルファ。PS がソフトパーティクルの fade を RGB へも掛けるために使う。
inline constexpr std::uint32_t kParticleFxPremultiplied = 32u;
/// @note albedo テクスチャが sRGB エンコード。PS が SRGBToLinear を掛ける。
inline constexpr std::uint32_t kParticleFxSrgbTexture   = 64u;
/// @note 歪み専用ノーマルマップ (t1) がバインドされている。
inline constexpr std::uint32_t kParticleFxDistortionMap = 128u;
/// @note bit8-10 は下のアルファの取り出し方が使うので、以降の機能ビットは bit11 から。
/// @note 点光源 (クラスタ) を粒子の中心で受ける。
inline constexpr std::uint32_t kParticleFxPunctual      = 1u << 11;
/// @note 6 方向ライトマップ (t0 = Positive / t3 = Negative) で陰影を付ける。
inline constexpr std::uint32_t kParticleFxSixWayMaps    = 1u << 12;
/// @note 加算合成。霧の補正 (ParticleLighting.hlsli) と TAA の反応マスクが合成式によって式を変える。
inline constexpr std::uint32_t kParticleFxAdditive      = 1u << 13;
/// @note six-way の色相 / emission atlas を t10/t11 から読む。
inline constexpr std::uint32_t kParticleFxSixWayColorMaps = 1u << 14;
/// @note 影・屈折・煙の陰影など、計算の重い機能の一覧。どれも立っていないエミッターは、軽い版のシェーダーで描く。
inline constexpr std::uint32_t kParticleFxHeavyFeatures = kParticleFxDistortion | kParticleFxSixWay | kParticleFxMotionVector
    | kParticleFxReceiveShadow | kParticleFxVolumetric | kParticleFxDistortionMap | kParticleFxSixWayMaps | kParticleFxSixWayColorMaps;
/// @note アルファの取り出し方は bit8-10 の 3 ビットに ParticleAlphaSource を格納する。
/// @note 値は Rendering/Mask.hlsli の FBZZ_MASK_* と共通 (全マテリアルで同じ語彙を使う)。
inline constexpr std::uint32_t kParticleAlphaShift = 8u;
inline constexpr std::uint32_t kParticleAlphaMask  = 7u;

/// @note ParticleRenderCB を束縛する DrawCall::constantBuffers のスロット。
/// @note LAYOUT: Assets/Shaders/Common/Binding.hlsli の CB_PARTICLE と一致させること。
/// @note b2 ではない理由: シェーダーリフレクションは cbuffer 名 "MaterialConstants" を
/// @note b2 に探すため、そこを占有すると .mat の [params] を束縛できなくなる。
/// @note b2 は材質へ明け渡す (Decal の CB_DECAL と同じ判断)。
inline constexpr std::size_t kParticleConstantSlot = cb::PARTICLE;
/// @note six-way 色アトラスは Particle pass 専用で、Bloom / Environment map と時分割する。
inline constexpr std::size_t kParticleSixWayAlbedoColorSlot = srv::PARTICLE_SIX_WAY_COLOR;
inline constexpr std::size_t kParticleSixWayEmissionColorSlot = srv::PARTICLE_SIX_WAY_EMISSION;

/// @note Particle描画専用CB (b11)。CPU/GPUシェーダーで同じRenderer設定を使う。
struct ParticleRenderCB {
    uint32_t renderMode = 0; ///< 粒子をビルボード等のどの方式で描くかを示す値。
    float stretchedVelocityScale = 0.1f; ///< 粒子の速度を伸びの長さに反映する倍率。
    float stretchedLengthScale = 1.0f; ///< 引き伸ばしビルボードの長手方向の倍率。
    float softParticleFadeDistance = 0.5f; ///< シーン深度に近づいた粒子を滑らかに消す距離。
    uint32_t softParticles = 0; ///< シーンとの交差部で粒子を薄くする機能を使うか。
    uint32_t maxParticles = 0; ///< 描画時に参照できる GPU 粒子数の上限。
    uint32_t effectsFlags = 0; ///< bit0 distortion / bit1 six-way lighting / bit2 motion-vector flipbook
    float distortionStrength = 0.015f; ///< 粒子による背景画像の屈折の強さ。
    float lightingStrength = 1.0f; ///< 粒子色に照明を反映する強さ。
    float emissiveScale = 1.0f; ///< 粒子の発光色に掛ける倍率。
    float motionVectorStrength = 1.0f; ///< フリップブック補間で速度テクスチャを適用する倍率。
    /// @note 描画先の解像度 [px]。
    /// @note 歪みはシーンカラーを画面 UV でサンプルするが、screenSize は PostProcConstants
    /// @note 側にありパーティクル描画はそれをバインドしない。未設定だと UV が saturate で
    /// @note 右下隅へ張り付き、屈折でなくべた塗りになるため、解像度はここから渡す。
    float screenWidth = 1.0f; ///< 参照する描画面の横方向の画素数。
    float screenHeight = 1.0f; ///< 参照する描画面の縦方向の画素数。
    /// @note ビルボードの軸ごとのサイズ倍率 (ParticleEmitter::sizeAxisScale の xy)。
    /// @note 縦横比はエミッター単位の値なので粒子ごとに持たせず CB で渡す。CPU 頂点
    /// @note フォーマットも GPU の GpuParticle も太らせずに、CPU/GPU 双方の描画へ
    /// @note 同じ 1 か所から効かせられる。
    float sizeAxisScaleX = 1.0f; ///< 粒子のビルボードを横方向に伸縮する倍率。
    float sizeAxisScaleY = 1.0f; ///< 粒子のビルボードを縦方向に伸縮する倍率。
    /// @note 受け影の強さ [0,1]。有効/無効は effectsFlags の bit3 で判定する。
    float shadowStrength = 1.0f; ///< 粒子が受ける影による暗化の強さ。
    /// @note ボリュメトリック煙 (effectsFlags bit4)。ビルボード内で球状密度場をレイマーチする。
    uint32_t volumetricSteps = 8;      ///< 視線方向のサンプル数
    float volumetricDensity = 1.0f;    ///< 消衰係数。大きいほど濃く不透明になる
    float volumetricAnisotropy = 0.3f; ///< Henyey-Greenstein g。正で前方散乱 (逆光で縁が光る)
    float volumetricNoiseScale = 2.0f; ///< 密度ノイズの空間周波数 [1/m]
    /// @note GPU ソート済みインデックス (t15) が有効か。GPU 経路の VS だけが読む。
    /// @note シェーダー分岐ではなく定数で切り替えるのは、ソート無効時に t15 へ何も
    /// @note バインドしない構成を許すため (未バインド SRV の読みを踏まない)。
    uint32_t gpuSortEnabled = 0; ///< 描画順の参照に GPU の並べ替え結果を使うか。
    /// @note 自己影の消衰係数。0 で無効。光源側密度バッファ (t9) を引いて透過率へ変換する。
    /// @note 受け影は「他の物体が落とす影」しか扱えない。粒子群が自分へ落とす影が無いと、
    /// @note 厚みのある煙・雲は光の当たり方が一様になり平坦な塊に見える。
    float selfShadowStrength = 0.0f; ///< 粒子がほかの粒子に落とす影の強さ。
    /// @name 煙の散乱 (effectsFlags bit1 有効時)
    /// @{
    /// @note 素の N・L は不透明な球の陰影で、光を透かす媒質には合わない。巻き込み拡散で
    /// @note 陰側の黒潰れを避け、前方散乱で逆光時に縁が光るようにする。
    float smokeWrap = 0.5f; ///< 光が煙の陰側へ回り込む度合い。
    float smokeTransmission = 0.0f; ///< 逆光が煙を通過する寄与の強さ。
    /// @note HLSL の cbuffer では float4 が 16 バイト境界を跨げない。ここまでで offset 96 に
    /// @note 揃えてあるので、この 2 つを動かすとシェーダー側と黙ってずれる。
    math::Vector4 tintColor = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< .mat の albedo (リニア済み)
    float smokeBackScatterPower = 4.0f; ///< 煙の逆光散乱の広がりを決める指数。
    float distortionChromatic = 0.0f; ///< 屈折で RGB ごとのずれを付ける量。
    /// @note カメラ距離フェード [m]。near 未満で 0、far 以上で 1 の不透明度になる。
    /// @note 0 / 0 (既定) で無効。near == far も無効扱い (0 除算になる)。
    /// @note 一人称の近距離で粒子が «顔に張り付いて画面を覆う» のを、粒子側のサイズや
    /// @note 寿命を変えずに消せる唯一の手段。pad 枠の転用なので CB サイズは動かない。
    float cameraFadeNear = 0.0f; ///< カメラ付近で粒子をフェードさせる範囲の近端。
    float cameraFadeFar = 0.0f; ///< カメラ付近で粒子をフェードさせる範囲の遠端。
    math::Vector4 sixWayEmission = { 0.0f, 0.0f, 0.0f, 0.0f }; ///< rgb = 6-way マップの発光色 (リニア HDR)
    /// @}
};
static_assert(sizeof(ParticleRenderCB) == 144);

}
