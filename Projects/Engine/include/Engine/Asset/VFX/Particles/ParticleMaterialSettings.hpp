/// @file    ParticleMaterialSettings.hpp
/// @brief   .mat の [particle] テーブル — パーティクルの «見た目» の正本
/// @author  Hasegawa Jin
/// @date    2026-08-24

/// @note ブレンド・フリップブック・歪み・煙・自己影は素材の «見た目» であり «いつどこに粒を
/// @note 出すか» ではないため、ParticleEmitter でなく .mat に 1 か所だけ持たせる。ここは
/// @note [params] (シェーダー変数名 → float 列) と違い、フリップブック UV や distortion の
/// @note 要否など **エンジンが分岐に使う** 型付き値のため専用テーブルにした。
#pragma once
#include <Engine/Api.hpp>

/// @note Particle* 列挙 (ParticleAlphaSource 等) を使うために ScriptParticleProxy.hpp を include する。
#include <Engine/Asset/VFX/Particles/ParticleTypes.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <string>
#include <string_view>

namespace fbzz::asset {

/// @note フリップブック (テクスチャシートアニメーション)。.mat の [particle] にはフラットな
/// @note キー (sprite_columns ...) のまま保存する。
/// @note この 11 個は «アトラスのどのコマをいつ出すか» という 1 つの仕事にしか使われない。
/// @note 再生範囲の丸めは CPU 経路・GPU 定数バッファ・Inspector プレビューが使う。
/// @note 型と評価関数を 1 つにして、3 者に同じ答えを出させる。
struct ParticleFlipbookSettings {
    int spriteColumns = 1; ///< アトラスの分割数。1x1 なら 1 枚絵として扱う。
    int spriteRows    = 1; ///< アトラスの行数。
    int spriteStartFrame = 0; ///< 再生を始めるコマの通し番号。
    int spriteEndFrame   = 0; ///< 0 は「最終フレームまで」を意味する (途中で止めたいときだけ指定する)。
    scene::ParticleFlipbookMode flipbookMode = scene::ParticleFlipbookMode::Lifetime; ///< コマの進め方。
    float flipbookFramesPerSecond = 24.0f; ///< FPS 系の進め方のときの 1 秒あたりのコマ数。
    bool flipbookFrameBlending = false; ///< 隣接コマを線形補間する。低フレームレートのアトラスを滑らかに見せる。
    bool spriteRandomStartFrame = false; ///< 粒子ごとに再生位相をずらす。同時に湧いた煙が全部同じコマで回るのを防ぐ。
    /// @note アトラスの各行を「見た目の異なるバリエーション」として扱い、粒子ごとに 1 行を選ぶ。
    /// @note 選ばれた行の中だけでアニメーションする (spriteStartFrame/EndFrame より優先)。
    bool spriteRandomRow = false;
    /// @note Motion Vector アトラスは各フレームの RG を [-1,1] として読み、隣接コマを双方向 warp する。
    /// @note アトラスは [textures] の tex5 に置く。保存値の規約は FlipbookMotionVectorEncoding.hpp。
    bool motionVectorFlipbook = false;
    /// @note MV アトラスを作ったときの最大移動量 S (Atlas UV)。生成器が返す recommendedStrength を入れる。
    /// @note 典型値は 0.002〜0.02。既定の 0 は «warp しない» (普通のコマ補間と同じ)。
    /// @note 1 を指定すると «Atlas 全幅ぶりずらす» 意味になり、MV を有効にした瞬間に絵が破綻する。
    float motionVectorStrength = 0.0f;

    /// @note 分割数 0 以下を 1 として数えたコマ数。
    [[nodiscard]] int FrameCount() const
    {
        return (spriteColumns > 1 ? spriteColumns : 1) * (spriteRows > 1 ? spriteRows : 1);
    }
};

/// @note 丸め済みの再生範囲。first / last はアトラス全体の通し番号 (左上から行優先)。
struct FlipbookFrameRange {
    int columns = 1; ///< アトラスの列数。
    int rows    = 1; ///< アトラスの行数。
    int first   = 0; ///< 再生範囲の先頭コマの通し番号。
    int last    = 0; ///< 再生範囲の末尾コマの通し番号。
};

/// @note ある粒子がいま出すコマ。blend は frame → nextFrame への補間率 (Frame Blending 無効なら 0)。
struct FlipbookFrameSample {
    int   frame     = 0; ///< 出すコマの通し番号。
    int   nextFrame = 0; ///< 補間先となる次のコマの通し番号。
    float blend     = 0.0f; ///< frame から nextFrame への補間率 [0,1]。
};

/// @note 分割数 0 や範囲外の Start / End を丸め、spriteEndFrame = 0 を «最後まで» と読む。
/// @note Random Row の «行で範囲を上書きする» 規則は粒子ごとなのでここでは適用しない。
[[nodiscard]] FBZZ_ENGINE_API FlipbookFrameRange ResolveFlipbookRange(const ParticleFlipbookSettings& flipbook);

/// @note 1 粒子ぶんのコマを決める。CPU シミュレーションと Inspector プレビューの正本。
/// @param[in] normalizedAge 寿命に対する経過 [0,1] (Lifetime が使う)
/// @param[in] ageSeconds    生まれてからの秒数 (FPS / Ping Pong が使う)
/// @param[in] spriteSeed    粒子固有の乱数 [0,1] (Random Row / Random Start / Random が使う)
/// @note GPU 経路 (ParticleGpuSim.cs.hlsl) は同じ規則を HLSL で持つ。変えるなら両方直すこと。
[[nodiscard]] FBZZ_ENGINE_API FlipbookFrameSample EvaluateFlipbookFrame(const ParticleFlipbookSettings& flipbook,
                                                        float normalizedAge,
                                                        float ageSeconds,
                                                        float spriteSeed);

/// @note .mat の [particle] テーブル。既定値は «この機能を使っていない» 状態で、
/// @note ParticleEmitter の既定と一致させてある (移行しても見た目が変わらないため)。
struct ParticleMaterialSettings {
    /// @name 合成
    /// @{
    /// @note 実際のブレンドは .mat トップレベルの blend_mode が決める。
    /// @note ここには持たない (同じ意味の値を 2 か所に置かない)。
    /// @}

    /// @name アルファの取り出し方
    /// @{
    /// @note テクスチャのどこを不透明度として読むか。値は Rendering/Mask.hlsli の FBZZ_MASK_*。
    scene::ParticleAlphaSource alphaSource = scene::ParticleAlphaSource::TextureAlpha;

    ParticleFlipbookSettings flipbook; ///< フリップブックの設定。
    /// @}

    /// @name ソフトパーティクル
    /// @{
    /// @note 背景との交差線を深度差でぼかす。板が地面へ突き刺さって見えるのを防ぐ。
    bool softParticles = false;
    float softParticleFadeDistance = 0.5f; ///< 深度差でぼかす距離 [ワールド単位]。
    /// @}

    /// @name カメラ距離フェード
    /// @{
    /// @note カメラから cameraFadeNear より近い粒子を薄くする [ワールド単位]。near で 0・far で 1 まで
    /// @note 戻る。カメラが煙へ突っ込んだときに 1 枚の板で画面全体が埋まるのを防ぐ。
    /// @note near >= far (既定の 0/0 を含む) は «距離フェードを使わない» の意味。ソフトパーティクル
    /// @note と違いシェーダー内で分岐なしに «使わない» を表現できるため (near >= far で常に 1)、
    /// @note 有効フラグは持たない。フラグを足すと «有効なのに near == far» という無意味な
    /// @note 組み合わせが Inspector に現れる。
    float cameraFadeNear = 0.0f;
    float cameraFadeFar  = 0.0f; ///< この距離以上で粒子の不透明度が 1 に戻る [ワールド単位]。
    /// @}

    /// @name 歪み (熱陽炎)
    /// @{
    /// @note 背景を屈折させる。有効にするとパスがシーン色を退避し、合成はアルファへ倒れる。
    bool distortion = false;
    float distortionStrength = 0.015f; ///< 屈折で背景をずらす強さ [画面 UV]。
    float distortionChromatic = 0.0f; ///< 色収差量 [画面 UV]。RGB を歪み方向へずらして屈折の分散を出す。0 で無効。
    /// @note 歪み専用ノーマルマップは [textures] の normal に置く。未設定なら albedo の RG を使う。
    /// @}

    /// @name 煙の散乱 (lit smoke)
    /// @{
    /// @note ビルボードの疑似法線で照明応答させる。volumetric とは役割が重複するため排他。
    bool sixWayLighting = false;
    float lightingStrength = 1.0f; ///< 疑似法線によるライティングの強さ。
    float smokeWrap = 0.5f; ///< 巻き込み拡散。光を透かす媒質では明暗の境界が N·L=0 で切れない。
    float smokeTransmission = 0.0f; ///< 逆光透過 (前方散乱)。煙が「向こう側の光で縁から光る」効果。
    float smokeBackScatterPower = 4.0f; ///< 逆光の散乱を絞る指数。大きいほど光源の真後ろだけが明るくなる。
    /// @note 6 方向ライトマップ (Volume Flipbook Baker の _6wayP / _6wayN) で陰影を付ける。
    /// @note albedo が Positive (右, 上, 奥, α)、emissive スロットが Negative (左, 下, 手前, 発光マスク)。
    /// @note sixWayLighting (疑似法線) より優先する。規約は SixWayLighting.hpp。
    bool sixWayMaps = false;
    math::Vector3 sixWayEmissionColor = { 0.0f, 0.0f, 0.0f }; ///< Negative の A (発光マスク) に掛ける色 (リニア HDR)。炎の芯を影の中でも光らせる。
    float sixWayEmissionScale = 1.0f; ///< 6 方向の発光色を持つアトラスに掛ける露出補正。
    /// @}

    /// @name ボリュメトリック煙
    /// @{
    /// @note ビルボード内で球状密度場をレイマーチして厚みを出す。
    bool volumetric = false;
    int volumetricSteps = 8; ///< レイマーチの刻み数。
    float volumetricDensity = 1.0f; ///< 密度場の濃さ。
    float volumetricAnisotropy = 0.3f; ///< 散乱の異方性。正で前方散乱。
    float volumetricNoiseScale = 2.0f; ///< 密度場のノイズの空間周波数。
    /// @}

    /// @name 影
    /// @{
    /// @note 他の物体が落とす影を受ける。
    bool receiveShadows = false;
    float shadowStrength = 1.0f; ///< 受けた影の濃さ。
    float selfShadowStrength = 0.0f; ///< 自分自身の密度で減光する。0 で無効 (専用 RT を回さない)。
    /// @}

    /// @name 点光源
    /// @{
    /// @note Point / Spot / 面光源 (クラスタ) を粒子の中心で受ける。煙が近くの炎や松明に照らされる。
    /// @note 1 画素ごとにライト一覧を走査するので、画面を覆う煙では重くなる。
    bool punctualLighting = false;
    /// @}

    /// @name 明るさ
    /// @{
    /// @note 粒子色に掛かる倍率。HDR (1 超) にするとブルームが拾う。
    float emissiveScale = 1.0f;
    /// @}
};

/// @note ParticleEmitter::materialPath は .mat 専用で、テクスチャは .mat の [textures] から来る。
/// @note ところが «貼りたいのは .png» という要求は消えないので、Editor の素材欄はテクスチャを
/// @note 落とすと決まった名前の .mat へ包んでからパスを書く。
/// @note 包む側 (Editor) と «テクスチャが materialPath に入ってしまった» ときに救う側
/// @note (ParticlePass) が別々に名前を組み立てると移行先が食い違うため、命名規則はエンジン側の
/// @note 1 か所に置く。

/// @note パスがテクスチャか (.png / .tga / .dds / .jpg / .jpeg)。
[[nodiscard]] FBZZ_ENGINE_API bool IsParticleTexturePath(std::string_view path);

/// @note テクスチャ 1 枚に対応する Particle 用 .mat の **決まった名前**。

/// @note 例として、`Assets/.../flame_03.png` に加算を選ぶと `Assets/Materials/Particles/Flame03_Additive.mat` になる。
/// @note 決定的なので、同じテクスチャ・同じブレンドなら常に同じ .mat を指す。
/// @note 実在するかは確かめない。作る側と探す側で «どこを見るか» を揃えるためだけの関数。
[[nodiscard]] FBZZ_ENGINE_API std::string ParticleMaterialPathForTexture(std::string_view texturePath,
                                                         scene::ParticleBlendMode blend);

} // namespace fbzz::asset
