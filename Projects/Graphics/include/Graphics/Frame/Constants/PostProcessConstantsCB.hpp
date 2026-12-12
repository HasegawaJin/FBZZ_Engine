/// @file    PostProcessConstantsCB.hpp
/// @brief   ポストプロセスの定数バッファ (PostProcCB・AutoExposureCB・CookieBlitCB・TaaCycleCB)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>


namespace fbzz::renderer {


/// @note 自動露出のヒストグラムのビン数。
/// @note LAYOUT: PostProcess/Color/ExposureCommon.hlsli の FBZZ_EXPOSURE_BINS と一致させること。
inline constexpr uint32_t kExposureHistogramBins = 256;

/// @note AutoExposureCB — ExposureCommon.hlsli の AutoExposureConstants (b2) と一致させること。
struct AutoExposureCB {
    float    minEV        = -6.0f; ///< 輝度ヒストグラムがカバーする露出値の下端。
    float    evRange      = 20.0f; ///< ヒストグラムがカバーする露出値の幅。
    float    lowPercent   = 0.45f; ///< 露出計算で考慮する暗部側のパーセンタイル。
    float    highPercent  = 0.95f; ///< 露出計算で考慮する明部側のパーセンタイル。

    float    speedUp      = 3.0f; ///< 自動露出の上昇側の順応速度。
    float    speedDown    = 1.0f; ///< 自動露出の下降側の順応速度。
    float    deltaTime    = 0.0f; ///< 順応量を決めるフレームの経過時間（秒）。
    float    compensation = 0.0f; ///< 自動計算した露出に加える補正（段）。

    float    minEVClamp   = -8.0f; ///< 自動露出に許容する最小の露出値。
    float    maxEVClamp   =  8.0f; ///< 自動露出に許容する最大の露出値。
    /// @note 1 = 順応を飛ばして即座に合わせる。初回フレームとシーン切り替えで立てる。
    uint32_t reset        = 1;
    float    _pad0        = 0.0f; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(AutoExposureCB) == 48, "AutoExposureCB size mismatch");

/// @note CookieBlitCB — CookieBlit.hlsl の CookieBlitConstants (b2) と一致させること。
struct CookieBlitCB {
    float    cookieRotation = 0.0f;  ///< [rad]
    uint32_t cookieSrgb     = 0;     ///< 1 = 元テクスチャが sRGB エンコード
    float    _cookiePad[2]  = { 0.0f, 0.0f }; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(CookieBlitCB) == 16, "CookieBlitCB size mismatch");

/// @note b2 は TAA 専用。位相は連続した資源フレーム番号の剰余で、ビューのジッター位置と固定対応する。
struct alignas(16) TaaCycleCB {
    static constexpr size_t PHASE_COUNT = 8; ///< TAA シェーダーと共有するサンプリング位相数。
    uint32_t phaseIndex = 0; ///< 現在のフレームに対応する TAA サンプリング位相。
    uint32_t enabled = 0; ///< 位相ごとの色履歴を使うときに立てるフラグ。
    uint32_t reserved[2]{}; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(TaaCycleCB) == 16);

/// @note Bloom のミップ連鎖の段数。連鎖の 1 段目が半解像度で、以降 1/2 ずつ。
/// @note 1080p で 5 段なら最小段は 33px 相当 = 全解像度で半径およそ 100px のにじみになる。
/// @note 増やすほど広がるが、画面全体がぼんやりする方向へ倒れる。
inline constexpr uint32_t kBloomMipCount = 5;
/// @brief Bloom の足し戻し連鎖 (BLOOM_UP_CHAIN) の段数。最小段は縮小の結果をそのまま足し戻しの始まりに使うので、足し戻し用の段を持たない。
inline constexpr uint32_t kBloomUpChainCount = kBloomMipCount - 1;

/// @brief Bloom のミップ連鎖の、指定した段の一辺 (幅または高さ) を返す。
/// @param[in] fullSize ビューの内部解像度の幅または高さ [px]。
/// @param[in] mipIndex 連鎖の段 (0 が半解像度)。kBloomMipCount 未満。
/// @return fullSize を 2, 4, 8, ... で割った値。最小は 1。
/// @note 連鎖の作成 (RenderResources) と Bloom パスの定数が同じ式を使う。大きさを持たない値なので、ハンドルの束ねに複写しない。
[[nodiscard]] constexpr uint32_t BloomMipExtent(uint32_t fullSize, uint32_t mipIndex)
{
    const uint32_t divisor = 2u << mipIndex;
    const uint32_t extent = fullSize / divisor;
    return extent > 1u ? extent : 1u;
}

/// @note 既存の PostProcCB フィールドへ float で格納する。反射元の生成と最終合成には別の値を割り当てる。
enum class ReflectionResolveStage : uint32_t { LEGACY = 0, FINAL = 1, SOURCE = 2 };

struct PostProcCB {
    float texelSize[2]; ///< このパスに設定した描画寸法の逆数。Bloom の縮小段では書き込み先の 1 画素に相当する。
    float screenSize[2]; ///< 対象とする画面の幅と高さ（画素）。
    float exposure; ///< トーンマッピング前の HDR 色に適用する露出倍率。
    float time; ///< 時間変化する画面効果に渡す経過時間。
    float fogDensity; ///< フォグの濃度を距離による減衰へ変換する係数。
    float bloomIntensity; ///< ブルーム画像をシーンに加算する強さ。
    float fogColor[3]; ///< 距離に応じて画面に合成する霧の RGB 色。
    float fogFar; ///< フォグの距離計算で使う遠方の境界。
    float contrast; ///< 中間調からの明暗差を調整する倍率。
    float saturation; ///< 色を輝度からどれだけ離すかを決める彩度の倍率。
    float hueShift; ///< 画面全体の色相に加える回転量。
    float temperature; ///< カラーグレーディングで暖色または寒色へ寄せる量。
    float tint; ///< カラーグレーディングの色かぶり補正量。
    float vignetteIntensity; ///< 画面外縁を暗くする強さ。
    float vignetteSmoothness; ///< ビネットの中心から周縁に向かう遷移の滑らかさ。
    float vignetteRoundness; ///< ビネットの輪郭の丸み。
    float vignetteColor[3]; ///< ビネットで画面外縁に重ねる RGB 色。
    float filmGrainIntensity; ///< 画面に重ねる粒状ノイズの強さ。
    float filmGrainResponse; ///< 元の輝度に応じて粒状ノイズの寄与を変える量。
    float chromaticAberration; ///< RGB チャンネルをずらす色収差の強さ。
    float lensDistortion; ///< レンズを模した画面座標の歪み量。
    float ssaoIntensity; ///< スクリーン空間の環境遮蔽を適用する強さ。
    float customIntensity; ///< カスタム画面効果に渡す強度。
    float customBlend; ///< 元画像に対してカスタム効果の出力を混ぜる割合。
    float _customPad[2]; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    float customParameters[4]; ///< カスタムポストシェーダーに渡す最初の 4 成分。
    float underwaterStrength; ///< 水中表示を画面へ適用する強さ。
    float underwaterDepth; ///< 水中表示が参照するカメラの水深。
    float _underwaterPad[2]; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    float underwaterColor[3]; ///< 水中フォグで散乱光に使う RGB 色。
    float underwaterFogDensity; ///< 水中フォグの密度。
    float sharpenStrength; ///< 隣接画素との明暗差を強調する量。
    float sharpenRadius; ///< 鮮鋭化で周囲を参照する範囲。
    float dofFocusDistance; ///< カメラから被写界深度の合焦面までの距離。
    float dofFocusRange; ///< 合焦面の前後で鮮明に保つ距離の範囲。
    float dofBlurRadius; ///< 焦点外の画素をぼかす半径。
    float sepiaIntensity; ///< セピア変換した色を元の色に混ぜる割合。
    float invertIntensity; ///< 反転色を元の色に混ぜる割合。
    float posterizeLevels; ///< ポスタライズで色を量子化する段階数。
    float pixelSize; ///< ピクセル化で一つの色にまとめる領域の大きさ。
    /// @note 以下の 3 つは旧 _stylizedPad[3]。pixelSize と同じ 16 バイトの残りなので配置は変わらない。
    float toneMapper; ///< ToneMapper の値 (0 = ACES 近似、1 = PBR Neutral、2 = AgX、3 = 内村式)。
    float dofAperture; ///< 被写界深度の絞り値 (F 値)。0 以下は従来の簡易ぼかし。
    float dofAutoFocus; ///< 自動合焦の測距点。0 = dofFocusDistance に固定、1 = 画面中央、2 = 右寄り、3 = 左寄り (RenderSettings の depthOfField.autoFocus と同じ値)。
    float bloomThreshold; ///< ブルームに寄与する高輝度域の下限。
    float bloomSoftKnee; ///< しきい値付近の明るさをブルームへ滑らかにつなぐ幅。
    float clarityStrength; ///< 局所コントラストを強調する量。
    float clarityRadius; ///< 局所コントラストの評価範囲。
    float shadowLift; ///< カラー補正で暗部の明るさを持ち上げる量。
    float highlightCompression; ///< カラー補正で明部の階調を圧縮する量。
    float colorFilterIntensity; ///< RGB フィルター色を画面に反映する強さ。
    float stencilShadowStrength = 0.0f; ///< ステンシル内の点光源の直接光を減らす割合。
    float colorFilter[3]; ///< カラーグレーディングに掛ける RGB フィルター色。
    /// @note Option の「明るさ」。colorFilter の 4 成分目の空きを使うのでレイアウトは変わらない。
    /// @note 1.0 で無加工。PostProcCB を zero-init する場所では 0 (= 真っ黒) になるので、
    /// @note Composite 以外のパスで読むなら必ず明示的に埋めること。
    float userBrightness;
    /// @note 画面フェード — Composite パスの最終出力に適用する。alpha=0 で通常, 1 で全面フェード色。
    float screenFadeColor[3]; ///< 画面フェードの RGB 色。
    float screenFadeAlpha; ///< 指定色で画面を覆う割合。
    /// @note 大気フォグ統合 (環境システム §3-3): フォグ色の出どころ。0=指数(従来), 1=大気散乱(エアリアル)。
    /// @note 末尾に追加し、既存フィールドのオフセット (HLSL PostProcConstants と一致) を変えない。
    float fogSource;
    /// @note 放射ブラー (VFXScreenEffect)。画面中心から外へ引き伸ばす量 [0,1]。
    /// @note 既存の padding を名前付きにするだけ。レイアウトを変えると Constants.hlsli の
    /// @note 4 コピーを同時に直す必要があり、1 つ漏らすとそのプロジェクトだけ値がずれる。
    float radialBlur;
    float _fogPad[2]; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    /// @note 投影コースティクス改良 (Phase C-2): 水域 XZ 範囲フェード + 波連動 UV ゆらぎ。
    /// @note HalfExtent<=0 で範囲無制限 (後方互換)。WaveAmp=0 でゆらぎ無し。
    float causticsCenterX; ///< 水底に投影する集光模様の中心のワールド X 座標。
    float causticsCenterZ; ///< 水底に投影する集光模様の中心のワールド Z 座標。
    float causticsHalfExtentX; ///< 集光模様の適用範囲の X 方向の半幅。
    float causticsHalfExtentZ; ///< 集光模様の適用範囲の Z 方向の半幅。
    float causticsWaveAmp; ///< 水底の集光模様を揺らす波の振幅。
    float causticsWaveFreq; ///< 集光模様を揺らす波の周波数。
    float causticsWaveSpeed; ///< 集光模様を揺らす波の進行速度。
    float _causticsPad; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    /// @note Bloom のミップ連鎖。texelSize は「書き込み先」のテクセルサイズで、
    /// @note こちらは「読み込み元」。段ごとに寸法が違うので両方要る。
    float bloomSrcTexel[2];
    /// @note 輝度閾値を掛ける段 (1 = 掛ける)。連鎖の 1 段目だけ 1 にする。
    /// @note 毎段掛けると暗い段から順に消えて広がりが出ない。閾値は「何を光らせるか」の
    /// @note 選別であって、ぼかしの一部ではない。
    float bloomApplyThreshold;
    /// @note 1 = 書き込み先へ加算 (アップサンプルの途中段)、0 = 上書き。
    float bloomAdditive;
    /// @note カスタムパスのパラメーター 4〜7。既存の customParameters (0〜3) は
    /// @note 中ほどに埋まっていて伸ばせないので、続きを末尾へ足す。
    /// @note 4 本では太さ・揺れ・速さ・明るさで埋まる。色や閾値を持たせようとすると
    /// @note «効果を 2 つに割る» しかなくなり、パスが増える。
    float customParameters2[4];
    /// @note カスタムパスの «走り方»。パラメーターと違い、書き手ではなくエンジンが埋める。
    /// @note x = 入力 UV の横の倍率 (縮小後の幅 / 実寸の幅)。縮小して走るときだけ 1 未満
    /// @note y = 今が何回目の反復か (0 起点) / z = 反復の総数
    /// @note w = 入力 UV の縦の倍率 (縮小後の高さ / 実寸の高さ)。縦横は別々に切り捨てられるので x と一致しない
    /// @note シェーダーは Constants.hlsli の FBZZ_CustomInputUV で読む。
    float customPassInfo[4];
    /// @note 衝撃波リング (VFXScreenEffect)。Amplitude=0 で無効。
    /// @note 途中の padding に詰めると、Constants.hlsli の 4 コピーの直し忘れが
    /// @note «別の効果» を壊す。末尾なら直し忘れは «リングが出ない» だけで済む。
    float shockRingCenter[2]; ///< 衝撃波リングを描く画面上の中心。
    float shockRingRadius; ///< 衝撃波リングの中心からの半径。
    float shockRingWidth; ///< 衝撃波の歪みを適用する帯の幅。
    float shockRingAmplitude; ///< 衝撃波の帯で画像をずらす振幅。
    /// @note 今フレーム生成したレイ反射を読むときだけ 1。既定 0 は未束縛 SRV を参照しない。
    float rayReflectionEnabled = 0.0f;
    /// @note ReflectionResolveStage は 0 が従来経路、1 が最終合成、2 が基準の反射元。主レイが当たるガラスの放射輝度の置き換えは最終合成で行う。
    float reflectionResolveEnabled = 0.0f;
    /// @note このビューで SSR の記録に成功したときだけ読み、有効性と材質応答を分離する。
    float reflectionSsrEnabled = 0.0f;
    /// @note 水面と共有するRGB係数 [m^-1]。mode=0は旧水中表示を維持する。
    float underwaterAbsorption[3]{}; ///< 水中を進む光の RGB ごとの吸収係数（1/m）。
    float underwaterOpticalMode = 0.0f; ///< 水中の吸収と散乱に使う描画方式。
    float underwaterScattering[3]{}; ///< 水中を進む光の RGB ごとの散乱係数（1/m）。
    float underwaterPhaseG = 0.0f; ///< 水中粒子の散乱の方向性を決める位相関数の g。
    /// @note カメラ列の水平slabと積分距離 [m]。Splineの遠方側面はslab近似。
    float underwaterSurfaceY = 0.0f;
    float underwaterBottomY = 0.0f; ///< 水中の光を積分する範囲の下端のワールド Y 座標。
    float underwaterMaxDistance = 0.0f; ///< 水中媒体を通る光の積分距離の上限。
    float underwaterLightStrength = 0.0f; ///< 水中の散乱光の寄与に掛ける倍率。
    float underwaterWaveAmplitude = 0.0f; ///< 水中表示の揺らぎに使う波の振幅。
    float underwaterWaveFrequency = 0.0f; ///< 水中表示の揺らぎに使う波の周波数。
    float underwaterWaveSpeed = 0.0f; ///< 水中表示に使う波の進行速度。
    float underwaterDistortion = 0.0f; ///< 水中で背景画像を歪ませる強さ。
    float underwaterCenter[2]{}; ///< 水域の水平面上の中心座標。
    float underwaterHalfExtent[2]{}; ///< 水域の水平面上の半幅と半奥行き。
    float underwaterCosYaw = 1.0f; ///< 水域の水平面上の回転角の余弦。
    float underwaterSinYaw = 0.0f; ///< 水域の水平面上の回転角の正弦。
    float underwaterLightSteps = 48.0f; ///< 水中散乱光を積分するサンプル数。
    /// @note 当該ビューで今フレームの水中散乱を記録した場合だけSRVを読む。
    float underwaterLightReady = 0.0f;
    /// @note 1 ワードに 16 ビットの行を 2 つ格納する。1 のビットは、光学計算の対象となる全水域の外にあるタイルを表す。
    std::array<uint32_t, 8> waterOpticalDryTiles{};
};
/// @note HLSL 側 (Common/Constants.hlsli の PostProcConstants) は複数コピーある。サイズがずれたら全コピーを直す。
static_assert(sizeof(PostProcCB) == 544, "PostProcCB must match PostProcConstants in Constants.hlsli (544 bytes)");

/// @note 画面サイズ由来のフィールドだけを埋めた PostProcCB を返す。
/// @note b5 は全ポストプロセスで共有され、各パスが構造体ごと上書きする。texelSize/screenSize を
/// @note 入れ忘れたパスは前パス (あるいは前フレーム) の残りを読んで静かに壊れるので、
/// @note b5 を使うパスは必ずここを起点にしてから固有フィールドを足すこと。
inline PostProcCB MakeScreenPostProcCB(uint32_t width, uint32_t height)
{
    const float w = static_cast<float>(width  != 0u ? width  : 1u);
    const float h = static_cast<float>(height != 0u ? height : 1u);
    PostProcCB data{};
    data.texelSize[0]  = 1.0f / w;
    data.texelSize[1]  = 1.0f / h;
    data.screenSize[0] = w;
    data.screenSize[1] = h;
    return data;
}

}
