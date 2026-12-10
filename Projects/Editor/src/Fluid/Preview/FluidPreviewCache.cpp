/// @file    FluidPreviewCache.cpp
/// @brief   Fluid Editor の 2D ライブプレビュー — 裏のスレッドで解き、コマとソルバーの途中経過を取っておく
/// @author  Hasegawa Jin
/// @date    2026-09-12
///
/// @note 部品が変わっても途中経過から続けられる: FluidInvalidationTime より前は新旧レシピの解きが 1 ビットも違わないため、その手前の途中経過は新レシピでも通用する。ReplaceOperators で部品だけを差し替え (場・粒子・時計・乱数は保持) し、変わり目の手前から続きを解く。格子の意味が変わるレシピは頭から解き直す。
/// @note 続きから解いた結果と頭から解き直した結果がずれるのは «変わり目の見積もりが遅すぎた» ときだけで、液体は汚れが変わり目より後へ粒子として残り得る。PartInvalidation の「値が 1 つでも違う部品はキーを見ずに startTime まで戻す」という縛りでこの差を抑えている。緩めるときはここを見直す。
#include <Editor/Fluid/Preview/FluidPreviewCache.hpp>

#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Fluid/Baking/FluidBaker.hpp>
#include <Engine/Asset/VFX/Particles/ParticleColorSpace.hpp>
#include <Fluid/Solver/FluidSolver.hpp>
#include <Fluid/Operators/FluidSourceMask.hpp>
#include <Fluid/Stepping/FluidStepping.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/ResourceOwnerBinding.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace fbzz::editor {
namespace {

using fluid::FluidKind;
using fluid::FluidShading;

/// @note 部品が変わっていない。
constexpr float kNever = (std::numeric_limits<float>::max)();
/// @note 頭から効く。
constexpr float kAlways = std::numeric_limits<float>::lowest();

constexpr int kDraftGrid      = 48;
constexpr int kNormalGrid     = 96;
constexpr int kFinalMaxGrid   = 256;
/// @note 画像の一辺の上限 [画素]。実寸はビューポートに出している一辺から決める — 格子より大きく描くのは
/// @note Catmull-Rom の補間が受け持つので、画像だけ上げても解きは重くならない。
constexpr int kDraftMaxImage  = 256;
constexpr int kNormalMaxImage = 384;
constexpr int kFinalMaxImage  = 512;
constexpr int kMinImage       = 32;
/// @note 画像の一辺の下限。出す一辺がまだ分からない (一度も描いていない) ときもこれで描く。
constexpr int kBaseImage      = 128;
/// @note 刻む: 画像の一辺は «描き直しが要るか» の鍵で、1 画素ごとに追うと窓を伸縮している間ずっと全コマ描き直し (途中経過の無いコマは解き直し) になる。
constexpr int kImageStep      = 64;
constexpr float kMaxViewSide  = 8192.0f;
constexpr float kMaxWarmup    = 30.0f;

/// @note 予算を持つ: コマ数は最大 32×32 = 1024。Final の 512px を float で全部持つと 4GB、256² 格子の途中経過 (作業領域込みで 1 つ約 8MB) を全コマ持つと 8GB になる。
constexpr std::size_t kImageBudgetBytes    = std::size_t{ 128 } << 20;
constexpr std::size_t kSnapshotBudgetBytes = std::size_t{ 128 } << 20;

/// @note 積算した時計の丸め誤差で «変わり目ちょうどのコマ» を残してしまわないための幅。
constexpr float kTimeEpsilon = 1.0e-4f;

/// @name 比較
/// @note 自前で比べる: math::Vector3::operator== は NearlyEqual (許容誤差つき) で、ドラッグで少しずつ動かした値を «同じ» と見なすと解き直しが要るのに古いコマが残る。

bool Same(float a, float b)
{
    return a == b;
}
bool Same(const math::Vector3& a, const math::Vector3& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}
bool Same(const math::Vector4& a, const math::Vector4& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

/// @brief 量のエンベロープが同じか比べる。
/// @param[in] a 比べる量。
/// @param[in] b 比べる量。
/// @return 同じなら true。
/// @note 量のエンベロープはキーの並びごと比べる。startTime より前には効かないので、部品の «値が変わった»
/// @note 扱い (PartInvalidation の fieldsDiffer) にしておけば startTime から解き直して足りる。
bool Same(const fluid::FluidAmount& a, const fluid::FluidAmount& b)
{
    if (a.keys.size() != b.keys.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.keys.size(); ++i)
        if (!Same(a.keys[i].time, b.keys[i].time) || !Same(a.keys[i].scale, b.keys[i].scale)) {
            return false;
        }
    return true;
}

bool Same(const fluid::FluidColorRamp& a, const fluid::FluidColorRamp& b)
{
    for (std::size_t i = 0; i < a.stops.size(); ++i)
        if (!Same(a.stops[i].color, b.stops[i].color) || !Same(a.stops[i].position, b.stops[i].position)) {
            return false;
        }
    return true;
}

bool GasDiffers(const fluid::FluidGasSettings& a, const fluid::FluidGasSettings& b)
{
    return a.resolution != b.resolution || !Same(a.buoyancy, b.buoyancy) || !Same(a.weight, b.weight)
        || !Same(a.vorticity, b.vorticity) || !Same(a.turbulence, b.turbulence)
        || !Same(a.turbulenceScale, b.turbulenceScale) || !Same(a.densityDissipation, b.densityDissipation)
        || !Same(a.temperatureDissipation, b.temperatureDissipation) || !Same(a.velocityDamping, b.velocityDamping)
        || !Same(a.ignitionTemperature, b.ignitionTemperature) || !Same(a.burnRate, b.burnRate)
        || !Same(a.burnHeat, b.burnHeat) || !Same(a.burnSmoke, b.burnSmoke) || !Same(a.burnExpansion, b.burnExpansion)
        || !Same(a.wind, b.wind) || a.floor != b.floor || a.pressureIterations != b.pressureIterations
        || a.sharpAdvection != b.sharpAdvection || !Same(a.detailPeriod, b.detailPeriod);
}

bool LiquidDiffers(const fluid::FluidLiquidSettings& a, const fluid::FluidLiquidSettings& b)
{
    return a.maxParticles != b.maxParticles || !Same(a.particleRadius, b.particleRadius)
        || !Same(a.gravity, b.gravity) || !Same(a.viscosity, b.viscosity) || !Same(a.cohesion, b.cohesion)
        || a.solverIterations != b.solverIterations || a.floor != b.floor || !Same(a.floorHeight, b.floorHeight)
        || !Same(a.floorFriction, b.floorFriction) || !Same(a.particleLifetime, b.particleLifetime);
}

/// @brief 2D プレビューの出力設定が、解き直しを要するほど違うか比べる。
/// @param[in] a 比べる出力設定。
/// @param[in] b 比べる出力設定。
/// @return 違えば true。
/// @note 2D プレビューのコマの刻み・格子・解像度に効くものだけ。supersampling / loop / motionVectors / vectorField* は
/// @note 焼きの段でしか使わない (プレビューは超解像もループのクロスフェードもしない)。
bool OutputDiffers(const fluid::FluidOutputSettings& a, const fluid::FluidOutputSettings& b)
{
    return a.frameSize != b.frameSize || a.columns != b.columns || a.rows != b.rows
        || !Same(a.duration, b.duration) || !Same(a.warmup, b.warmup) || a.substeps != b.substeps;
}

/// @brief 発生源が、解き直しを要するほど違うか比べる。
/// @param[in] a 比べる発生源。
/// @param[in] b 比べる発生源。
/// @return 違えば true。
/// @note 名前は解き方に関係しない。種類ごとの «使わない値» (気体の count など) まで比べるのは、使っていないことを
/// @note ソルバーの中身に頼って決めないため (無駄な解き直しは起きても、要る解き直しを落とさない)。
bool SourceDiffers(const fluid::FluidSource& a, const fluid::FluidSource& b)
{
    return a.shape != b.shape || !Same(a.center, b.center) || !Same(a.size, b.size)
        || !Same(a.direction, b.direction) || a.texture != b.texture || !Same(a.density, b.density)
        || !Same(a.temperature, b.temperature) || !Same(a.fuel, b.fuel) || !Same(a.noise, b.noise)
        || !Same(a.velocity, b.velocity) || !Same(a.startTime, b.startTime) || !Same(a.duration, b.duration)
        || !Same(a.colorKey, b.colorKey) || !Same(a.spread, b.spread) || a.count != b.count
        || !Same(a.amount, b.amount);
}

bool ForceDiffers(const fluid::FluidForce& a, const fluid::FluidForce& b)
{
    return a.type != b.type || !Same(a.center, b.center) || !Same(a.direction, b.direction)
        || !Same(a.strength, b.strength) || !Same(a.radius, b.radius) || !Same(a.falloffPower, b.falloffPower)
        || !Same(a.noiseFrequency, b.noiseFrequency) || !Same(a.noiseSpeed, b.noiseSpeed)
        || !Same(a.startTime, b.startTime) || !Same(a.duration, b.duration) || !Same(a.amount, b.amount);
}

bool ColliderDiffers(const fluid::FluidCollider& a, const fluid::FluidCollider& b)
{
    return a.shape != b.shape || !Same(a.center, b.center) || !Same(a.size, b.size)
        || !Same(a.direction, b.direction) || !Same(a.friction, b.friction)
        || !Same(a.startTime, b.startTime) || !Same(a.duration, b.duration);
}

/// @brief 動きの変更が姿に効き始める時刻を求める。
/// @param[in] a 変更前の動き。
/// @param[in] b 変更後の動き。
/// @return 効き始める時刻 [s]。先頭から効くなら kAlways、変わっていなければ kNever。
/// @note 動きが変わって姿が変わり始める時刻。キーの間は直線で結ぶので、i 番目のキーを変えると
/// @note «1 つ前のキー» から先の道筋が変わる。先頭を変えると先頭より前 (端のキーで止まっている間) も変わる。
float MotionInfluenceStart(const fluid::FluidMotion& a, const fluid::FluidMotion& b)
{
    if (a.inheritVelocity != b.inheritVelocity) {
        return kAlways;
    }
    const std::size_t common = (std::min)(a.keys.size(), b.keys.size());
    std::size_t first = common;
    for (std::size_t i = 0; i < common; ++i) {
        if (!Same(a.keys[i].time, b.keys[i].time) || !Same(a.keys[i].offset, b.keys[i].offset)) {
            first = i;
            break;
        }
    }
    if (first == common && a.keys.size() == b.keys.size()) {
        return kNever;
    }
    if (first == 0) {
        return kAlways;
    }
    // 昇順が崩れたキー (編集途中) でも取りこぼさないよう、以降のキーの最小を取る。
    float start = kNever;
    for (std::size_t i = first - 1; i < a.keys.size(); ++i) {
        start = (std::min)(start, a.keys[i].time);
    }
    for (std::size_t i = first - 1; i < b.keys.size(); ++i) {
        start = (std::min)(start, b.keys[i].time);
    }
    return start;
}

/// @note 部品 1 つが解きに効き始める時刻 [ソルバーの時計]。
/// @note enabled の切り替えは頭から: ソルバーは有効な部品だけを詰めて持ち、ノイズの切り出し位置が «有効な部品の中での添字» で決まるため、1 つ消すと後ろの部品のノイズが最初から変わる。
template <class Part>
float PartInvalidation(const Part& a, const Part& b, bool fieldsDiffer)
{
    if (!a.enabled && !b.enabled) {
        return kNever;
    }
    if (a.enabled != b.enabled) {
        return kAlways;
    }
    const float start = (std::min)(a.startTime, b.startTime);
    if (fieldsDiffer) {
        return start;
    }
    const float motion = MotionInfluenceStart(a.motion, b.motion);
    if (motion == kNever) {
        return kNever;
    }
    // 居ない間 (startTime より前) の姿は解きに効かない。
    return (std::max)(start, motion);
}

/// @brief Glow の Ramp を温度で引くかを判定する。
/// @param[in] recipe 判定するレシピ。
/// @return 温度か燃料を注ぐ発生源が 1 つでもあれば true。
/// @note 焼きと同じく、Glow の Ramp を温度で引くかは «温度か燃料を注ぐ発生源が 1 つでもあるか» で決まる。
/// @note 時刻に関係なく全コマの色が変わるので、解きは同じでも描き直しが要る。
bool GlowRampFollowsTemperature(const fluid::FluidRecipe& recipe)
{
    return std::any_of(recipe.sources.begin(), recipe.sources.end(), [](const fluid::FluidSource& source) {
        return source.enabled && (source.temperature > 0.0f || source.fuel > 0.0f);
    });
}

/// @brief 2D の描画に効く Look の値が違うか比べる。
/// @param[in] a 比べる描画設定。
/// @param[in] b 比べる描画設定。
/// @return 違えば true。
/// @note 2D の描画 (RenderFluidGasFrame / RenderFluidLiquidFrame) が読む Look の値。
/// @note liquidSoftness / Extinction / Gloss / Fresnel は 3D (Volume Flipbook Baker) だけが読む。
bool RenderDiffers(const fluid::FluidRenderSettings& a, const fluid::FluidRenderSettings& b)
{
    return a.shading != b.shading || !Same(a.smokeColor, b.smokeColor) || !Same(a.shadowColor, b.shadowColor)
        || !Same(a.opacity, b.opacity) || !Same(a.selfShadow, b.selfShadow)
        || !Same(a.lightDirection, b.lightDirection) || !Same(a.detailStrength, b.detailStrength)
        || !Same(a.detailScale, b.detailScale) || !Same(a.fireKelvin, b.fireKelvin)
        || !Same(a.fireIntensity, b.fireIntensity) || a.useEmissionRamp != b.useEmissionRamp
        || !Same(a.emissionRamp, b.emissionRamp) || a.useAlbedoRamp != b.useAlbedoRamp
        || !Same(a.albedoRamp, b.albedoRamp) || !Same(a.liquidColor, b.liquidColor)
        || !Same(a.liquidRadiusScale, b.liquidRadiusScale) || !Same(a.liquidThreshold, b.liquidThreshold)
        || !Same(a.specular, b.specular);
}

bool LookDiffers(const fluid::FluidRecipe& before, const fluid::FluidRecipe& after)
{
    return RenderDiffers(before.render, after.render)
        || GlowRampFollowsTemperature(before) != GlowRampFollowsTemperature(after);
}

/// @brief 2 つの無効化時刻のうち早い方を選ぶ。
/// @param[in] a 呼び手が申告した無効化時刻 [s]。負なら無し。
/// @param[in] b 自前の比較で求めた無効化時刻 [s]。負なら無し。
/// @return 早い方の時刻 [s]。両方負なら負。
/// @note どちらかが解き直しを求めていれば、早い方を取る。
float CombineInvalidation(float a, float b)
{
    if (a < 0.0f) {
        return b;
    }
    if (b < 0.0f) {
        return a;
    }
    return (std::min)(a, b);
}

/// @name プレビューのレシピ

/// @brief プレビュー用にレシピを焼きと同じ丸めへ正規化する。
/// @param[in] source 元のレシピ。
/// @return 正規化したレシピ。
/// @note 焼き (BakeFluid) と同じ丸め。違えるとコマの時刻が焼いたアトラスとずれる。
fluid::FluidRecipe NormalizedForPreview(const fluid::FluidRecipe& source)
{
    fluid::FluidRecipe recipe = source;
    fluid::NormalizeFluidOutput(recipe.output);
    recipe.render.shading = fluid::EffectiveShading(recipe);
    return recipe;
}

int FrameCountOf(const fluid::FluidRecipe& normalized)
{
    return normalized.output.columns * normalized.output.rows;
}

float FrameDtOf(const fluid::FluidRecipe& normalized)
{
    return normalized.output.duration / static_cast<float>(FrameCountOf(normalized));
}

struct PreviewScale {
    int grid  = kDraftGrid; ///< 格子の一辺の分割数。
    int image = kBaseImage; ///< 画像の一辺の画素数。
};

/// @brief 表示の一辺に見合う画像の一辺を求める。
/// @param[in] viewSide 画面に出す一辺 [画素]。
/// @param[in] cap 画像の一辺の上限 [画素]。
/// @return 刻みに切り上げ、上限に収めた画像の一辺 [画素]。
/// @note 画面に出す一辺 [画素] に見合う画像の一辺。
int ImageSideFor(float viewSide, int cap)
{
    if (!(viewSide > 0.0f)) {
        return kBaseImage;
    }
    const float clamped = (std::min)(viewSide, kMaxViewSide);
    const int steps = static_cast<int>(std::ceil(clamped / static_cast<float>(kImageStep)));
    return std::clamp(steps * kImageStep, kBaseImage, cap);
}

PreviewScale ScaleFor(const fluid::FluidRecipe& normalized, FluidPreviewQuality quality, int frameCount,
                      float viewSide)
{
    // 利用者が Auto より粗い格子を指定していれば、それより細かくはしない (焼きより細かいプレビューは嘘になる)。
    const int resolved = fluid::ResolveGasResolution(normalized);
    PreviewScale scale;
    switch (quality) {
    case FluidPreviewQuality::Draft:
        scale = { (std::min)(resolved, kDraftGrid), ImageSideFor(viewSide, kDraftMaxImage) };
        break;
    case FluidPreviewQuality::Normal:
        scale = { (std::min)(resolved, kNormalGrid), ImageSideFor(viewSide, kNormalMaxImage) };
        break;
    case FluidPreviewQuality::Final:
        // Final は «焼きと同じコマの大きさ» を下回らない。画面がそれより大きいときだけ上限まで足す
        // (プレビューの画素数は焼きのコマの大きさとは別物なので、超えて構わない)。
        scale = { (std::min)(resolved, kFinalMaxGrid),
                  (std::max)((std::min)(normalized.output.frameSize, kFinalMaxImage),
                             ImageSideFor(viewSide, kFinalMaxImage)) };
        break;
    }
    // 1 画素 = float4 (motion は捨てて持つ)。コマ数が多いときだけ解像度を落として予算に収める。
    const double perFrame = static_cast<double>(kImageBudgetBytes)
                          / (static_cast<double>((std::max)(frameCount, 1)) * 4.0 * sizeof(float));
    const int budgetSide = static_cast<int>(std::floor(std::sqrt(perFrame)));
    scale.image = (std::max)((std::min)(scale.image, budgetSide), kMinImage);
    return scale;
}

/// @brief 途中経過 1 つの大きさを見積もる。
/// @param[in] normalized 正規化済みのレシピ。
/// @param[in] grid 格子の一辺の数。
/// @return 見積もったバイト数。
/// @note 途中経過 1 つの大きさの見積もり。ソルバーのコピーは作業領域まで丸ごと写す。
std::size_t EstimateSnapshotBytes(const fluid::FluidRecipe& normalized, int grid)
{
    if (IsGasKind(normalized.kind)) {
        // 場 (密度・温度・燃料・色・速度 3・圧力・発散・膨張) + 作業領域 (前の速度 3・scratch 3・curl 4・
        // 固体の速度 3・細部の座標 4) でおよそ 30 本 + 固体フラグ。
        const std::size_t cells = static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid);
        std::size_t bytes = cells * (30 * sizeof(float) + 1);
        const std::size_t maskBytes = static_cast<std::size_t>(fluid::kFluidSourceMaskSize)
                                    * static_cast<std::size_t>(fluid::kFluidSourceMaskSize) * sizeof(float);
        for (const fluid::FluidSource& source : normalized.sources)
            if (source.enabled && source.shape == fluid::FluidSourceShape::Texture) {
                bytes += maskBytes;
            }
        return bytes;
    }
    std::size_t particles = 0;
    for (const fluid::FluidSource& source : normalized.sources)
        if (source.enabled) {
            particles += static_cast<std::size_t>((std::max)(source.count, 0));
        }
    particles = (std::min)(particles, static_cast<std::size_t>((std::max)(normalized.liquid.maxParticles, 0)));
    // 粒子本体 32B + 予測位置・λ・密度・補正・格子の添字 + 近傍リスト (20 近傍ほど)。
    return particles * 192 + (std::size_t{ 64 } << 10);
}

/// @note スレッド構成: UI (メインスレッド) の Tick が、裏のソルバーのスレッドを高々 1 本だけ起動する。裏のスレッドはシミュレーションを解いて絵を描き、結果を Channel に積む。
/// @note メインが結果を受け取る (Drain) のは Tick の中だけ。ソルバーの状態 (Slot・snapshot) を書き換えるのはメインだけで、裏のスレッドは Job (起動時のコピー) と Channel しか触らない。
/// @note 用語: データ競合とは、2 つ以上のスレッドが同じ変数を同時に触り、うち 1 つが書き込みである状態で、C++ では未定義動作になる。以下の atomic・mutex はこれを避けるために使う。
/// @name 裏のスレッド

/// @brief あるコマ時点のソルバーの完全なコピー。続きを解く起点に使う。
/// @note 作った後は変更しない (shared_ptr<const>)。メインと裏のスレッドが同時に読んでも安全で、参照数 (shared_ptr の数え方) は atomic に増減する。
struct SolverSnapshot {
    /// @note 作ったときの場 (格子・粒子半径) の世代。今と同じときだけ «続きを解く» 起点に使える。
    std::uint64_t simEpoch = 0;
    /// @note 作ったときの部品の世代。今と違うなら、続ける前に ReplaceOperators で部品を差し替える。
    std::uint64_t partEpoch = 0;
    fluid::FluidGasSolver    gas; ///< 気体ソルバーの状態。
    fluid::FluidLiquidSolver liquid; ///< 液体ソルバーの状態。
};

/// @brief 裏のスレッドが 1 コマ分作った結果。Channel を通ってメインへ所有権ごと渡る。
struct Produced {
    int index = 0; ///< コマ番号。
    bool hasImage = false; ///< 絵を描いたか。
    asset::FluidFrameImage image; ///< 描いた画像。
    std::shared_ptr<const SolverSnapshot> snapshot; ///< このコマ時点のソルバーの状態。保持しないなら空。
};

/// @brief 裏のスレッドとメインスレッドの間の連絡口。中止の合図・完了の印・結果の受け渡し箱を持つ。
/// @note shared_ptr で持つので、メインが channel.reset() した後も、裏のスレッドが終わるまで Channel は生き残る。
struct Channel {
    /// @note メインが true にし、裏のスレッドが解きの各ステップで読む。メモリオーダー (書き込みが他スレッドからいつ見えるかの約束) は relaxed: 「そのうち気づけば止まる」合図で、他のデータの受け渡しに使わないので順序の保証は要らない。
    std::atomic<bool> cancel{ false }; ///< 中止の要求。裏のスレッドが読む。
    /// @note 裏のスレッドが最後に release で true にし、メインが acquire で読む。true と見えたら、裏のスレッドがそれ以前に Push した結果と共有状態の書き込みは全て見える。
    /// @note done が true になった後、裏のスレッドは Channel に触らないので、メインは join してからでも、しなくても結果を取り出せる。
    std::atomic<bool> done{ false }; ///< 裏のスレッドが解き終えたか。
    /// @note mutex が守るのは produced だけ。裏のスレッドの Push とメインの Take (swap) が同時に vector を変更して壊れるのを防ぐ。
    /// @note ロックは 1 本だけで、保持中に他のロックや重い処理 (描画・コピー) をしない。ロック順の決まりは無い。
    std::mutex mutex; ///< produced を守る排他。
    std::vector<Produced> produced; ///< 裏のスレッドが作って UI 側がまだ受け取っていない結果。

    [[nodiscard]] bool Cancelled() const { return cancel.load(std::memory_order_relaxed); }

    void Push(Produced&& item)
    {
        // Push: 裏のスレッドから呼ばれ、できた結果を箱へ積む。ロックの中では vector への追加だけを行う (画像の描画は呼ぶ前に終わっている)。
        std::lock_guard<std::mutex> lock(mutex);
        produced.push_back(std::move(item));
    }

    /// @brief 溜まった結果を全て取り出す。
    /// @return 取り出した結果。以後 produced は空になる。
    [[nodiscard]] std::vector<Produced> Take()
    {
        // Take: メインスレッドから呼ばれ、溜まった結果を全部取り出す。
        // ロックの中では swap だけを行い、中身の処理 (画像のコピーなど) はロックの外で行う。長く持つと裏のスレッドの Push が待たされるため。
        std::vector<Produced> taken;
        std::lock_guard<std::mutex> lock(mutex);
        taken.swap(produced);
        return taken;
    }
};

struct Job {
    fluid::FluidRecipe recipe; ///< プレビュー対象のレシピ。
    FluidKind kind = FluidKind::Gas; ///< 流体の種類。
    int grid = kDraftGrid; ///< 格子の一辺の分割数。
    int imageSize = kBaseImage; ///< 画像の一辺の画素数。
    fluid::FluidStepPlan stepPlan; ///< プレビューのコマ間隔・内部積分の分割数・ウォームアップのコマ数。
    std::uint64_t simEpoch = 0; ///< 作成時の場の世代。
    std::uint64_t partEpoch = 0; ///< 作成時の部品の世代。

    /// @note 1 段目: 途中経過から描き直すだけのコマ (Look の変更)。解かないので速い。
    std::vector<std::pair<int, std::shared_ptr<const SolverSnapshot>>> rerender;

    /// @note 2 段目: resumeFrom (無ければ Reset + warmup でコマ 0) から lastIndex まで解く。負なら解かない。
    std::shared_ptr<const SolverSnapshot> resumeFrom;
    /// @note resumeFrom の部品が古い。続ける前に差し替える (断られたら頭から解き直す)。
    bool replaceOperators = false;
    int resumeIndex = 0; ///< 解きを再開するコマ番号。
    int lastIndex = -1; ///< 最後に解くコマ番号。
    std::vector<std::uint8_t> render; ///< コマごとの描画要否。1 で描く。
    std::vector<std::uint8_t> keepSnapshot; ///< コマごとのソルバー保存要否。1 で保存する。
};

void RenderWith(const fluid::FluidGasSolver& solver, const Job& job, asset::FluidFrameImage& out)
{
    asset::RenderFluidGasFrame(solver, job.recipe, job.imageSize, job.stepPlan.frameDt, out);
}

void RenderWith(const fluid::FluidLiquidSolver& solver, const Job& job, asset::FluidFrameImage& out)
{
    asset::RenderFluidLiquidFrame(solver, job.recipe, job.imageSize, job.stepPlan.frameDt, out);
}

/// @brief プレビューでは使わない motion を捨てる。
/// @param[in,out] image 捨てる対象のコマ画像。
/// @note プレビューは motion を使わない。持つ量が 2/3 になる。
void DropMotion(asset::FluidFrameImage& image)
{
    std::vector<float>().swap(image.motion);
}

template <class Solver>
bool TryRestoreSolver(const Job& job, Solver& solver)
{
    if (!job.resumeFrom) {
        return false;
    }

    // オペレーターの差し替えが失敗した場合、途中まで更新された状態を破棄する。
    Solver restored;
    if constexpr (std::is_same_v<Solver, fluid::FluidGasSolver>) {
        restored = job.resumeFrom->gas;
    } else {
        restored = job.resumeFrom->liquid;
    }
    if (job.replaceOperators && !restored.ReplaceOperators(job.recipe)) {
        return false;
    }
    solver = std::move(restored);
    return true;
}

template <class Solver>
void PublishSolvedFrame(const Solver& solver, const Job& job, int index, Channel& channel)
{
    const auto slot = static_cast<std::size_t>(index);
    const bool render = job.render[slot] != 0;
    const bool keep = job.keepSnapshot[slot] != 0;
    if (!render && !keep) {
        return;
    }

    Produced produced;
    produced.index = index;
    if (render) {
        RenderWith(solver, job, produced.image);
        DropMotion(produced.image);
        produced.hasImage = true;
    }
    if (keep) {
        auto snapshot = std::make_shared<SolverSnapshot>();
        snapshot->simEpoch = job.simEpoch;
        snapshot->partEpoch = job.partEpoch;
        if constexpr (std::is_same_v<Solver, fluid::FluidGasSolver>) {
            snapshot->gas = solver;
        } else {
            snapshot->liquid = solver;
        }
        produced.snapshot = std::move(snapshot);
    }
    channel.Push(std::move(produced));
}

template <class Solver>
void SolveStage(const Job& job, Channel& channel)
{
    Solver solver;
    const bool resumed = TryRestoreSolver(job, solver);
    int index = resumed ? job.resumeIndex : 0;
    const auto advanceStep = [&solver, &channel](float stepDt) {
        // 1 コマ描く前に中止の合図を確認する。立っていれば残りは捨てて抜ける。
        if (channel.Cancelled()) {
            return false;
        }
        solver.Advance(stepDt);
        return true;
    };

    if (!resumed) {
        if constexpr (std::is_same_v<Solver, fluid::FluidGasSolver>) {
            solver.Reset(job.recipe, job.grid, job.grid, 1);
        } else {
            solver.Reset(job.recipe);
        }
        if (!fluid::TryAdvanceFluidFrames(job.stepPlan, job.stepPlan.warmupFrames, advanceStep)) {
            return;
        }
    }

    for (;;) {
        PublishSolvedFrame(solver, job, index, channel);
        if (index >= job.lastIndex) {
            return;
        }
        if (!fluid::TryAdvanceFluidFrames(job.stepPlan, 1, advanceStep)) {
            return;
        }
        ++index;
    }
}

void RunJob(const Job& job, Channel& channel)
{
    // RunJob: 裏のスレッドの本体。2 段階で処理する。
    // 1 段目は、持っている途中経過から絵を描き直すだけ (解かないので速い)。2 段目は、必要なコマまでソルバーを解いて絵を描く。
    // job は起動時にスレッドへ move したコピーなので、メインのデータと共有しない。結果は Channel へ Push するだけで渡す。
    // どの経路で戻っても最後に done を立てるので、メインは完了を取りこぼさない。
    for (const auto& [index, snapshot] : job.rerender) {
        if (channel.Cancelled()) {
            break;
        }
        Produced produced;
        produced.index = index;
        if (IsGasKind(job.kind)) {
            RenderWith(snapshot->gas, job, produced.image);
        } else {
            RenderWith(snapshot->liquid, job, produced.image);
        }
        DropMotion(produced.image);
        produced.hasImage = true;
        channel.Push(std::move(produced));
    }
    if (!channel.Cancelled() && job.lastIndex >= 0) {
        if (IsGasKind(job.kind)) {
            SolveStage<fluid::FluidGasSolver>(job, channel);
        } else {
            SolveStage<fluid::FluidLiquidSolver>(job, channel);
        }
    }
    // 完了の印。release で書くので、これ以前の Push などの書き込みを、acquire で読んだメインから見える。ここより後でスレッドは共有データを触らない。
    channel.done.store(true, std::memory_order_release);
}

/// @name 表示

/// @note 矩形を並べて描かない: 128px で 16384 個の矩形になり、しかも 1 画素が拡大表示の 1 マスになるので «焼いたものより粗く» 見える。
struct PreviewTexture {
    renderer::ResourceHandle<renderer::TextureTag> handle; ///< GPU テクスチャのハンドル。
    int   size = 0; ///< テクスチャの一辺の画素数。
    void* textureId = nullptr; ///< ImGui 用のテクスチャ ID。
    bool  unsupported = false; ///< このテクスチャを作れない環境か。
};

struct Slot {
    asset::FluidFrameImage image; ///< コマの絵。
    /// @note 絵がある (stale でも見せる)。
    bool has = false;
    /// @note 絵は今の Look で描いたものではない (描き直し待ち)。
    bool stale = false;
    FluidShading shading = FluidShading::Smoke; ///< このコマの絵を描いたときの陰影。
    /// @note 絵を差し替えるたびに増える。GPU へ上げ直すかの判定に使う。
    std::uint64_t version = 0;
    /// @note このコマ時点のソルバー (予算内で数コマおき)。
    std::shared_ptr<const SolverSnapshot> snapshot;
};

}

ImU32 FluidPreviewBackgroundPixel(int x, int y, bool checkerBackground)
{
    if (!checkerBackground) {
        return IM_COL32(8, 8, 10, 255);
    }
    const bool light = (((x / 8) + (y / 8)) & 1) != 0;
    const int channel = light ? 56 : 31;
    return IM_COL32(channel, channel, channel, 255);
}

void CompositeFluidPreviewPixel(const float rgba[4], int x, int y, int imageSide, float viewSidePixels,
                                fluid::FluidShading shading, bool checkerBackground, float outRgb[3])
{
    const float imageToView = imageSide > 0 && viewSidePixels > 0.0f
        ? viewSidePixels / static_cast<float>(imageSide) : 1.0f;
    const int backgroundX = static_cast<int>((static_cast<float>(x) + 0.5f) * imageToView);
    const int backgroundY = static_cast<int>((static_cast<float>(y) + 0.5f) * imageToView);
    const ImU32 backgroundColor = FluidPreviewBackgroundPixel(backgroundX, backgroundY, checkerBackground);
    const float background[3] = {
        scene::ParticleSrgbToLinear(static_cast<float>((backgroundColor >> IM_COL32_R_SHIFT) & 0xFFu) / 255.0f),
        scene::ParticleSrgbToLinear(static_cast<float>((backgroundColor >> IM_COL32_G_SHIFT) & 0xFFu) / 255.0f),
        scene::ParticleSrgbToLinear(static_cast<float>((backgroundColor >> IM_COL32_B_SHIFT) & 0xFFu) / 255.0f),
    };
    const bool premultiplied = asset::FluidShadingIsPremultiplied(shading);
    const bool additive = shading == fluid::FluidShading::Glow;
    const float alpha = std::clamp(rgba[3], 0.0f, 1.0f);
    for (int channel = 0; channel < 3; ++channel) {
        const float source = scene::ParticleSrgbToLinear(rgba[channel]);
        float value = 0.0f;
        if (premultiplied) {
            value = source + background[channel] * (1.0f - alpha);
        } else if (additive) {
            value = background[channel] + source * alpha;
        } else {
            value = source * alpha + background[channel] * (1.0f - alpha);
        }
        outRgb[channel] = scene::ParticleLinearToSrgb(std::clamp(value, 0.0f, 1.0f));
    }
}

float FluidInvalidationTime(const fluid::FluidRecipe& before, const fluid::FluidRecipe& after)
{
    if (before.kind != after.kind || before.seed != after.seed) {
        return 0.0f;
    }
    // 使っていない側の設定 (気体のときの liquid) は解きにも 2D の描画にも効かない。
    const bool simulationChanged = IsGasKind(after.kind) ? GasDiffers(before.gas, after.gas)
                                                                : LiquidDiffers(before.liquid, after.liquid);
    if (simulationChanged || OutputDiffers(before.output, after.output)) {
        return 0.0f;
    }
    if (before.sources.size() != after.sources.size() || before.forces.size() != after.forces.size()
        || before.colliders.size() != after.colliders.size()) {
        return 0.0f;
    }

    float first = kNever;
    for (std::size_t i = 0; i < after.sources.size(); ++i)
        first = (std::min)(first, PartInvalidation(before.sources[i], after.sources[i],
                                                   SourceDiffers(before.sources[i], after.sources[i])));
    for (std::size_t i = 0; i < after.forces.size(); ++i)
        first = (std::min)(first, PartInvalidation(before.forces[i], after.forces[i],
                                                   ForceDiffers(before.forces[i], after.forces[i])));
    for (std::size_t i = 0; i < after.colliders.size(); ++i)
        first = (std::min)(first, PartInvalidation(before.colliders[i], after.colliders[i],
                                                   ColliderDiffers(before.colliders[i], after.colliders[i])));
    if (first == kNever) {
        return -1.0f;
    }
    // 部品の時刻はソルバーの時計 (warmup を含む)。プレビューの時計は warmup の後を 0 とする。
    const float warmup = std::clamp(after.output.warmup, 0.0f, kMaxWarmup);
    return (std::max)(first - warmup, 0.0f);
}

/// @note 表示用のテクスチャを持つので、この実体自身が ResourceManager の持ち主になる (Upload で登録)。
/// @note 実体は unique_ptr の先にあるので、FluidPreviewCache を動かしても登録先のアドレスは変わらない。
struct FluidPreviewCache::Impl : private renderer::IGpuResourceOwner {
    /// @note 最後に受け取ったレシピ (次の変更と比べる基準) と、焼きと同じ丸めをしたもの (解きに渡す)。
    fluid::FluidRecipe recipe;
    fluid::FluidRecipe preview; ///< 最後に受け取ったレシピを、焼きと同じ丸めにしたもの。
    bool hasRecipe = false; ///< レシピを受け取り済みか。
    std::uint64_t revision = 0; ///< レシピが変わるたびに増える番号。
    FluidPreviewQuality quality = FluidPreviewQuality::Draft; ///< プレビューの品質。
    /// @note 呼び手が絵を出している一辺 [画面画素]。0 = まだ描いていない。
    float viewSide = 0.0f;

    std::vector<Slot> slots; ///< コマごとのスロット。
    float frameDt = 0.0f; ///< 1 コマの時間 [s]。
    /// @note 場 (格子の大きさ・コマ割り) が変わるたびに増える。古い世代の途中経過は続きを解く起点にできない。
    std::uint64_t simEpoch = 1;
    /// @note 部品が変わるたびに増える。古い世代でも、ReplaceOperators で部品を差し替えれば起点に使える。
    std::uint64_t partEpoch = 1;
    /// @note 走っている解きの結果を受け取ってよいか。取り消すたびに増える。
    /// @note 走っているジョブの結果を採用してよいかの世代番号 (メインだけが読み書きする。裏のスレッドは見ない)。取り消すたびに増やし、古い世代のジョブが積んだ結果は Drain で捨てる。
    std::uint64_t generation = 1;
    std::uint64_t nextVersion = 1; ///< 次に割り当てる絵の版。

    /// @note スレッドの寿命: StartNextJob で起動し、ReapFinished (完了を見届けて join)・StopWorker (中止して join)・デストラクターのどれかで必ず join する。joinable() は「起動済みでまだ join していない」を表す。
    /// @note 同時に走る worker は常に 1 本 (StartNextJob の先頭が joinable なら何もしない)。
    std::thread worker; ///< 裏のソルバーのスレッド。
    /// @note 裏のスレッドとの連絡口。メインだけが代入・reset し、裏のスレッドは起動時に渡されたコピーを使う。
    std::shared_ptr<Channel> channel; ///< 裏のスレッドとやり取りするチャンネル。
    std::uint64_t jobGeneration = 0; ///< 走っているジョブを起動した時点の generation。
    FluidShading jobShading = FluidShading::Smoke; ///< 走っているジョブの陰影。

    /// @note TextureAt は引数にレンダラーを取らないので、最後の Tick で受け取ったものを使う。
    renderer::ResourceManager* resources = nullptr;
    renderer::IImGuiRenderer* imguiRenderer = nullptr; ///< ImGui のテクスチャを管理するレンダラー。所有しない。
    PreviewTexture texture; ///< 表示用のテクスチャ。
    bool checkerBackground = true; ///< 背景に市松模様を敷くか。
    std::vector<std::uint8_t> pixels; ///< GPU へ上げる前の画素の作業領域。
    int uploadedIndex = -1; ///< GPU へ上げた絵のコマ番号。未アップロードは -1。
    std::uint64_t uploadedVersion = 0; ///< GPU へ上げた絵の版。
    renderer::ResourceOwnerBinding binding; ///< 登録先の Manager との結び付き。

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete; ///< コピー代入の禁止。

    /// @brief 先に登録を外してから破棄する。
    /// @note 先に登録を外す (Manager が残っていればテクスチャも返る)。
    ~Impl()
    {
        // スレッドの寿命: 破棄の前に、必ず裏のスレッドへ中止を頼み、join で終わりを待つ。
        // 待たずに破棄すると、裏のスレッドが Channel 以外の解放済みメモリを読むことは無いが、std::thread が joinable のまま破棄されて std::terminate になる。
        binding.Unbind();
        CancelJob();
        if (worker.joinable()) {
            worker.join();
        }
    }

    void CancelJob()
    {
        // CancelJob: メインから、走っている裏のスレッドへ中止を依頼する。依頼するだけで待たない (待つのは join する側)。
        if (channel != nullptr) {
            channel->cancel.store(true, std::memory_order_relaxed);
        }
    }

    void Apply(Produced& item)
    {
        if (item.index < 0 || item.index >= static_cast<int>(slots.size())) {
            return;
        }
        Slot& slot = slots[static_cast<std::size_t>(item.index)];
        if (item.hasImage) {
            slot.image = std::move(item.image);
            slot.has = true;
            slot.stale = false;
            slot.shading = jobShading;
            slot.version = nextVersion++;
        }
        if (item.snapshot != nullptr) {
            slot.snapshot = std::move(item.snapshot);
        }
    }

    void Drain()
    {
        // Drain: メインスレッドで、Channel に溜まった結果を Slot へ反映する。
        // 取り出し (Take) は必ず行う: 取り出さないと、取り消した古い世代の結果が箱に溜まり続ける。反映するのは、今の世代と同じジョブの結果だけ。
        if (channel == nullptr) {
            return;
        }
        std::vector<Produced> produced = channel->Take();
        // このジョブは取り消し済み (generation が進んだ)。結果は古い入力で解いたものなので、捨てる。
        if (jobGeneration != generation) {
            return;
        }
        for (Produced& item : produced) {
            Apply(item);
        }
    }

    void ReapFinished()
    {
        // ReapFinished: メインスレッドで、裏のスレッドが解き終えていれば join して後片付けする。待たない。
        // done が true のときだけ join するので、join はすぐ戻る (まだ走っているスレッドを join して UI を止めない)。
        // acquire で done を読む。true と見えれば、裏のスレッドの Push は全て見える。
        if (!worker.joinable() || channel == nullptr || !channel->done.load(std::memory_order_acquire)) {
            return;
        }
        worker.join();
        // join 後の最後の Drain で、スレッドが終わる直前に積んだ分も取りこぼさず受け取る。その後 Channel を手放す。
        Drain();
        channel.reset();
    }

    void StopWorker()
    {
        // StopWorker: メインスレッドで、裏のスレッドを中止して終わるまで待つ (終了処理用)。
        // 取り残しが無い理由: 中止の合図 → join で終了を待つ → 最後に Drain で残りの結果を取り出す、の順に行うため。
        CancelJob();
        if (worker.joinable()) {
            worker.join();
        }
        Drain();
        channel.reset();
    }

    /// @brief 進行中の解きを取り消し、世代を進める。
    /// @note 取り消した解きは、次の Tick で終わったのを見届けてから次を出す (裏のスレッドは常に 1 本)。
    void Abandon()
    {
        Drain();
        CancelJob();
        ++generation;
    }

    [[nodiscard]] float FrameTime(std::size_t index) const { return static_cast<float>(index) * frameDt; }

    void ResetLayout(int frameCount, float dt)
    {
        Abandon();
        ++simEpoch;
        ++partEpoch;
        slots.assign(static_cast<std::size_t>(frameCount), Slot{});
        frameDt = dt;
        uploadedIndex = -1;
    }

    void Invalidate(float from, bool lookChanged)
    {
        const bool resolve = from >= 0.0f;
        if (!resolve && !lookChanged) {
            return;
        }
        Abandon();
        if (resolve) {
            // 場はそのまま。残したコマの手前の途中経過は «部品を差し替えて続ける» 起点として生かす。
            ++partEpoch;
            // 変わり目ちょうどのコマも捨てる (時計の積算誤差で変わった後の刻みを含んでいることがある)。
            for (std::size_t i = 0; i < slots.size(); ++i)
                if (FrameTime(i) >= from - kTimeEpsilon) {
                    slots[i] = Slot{};
                }
        }
        if (lookChanged)
            for (Slot& slot : slots)
                if (slot.has) {
                    slot.stale = true;
                }
    }

    /// @brief まだ解くか描き直す必要のあるコマがあるか。
    /// @return レシピを受け取っていて、絵が無い、または古いコマがあれば true。
    [[nodiscard]] bool HasPendingWork() const
    {
        if (!hasRecipe) {
            return false;
        }
        return std::any_of(slots.begin(), slots.end(), [](const Slot& slot) { return !slot.has || slot.stale; });
    }

    /// @brief 今のレシピ・品質・表示の大きさで描く画像の一辺を返す。
    /// @return 画像の一辺 [画素]。レシピが無ければ 0。
    /// @note 今のレシピ・品質・表示の大きさで描く画像の一辺。
    [[nodiscard]] int ImageSide() const
    {
        if (!hasRecipe) {
            return 0;
        }
        return ScaleFor(preview, quality, static_cast<int>(slots.size()), viewSide).image;
    }

    void StartNextJob()
    {
        // StartNextJob: メインスレッドの Tick から呼ばれ、描き直しや解き直しが必要なコマがあれば、裏のスレッドを 1 本起動する。
        // 裏のスレッドへ渡すのは Job (レシピ・世代・途中経過のコピーなど) と Channel だけ。Slot など、メインが書き換えるデータへの参照は渡さない。
        if (!hasRecipe || slots.empty() || worker.joinable()) {
            return;
        }
        const int count = static_cast<int>(slots.size());
        const PreviewScale scale = ScaleFor(preview, quality, count, viewSide);

        // 全コマ持てる予算なら毎コマ、超えるなら数コマおきに途中経過を持つ。
        const std::size_t total = EstimateSnapshotBytes(preview, scale.grid) * static_cast<std::size_t>(count);
        const int stride = total <= kSnapshotBudgetBytes
                               ? 1
                               : static_cast<int>((total + kSnapshotBudgetBytes - 1) / kSnapshotBudgetBytes);
        for (int i = 0; i < count; ++i)
            if (i % stride != 0) {
                slots[static_cast<std::size_t>(i)].snapshot.reset();
            }

        // 裏のスレッドへ渡す Job を作る。ここでメインのデータを値でコピーするので、起動後にメインがレシピなどを書き換えても、裏のスレッドは影響を受けない。
        Job job;
        job.recipe = preview;
        job.kind = preview.kind;
        job.grid = scale.grid;
        job.imageSize = scale.image;
        job.stepPlan.frameDt = frameDt;
        job.stepPlan.substeps = preview.output.substeps;
        job.stepPlan.warmupFrames = fluid::FluidWarmupFrames(preview.output.warmup, frameDt);
        job.simEpoch = simEpoch;
        job.partEpoch = partEpoch;

        const auto needsSolve = [](const Slot& slot) { return !slot.has || (slot.stale && slot.snapshot == nullptr); };
        int first = -1;
        int last = -1;
        for (int i = 0; i < count; ++i) {
            const Slot& slot = slots[static_cast<std::size_t>(i)];
            if (slot.has && slot.stale && slot.snapshot != nullptr) {
                job.rerender.emplace_back(i, slot.snapshot);
            }
            if (needsSolve(slot)) {
                if (first < 0) {
                    first = i;
                }
                last = i;
            }
        }
        if (job.rerender.empty() && first < 0) {
            return;
        }

        if (first >= 0) {
            // 解き直しの起点は «変わり目の手前で一番新しい途中経過»。残したコマと同じ状態なので、
            // そこから続けても残したコマと食い違わない。
            for (int i = first - 1; i >= 0; --i) {
                const Slot& slot = slots[static_cast<std::size_t>(i)];
                if (slot.snapshot != nullptr && slot.snapshot->simEpoch == simEpoch) {
                    job.resumeFrom = slot.snapshot;
                    job.resumeIndex = i;
                    job.replaceOperators = slot.snapshot->partEpoch != partEpoch;
                    break;
                }
            }
            job.lastIndex = last;
            job.render.assign(static_cast<std::size_t>(count), 0);
            job.keepSnapshot.assign(static_cast<std::size_t>(count), 0);
            // 起点より前にも印を付ける。続きを解くときは通らないが、差し替えを断られて頭から解き直す
            // ことになったら、通りがかりで古い途中経過を取り直せる。
            for (int i = 0; i <= last; ++i) {
                const Slot& slot = slots[static_cast<std::size_t>(i)];
                const bool current = slot.snapshot != nullptr && slot.snapshot->simEpoch == simEpoch
                                  && slot.snapshot->partEpoch == partEpoch;
                job.render[static_cast<std::size_t>(i)] = needsSolve(slot) ? 1 : 0;
                job.keepSnapshot[static_cast<std::size_t>(i)] = (i % stride == 0 && !current) ? 1 : 0;
            }
        }

        jobGeneration = generation;
        jobShading = fluid::EffectiveShading(preview);
        // 新しいジョブ用の連絡口を作る。ジョブごとに作り直すので、前のジョブ (取り消し済み) の結果が混ざらない。
        channel = std::make_shared<Channel>();
        // スレッドを起動する。std::thread の構築は、それ以前のメインの書き込みを裏のスレッドから見える状態にする同期点になる。
        // channel は shared_ptr のコピーを渡す。メインが先に reset しても、裏のスレッドが終わるまで Channel は壊れない。
        worker = std::thread([shared = channel, job = std::move(job)]() { RunJob(job, *shared); });
    }

    /// @brief 指定した時刻のコマを返す。絵が無ければ手前、次に後ろの、絵を持つコマで代用する。
    /// @param[in] time 再生時刻 [s]。
    /// @return コマの番号。1 つも絵が無い、またはコマの間隔が不正なら -1。
    [[nodiscard]] int FindFrame(float time) const
    {
        if (slots.empty() || !(frameDt > 0.0f)) {
            return -1;
        }
        const int count = static_cast<int>(slots.size());
        float position = time / frameDt + 1.0e-3f;
        if (!std::isfinite(position)) {
            position = 0.0f;
        }
        const int index = static_cast<int>(std::floor(std::clamp(position, 0.0f, static_cast<float>(count - 1))));
        for (int i = index; i >= 0; --i)
            if (slots[static_cast<std::size_t>(i)].has) {
                return i;
            }
        for (int i = index + 1; i < count; ++i)
            if (slots[static_cast<std::size_t>(i)].has) {
                return i;
            }
        return -1;
    }

    void CreateResources(renderer::ResourceManager&) override
    {
        // テクスチャは Upload が使う時に作る。リセット後も次の Upload が作り直す。
    }

    void ReleaseResources(renderer::ResourceManager& manager) override
    {
        ReleaseTexture(manager);
    }

    void ReleaseTexture(renderer::ResourceManager& manager)
    {
        if (texture.handle.IsValid()) {
            manager.Release(texture.handle);
        }
        texture = PreviewTexture{};
        uploadedIndex = -1;
    }

    /// @brief コマの絵を GPU のテクスチャへ上げ、表示用のテクスチャ ID を返す。
    /// @param[in] index 上げるコマの番号。
    /// @return ImGui のテクスチャ ID。レンダラーが無い、または作れない環境なら空の ID。
    [[nodiscard]] ImTextureID Upload(int index)
    {
        if (resources == nullptr || imguiRenderer == nullptr || texture.unsupported) {
            return ImTextureID{};
        }
        const Slot& slot = slots[static_cast<std::size_t>(index)];
        const asset::FluidFrameImage& frame = slot.image;
        const std::size_t pixelCount = static_cast<std::size_t>((std::max)(frame.size, 0))
                                     * static_cast<std::size_t>((std::max)(frame.size, 0));
        if (frame.size <= 0 || frame.rgba.size() < pixelCount * 4) {
            return ImTextureID{};
        }

        binding.Bind(*resources, *this);
        if (!texture.handle.IsValid() || texture.size != frame.size) {
            ReleaseTexture(*resources);
            const auto size = static_cast<std::uint32_t>(frame.size);
            texture.handle = resources->RenderTargets().CreateDynamicTexture(size, size, renderer::DynamicTextureFormat::RGBA8);
            if (!texture.handle.IsValid()) {
                // 未対応バックエンド。以降は作り直そうとせず、呼び手が FrameAt を矩形で描く。
                texture.unsupported = true;
                return ImTextureID{};
            }
            texture.size = frame.size;
            texture.textureId = imguiRenderer->GetImTextureID(texture.handle, *resources);
        }
        if (texture.textureId == nullptr) {
            return ImTextureID{};
        }
        if (uploadedIndex == index && uploadedVersion == slot.version) {
            return widgets::ToImTextureID(texture.textureId);
        }

        renderer::ITexture* gpu = resources->Get(texture.handle);
        if (gpu == nullptr) {
            return ImTextureID{};
        }
        pixels.resize(pixelCount * 4);
        for (int y = 0; y < frame.size; ++y) {
            for (int x = 0; x < frame.size; ++x) {
                const std::size_t pixel = static_cast<std::size_t>(y) * static_cast<std::size_t>(frame.size)
                                        + static_cast<std::size_t>(x);
                float color[3];
                CompositeFluidPreviewPixel(&frame.rgba[pixel * 4], x, y, frame.size, viewSide,
                                           slot.shading, checkerBackground, color);
                for (int c = 0; c < 3; ++c) {
                    pixels[pixel * 4 + static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(color[c] * 255.0f + 0.5f);
                }
                pixels[pixel * 4 + 3] = 255;
            }
        }
        const auto size = static_cast<std::uint32_t>(frame.size);
        if (!gpu->UpdateRegion(0, 0, size, size, pixels.data(), size * 4)) {
            return ImTextureID{};
        }
        uploadedIndex = index;
        uploadedVersion = slot.version;
        return widgets::ToImTextureID(texture.textureId);
    }
};

FluidPreviewCache::FluidPreviewCache() : m_impl(std::make_unique<Impl>()) {}

FluidPreviewCache::~FluidPreviewCache() = default;

void FluidPreviewCache::SetRecipe(const fluid::FluidRecipe& recipe, std::uint64_t revision, float invalidateFrom)
{
    Impl& s = *m_impl;
    if (s.hasRecipe && revision == s.revision) {
        return;
    }

    // 呼び手の申告と自前の比較の早い方を取る。呼び手はレシピに現れない変化 (発生源の画像ファイルの
    // 書き換えなど) を知っていることがあり、自前の比較は申告の取りこぼしを拾う。
    float from = 0.0f;
    bool lookChanged = false;
    const bool first = !s.hasRecipe;
    if (!first) {
        from = CombineInvalidation(invalidateFrom, FluidInvalidationTime(s.recipe, recipe));
        lookChanged = LookDiffers(s.recipe, recipe);
    }
    s.recipe = recipe;
    s.preview = NormalizedForPreview(recipe);
    s.revision = revision;
    s.hasRecipe = true;

    const int count = FrameCountOf(s.preview);
    const float dt = FrameDtOf(s.preview);
    if (first || count != static_cast<int>(s.slots.size()) || dt != s.frameDt) {
        s.ResetLayout(count, dt);
        return;
    }
    s.Invalidate(from, lookChanged);
}

void FluidPreviewCache::SetQuality(FluidPreviewQuality quality)
{
    Impl& s = *m_impl;
    if (quality == s.quality) {
        return;
    }
    s.quality = quality;
    if (!s.hasRecipe) {
        return;
    }
    // 格子が変わると途中経過は使えない (部品の差し替えでは直せない)。絵は解き直しが追いつくまで古いまま見せる。
    s.Abandon();
    ++s.simEpoch;
    ++s.partEpoch;
    for (Slot& slot : s.slots) {
        slot.snapshot.reset();
        if (slot.has) {
            slot.stale = true;
        }
    }
}

FluidPreviewQuality FluidPreviewCache::Quality() const
{
    return m_impl->quality;
}

void FluidPreviewCache::SetCheckerBackground(bool enabled)
{
    if (m_impl->checkerBackground == enabled) {
        return;
    }
    m_impl->checkerBackground = enabled;
    m_impl->uploadedIndex = -1;
}

void FluidPreviewCache::SetPreviewSide(float sidePixels)
{
    Impl& s = *m_impl;
    const float side = sidePixels > 0.0f ? (std::min)(sidePixels, kMaxViewSide) : 0.0f;
    if (side == s.viewSide) {
        return;
    }
    const int before = s.ImageSide();
    s.viewSide = side;
    if (!s.hasRecipe || s.ImageSide() == before) {
        return;
    }
    // 格子は変わらないので途中経過はそのまま通じる。Look の変更と同じく «描き直し» で済み、
    // 途中経過を捨てられたコマだけが解き直しになる。
    s.Abandon();
    for (Slot& slot : s.slots)
        if (slot.has) {
            slot.stale = true;
        }
}

void FluidPreviewCache::Tick(renderer::ResourceManager* resources, renderer::IImGuiRenderer* imguiRenderer)
{
    // Tick: メインスレッドで毎フレーム呼ばれる。結果の受け取り → 終わったスレッドの回収 → 次のジョブの起動、の順に行う。
    // この順にしておくと、回収した直後の同じフレームで次の解きを始められ、スレッドが 1 本だけという制約も保てる。
    Impl& s = *m_impl;
    s.resources = resources;
    s.imguiRenderer = imguiRenderer;
    s.Drain();
    s.ReapFinished();
    s.StartNextJob();
}

const asset::FluidFrameImage* FluidPreviewCache::FrameAt(float time, fluid::FluidShading* shading) const
{
    const int index = m_impl->FindFrame(time);
    if (index < 0) {
        return nullptr;
    }
    const Slot& slot = m_impl->slots[static_cast<std::size_t>(index)];
    if (shading != nullptr) {
        *shading = slot.shading;
    }
    return &slot.image;
}

ImTextureID FluidPreviewCache::TextureAt(float time)
{
    const int index = m_impl->FindFrame(time);
    return index >= 0 ? m_impl->Upload(index) : ImTextureID{};
}

float FluidPreviewCache::SolvedUntil() const
{
    // コマ i は [i·dt, (i+1)·dt) を受け持つ。全コマ解ければ Duration() に届く。
    std::size_t solved = 0;
    for (const Slot& slot : m_impl->slots) {
        if (!slot.has || slot.stale) {
            break;
        }
        ++solved;
    }
    return static_cast<float>(solved) * m_impl->frameDt;
}

float FluidPreviewCache::Duration() const
{
    return m_impl->hasRecipe ? m_impl->preview.output.duration : 0.0f;
}

int FluidPreviewCache::FrameCount() const
{
    return static_cast<int>(m_impl->slots.size());
}

float FluidPreviewCache::FrameDt() const
{
    return m_impl->frameDt;
}

bool FluidPreviewCache::IsSolving() const
{
    return m_impl->worker.joinable() || m_impl->HasPendingWork();
}

void FluidPreviewCache::Shutdown(renderer::ResourceManager* resources)
{
    // Shutdown: メインスレッドで終了時に呼ばれる。裏のスレッドを止めて join してから GPU テクスチャを返す。スレッドが生きている間はテクスチャを手放さない。
    Impl& s = *m_impl;
    s.StopWorker();
    if (resources != nullptr) {
        s.ReleaseTexture(*resources);
    } else {
        s.texture = PreviewTexture{};
    }
    s.resources = nullptr;
    s.imguiRenderer = nullptr;
    s.uploadedIndex = -1;
}

}
