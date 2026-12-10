/// @file    PostProcessSettings.hpp
/// @brief   ポストプロセスの設定 (ブルーム・フォグ・カラーグレーディング・レンズ・カスタムパスなど)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/State/RenderState.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::renderer {

struct BloomSettings {
    bool enabled = true;  ///< ブルームを有効にするか。
    float intensity = 0.8f;  ///< ブルームの加算強度。
    float threshold = 0.7f;  ///< ブルームへ回す輝度のしきい値。
    float softKnee = 0.35f;  ///< しきい値付近を滑らかにつなぐ幅 (ソフトニー)。
};

struct AmbientOcclusionSettings {
    bool enabled = true;  ///< AO を有効にするか。
    float intensity = 1.0f;  ///< AO の暗さの強度。
};

struct FogSettings {
    bool enabled = false;  ///< 距離フォグを有効にするか。
    float density = 0.06f;  ///< フォグ密度。
    float farDistance = 10.0f;  ///< フォグが完全に効く距離 [m]。
    float color[3] = { 0.01f, 0.01f, 0.04f };  ///< フォグ色 (リニア RGB)。source が Exponential のときに使う。
    /// @note フォグ色の出どころ。0=Exponential(固定 color), 1=Atmosphere(大気散乱)。
    int   source = 0;
};

struct ColorGradingSettings {
    bool enabled = true;  ///< カラーグレーディングを有効にするか。
    float contrast = 0.0f;  ///< コントラスト調整量。0 で無加工。
    float saturation = 1.0f;  ///< 彩度の倍率。1 で無加工。
    float hueShift = 0.0f;  ///< 色相のずらし量。0 で無加工。
    float temperature = 0.0f;  ///< 色温度の調整量。0 で無加工。
    float tint = 0.0f;  ///< 緑〜マゼンタ方向の色かぶり調整量。0 で無加工。
};

struct VignetteSettings {
    bool enabled = false;  ///< ビネットを有効にするか。
    float intensity = 0.25f;  ///< 周辺を暗くする強さ。
    float smoothness = 0.45f;  ///< 暗くなる領域の境界の滑らかさ。
    float roundness = 1.0f;  ///< 暗くなる領域の丸さ。1 で円形。
    float color[3] = { 0.0f, 0.0f, 0.0f };  ///< ビネットの色 (リニア RGB)。
};

struct FilmGrainSettings {
    bool enabled = false;  ///< フィルムグレインを有効にするか。
    float intensity = 0.03f;  ///< 粒子ノイズの強さ。
    float response = 0.8f;  ///< 明るさに対するグレインの応答の強さ。
};

/// @note SharpenSettings — 画面全体の輪郭を軽く強調するポストプロセス設定。
/// @note モデルやテクスチャ側を変えず、最終出力だけで画の解像感を調整できるようにする。
struct SharpenSettings {
    bool enabled = false;  ///< シャープを有効にするか。
    float strength = 0.35f;  ///< 輪郭を強調する強さ。
    float radius = 1.0f;  ///< 強調に使うサンプル半径 [px]。
};

/// @note DepthOfFieldSettings — 深度バッファを使った簡易被写界深度。
/// @note 速度バッファを必要としない Composite 内の軽量実装に留め、既存 RenderGraph を複雑にしない。
struct DepthOfFieldSettings {
    bool enabled = false;  ///< 被写界深度を有効にするか。
    float focusDistance = 8.0f;  ///< ピントが合う距離 [m]。
    float focusRange = 4.0f;  ///< ピントが合っているとみなす奥行きの幅 [m]。
    float blurRadius = 3.0f; ///< ぼけの半径の上限 [px]。aperture <= 0 では focusRange の外で使う半径。
    float aperture = 0.0f; ///< 絞り値 (F 値)。正のとき画角から求めた焦点距離で物理的なぼけと玉ボケを描く。0 以下は従来の簡易ぼかし。
    int autoFocus = 0; ///< 0 = focusDistance に合わせる。1 = 画面中央、2 = 右寄り、3 = 左寄りの測距点で最も近い面に合わせる。
};

struct LensSettings {
    bool chromaticAberrationEnabled = false;  ///< 色収差を有効にするか。
    bool distortionEnabled = false;  ///< レンズ歪みを有効にするか。
    float chromaticAberration = 0.005f;  ///< 色収差のずれ量。
    float distortion = 0.0f;  ///< レンズ歪みの量。0 で無歪み。
    /// @note 放射ブラー。画面中心から外へ引き伸ばす量 [0,1]。
    /// @note «その瞬間だけ» の演出のためボリューム側に既定値を持たせない。常時掛かっていると
    /// @note       画面端が常にぼける。供給源は VFXScreenEffect の加算だけ。
    float radialBlur = 0.0f;

    /// @note 衝撃波リング。輪の上だけ色を読む座標を半径方向へずらす。amplitude=0 で無効。
    /// @note RenderSystem は加算せず «一番強い 1 枚» を採る。中心と半径を足し合わせると、
    /// @note       2 つの爆発が «画面のどこにも無い中心を持つ 1 つの輪» に化ける。
    float shockRingAmplitude = 0.0f;
    float shockRingRadius = 0.0f;  ///< 衝撃波リングの半径 (画面正規化)。
    float shockRingWidth = 0.12f;  ///< 衝撃波リングの幅 (画面正規化)。
    float shockRingCenter[2] = { 0.5f, 0.5f };  ///< 衝撃波リングの中心 (画面 UV、0..1)。
};

/// @note StylizedPostProcessSettings — セピア、反転、ポスタライズ、ピクセル化を
/// @note Composite パス内で順番に適用する演出寄りの色・解像度変換設定。
struct StylizedPostProcessSettings {
    bool sepiaEnabled = false;  ///< セピアを有効にするか。
    bool invertEnabled = false;  ///< 色反転を有効にするか。
    bool posterizeEnabled = false;  ///< ポスタライズを有効にするか。
    bool pixelateEnabled = false;  ///< ピクセル化を有効にするか。
    float sepiaIntensity = 0.75f;  ///< セピアの混合率。
    float invertIntensity = 1.0f;  ///< 色反転の混合率。
    float posterizeLevels = 6.0f;  ///< ポスタライズの階調数。
    float pixelSize = 4.0f;  ///< ピクセル化の 1 ブロックの一辺 [px]。
};

/// @note ImageQualitySettings — 写実寄りの最終画質補正をまとめた設定。
/// @note セピアや反転のような演出効果とは分け、通常のゲーム画面を自然に見やすくする調整を扱う。
struct ImageQualitySettings {
    bool clarityEnabled = true;  ///< 明瞭度 (局所コントラスト) 補正を有効にするか。
    bool shadowHighlightEnabled = true;  ///< シャドウ持ち上げとハイライト圧縮を有効にするか。
    bool colorFilterEnabled = false;  ///< カラーフィルターを有効にするか。
    float clarityStrength = 0.12f;  ///< 明瞭度補正の強さ。
    float clarityRadius = 2.0f;  ///< 明瞭度補正に使うぼかし半径 [px]。
    float shadowLift = 0.08f;  ///< 暗部を持ち上げる量。
    float highlightCompression = 0.08f;  ///< 明部を圧縮する量。
    float colorFilter[3] = { 1.0f, 1.0f, 1.0f };  ///< カラーフィルターの色 (リニア RGB)。
    float colorFilterIntensity = 0.0f;  ///< カラーフィルターを掛ける強さ。
};

/// @note ユーザーシェーダーのパスを «いつ» 走らせるか。
/// @note PostProcess (従来) はトーンマップ後の LDR で、画面を作り直す変換 (歪み・階調・
/// @note       ビネット) の場所。1 を超える値は既に潰れているので足した光は滲まず露出とも
/// @note       噛み合わない。SceneHDR はトーンマップ前で、書いた値がそのままブルームと露出へ流れる。
/// @note 番号を詰め直さず末尾へ足すのは、.volume が段を整数で持つため。並べ替えると
/// @note       既に書かれたアセットの «同じ数字» が別の段を指し始める。
enum class CustomPassStage : uint8_t {
    SceneHDR    = 0, ///< Composite の前 (HDR)。絵が出揃った後。ブルーム・露出が後段に掛かる
    PostProcess = 1, ///< Composite の後 (LDR)。最終画をそのまま作り直す
    /// @note 不透明の直後 (HDR)。デカール・トレイル・パーティクル・半透明はこの «後» に描かれる。
    /// @note SceneHDR と分けるのは、画面を歪める効果を SceneHDR に置くと既に描かれた
    /// @note       パーティクルごと曲がってしまうため。背景だけを歪めてから半透明を重ねられる。
    AfterOpaque = 2,
};

/// @note カスタムパスが «追加で» 読みたい画面リソース。ビットで足し合わせる。
/// @note Velocity / GBuffer は «有効なフレームにしか存在しない» リソースで、無条件に
/// @note       要求するとパスの成立条件が暗黙になるため、宣言制にして不足を名指しで言える。
/// @note 深度 (SceneDepth) は SceneHDR / AfterOpaque では束縛されない。描き先が hdrRT で、
/// @note       その深度は書き込み先として押さえられているため。
enum CustomPassInput : uint32_t {
    CUSTOM_PASS_INPUT_NONE        = 0u,
    CUSTOM_PASS_INPUT_SCENE_DEPTH = 1u << 0, ///< t7  シーン深度
    CUSTOM_PASS_INPUT_OBJECT_MASK = 1u << 1, ///< t6  オブジェクトマスク (+ t8 その深度)
    CUSTOM_PASS_INPUT_VELOCITY    = 1u << 2, ///< t11 モーションベクター (TAA/MotionBlur 有効時)
    CUSTOM_PASS_INPUT_NORMAL      = 1u << 3, ///< t12 GBuffer 法線 (Deferred 系のみ)
    CUSTOM_PASS_INPUT_BLOOM       = 1u << 4, ///< t10 ブルーム (PostProcess 段のみ意味を持つ)
    CUSTOM_PASS_INPUT_SSAO        = 1u << 5, ///< t9  遮蔽
};

struct CustomPostProcessSettings {
    std::string name = "Custom";  ///< エディタに表示する効果名。
    bool enabled = false;  ///< この効果を実行するか。
    std::string shaderPath = "assets/shaders/PostProcess/Custom/CustomPostProcess.hlsl";  ///< カスタムシェーダー (HLSL) のパス。materialPath が解決できれば使われない。

    /// @note .mat を指すと、シェーダー・テクスチャ・名前付きパラメーター (b2) がそこから来る。
    /// @note materialPath が解決できたときは shaderPath より優先する。
    /// @note 数値 4〜8 個で足りる効果に .mat を要求するのは重く、逆に名前付きの値が
    /// @note       要る段階で parameters[8] に押し込むのは書いた本人にしか読めない。
    /// @note       小さいものは shaderPath、育ったものは .mat へ移す。
    std::string materialPath;

    float intensity = 1.0f;  ///< 効果全体の強度。
    float blend = 1.0f;  ///< 元画像との混合率。0 で元画像のまま。
    /// @note customParameters (0-3) / customParameters2 (4-7) として b5 へ届く。
    float parameters[8] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };

    /// @note 追加入力 (CustomPassInput の OR)。オブジェクトマスクは既定で読める。
    uint32_t inputs = CUSTOM_PASS_INPUT_OBJECT_MASK;

    /// @note 同じシェーダーを何回続けて掛けるか。何回目かは customPassInfo.y で分かる。
    /// @note ぼかしは «横 → 縦» のように同じ処理を向きだけ変えて重ねるのが定石で、
    /// @note       1 回きりだとパスを人数分だけ登録するしかない。
    int iterations = 1;

    /// @note 1 = 実寸 / 2 = 1/2 / 4 = 1/4 の解像度で走らせ、拡大して合成する。
    /// @note 縮小して線形拡大した時点で 1 段のぼかしが掛かるため、半径の大きいぼかしは
    /// @note       フル解像度でタップを増やすより桁で安い。
    /// @note PostProcess 段では無視される (ping-pong の 2 枚を直列チェーンが使い切っていて、
    /// @note       縮小結果を置く 3 枚目が無い)。
    int downscale = 1;

    CustomPassStage stage = CustomPassStage::PostProcess;  ///< この効果を走らせる段。

    /// @note 出力の載せ方。HDR の段 (SceneHDR / AfterOpaque) のときだけ効く。PostProcess 段では
    /// @note 無視される (ping-pong する RT の直列チェーンで、各パスが «次の 1 枚» を丸ごと書く
    /// @note 契約のため、途中に加算を挟むと未書き込みの RT へ足すことになり未定義になる)。
    /// @note .mat を指している場合は、そちらの blend_mode が優先される。
    /// @note   OPAQUE_BLEND — 画面を作り直す。入力の色が t5 に来て、返した色で置き換わる
    /// @note   それ以外     — 寄与だけを描き足す。描き先を読みながら書けないので t5 は来ない
    BlendMode blendMode = BlendMode::OPAQUE_BLEND;
};

/// @brief 最終合成で HDR を表示域へ収めるトーンマッパー。値は Rendering/ToneMap.hlsli の TONEMAPPER_* と一致させる。
enum class ToneMapper : int {
    ACES_NARKOWICZ = 0, ///< ACES の近似曲線 (Narkowicz 2016)。従来の既定。明るい赤が黄へ転びやすい。
    PBR_NEUTRAL = 1,    ///< Khronos PBR Neutral。基準色をほぼ変えず、明るい所だけを白へ寄せる。
    AGX = 2,            ///< AgX。明るい所が色相を保ったまま白へ抜ける。
    GRAN_TURISMO = 3,   ///< 内村式 (グランツーリスモ SPORT)。暗部・直線部・肩を別々に決める。
};

struct PostProcessSettings {
    bool fxaaEnabled = true;  ///< FXAA を有効にするか。
    float exposure = 1.0f;  ///< 露出の倍率。1 で無加工。
    int toneMapper = static_cast<int>(ToneMapper::ACES_NARKOWICZ); ///< ToneMapper の値。
    BloomSettings bloom;  ///< ブルーム設定。
    AmbientOcclusionSettings ambientOcclusion;  ///< AO 設定。
    FogSettings fog;  ///< 距離フォグ設定。
    ColorGradingSettings colorGrading;  ///< カラーグレーディング設定。
    VignetteSettings vignette;  ///< ビネット設定。
    FilmGrainSettings filmGrain;  ///< フィルムグレイン設定。
    SharpenSettings sharpen;  ///< シャープ設定。
    DepthOfFieldSettings depthOfField;  ///< 被写界深度設定。
    LensSettings lens;  ///< レンズ効果の設定。
    StylizedPostProcessSettings stylized;  ///< 演出寄りの画面効果の設定。
    ImageQualitySettings imageQuality;  ///< 画質補正の設定。
    std::vector<CustomPostProcessSettings> customEffects;  ///< ユーザーシェーダーによるカスタム効果のリスト。

    /// @note 画面フェード — 全ポストプロセス完了後の最終 lerp として適用する。
    /// @note alpha 0=透明(通常), 1=完全にフェード色で塗りつぶし。
    float screenFadeAlpha        = 0.0f;
    float screenFadeColor[3]     = { 0.0f, 0.0f, 0.0f };  ///< RGB (デフォルト黒)
};

} // namespace fbzz::renderer
