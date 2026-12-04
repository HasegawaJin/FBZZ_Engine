/// @file    RenderSettings.hpp
/// @brief   Rendering and post-process settings.
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>
#include <Graphics/Renderer/View/RenderMode.hpp>
#include <Graphics/Renderer/View/HybridQualitySettings.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <cmath>

namespace fbzz::renderer {

enum class RenderingPipeline : uint8_t {
    Forward      = 0,
    Deferred     = 1,
    /// @note クラスタライトカリングを併用する経路。不透明の描き方は上の 2 つと同じで、
    /// @note 「点光源 / スポットをどう供給するか」だけが変わる。
    ForwardPlus  = 2,
    DeferredPlus = 3,
};

/// @note Experimental geometry paths retain the existing draw path on unsupported devices or inputs.
/// @see Docs/design/gpu-driven-geometry.md
enum class GeometryDrawMode : uint8_t {
    CPU = 0,
    GPU_INDIRECT = 1,
    MESH_SHADER = 2,
    GPU_INSTANCE_INDIRECT = 3,
};

/// @note 比較用のビュー設定。対応するラスタ描画でのみ使用する。
enum class RasterGeometryMode : uint8_t {
    TRIANGLE_LIST,
    TRIANGLE_STRIP,
    INDEXED_FIBER_LIST,
};

/// @note クラスタライトカリング (Forward+ / Deferred+) の設定。
struct ClusteredSettings {
    /// @note pipeline が *Plus のときの実行可否。false ならクラスタ経路を止めて従来動作へ戻す。
    bool  enabled      = true;
    /// @note クラスタ Z 分割の最遠距離 [m]。これより遠いライトは最終スライスへ丸める。
    /// @note camera.far をそのまま使わないのは、far が 10000 のようなシーンでは指数分割の
    /// @note       手前側が潰れ、カメラ近傍のクラスタがほとんど機能しなくなるため。
    float maxDistance  = 200.0f;
    /// @note 1 クラスタあたりのライト数をヒートマップ表示する (緑=空き, 赤=上限, 青成分=あふれ)。
    bool  debugHeatmap = false;
    /// @note カリングを無効化し、全ライトを線形評価する。
    /// @note 評価側のバグとカリング側のバグを切り分ける A/B スイッチ。true でレガシー経路と
    /// @note       絵が一致すれば評価側は正しいと確定できる。
    bool  forceAllLights = false;
    bool manyLights = false;
    int manyLightSamples = 8;
};

struct RenderSelectionID {
    uint32_t index = 0xFFFFFFFFu;
    uint32_t generation = 0;
};

/// @note オブジェクトマスクへの申告 1 件。selectedObjects (エディタ選択) とは別系統で、
/// @note スクリプトが「この GameObject をマスクへ描け」と毎フレーム申告する。
/// @note RGB/A の意味は «エンジンが決めた意味» を持たず、読む側 (カスタムパスの
/// @note       シェーダー) と対で決まる (輪郭=縁の色/太さ、グロー=光る色/強さ、シルエット=
/// @note       透視色/濃さ等)。同じフレームに複数の意味が並びうるため要求ごとに値を持つ。
/// @note frame は Time::frameCount。対象破棄・Play 停止・スクリプト無効化のいずれでも
/// @note       消し忘れが起こりうる上、EntityID の index は世代を跨いで再利用されるため、
/// @note       申告フレームだけ有効とみなして生存を判定する (IsObjectMaskRequestLive)。
struct RenderObjectMaskRequest {
    RenderSelectionID id;
    /// @note マスクの RGB (輪郭=縁の色 / グロー=光らせる色 / シルエット=透視する色 / DoF=任意)。
    float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    /// @note マスクの A へ入る 0〜1 のスカラー (輪郭=太さ / グロー=強さ / シルエット=濃さ / DoF=ボカすな重み)。
    float value = 1.0f;
    /// @note 子の MeshRenderer / SkinnedMeshRenderer も同じ値で描くか。マテリアル単位で
    /// @note メッシュを分けたモデルは、これが無いとルートだけが描かれて形にならない。
    bool includeChildren = true;
    /// @note 手前に何かある画素を捨てるか。
    /// @note 輪郭は «見えているもの» の縁でないと透視になるが、壁越しのシルエット表示は
    /// @note       «見えていない» ことそのものが目的で判定の向きが逆になる。ここ 1 つで両方書ける。
    bool visibleOnly = true;
    /// @note Time::frameCount。描画側はこのフレームに申告されたものだけを描く。
    uint64_t frame = 0;
};

/// @note 今フレームの申告として扱ってよいか。
/// @note frame + 1 >= frameCount という不等式にしないのは、Time::frameCount がシーンの
/// @note       リセットで 0 へ戻りうる (Time::Reset) ため。不等式だとリセット前の古い要求が
/// @note       すべて «未来» として生き残り、EntityID の index 再利用と噛み合って誤爆する。
/// @note 1 フレーム前まで許すのは、スクリプト更新より前に描かれるビュー (Editor が
/// @note       1 フレームに 2 面描く構成) で片方だけ輪郭が消えるのを防ぐため。
[[nodiscard]] inline bool IsObjectMaskRequestLive(const RenderObjectMaskRequest& request,
                                               uint64_t frameCount)
{
    return request.frame == frameCount || request.frame + 1 == frameCount;
}

struct BloomSettings {
    bool enabled = true;
    float intensity = 0.8f;
    float threshold = 0.7f;
    float softKnee = 0.35f;
};

struct AmbientOcclusionSettings {
    bool enabled = true;
    float intensity = 1.0f;
};

struct FogSettings {
    bool enabled = false;
    float density = 0.06f;
    float farDistance = 10.0f;
    float color[3] = { 0.01f, 0.01f, 0.04f };
    /// @note フォグ色の出どころ。0=Exponential(固定 color), 1=Atmosphere(大気散乱)。
    int   source = 0;
};

struct ColorGradingSettings {
    bool enabled = true;
    float contrast = 0.0f;
    float saturation = 1.0f;
    float hueShift = 0.0f;
    float temperature = 0.0f;
    float tint = 0.0f;
};

struct VignetteSettings {
    bool enabled = false;
    float intensity = 0.25f;
    float smoothness = 0.45f;
    float roundness = 1.0f;
    float color[3] = { 0.0f, 0.0f, 0.0f };
};

struct FilmGrainSettings {
    bool enabled = false;
    float intensity = 0.03f;
    float response = 0.8f;
};

/// @note SharpenSettings — 画面全体の輪郭を軽く強調するポストプロセス設定。
/// @note モデルやテクスチャ側を変えず、最終出力だけで画の解像感を調整できるようにする。
struct SharpenSettings {
    bool enabled = false;
    float strength = 0.35f;
    float radius = 1.0f;
};

/// @note DepthOfFieldSettings — 深度バッファを使った簡易被写界深度。
/// @note 速度バッファを必要としない Composite 内の軽量実装に留め、既存 RenderGraph を複雑にしない。
struct DepthOfFieldSettings {
    bool enabled = false;
    float focusDistance = 8.0f;
    float focusRange = 4.0f;
    float blurRadius = 3.0f;
};

struct LensSettings {
    bool chromaticAberrationEnabled = false;
    bool distortionEnabled = false;
    float chromaticAberration = 0.005f;
    float distortion = 0.0f;
    /// @note 放射ブラー。画面中心から外へ引き伸ばす量 [0,1]。
    /// @note «その瞬間だけ» の演出のためボリューム側に既定値を持たせない。常時掛かっていると
    /// @note       画面端が常にぼける。供給源は VFXScreenEffect の加算だけ。
    float radialBlur = 0.0f;

    /// @note 衝撃波リング。輪の上だけ色を読む座標を半径方向へずらす。amplitude=0 で無効。
    /// @note RenderSystem は加算せず «一番強い 1 枚» を採る。中心と半径を足し合わせると、
    /// @note       2 つの爆発が «画面のどこにも無い中心を持つ 1 つの輪» に化ける。
    float shockRingAmplitude = 0.0f;
    float shockRingRadius = 0.0f;
    float shockRingWidth = 0.12f;
    float shockRingCenter[2] = { 0.5f, 0.5f };
};

/// @note StylizedPostProcessSettings — セピア、反転、ポスタライズ、ピクセル化を
/// @note Composite パス内で順番に適用する演出寄りの色・解像度変換設定。
struct StylizedPostProcessSettings {
    bool sepiaEnabled = false;
    bool invertEnabled = false;
    bool posterizeEnabled = false;
    bool pixelateEnabled = false;
    float sepiaIntensity = 0.75f;
    float invertIntensity = 1.0f;
    float posterizeLevels = 6.0f;
    float pixelSize = 4.0f;
};

/// @note ImageQualitySettings — 写実寄りの最終画質補正をまとめた設定。
/// @note セピアや反転のような演出効果とは分け、通常のゲーム画面を自然に見やすくする調整を扱う。
struct ImageQualitySettings {
    bool clarityEnabled = true;
    bool shadowHighlightEnabled = true;
    bool colorFilterEnabled = false;
    float clarityStrength = 0.12f;
    float clarityRadius = 2.0f;
    float shadowLift = 0.08f;
    float highlightCompression = 0.08f;
    float colorFilter[3] = { 1.0f, 1.0f, 1.0f };
    float colorFilterIntensity = 0.0f;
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
    std::string name = "Custom";
    bool enabled = false;
    std::string shaderPath = "assets/shaders/PostProcess/Custom/CustomPostProcess.hlsl";

    /// @note .mat を指すと、シェーダー・テクスチャ・名前付きパラメーター (b2) がそこから来る。
    /// @note materialPath が解決できたときは shaderPath より優先する。
    /// @note 数値 4〜8 個で足りる効果に .mat を要求するのは重く、逆に名前付きの値が
    /// @note       要る段階で parameters[8] に押し込むのは書いた本人にしか読めない。
    /// @note       小さいものは shaderPath、育ったものは .mat へ移す。
    std::string materialPath;

    float intensity = 1.0f;
    float blend = 1.0f;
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

    CustomPassStage stage = CustomPassStage::PostProcess;

    /// @note 出力の載せ方。HDR の段 (SceneHDR / AfterOpaque) のときだけ効く。PostProcess 段では
    /// @note 無視される (ping-pong する RT の直列チェーンで、各パスが «次の 1 枚» を丸ごと書く
    /// @note 契約のため、途中に加算を挟むと未書き込みの RT へ足すことになり未定義になる)。
    /// @note .mat を指している場合は、そちらの blend_mode が優先される。
    /// @note   OPAQUE_BLEND — 画面を作り直す。入力の色が t5 に来て、返した色で置き換わる
    /// @note   それ以外     — 寄与だけを描き足す。描き先を読みながら書けないので t5 は来ない
    BlendMode blendMode = BlendMode::OPAQUE_BLEND;
};

struct PostProcessSettings {
    bool fxaaEnabled = true;
    float exposure = 1.0f;
    BloomSettings bloom;
    AmbientOcclusionSettings ambientOcclusion;
    FogSettings fog;
    ColorGradingSettings colorGrading;
    VignetteSettings vignette;
    FilmGrainSettings filmGrain;
    SharpenSettings sharpen;
    DepthOfFieldSettings depthOfField;
    LensSettings lens;
    StylizedPostProcessSettings stylized;
    ImageQualitySettings imageQuality;
    std::vector<CustomPostProcessSettings> customEffects;

    /// @note 画面フェード — 全ポストプロセス完了後の最終 lerp として適用する。
    /// @note alpha 0=透明(通常), 1=完全にフェード色で塗りつぶし。
    float screenFadeAlpha        = 0.0f;
    float screenFadeColor[3]     = { 0.0f, 0.0f, 0.0f };  ///< RGB (デフォルト黒)
};

enum class ViewMode : uint8_t {
    Lit             = 0,
    Unlit           = 1,
    WireframeLit    = 2,
    WireframeUnlit  = 3,
    RayHitDistance = 4,
    RayGeometricNormal = 5,
    RayInstanceId = 6,
};

/// @note NavMesh オーバーレイの描き方。showNavMesh が true のときだけ効く。
/// @note 1 枚に全部載せると cellSize が小さいシーンでポリゴン境界の線だけで画面が埋まる。
/// @note Recast Demo と同じく、何を確かめたいかで描くものを切り替える。
enum class NavMeshDrawMode : uint8_t {
    /// @note 歩行可能面を不透明寄りに塗り、外周のエッジだけを強調する。形と穴を読む既定値。
    Solid       = 0,
    /// @note 同じ塗りを薄くして地形を透かす。NavMesh と地面のズレを見るとき。
    Transparent = 1,
    /// @note areaType ごとに色を変える。NavMesh Modifier の塗り分けが効いているかを見るとき。
    Areas       = 2,
    /// @note 隣接ポリゴン間の Portal を描く。経路が繋がらない原因が接続かを見るとき。
    Portals     = 3,
    /// @note ベイクのセル判定 (歩行可 / 急斜面 / 段差 / 障害物 / 半径不足) をそのまま描く。
    /// @note 「なぜここに面が張られないか」を追うとき。ベイク時の格子が残っている場合のみ。
    Voxels      = 4,
};

/// @note ShadowSettings — シャドウマップ品質の一元管理。
/// @note 解像度と PCF 半径は精細度と GPU コストのトレードオフなのでシーン単位で調整できる。
/// @note カスケードシャドウの最大分割数。定数バッファが固定長なので上限を切る。
/// @note 4 は 2x2 のアトラス配置と対応し、HLSL 側のループ展開も現実的な長さに収まる。
inline constexpr int kMaxShadowCascades = 4;

struct ShadowSettings {
    /// @note シャドウマップ「アトラス全体」の解像度 (512/1024/2048/4096/8192)。
    /// @note 8192² は深度だけで 268MB / 67M テクセルあり、クリアと塗りだけで数十 ms に達する。
    /// @note cascadeCount >= 2 のときは 2x2 タイルへ分割され、1 カスケードは mapResolution / 2。
    /// @note メモリと塗り量はカスケードを増やしても変わらず、近距離の密度だけが上がる。
    uint32_t mapResolution = 2048u;
    /// @note カスケード分割数 (1 = 従来の単一シャドウマップ, 2〜4 = CSM)。
    /// @note 単一マップでは「近くを細かく」と「遠くまで届かせる」を同じ密度で両立できない。
    int      cascadeCount = 4;
    /// @note 分割位置の対数/等分ブレンド係数 [0,1]。1 に近いほど手前が細かくなる。
    /// @note 等分割は手前が粗すぎ、対数分割は遠方が粗すぎるため、両者の線形補間
    /// @note       (practical split scheme) を使い、シーンに合わせて係数で寄せる。
    float    cascadeSplitLambda = 0.75f;
    /// @note カスケード境界のクロスフェード幅 [0,1] (カスケード端からの割合)。0 で境界が硬くなる。
    /// @note カスケードが切り替わるとテクセル密度が跳び、境界に不連続な線が地面を横切って
    /// @note       見える。隣接カスケードを重ねて混ぜると、その線が消える。
    float    cascadeBlend = 0.1f;
    /// @note 影ボリュームをカメラ前方の何 m まで合わせるか [m] = 影の最大到達距離。
    /// @note LightComponent::shadowDistance > 0 の手動指定があるときはそちらが優先される。
    /// @note シーン全体へ合わせると広いレベルほどテクセルが粗くなる。
    float    autoFitDistance = 120.0f;
    int      pcfRadius     = 2;     ///< PCF カーネル半径: 0=ハード, 1=3x3, 2=5x5, 3=7x7
    /// @note カスケード可視化 (デバッグ)。1 = 影の色をカスケード番号で塗り分ける。
    /// @note 分割位置と境界ブレンドは数値だけでは詰められない。どこで切り替わっているかを
    /// @note       直接見せるのが、cascadeSplitLambda を調整する唯一の実用的な方法。
    bool     debugVisualizeCascades = false;
    /// @note PCSS (Percentage Closer Soft Shadows) — 距離に応じてペナンブラが変化するソフトシャドウ。
    bool     pcssEnabled     = false;
    float    pcssLightRadius = 3.0f; ///< 仮想ライト半径 (world space): 大きいほどソフト

    /// @name Spot / Point シャドウ
    /// @{
    /// @note Directional の CSM とは独立したアトラス。4x4 = 16 タイルへ分割する。
    /// @note CSM は「カメラからの距離帯」で決まるが、こちらは range と円錐角で決まる。
    /// @note 既定 2048² なら 1 タイル 512² で、range 10m の Spot がおよそ 2cm/テクセル。
    uint32_t punctualMapResolution = 2048u;
    int      punctualPcfRadius     = 1;   ///< 0=ハード, 1=3x3, 2=5x5
    /// @note 影を落とす「全方位ライト」(Point / Sphere / Tube) の上限。
    /// @note 1 個でキューブ 6 面 = 6 タイルを消費する。既定 2 個で 12 タイル、
    /// @note 残り 4 タイルが Spot / Area (1 個 1 タイル) へ回る。
    /// @note 割り当てはカメラから近い順なので、近くに全方位ライトを置くと 6 枚まとめて
    /// @note   持っていかれ、遠くの Spot が枠から落ちる。蛍光灯を何十本も並べた部屋で
    /// @note   「主照明の影だけ消える」のがこれ。器具側の castShadows を絞って調整する。
    int      maxShadowedPointLights = 2;
    /// @note カメラからこの距離を超えるライトは影を落とさない [m]。
    /// @note アトラスのタイルは 16 枚しかないので、遠くて画面に数ピクセルしか映らない
    /// @note       ライトへ 1 枚割り当てるより、手前のライトへ回す方が常に得。
    float    punctualShadowDistance = 60.0f;
    /// @}
};

/// @note IBLSettings — Image-Based Lighting による環境光。PBR の ambient を物理的に正確に置き換える。
/// @note 定数 ambient では金属素材がくすんで見えるが、事前畳み込みキューブマップで
/// @note       環境光を再現することで金属の映り込みが正しく現れる。
struct IBLSettings {
    bool        enabled       = false;  ///< テクスチャ未ロード時は無効
    float       intensity     = 1.0f;
    float       diffuseScale  = 1.0f;
    float       specularScale = 1.0f;
    int         maxMipLevel   = 6;      ///< prefilter キューブマップの最大 mip
    std::string irradiancePath;         ///< Diffuse irradiance cubemap (.dds)
    std::string prefilterPath;          ///< Specular prefiltered cubemap (.dds)
};

/// @note SSRSettings — スクリーンスペース反射。金属・濡れた床・水面の映り込みをリアルタイムに表現。
/// @note キューブマップでは静的シーンしか反射できないが、SSR は動的オブジェクトも映せる。
struct SSRSettings {
    bool  enabled     = false;
    float maxDistance = 50.0f;  ///< 最大レイ距離
    float thickness   = 0.15f;  ///< 深度交差判定の厚み
    int   steps       = 32;
    float intensity   = 0.8f;
};

/// @note VolumetricLightSettings — レイマーチによる体積光（ゴッドレイ・霧中の光柱）。
struct VolumetricLightSettings {
    bool  enabled    = false;
    int   steps      = 32;
    float scattering = 0.3f;   ///< Henyey-Greenstein 散乱係数 g
    float intensity  = 0.8f;
    float maxDist    = 30.0f;
    /// @note この距離まではレイを積分しない。カメラ直前に薄い靄が張り付くのを避ける。
    float minDist    = 0.0f;
    /// @note 大気自身の消散係数。0 で減衰なし (光芒が距離に比例して増え続ける従来挙動)。
    /// @note 上げると遠くの光芒ほど手前の大気に吸われ、奥行きが出る。
    float density    = 0.0f;
    /// @note 高度による密度減衰 [1/m]。0 で無効。地表付近ほど濃い霧になり、光芒が床から立ち上がる。
    float heightFalloff = 0.0f;
    float heightStart   = 0.0f; ///< 減衰の基準高度 [world Y]
    /// @note maxDist 手前でフェードする幅 (割合 [0,1])。0 だと最遠部で光芒が硬く切れる。
    float edgeFade   = 0.2f;
    float tint[3]    = { 1.0f, 1.0f, 1.0f }; ///< 光芒に掛ける色
};

/// @note FroxelFogSettings — 視錐台を 3D グリッドへ切って霧を焼く方式の体積フォグ。
/// @note VolumetricLightSettings は画面空間レイマーチで解像度に比例して重く、Directional 1 本
/// @note しか扱えない。こちらは粗いグリッドへ一度焼くだけで、点光源やスポットも霧に映る。
/// @note 両方有効にもできるが二重に霧が乗るので、普通はどちらか一方を使う。
struct FroxelFogSettings {
    bool enabled = false;
    /// @note グリッド寸法。XY は画面を切るタイル数、Z は奥行きのスライス数。
    /// @note 既定 160x90x64 は 16:9 に合わせた粗さで、1 タイルが 1080p の 12x12 画素ぶん。
    /// @note       霧は低周波なのでこれで足り、RGBA16F 2 枚で約 14MB に収まる。
    uint32_t gridX = 160;
    uint32_t gridY = 90;
    uint32_t gridZ = 64;
    /// @note グリッドが覆う奥行き [m]。これより奥は最終スライスの値がそのまま伸びる。
    float nearDistance = 0.1f;
    float farDistance  = 64.0f;
    /// @note 一様な消散係数 [1/m]。0.02 で 50m 先の背景が e^-1 まで霞む。
    float density = 0.02f;
    /// @note 散乱アルベド。霧そのものの色。
    float albedo[3] = { 1.0f, 1.0f, 1.0f };
    /// @note 自己発光。夜間のもやを完全な黒に落とさないための下駄。
    float emissive[3] = { 0.0f, 0.0f, 0.0f };
    /// @note Henyey-Greenstein の g。正で前方散乱 (逆光で霧が光る)。
    float anisotropy = 0.4f;
    /// @note 高度による密度減衰 [1/m]。0 で無効。地表付近ほど濃い霧になる。
    float heightFalloff = 0.0f;
    float heightStart   = 0.0f;
    /// @note 環境光が霧へ寄与する倍率。
    float ambient = 1.0f;
    /// @note 直接光が霧へ散乱する倍率。1 が基準。
    float lightScattering = 2.0f;
};

/// @note AutoExposureSettings — 画面の明るさから露出を自動で決める (眼の順応)。
/// @note 単純平均だと空や光源のごく一部の超高輝度が支配する。対数輝度のヒストグラムを作り、
/// @note 上下のパーセンタイルを捨てて「見ている物」の明るさに合わせる。
struct AutoExposureSettings {
    bool  enabled = false;
    /// @note ヒストグラムが覆う対数輝度の範囲 [EV]。この外の画素は端のビンへ丸める。
    float minEV = -6.0f;
    float maxEV = 14.0f;
    /// @note 露出計算から外す明るさの割合。lowPercent 未満と highPercent 超のビンを捨てる。
    /// @note 暗部の黒つぶれと光源のハイライトはどちらも「見ている物」ではない。
    float lowPercent  = 0.45f;
    float highPercent = 0.95f;
    /// @note 順応速度 [1/秒]。明るい方へ / 暗い方へで別々に持つ。
    /// @note 実際の眼も明順応は速く暗順応は遅いため非対称。同じ速度にすると、
    /// @note       暗い場所へ入った瞬間に画面が白飛びして見え、体感と合わない。
    float speedUp   = 3.0f;
    float speedDown = 1.0f;
    /// @note 求まった露出への手動オフセット [EV]。絵作りの最終調整。
    float compensation = 0.0f;
    /// @note 露出の下限 / 上限 [EV]。真っ暗な画面で露出が無限に上がるのを防ぐ。
    float minExposureEV = -8.0f;
    float maxExposureEV =  8.0f;
};

/// @note TAASettings — テンポラルアンチエイリアシング。FXAA より大幅に高品質でサブピクセルを安定させる。
/// @note 前フレームの情報を蓄積してジャギーを消す。静止シーンはほぼ完璧になる。
struct TAASettings {
    bool  enabled  = false;
    float feedback = 0.9f;  ///< 前フレームブレンド比 (0=無効, 0.9=標準, 1=完全履歴)
};

/// @note MotionBlurSettings — カメラモーションブラー。映像的な動きの残像表現。
struct MotionBlurSettings {
    bool  enabled  = false;
    float strength = 0.5f;
    int   samples  = 8;
};

/// @note GTAOSettings — Ground Truth AO (Horizon-Based AO)。SSAO より高品質で接触部の影が自然になる。
struct GTAOSettings {
    bool  enabled       = false;
    float intensity     = 1.0f;
    float radius        = 1.5f;  ///< サンプリング半径 (world space)
    int   slices        = 3;
    int   stepsPerSlice = 4;
};

/// @note ContactShadowSettings — スクリーンスペースコンタクトシャドウ。
/// @note シャドウマップが捉えられない小物直下の接触影を高精度に表現する。
struct ContactShadowSettings {
    bool  enabled   = false;
    float strength  = 0.5f;
    float rayLength = 1.5f;
    int   steps     = 8;
    float thickness = 0.2f;
};

/// @note LensFlareSettings — スクリーンスペースレンズフレア。強いライトソースによる光学現象の表現。
struct LensFlareSettings {
    bool  enabled    = false;
    float intensity  = 0.5f;
    int   ghostCount = 4;
    float haloWidth  = 0.4f;
    float distortion = 1.0f;
};

/// @note LUTColorGradingSettings — Renderer互換の32^3 LUTをCPU生成するカラーグレーディング設定。
/// @note 外部DDSの色空間・RGB軸順・解像度差を排除し、全プロジェクトで同じルックを再現する。
struct LUTColorGradingSettings {
    bool        enabled     = false;
    float       blend       = 1.0f;   ///< LUT とオリジナルのブレンド比
    float       contrast    = 0.0f;
    float       saturation  = 1.0f;
    float       hueShift    = 0.0f;
    float       temperature = 0.0f;
    float       tint        = 0.0f;
};

/// @note VolumeSettings — PostProcessVolume が上書きできる「シーンのルック」設定の全体。
/// @note ポストプロセスも高度グラフィクスも「この場所ではどう見えるか」を決める設定なので、
/// @note ブレンドできる単位を 1 つの型へ集約する (Unity の Volume と同じ考え方)。
/// @note RenderSettings をそのまま使わないのは、pipeline / shadow / デバッグ表示が
/// @note 「プロジェクトの構成」で、場所ごとに切り替えるものではないため。
/// @note IBL も含めない ─ EnvironmentLightComponent が既に唯一の所有者になっている。
struct VolumeSettings {
    PostProcessSettings     post;
    SSRSettings             ssr;
    GTAOSettings            gtao;
    ContactShadowSettings   contactShadow;
    TAASettings             taa;
    MotionBlurSettings      motionBlur;
    VolumetricLightSettings volumetricLight;
    /// @note グリッド寸法は Volume でブレンドしない。ApplyVolumeSettings が
    /// @note       RenderSettings 側の寸法を残す (解像度が変わるとボリュームの再確保が走る)。
    FroxelFogSettings       froxelFog;
    AutoExposureSettings    autoExposure;
    LensFlareSettings       lensFlare;
    LUTColorGradingSettings lutColorGrading;

    /// @note 既定は「全効果 OFF」。ルックの供給源は VolumeOverride のリストで、
    /// @note 「リストに入っている効果だけが効く」のが唯一の規則。
    /// @note 個々の XxxSettings の既定値は他の経路 (旧シーン・単体テスト) が期待しているので触らない。
    VolumeSettings()
    {
        post.fxaaEnabled                       = false;
        post.bloom.enabled                     = false;
        post.ambientOcclusion.enabled          = false;
        post.colorGrading.enabled              = false;
        post.imageQuality.clarityEnabled       = false;
        post.imageQuality.shadowHighlightEnabled = false;
        post.imageQuality.colorFilterEnabled   = false;
        // 残りのセクション (fog / vignette / filmGrain / sharpen / dof / lens /
        // stylized / ssr / gtao / …) は構造体側の既定が既に false。
    }

    /// @note 排他的な論理スロット (AA: FXAA/TAA, AO: SSAO/GTAO) を正規化する。
    /// @note 両方をリストへ入れることは操作として可能なので、履歴バッファを必要としない
    /// @note 既存パス (FXAA / SSAO) を優先する。
    void NormalizeExclusiveSlots()
    {
        if (taa.enabled && post.fxaaEnabled) {
            taa.enabled  = false;
        }
        if (gtao.enabled && post.ambientOcclusion.enabled) {
            gtao.enabled = false;
        }
    }
};

/// @note RenderGraph::SchedulePolicy の設定側の写し。
/// @note RenderSettings は RenderGraph.hpp を include していない (設定は依存解決器を知らなくて
/// @note       よい) ため列挙を写す。値の対応は RenderPipeline が付ける。
enum class RenderGraphSchedulePolicy : uint8_t {
    RegistrationOrder = 0,  ///< 既定。依存が同じなら登録順が最小のものから出す
    MinimizeLifetimes = 1,  ///< 同時に生きる中間 RT を減らす。申告漏れがあると壊れる
};

/// @note RenderGraph に載せる 1 パスへの上書き。エディターから編集し、プロジェクトへ保存する。
/// @note このグラフの唯一の思想は «順序は申告された依存が決める» で、実行順そのものを
/// @note       直接書けるようにするとそれが壊れる。動かしたいときは extraReads で «何を待つか»
/// @note       を足す。結果として実行順は動くが、理由がグラフに残る。
struct RenderPassOverride {
    std::string name;                     ///< RenderGraph 上のパス名
    bool enabled = true;                  ///< false でこのフレームに載せない
    bool allowCulling = true;             ///< false で «出力へ届かなくても残す»
    std::vector<std::string> extraReads;  ///< 追加で待たせるリソース名

    /// @brief 保存済みの旧名も含めて、パスがこの上書きの対象か調べる。
    /// @param[in] passName 現在の RenderGraph 上のパス名。
    /// @return この上書きが対象のパスに適用される場合は true。
    [[nodiscard]] bool MatchesPass(std::string_view passName) const
    {
        return name == passName
            || (passName == "DeferredForwardOpaque" && name == "DeferredSkinnedForward");
    }

    /// @note 既定と同じなら保存もしない。無害な行がプロジェクトに溜まるのを避ける。
    [[nodiscard]] bool IsDefault() const
    {
        return enabled && allowCulling && extraReads.empty();
    }
};

struct RenderSettings {
    static constexpr uint32_t SEQUENCE_MOVIE_VIEW = 64; ///< 動画出力専用の描画資源を識別するビュー番号。
    uint32_t sequenceMovieSamplesPerDispatch = 0; ///< 動画ビューの 1 ディスパッチあたりのサンプル数。0 は通常描画。
    bool projectRayQueryInputs = false; ///< Raster ビューでプロジェクトの照会パス用に材質と変形を抽出するフレームごとの要求。
    RenderingPipeline pipeline  = RenderingPipeline::Forward;
    ViewMode          viewMode  = ViewMode::Lit;
    bool shadowEnabled = true;
    ShadowSettings shadow;
    /// @note 同じメッシュ・同じマテリアルの連続する描画を 1 回の Instanced Draw へ束ねる。
    /// @note 切れるようにしておくのは、束ねても絵が変わらないことと、減ったドロー数が
    /// @note       本当に束ねによるものだということを同じシーンで確かめられるようにするため。
    /// @see Docs/design/gpu-instancing.md
    bool gpuInstancing = true;
    /// @note View-local comparison switch; preserve balanced water topology and custom shader fallback.
    GeometryDrawMode geometryDrawMode = GeometryDrawMode::CPU;
    RasterGeometryMode rasterGeometryMode = RasterGeometryMode::TRIANGLE_LIST;
    /// @note Diagnostic comparison for the bulk placement renderer; authoring components do not expose backend choices.
    bool bulkInstanceGpuCulling = true;
    /// @note 画面空間 Compute (今は AO) を非同期コンピュートキューへ出し、描画と重ねる。
    /// @note 既定 false。絵が 1 ピクセルも変わらないことと、速くなることを測ってから入れる。
    /// @note 機械がコンピュートキューを持たない場合は true でも描画キューのまま動く (絵は同じ)。
    /// @see Docs/design/async-compute.md
    bool asyncCompute = false;
    /// @name 診断表示 (StripDebugVisualization が落とす)
    /// @{
    bool showColliders        = false;
    bool showWheelColliders   = false; ///< Scene View で車輪だけを表示する。Colliders がオンの場合も車輪を描く。
    bool showTerrainCollision = false;
    bool showDecalBounds      = false;
    bool showNavMesh          = true;
    bool showNavSensors       = false;
    NavMeshDrawMode navMeshDrawMode = NavMeshDrawMode::Solid;
    /// @note NavMesh オーバーレイを描くカメラ距離 [m]。0 以下で無制限。
    /// @note 既定で切るのは、遠景の細かいポリゴンが画面を線で埋めて手前の穴が読めなくなるため。
    float navMeshDrawDistance = 120.0f;
    bool showSkeleton         = false;
    /// @note true なら選択中 (selectedObjects) のスケルトンだけ描く。モードなので Strip しない。
    bool skeletonSelectedOnly = true;
    bool showGrid             = false;
    bool showLightRange       = false;
    /// @note エミッターの発生形状と初速。
    bool showVFXGizmos        = false;
    /// @note FlowField の範囲・減衰・流れの向き。
    bool showFlowFields       = false;
    /// @note 格子点で評価した実効流速の矢印。
    bool showFlowSamples      = false;
    /// @note VolumeComponent のトリガー形状と効果。
    bool showPhysicsVolumes   = false;
    /// @note 全 WaterComponent の水流・渦・浮力の届く深さ。選択に依らず出す。
    bool showWaterFlow        = false;
    /// @note 物理拘束。Play 中は World の実体、編集中は JointComponent の値から描く。
    bool showConstraints      = false;
    /// @note ラグドールの剛体・可動域・接触点。
    bool showRagdoll          = false;
    /// @note スクリプトの OnDrawGizmos / OnDrawGizmosSelected と debug.Draw* の要求。
    /// @note 既定 false。配布ビルドと Game View で出さないため、エディターが Scene View でだけ立てる。
    bool showScriptGizmos     = false;
    /// @note 選択中 RigidBody の速度 (1 秒後の到達点) と重心。
    bool showRigidBodies      = false;
    /// @note IKSolver のチェーン・ターゲット・ポール。
    bool showIK               = false;
    /// @note SpringBone のチェーンとコライダー。
    bool showSpringBones      = false;
    /// @note SocketAttachment / TransformConstraint の追従先への線。
    bool showAttachments      = false;
    /// @note 選択中の VFXLine / VFXBeam / Trail / MeshTrail / LineRenderer の経路。
    bool showVFXPaths         = false;
    bool showTerrainBounds    = false;
    /// @note LODGroup の判定球 (size × 最大スケール)。色は現在の LOD 段。
    bool showLODBounds        = false;
    /// @}
    /// @note UI 要素の矩形・アンカー・ピボットを Canvas 上へ重ねる。
    bool showUIRects          = false;
    bool showSelectionOutline = true;
    /// @note 各パスの RT サムネイルと CPU タイミングを ImGui で出す。
    /// @pre RenderSystem を ImGuiNewFrame〜Render の間で呼ぶこと。
    bool passViewerEnabled = false;
    /// @note RenderGraph の実行順の決め方。既定は登録順どおり。
    /// @note MinimizeLifetimes は同時に生きる中間 RT を減らす代わりに実行順が
    /// @note       登録順から離れる。申告漏れのあるパス (読むと言っていないものを束縛する
    /// @note       パス) はそこで即座に壊れるので、«申告が本当に揃っているか» を試す
    /// @note       診断モードとしても使える。既定を変えないのはそのため。
    RenderGraphSchedulePolicy schedulePolicy = RenderGraphSchedulePolicy::RegistrationOrder;
    /// @note RenderGraph のパス単位の上書き。既定は空 (＝素のパイプライン)。
    /// @note StripDebugVisualization では消さない。診断表示ではなく «この構成で描く»
    /// @note       という指定なので、Game View でも同じ絵が出なければ確かめる意味が無い。
    std::vector<RenderPassOverride> passOverrides;
    /// @note 全Particleのフレーム予算。0以下は無制限。RenderPassがエミッター順に残量を配分する。
    int particleBudget = 20000;
    bool particleBudgetEnabled = true;
    /// @note true のとき、パーティクル描画の上へ「重なり枚数」のヒートマップを上書きする診断表示。
    /// @note パーティクルの実コストは粒子数ではなく fill rate で決まるが、重なりは通常の
    /// @note       絵からは読めない。VFX Editor のプレビューから切り替えて使う。
    bool particleOverdrawView = false;
    /// @note trueならヒートマップ未描画領域に通常のMesh/SkinnedMesh表示を残す。
    bool particleOverdrawIncludeModels = false;
    /// @note true のとき、重なり枚数を GPU から CPU へ読み戻して統計を取る (ParticleOverdrawStats)。
    /// @note ヒートマップは見れば判るが、AI は数値でないと閾値を持てない。
    /// @note 読み戻しは GPU 同期でフレームを止めるので既定は false。
    bool particleOverdrawReadback = false;

    bool IsWireframe() const { return viewMode == ViewMode::WireframeLit || viewMode == ViewMode::WireframeUnlit; }
    bool IsUnlit()     const { return viewMode == ViewMode::Unlit        || viewMode == ViewMode::WireframeUnlit; }

    /// @brief 診断表示 (ワイヤーフレーム・コライダー・NavMesh・ギズモ・ヒートマップ等) をすべて切る。
    /// @note Game View へ渡す設定を作るときに使う。Scene View で点けた表示をゲーム画面へ漏らさない。
    /// @note showUIRects だけは残す。当たり判定を試すクリックは Game View で行うため。
    /// @warning 診断表示のフラグを足したら、ここ、CopyDebugVisualizationFrom と RenderSettingsTests にも足すこと。
    void StripDebugVisualization()
    {
        viewMode                      = ViewMode::Lit;
        showColliders                 = false;
        showWheelColliders             = false;
        showTerrainCollision          = false;
        showDecalBounds               = false;
        showNavMesh                   = false;
        showNavSensors                = false;
        showSkeleton                  = false;
        showGrid                      = false;
        showLightRange                = false;
        showVFXGizmos                 = false;
        showFlowFields                = false;
        showFlowSamples               = false;
        showPhysicsVolumes            = false;
        showWaterFlow                 = false;
        showConstraints               = false;
        showRagdoll                   = false;
        showScriptGizmos              = false;
        showRigidBodies               = false;
        showIK                        = false;
        showSpringBones               = false;
        showAttachments               = false;
        showVFXPaths                  = false;
        showTerrainBounds             = false;
        showLODBounds                 = false;
        passViewerEnabled             = false;
        particleOverdrawView          = false;
        particleOverdrawReadback      = false;
        shadow.debugVisualizeCascades = false;
        clustered.debugHeatmap        = false;
    }

    /// @note Scene View diagnostics remain live during Play without replacing the runtime pipeline, quality or Volume snapshot.
    void CopyDebugVisualizationFrom(const RenderSettings& source)
    {
        viewMode                     = source.viewMode;
        showColliders                = source.showColliders;
        showWheelColliders            = source.showWheelColliders;
        showTerrainCollision         = source.showTerrainCollision;
        showDecalBounds              = source.showDecalBounds;
        showNavMesh                  = source.showNavMesh;
        showNavSensors               = source.showNavSensors;
        navMeshDrawMode              = source.navMeshDrawMode;
        navMeshDrawDistance          = source.navMeshDrawDistance;
        showSkeleton                 = source.showSkeleton;
        skeletonSelectedOnly         = source.skeletonSelectedOnly;
        showGrid                     = source.showGrid;
        showLightRange               = source.showLightRange;
        showVFXGizmos                = source.showVFXGizmos;
        showFlowFields               = source.showFlowFields;
        showFlowSamples              = source.showFlowSamples;
        showPhysicsVolumes           = source.showPhysicsVolumes;
        showWaterFlow                = source.showWaterFlow;
        showConstraints              = source.showConstraints;
        showRagdoll                   = source.showRagdoll;
        showScriptGizmos             = source.showScriptGizmos;
        showRigidBodies              = source.showRigidBodies;
        showIK                       = source.showIK;
        showSpringBones              = source.showSpringBones;
        showAttachments              = source.showAttachments;
        showVFXPaths                 = source.showVFXPaths;
        showTerrainBounds            = source.showTerrainBounds;
        showLODBounds                = source.showLODBounds;
        showUIRects                  = source.showUIRects;
        showSelectionOutline         = source.showSelectionOutline;
        outlineWidth                 = source.outlineWidth;
        for (int i = 0; i < 4; ++i) {
            outlineColor[i] = source.outlineColor[i];
        }
        passViewerEnabled            = source.passViewerEnabled;
        particleOverdrawView         = source.particleOverdrawView;
        particleOverdrawIncludeModels = source.particleOverdrawIncludeModels;
        particleOverdrawReadback      = source.particleOverdrawReadback;
        shadow.debugVisualizeCascades = source.shadow.debugVisualizeCascades;
        clustered.debugHeatmap        = source.clustered.debugHeatmap;
        clustered.forceAllLights      = source.clustered.forceAllLights;
    }

    PostProcessSettings postProcess;

    /// @note ユーザー設定レイヤー (Option 画面の「明るさ」)。Composite が画面フェードの
    /// @note 直前に 1 度だけ掛ける。1.0 で無加工、0.5〜2.0 を想定。
    /// @note postProcess の中には置かない ─ ApplyVolumeSettings が丸ごと差し替えるので、
    /// @note PostProcessVolume へ入った瞬間にプレイヤーの設定が消える。
    /// @note exposure も兼用しない (あちらはプロファイルが自由に上書きしてよい絵作りの値)。
    float userBrightness = 1.0f;

    /// @note 描画スケール (Option 画面の「描画解像度」)。内部の描画解像度だけを倍率で変え、
    /// @note 出力先 (ウィンドウ / ビューポート RT) は元の寸法のまま保つ。
    /// @note GPU コストは面積比で効くので 0.7 でおよそ半分になる。1.0 で等倍。
    /// @note UI は全ポストプロセスの後に出力先へ直接描くので、この倍率の影響を受けない。
    /// @note 値が変わると中間 RT を作り直す。UI 側は離散値か「離した時だけ反映」にすること。
    float renderScale = 1.0f;

    /// @note 発光の強さ (Option 画面の「発光の強さ」)。bloom.intensity へ掛ける倍率。
    /// @note 直接動かさないのは userBrightness と同じ理由 (ApplyVolumeSettings が丸ごと差し替える)。
    float userBloomScale = 1.0f;

    /// @note 高度グラフィクス設定 — 追加コストが大きい機能はここでまとめて制御する。
    IBLSettings              ibl;
    SSRSettings              ssr;
    VolumetricLightSettings  volumetricLight;
    FroxelFogSettings        froxelFog;
    AutoExposureSettings     autoExposure;
    TAASettings              taa;
    MotionBlurSettings       motionBlur;
    GTAOSettings             gtao;
    ContactShadowSettings    contactShadow;
    LensFlareSettings        lensFlare;
    LUTColorGradingSettings  lutColorGrading;
    ClusteredSettings        clustered;

    float outlineWidth = 0.045f;
    float outlineColor[4] = { 1.0f, 0.82f, 0.22f, 1.0f };
    std::vector<RenderSelectionID> selectedObjects;

    /// @brief エディターで選択中か (selectedObjects は選択の子孫も含む)。
    [[nodiscard]] bool IsSelected(uint32_t index, uint32_t generation) const
    {
        for (const RenderSelectionID& selected : selectedObjects) {
            if (selected.index == index && selected.generation == generation) {
                return true;
            }
        }
        return false;
    }

    /// @note ランタイムの輪郭要求。エディタ選択とは別の RT (objectMask) へ描かれ、
    /// @note 見た目は CustomPostProcess のシェーダーが決める。ProjectSettings へは保存しない。
    std::vector<RenderObjectMaskRequest> objectMaskRequests;

    /// @note 保存する要求。GPU 能力による縮退結果はビューの Plan に置き、この値を変更しない。
    RenderModeRequest modeRequest;
    HybridQualitySettings hybridQuality;

    /// @note 排他的な論理スロットを正規化し、修正した競合をビットで返す。
    /// @note TOML・Inspector・ランタイムで別々の排他規則を持つと、設定経路によって
    /// @note       FXAA/TAA や SSAO/GTAO が二重に有効化されるため、判定をここへ集約する。
    enum PipelineConflict : uint32_t {
        PIPELINE_CONFLICT_NONE    = 0,
        PIPELINE_CONFLICT_AA_SLOT = 1u << 0,
        PIPELINE_CONFLICT_AO_SLOT = 1u << 1,
    };

    uint32_t NormalizeExclusivePipelineSlots()
    {
        uint32_t conflicts = PIPELINE_CONFLICT_NONE;
        if (taa.enabled && postProcess.fxaaEnabled) {
            taa.enabled = false;
            conflicts |= PIPELINE_CONFLICT_AA_SLOT;
        }
        if (gtao.enabled && postProcess.ambientOcclusion.enabled) {
            gtao.enabled = false;
            conflicts |= PIPELINE_CONFLICT_AO_SLOT;
        }
        return conflicts;
    }

    /// @note 登録順で最初の override を採用し、未指定のパスは許可する。
    [[nodiscard]] bool IsPassEnabled(std::string_view name) const
    {
        for (const auto& override : passOverrides) {
            if (override.MatchesPass(name)) {
                return override.enabled;
            }
        }
        return true;
    }

    /// @note ジッター・履歴確保・パス登録を同じ実効判定に揃える。
    [[nodiscard]] bool IsTaaActive() const
    {
        return taa.enabled && !postProcess.fxaaEnabled && IsPassEnabled("TAA");
    }

    /// @note 水域の存在では起動しない。大気・水中の積分、資源確保、Composite の読取を同じ設定に揃える。
    /// @see Docs/design/volumetric-light.md
    [[nodiscard]] bool IsVolumetricLightActive() const
    {
        return volumetricLight.enabled && IsPassEnabled("VolumetricLight") && volumetricLight.steps > 0
            && std::isfinite(volumetricLight.intensity) && volumetricLight.intensity > 0.0f
            && std::isfinite(volumetricLight.maxDist) && volumetricLight.maxDist > 0.0f;
    }

    [[nodiscard]] bool IsGtaoActive() const
    {
        return gtao.enabled && !postProcess.ambientOcclusion.enabled;
    }

    /// @note クラスタライティング経路を使うか。
    /// @note 実際に有効化できるかは CS とバッファが揃っているかにも依存するため、
    /// @note       RenderSystem 側でリソースの有無と AND を取ってから使うこと。
    [[nodiscard]] bool UsesClusteredLighting() const
    {
        return clustered.enabled
            && (pipeline == RenderingPipeline::ForwardPlus
             || pipeline == RenderingPipeline::DeferredPlus);
    }

    /// @note 不透明物を GBuffer へ描くパイプラインか。
    /// @note スクリーンスペース系 (SSAO / GTAO / SSR / 接触影) はどれも GBuffer の法線を要るので、
    /// @note この 1 つの条件が「有効にしても効かない」機能の境界を決める。
    /// @note RenderSystem のパス登録と UI の警告が同じ関数を見ること。
    /// @note 実際に入れるかは RT とシェーダーの有無にも依存するので、呼び出し側で AND を取る。
    [[nodiscard]] bool UsesGBuffer() const
    {
        return pipeline == RenderingPipeline::Deferred
            || pipeline == RenderingPipeline::DeferredPlus;
    }

    /// @note IBL は irradiance と prefilter の両キューブマップが揃って初めて有効になる。
    [[nodiscard]] bool HasValidIblAssets() const
    {
        return !ibl.irradiancePath.empty() && !ibl.prefilterPath.empty();
    }
};

/// @name 描画スケール
/// @{
/// @note renderScale として意味を持つ範囲。これを超える値は丸められる。
/// @note 上限 2.0 はスーパーサンプリング用。面積が 4 倍になり VRAM も 4 倍要る。
inline constexpr float kMinRenderScale = 0.5f;
inline constexpr float kMaxRenderScale = 2.0f;

/// @note 縮小してもここより小さくはしない。ポストプロセスが破綻して
/// @note 「軽くはなったが何も見えない」状態を避けるための床。
inline constexpr uint32_t kMinRenderWidth  = 640u;
inline constexpr uint32_t kMinRenderHeight = 360u;

/// @note 出力寸法と倍率から内部描画解像度を決める。
/// @note RenderTarget の生成側とビューポート計算側で同じ値を出す必要があり、丸めが
/// @note       1 ピクセルずれるだけでポストプロセスの UV が半テクセルずれるため、丸め規則を
/// @note       1 か所に閉じる。
/// @note 元の寸法が床より小さい場合は元の寸法をそのまま使う。小さなビューポートで
/// @note       床が勝ってしまい、縮小のつもりが拡大になるのを防ぐ。
inline void ResolveRenderResolution(uint32_t nativeWidth, uint32_t nativeHeight, float scale,
                                    uint32_t& outWidth, uint32_t& outHeight)
{
    const float clamped = (scale < kMinRenderScale) ? kMinRenderScale
                        : (scale > kMaxRenderScale) ? kMaxRenderScale
                                                    : scale;
    const auto apply = [clamped](uint32_t native, uint32_t minimum) -> uint32_t {
        if (native == 0u) {
            return 0u;
        }
        const float scaled = static_cast<float>(native) * clamped + 0.5f;
        const uint32_t value = static_cast<uint32_t>(scaled);
        const uint32_t floorValue = native < minimum ? native : minimum;
        return value < floorValue ? floorValue : value;
    };
    outWidth  = apply(nativeWidth,  kMinRenderWidth);
    outHeight = apply(nativeHeight, kMinRenderHeight);
}
/// @}

/// @note Option 画面の「画質」。1 つのつまみで重い機能をまとめて切り替える。
enum class QualityPreset : uint8_t {
    Low = 0,
    Medium,
    High,
    Ultra,
};

/// @note preset に対応する影・AA・AO・反射・体積光の構成を settings へ流し込む。
/// @note アセット参照 (IBL の cubemap パス) と絵作りのパラメーターには触れない。
/// @note 中身を Engine 側に置くのは、ゲーム側へ散らすと機能追加時に古いまま取り残されるため。
/// @note プリセットは出発点でしかないので、適用後に個別 setter で上書きできる。
FBZZ_GRAPHICS_API void ApplyQualityPreset(RenderSettings& settings, QualityPreset preset);

/// @note settings の構成が どのプリセットと一致するかを引き当てる。一致しなければ
/// @note 直近の (= より軽い側の) プリセットを返す。Option 画面の初期表示に使う。
[[nodiscard]] FBZZ_GRAPHICS_API QualityPreset DetectQualityPreset(const RenderSettings& settings);

} // namespace fbzz::renderer
