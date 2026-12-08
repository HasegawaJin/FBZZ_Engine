/// @file    ParticleEmitterSettings.hpp
/// @brief   パーティクルエミッターのオーサリング設定 (保存される値型)。ランタイム状態と GPU 資源は ParticleRuntime.hpp。
/// @author  Hasegawa Jin
/// @date    2026-12-06

#pragma once
#include <Engine/Api.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleDrawTypes.hpp>
#include <Engine/Asset/VFX/Particles/ParticleTypes.hpp>
#include <Engine/Asset/VFX/Particles/ParticleColorSpace.hpp>
#include <Engine/Asset/VFX/Fields/FlowField.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleCurve.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::scene {

/// @note ParticleCurve / ParticleGradient は Script からも宣言できるよう別ヘッダーに住む。

/// @brief ParticleBurst — 再生時間上の繰り返しBurst設定。
struct ParticleBurst {
    float time = 0.0f; ///< 再生開始から最初のバーストまでの時間（秒）。
    int count = 10; ///< バースト 1 回で放出する粒子の数。
    int cycles = 1; ///< time から開始するバーストの発火回数。
    float interval = 0.1f; ///< 繰り返すバーストの間隔（秒）。
    float probability = 1.0f; ///< 各バーストの発火を許可する抽選確率（0〜1）。
};

/// @brief 新しいエミッターの既定の重力加速度 [m/s^2]。
/// @note 旧 MakeDefaultLocalForces が «下向き strength 5 の Wind» として場に相乗りさせていた値。
/// @note 重力は媒質の運動ではないので、場ではなくエミッターの加速度として持つ
/// @note (物理の 9.81 と違うことに気付けなかったのは、場に紛れていたため)。
inline constexpr math::Vector3 kDefaultParticleGravity = { 0.0f, -5.0f, 0.0f };

/// @brief Burst と内蔵の力は構造体の可変長リスト。IReflector の BeginObjectList /
/// @brief BeginObjectElement / EndObjectList がそのまま使える (SequencePlayerComponent と同じ形)。
/// @note 自由関数にしたのは、Reflect() の本体が長くなりすぎると «どこまでが 1 項目か» が
/// @note 読めなくなるため。
FBZZ_ENGINE_API void ReflectParticleBursts(IReflector& r, std::vector<ParticleBurst>& bursts);

/// @brief 内蔵の流れの並びは FlowField::forces と同じ形。実体は ReflectFlowFieldList 1 つで、
/// @brief ここはキー名 (localForces) を与えるだけ。
/// @note 同じ GameObject に «エミッター内蔵の流れ» と «シーンの場» が両方付くことがあり、
/// @note 同じキー名だと TOML の同じ枠を奪い合うため分ける。
inline void ReflectLocalForces(IReflector& r, std::vector<FlowFieldSettings>& forces)
{
    ReflectFlowFieldList(r, forces, "localForces", "Forces");
}

/// @brief materialPath 未設定の Emitter が使う既定 .mat。加算の丸い光。
/// @brief 何も無いと 1x1 白 (alpha=1) へ落ち、粒子が「不透明な四角」として描かれる。
/// @brief これが無いプロジェクトでは従来どおり白へ落ちる (存在しなくても壊れない)。
inline constexpr const char* PARTICLE_FALLBACK_MATERIAL =
    "Assets/Materials/Particles/ParticleFallback.mat";

/// @note 以下、設定を仕事ごとの型へ塊分けする。100 以上の値が接頭辞でしか区別できなかったため。
/// @note TOML のキーはフラットのまま (葉の名前 = キー) で、モジュール名は保存形式に出ない。

/// @brief 距離と画面占有によるカリングと、発生量の LOD。
/// @brief 粒子の現在 Bounds を使い、遠距離では発生数と描画数を段階的に削減する。
struct ParticleCullingSettings {
    bool  cullingEnabled          = true; ///< ビューの範囲外や画面占有率が足りないエミッターを描画しない。
    float cullingBoundsPadding    = 0.25f; ///< 粒子の描画用包含球の半径に加える余裕（ワールド m）。
    bool  lodEnabled              = true; ///< カメラからの距離に応じて粒子生成数と描画数を調整する。
    float lodNearDistance         = 12.0f; ///< lodNearRateScale をそのまま使う上限距離（カメラからの m）。
    float lodFarDistance          = 40.0f; ///< lodFarRateScale に達する距離（カメラからの m）。
    float lodNearRateScale        = 1.0f; ///< lodNearDistance 以内で使う発生・描画数の倍率。
    float lodFarRateScale         = 0.25f; ///< lodFarDistance 以遠で使う発生・描画数の倍率。
    float screenCoverageThreshold = 0.0f; ///< 描画に必要な包含球半径とカメラ距離の比。0 以下ならこの判定を行わない。
    bool  pauseWhenCulled         = false; ///< カリングされた場合に粒子のシミュレーションを一時停止する。
};

/// @brief 粒子 1 つ 1 つに付ける尾 (per-particle Trail)。火の粉・魔法の軌跡のように «粒が線を引く» 表現用。
/// @brief 既定は履歴点へビルボードを連ねる方式で、既存の描画 (シェーダー・PSO・テクスチャ・ブレンド) を
/// @brief そのまま使えるので素材が揃う。太い帯が主役なら trailRibbon を使う。
/// @note GPU シミュレーションでは履歴を保持できないため、有効時は CPU へ縮退する。
using renderer::ParticleTrailSettings;

/// @brief 粒子を点光源にする (Niagara の Light Renderer 相当)。火の粉や魔法弾が地面・壁を照らす。
/// @note CPU シミュレーションの粒子だけが対象 (GPU の粒子は CPU から位置を読めない)。
/// @note 光は RenderSystem のライト配列 (kMaxPunctualLights) を LightComponent と共有し、
/// @note LightComponent を先に積んだ残りの枠だけを使う。
struct ParticleLightSettings {
    bool  lightEnabled          = false; ///< 選択した CPU 粒子を点光源として抽出する。
    float lightRatio            = 1.0f; ///< 光らせる粒子の割合 [0,1]。粒子ごとの固定乱数で決まるので寿命の間は変わらない。
    int   lightMaxCount         = 8; ///< 1 エミッターから出す本数の上限。明るい順に選ぶ。
    float lightRange            = 2.0f; ///< 粒子に付ける点光源の影響半径（m）。
    bool  lightRangeFromSize    = false; ///< true なら lightRange × 粒子サイズを届く距離にする (大きな火の玉ほど遠くまで照らす)。
    float lightIntensity        = 1.0f; ///< 粒子から抽出する点光源の基本強度。
    bool  lightUseParticleColor = true; ///< true なら lightColor × 粒子の色 (色のグラデーションに光の色も追従する)。
    math::Vector4 lightColor    = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< 粒子色の適用前に設定する点光源の基本 RGBA 色。
    bool  lightFadeWithAlpha    = true; ///< true なら粒子のアルファで強さを落とす (消えかけの粒子が光り続けない)。
};

/// @brief エミッターのオーサリング設定。GameObject に依存しない値の塊。
/// @note VFXGraphNode 等 GameObject を持たない側とも共有するため、コンポーネントと型を分けた
/// @note (`emitter.settings = node.particle;` で写せる)。直列化の正本もこの構造体 1 つに揃える。
struct ParticleEmitterSettings {

    math::Vector3 emitPosition   = {}; ///< 形状のオフセットを加えるエミッターのローカル発生中心。
    math::Vector3 emitVelocity   = { 0.0f, 4.0f, 0.0f }; ///< 形状とばらつきを加える前のエミッターローカル初速（m/s）。
    /// @brief 初速のばらつき [m/s]。emitVelocity の 3 軸へ等方に ±velocitySpread を加える。
    /// @brief Sphere / Cone 形状が持つ方向成分 (shapeVelocity) とは別枠で、こちらは純粋な揺らぎ。
    float         velocitySpread = 1.5f; ///< 発生時に各軸の初速へ加えるばらつきの最大絶対値（m/s）。
    math::Vector4 colorStart     = { 1.0f, 0.7f, 0.2f, 1.0f }; ///< 寿命ベースの既定の色補間における生成直後の RGBA 色。
    math::Vector4 colorEnd       = { 1.0f, 0.1f, 0.0f, 0.0f }; ///< 寿命ベースの既定の色補間における消滅直前の RGBA 色。
    float         sizeStart      = 0.4f; ///< 寿命ベースの既定の大きさ補間における生成直後の値（m）。
    float         sizeEnd        = 0.05f; ///< 寿命ベースの既定の大きさ補間における消滅直前の値（m）。
    /// @brief ビルボードの縦横比。size に対する軸ごとの倍率で、xy のみ使う (z は Mesh Particle 用)。
    /// @brief エミッター単位の値なので per-particle ではなく定数バッファへ載せる。
    math::Vector3 sizeAxisScale  = { 1.0f, 1.0f, 1.0f }; ///< 粒子の基本サイズに掛ける軸別倍率。ビルボードで使うのは X と Y。
    float         lifetime       = 2.0f; ///< 新規粒子に与える寿命の基準値（秒）。
    float         lifetimeRandom = 0.0f; ///< 基準寿命に対する個体差の最大割合。符号は粒子ごとの乱数で決まる。
    float         emitRate       = 30.0f; ///< 発生条件が有効なときの時間ベースの放出量（個/秒）。
    int           maxParticles   = 300; ///< このエミッターで同時に保持する粒子数の上限。

    /// @brief エミッターが内蔵する流れ。乱流・周回・放射・焼いた場がここに入る。
    /// @note FlowField と同じ式を持つため個別フィールドをやめて統合した。エミッターに追従する
    /// @note 固有の流れとして効き、channels は無関係 (相手は既に 1 体に決まっている)。重力・
    /// @note 空気抵抗は媒質の運動ではないため gravity / flowCoupling が別に持つ。
    std::vector<FlowFieldSettings> localForces; ///< このエミッターの粒子だけに作用する内蔵の流れの設定。

    /// @brief 粒子だけに掛かる加速度 [m/s^2]。重力・浮力の «上昇» をここで表す。
    /// @note 正本は物理の ProjectSettings ではない。粒子は «絵» なので落ち方を個別に決める。
    math::Vector3 gravity = kDefaultParticleGravity; ///< 粒子だけに作用する加速度（m/s²）。

    /// @brief 流れへの結合係数 [1/s]。v += (v_flow − v) · flowCoupling · dt。
    /// @note 旧 «内蔵 Drag の strength» と同じ枠・同じ単位。空気抵抗は流れの種類ではなく
    /// @note «この粒子がどれだけ流れに乗るか» なので、型ではなくエミッターの設定にした。
    /// @note Drag over Lifetime カーブはこの値に掛かる。
    float flowCoupling = kDefaultFlowCoupling; ///< 粒子の速度を周囲の流れへ近づける速さ（1/s）。

    uint32_t      randomSeed     = 1; ///< std::rand() のグローバル状態を避け、エミッター単位で再現可能な分布にする。
    bool          enabled        = true; ///< エミッターをシーンの更新および描画対象にする。

    bool  playing     = true; ///< 再生状態。enabled は Component の有効/無効、playing はエフェクト再生を表す。
    bool  loop        = true; ///< duration ごとに発生時刻やバーストの判定を繰り返す。
    float duration    = 5.0f; ///< エミッターの 1 回の発生区間（秒）。個々の寿命とは独立する。
    float startDelay  = 0.0f; ///< 再生してから最初に粒子を発生させるまでの待機時間（秒）。
    bool  clearOnStop = false; ///< 再生停止時に生存している粒子も消去する。

    ParticleEmitterShape shape = ParticleEmitterShape::Point; ///< 粒子の初期位置と形状由来の速度をサンプルする発生形状。
    float         sphereRadius = 1.0f; ///< 球形で発生位置の分布に使うローカル半径（m）。
    float         coneAngleDegrees = 25.0f; ///< 円錐形で初速を中心方向から傾ける最大角（度）。
    float         coneRadius = 1.0f; ///< 円錐形で粒子の発生位置を広げるローカル半径（m）。
    math::Vector3 boxExtents = { 1.0f, 1.0f, 1.0f }; ///< 直方体内の発生位置に使う各軸のローカル半辺長（m）。
    /// @brief FBX / Model の頂点群を発生位置として使う。meshIndex < 0 なら全サブメッシュを結合する。
    /// @note CPU/GPU の両モードで同じスポーンバッファを使い、モデル形状 Particle を同じ見た目にする。
    std::string meshShapePath; ///< 表面を発生位置として標本化するモデルアセットの参照。
    int         meshShapeIndex = -1; ///< 発生に使うモデルのサブメッシュ添字。負値は全サブメッシュ。
    float       meshShapeScale = 1.0f; ///< モデルから得た発生頂点座標に掛ける倍率。
    bool        meshShapeFollowSkinnedAnimation = false; ///< 同じ GameObject の AnimatorComponent が持つ現在のボーン行列で発生点を変形する。
    /// @brief 表面法線方向へ与える初速 [m/s]。0 なら emitVelocity だけで飛ぶ。
    /// @brief 表面から «にじみ出る» 崩壊は、法線が初速に入って初めて成立する。
    /// @brief 負値は «表面へ吸い込む» 収束エフェクトになる。
    float       meshShapeNormalVelocity = 0.0f; ///< 表面発生時に法線方向へ足す初速（m/s）。負値は面の内向き。

    ParticleSortMode  sortMode  = ParticleSortMode::None; ///< 単一エミッター内の粒子の描画ソート方式。
    /// @brief エミッター間の描画順。小さいほど先に描かれる (＝奥に見える)。
    /// @brief sortMode は 1 エミッター内しか並べ替えないので、別エミッターが重なる構成では
    /// @brief GameObject の並び順で前後が決まってしまう。同値ならカメラから遠い順。
    int renderPriority = 0; ///< エミッター間の描画順。小さい値から描き、同値は遠い方が先。
    ParticleSimulationMode simulationMode = ParticleSimulationMode::Cpu; ///< 粒子を更新する CPU または GPU の希望経路。
    ParticleSimulationSpace simulationSpace = ParticleSimulationSpace::World; ///< 発生後の粒子の位置と速度を保持する座標空間。
    ParticleRenderMode renderMode = ParticleRenderMode::Billboard; ///< ビルボード等の粒子の表示形状。
    float stretchedVelocityScale = 0.1f; ///< 速度方向へ伸ばす粒子の追加長さに適用する速度係数。
    float stretchedLengthScale = 1.0f; ///< 速度方向へ伸ばす粒子の基本長さ倍率。

    /// @brief CollisionはCPUで自作Physics WorldをQueryする。GPU指定時は正確性優先でCPUへ縮退する。

    /// @brief 見た目の正本となる .mat アセットへの参照。ブレンド・アルベド・フリップブック・
    /// @brief 歪み・煙・自己影・明るさはすべてここから来る (解決結果は runtime.material)。
    /// @brief 同じ素材を複数のエミッターで共有するため .mat 側に持つ。
    /// @brief 空のときは PARTICLE_FALLBACK_MATERIAL が使われる (白い矩形にはならない)。
    std::string materialPath; ///< 粒子の実効描画設定を読み込む .mat の参照。空なら既定の粒子材質を使う。
    /// @brief 空でなければビルボードの代わりに «メッシュ粒子» として描く (粒子 1 個 = 1 TRS)。
    /// @warning このパスは読み込まれない。実体は同じ GameObject の MeshRenderer::mesh (bool が
    /// @note 正しい型だが .scene 等で文字列保存済みのため互換で型を変えない)。意味を持つのは空か否かだけ。
    /// @note CPU 経路はさらに同じ GameObject の MeshTrailComponent を要求する。
    std::string meshParticlePath; ///< 空でなければ同じオブジェクトの MeshRenderer を粒子の形状として使う。
    /// @brief 粒子ごとの色ゆらぎ [0,1]。発生時に RGB を各チャンネル独立で ±colorVariation 倍する。
    /// @brief 完全に同色だと群れが一枚のベタ塗りに見える。チャンネル独立にすると明度差と
    /// @brief 軽い色相差が同時に出て厚みが出る。
    float colorVariation = 0.0f; ///< 生成時に RGB の各成分へ独立に適用する色ばらつきの最大割合。
    float sizeCurvePower = 1.0f; ///< 生成時から消滅時までの既定サイズ補間の指数。
    float colorCurvePower = 1.0f; ///< 生成時から消滅時までの既定色補間の指数。
    float angularVelocityMin = 0.0f; ///< 生成時に抽選する回転角速度の下限（rad/s）。
    float angularVelocityMax = 0.0f; ///< 生成時に抽選する回転角速度の上限（rad/s）。
    bool randomStartRotation = true; ///< false なら生成時の板の向きを 0 rad に固定する。角速度には影響しない。
    bool useSizeCurve = false; ///< 開始・終了サイズの既定補間に代えて寿命カーブを適用する。
    renderer::ParticleCurve sizeCurve; ///< 正規化寿命から粒子の大きさを決めるカーブ。
    bool useVelocityCurve = false; ///< 正規化寿命に応じて速度カーブを適用する。
    renderer::ParticleCurve velocityCurve; ///< 正規化寿命から粒子の速度倍率を決めるカーブ。
    bool useColorGradient = false; ///< 開始・終了色の既定補間に代えて寿命グラデーションを適用する。
    renderer::ParticleGradient colorGradient; ///< 正規化寿命から粒子の RGBA 色を決めるグラデーション。

    /// @brief 角速度に掛ける時間倍率。定数の angularVelocity だけでは
    /// @brief 「勢いよく回り始めて減速する」火の粉・破片の動きが作れない。
    bool useRotationCurve = false; ///< 正規化寿命に応じて回転角速度のカーブを適用する。
    renderer::ParticleCurve rotationCurve; ///< 正規化寿命から回転角速度に掛ける倍率を求めるカーブ。
    /// @brief flowCoupling に掛ける時間倍率。噴き出し直後は素直に飛び、
    /// @brief 後半で急に流れへ乗る、といった作り分けに使う。
    bool useDragCurve = false; ///< 正規化寿命に応じて flowCoupling のカーブを適用する。
    renderer::ParticleCurve dragCurve; ///< 正規化寿命から流れへの結合係数に掛ける倍率を求めるカーブ。

    /// @name 発生量の時間変化
    /// @{
    /// @brief emitRate に掛ける倍率。エミッターの再生時刻を duration で正規化した 0..1 で引く。
    /// @brief burst を刻んで近似すると粒の湧き方が段になって «脈打つ» ように見える。
    /// @brief loop するエミッターでは playTime を duration で割った余りで引く。
    bool useEmitRateCurve = false; ///< 発生レートにエミッター再生時刻ベースのカーブを適用する。
    renderer::ParticleCurve emitRateCurve; ///< エミッターの正規化再生時刻から発生レートの倍率を求めるカーブ。
    /// @}

    /// @name 速度による見た目
    /// @{
    /// @brief 粒の «速さ» で大きさと色を変える。寿命ベースのカーブとは別の軸。
    /// @brief 火花は «速いものほど明るく長い» のであって «出てすぐが明るい» のではないので、
    /// @brief 寿命だけを見ると跳ね返って減速した粒が «まだ若いから明るい» まま残る。
    /// @brief 正規化: speed / speedRange を 0..1 にクランプしてカーブを引く。
    float speedRange = 10.0f; ///< 速度依存のカーブを最大入力にする粒子速度（m/s）。
    bool useSpeedSizeCurve = false; ///< 粒子の速度に応じた大きさの補正を適用する。
    renderer::ParticleCurve speedSizeCurve; ///< size への倍率
    bool useSpeedColorGradient = false; ///< 粒子の速度に応じた色の補正を適用する。
    renderer::ParticleGradient speedColorGradient; ///< 寿命の色へ乗算する

    /// @brief 周回 (Vortex) と放射 (Source) は localForces に space = Emitter で入る。
    /// @brief 発生時にエミッター自身の移動速度を初速へ加算する割合 [0,1]。
    /// @brief 移動する剣・ロケットから出る火花が置き去りにならず、引きずられて見えるようになる。
    float inheritVelocity = 0.0f; ///< 新しい粒子の初速へ加えるエミッター自身の移動速度の割合（0〜1）。

    float rateOverDistance = 0.0f; ///< Emission拡張: 移動距離、Prewarm、時刻指定Burst。
    bool prewarm = false; ///< 再生開始時に既に経過時間を持つ粒子を用意する。
    std::vector<ParticleBurst> bursts; ///< 再生時刻ごとの一括発生と、その繰り返しの設定列。

    /// @brief 履歴点へビルボードを並べるのではなく、連続した 1 枚の帯として描く。
    /// @brief ビルボード方式は太くすると粒の連なりが露見するので、幅のある帯が主役の表現
    /// @brief (剣閃・魔法の軌跡) には使えない。有効時は Trail ノードと同じリボン生成を通す。
    /// @brief 帯は 1 エミッターを 1 DrawCall で描くので、色は colorStart / colorEnd を長さ方向へ配る
    /// @brief (粒子ごとの色ゆらぎを尾へ乗せたいならビルボード方式のまま)。
    /// @brief SubEmitterはGameObject名で参照し、各イベントで対象EmitterへBurstを積む。

    ParticleCullingSettings culling; ///< 描画抽出の可視判定と距離 LOD を制御する設定。

    /// @brief 乱流 (Curl) と焼いた場 (Baked) も localForces に入る。
    /// @brief シーン内の FlowField から流れを受けるか。
    /// @note UI 演出用パーティクルなど、環境の流れに反応させたくないエミッターを除外できるようにする。
    bool receiveFlowFields = true; ///< エミッター内蔵の流れに加えてシーン内の流れも適用する。

    /// @brief 受け取る場を選ぶビットマスク。FlowField::channels と 1 ビットでも
    /// @brief 重なった場だけがこのエミッターに作用する。receiveFlowFields が false なら無関係。
    /// @brief 既定は全ビット ON で、従来どおり全部の場を受け取る。
    uint32_t flowFieldChannels = 0xFFFFFFFFu; ///< シーン内の流れを受け取るチャンネルのビット集合。1 ビット以上一致する場を使う。
    /// @}



    /// @name 任意機能 (既定のまま使わないことが多い)
    /// @{
    ParticleCollisionMode collisionMode = ParticleCollisionMode::None; ///< 粒子の衝突を無効、平面、または物理ワールド照会から選ぶ。
    ParticleCollisionResponse collisionResponse = ParticleCollisionResponse::Bounce; ///< 衝突時に粒子を跳ね返す・停止する等の応答の種類。
    float collisionRadius = 0.05f; ///< 粒子の中心に対する当たり判定の半径（m）。
    float collisionBounciness = 0.5f; ///< 反射後の法線方向速度に掛ける反発係数。
    float collisionDamping = 0.0f; ///< 衝突時に粒子の速度を減衰させる割合。
    float collisionPlaneY = 0.0f; ///< 平面衝突モードで判定する水平面のワールド Y 座標。
    /// @brief Physics 衝突で «当たってよい» コライダーのレイヤー集合 (ビット n = レイヤー n)。
    /// @brief 既定は全ビット ON で従来どおり全レイヤーに当たる。
    /// @note トリガーはマスクに関わらず常に素通しする。トリガーは «通過を検知する体積» で
    /// @note あって面ではないので、そこで跳ねると «見えない壁で火花が止まる» になる。
    uint32_t collisionLayerMask = 0xFFFFFFFFu; ///< 物理ワールド照会で衝突候補とするレイヤーのビット集合。
    /// @}
    /// @name 黒体放射 (色温度オーサリング)
    /// @{
    /// @brief 有効にすると colorGradient の RGB を温度カーブから毎フレーム作り直す
    /// @brief (アルファはグラデーション側の値をそのまま使う)。
    /// @brief 炎・爆発の色はすす粒子の温度による黒体放射で決まるので、任意の RGB を並べても
    /// @brief 炎に見えない。輻射輝度は T^4 に比例し、根元と先端の差は色差ではなく輝度差として出る。
    bool  blackbodyEnabled = false; ///< 寿命グラデーションの RGB を色温度カーブから作る。
    /// @brief 寿命 [0,1] → 色温度 [K]。既定は焚き火の実測域 (根元 1900K → 先端 1100K)。
    /// @note ParticleCurve の既定キーは 0→1 なので、そのまま温度に使うと 1K = 真っ黒になる。
    /// @note 有効化した瞬間に炎らしい値が出ないと機能に気付けない。
    renderer::ParticleCurve temperatureCurve{
        {{ {0.0f, 1900.0f}, {1.0f, 1100.0f}, {1.0f, 1100.0f}, {1.0f, 1100.0f},
           {1.0f, 1100.0f}, {1.0f, 1100.0f}, {1.0f, 1100.0f}, {1.0f, 1100.0f} }},
        2, renderer::ParticleCurveInterpolation::Linear };
    float blackbodyReferenceTemperature = 1800.0f; ///< ここで intensity 倍の明るさになる
    float blackbodyIntensity = 1.0f; ///< 基準色温度における黒体放射の明るさ倍率。
    ParticleTrailSettings trail; ///< 粒子の履歴を使って軌跡や連続リボンを描く設定。
    ParticleLightSettings light; ///< 粒子から点光源を抽出するための選択と見た目の設定。
    int subEmitterBurstCount = 1; ///< 1 件のサブエミッターイベントが要求する生成粒子数。
    /// @brief 発火元の粒子の速度をこのエミッターの初速へ継ぐ割合 [0,1]。既定 0 = 継がない。
    /// @note 既定 0 は、全部継ぐと火花が発火元と同じ向きに流れる «二番煎じ» になるため。
    /// @note 当たりの火花は 0.1〜0.3 程度、煙のように流れを見せたいときだけ大きくする。
    /// @note 効くのは注入されたスポーン (birth/death/collision) だけ。エミッター自身の移動を
    /// @note 継ぐのは inheritVelocity で別の値。
    float subEmitterInheritVelocity = 0.0f; ///< サブエミッターへ生成要求を送る際に引き継ぐ発火元速度の割合（0〜1）。
    /// @brief 名前引きの探索範囲を限定するルート GameObject。INVALID でシーン全体。
    /// @brief 同じ .vfx を複数配置すると同名の GO が並ぶので、シーン全体で引くと隣のインスタンスを
    /// @brief 吹かせてしまう。VFXSystem が頭出し (ResetSubtree) のたびに配下へ VFX ルートを配る。
    /// @brief シーンへ手で置いた Emitter は INVALID のままで、従来どおりシーン全体から引く。
    /// @brief ランタイム専用。シーン保存対象ではない。
    EntityID subEmitterScopeRoot = EntityID::INVALID; ///< サブエミッター名を探索するルート。INVALID の場合はシーン全体。
    std::string birthSubEmitter; ///< 粒子の発生イベントで一括生成を要求するエミッターのオブジェクト名。
    std::string deathSubEmitter; ///< 粒子の消滅イベントで一括生成を要求するエミッターのオブジェクト名。
    std::string collisionSubEmitter; ///< 粒子の衝突イベントで一括生成を要求するエミッターのオブジェクト名。
    /// @}

    /// @name 内蔵の流れを «役割» で引く
    /// @{
    /// @note 添字ではなく型で引く: プリセットもスクリプトも «乱れ» «渦» を触りたいのであって、
    /// @note リストの何番目かは知らない。同じ型が複数あれば先頭を返す。

    [[nodiscard]] const FlowFieldSettings* FindLocalForce(FlowFieldType type) const
    {
        for (const auto& force : localForces)
            if (force.fieldType == type) {
                return &force;
            }
        return nullptr;
    }

    [[nodiscard]] FlowFieldSettings* FindLocalForce(FlowFieldType type)
    {
        for (auto& force : localForces)
            if (force.fieldType == type) {
                return &force;
            }
        return nullptr;
    }

    /// @brief 無ければ既定値で 1 本足して返す。space は型ごとに «その流れが意味を持つ座標系» へ倒す。
    FBZZ_ENGINE_API FlowFieldSettings& EnsureLocalForce(FlowFieldType type);

    /// @brief 重力加速度 [m/s^2]。
    /// @note 場だった頃の呼び出し側 (プリセット / ScriptProxy / Inspector) を残すための別名。
    [[nodiscard]] math::Vector3 GravityAcceleration() const { return gravity; }
    void SetGravityAcceleration(const math::Vector3& acceleration) { gravity = acceleration; }

    FBZZ_ENGINE_API void Reflect(IReflector& r);
    /// @}
};

}
