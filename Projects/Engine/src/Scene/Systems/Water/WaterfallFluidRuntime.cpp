/// @file    WaterfallFluidRuntime.cpp
/// @brief   衝突入力を不変化し、非同期で読み込んだ滝のメッシュフレームを上限付きで再生する。
/// @author  Hasegawa Jin
/// @date    2026-11-11
#include "WaterfallFluidRuntime.hpp"
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/References/AssetPath.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Engine/Scene/Components/Physics/ColliderComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Geometry/ProceduralMeshComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterfallComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Water/Waterfall/WaterfallFluid.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace fbzz::scene {
namespace {
using math::Vector3;
constexpr float GRAVITY = 9.81f;
constexpr std::size_t FLUID_PART = 5;
constexpr char SURFACE_MATERIAL[] = "guid:4d940c1f438a4b968274ef36d2da9598|Assets/Materials/Water/WaterfallSurface.mat";

struct InputStamp {
    std::uint64_t value = ::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    void Add(std::uint64_t word) { value = (value ^ word) * ::fbzz::util::FNV1A_64_PRIME; }
    void AddFloat(float number)
    {
        // 1 mm 未満の許容差を設け、シーンの保存・復元でクリップが不用意に無効にならないようにする。
        Add(std::isfinite(number) ? static_cast<std::uint64_t>(std::llround(std::clamp(number, -1.0e8f, 1.0e8f)
            * 10000.0)) : std::numeric_limits<std::uint64_t>::max());
    }
    void AddVector(const Vector3& v)
    {
        AddFloat(v.x);
        AddFloat(v.y);
        AddFloat(v.z);
    }
};

Vector3 Center(const Vector3& a, const Vector3& b)
{
    return (a + b) * 0.5f;
}

float HalfSize(const WaterfallComponent& waterfall)
{
    return std::isfinite(waterfall.fluidSize) ? std::clamp(waterfall.fluidSize, 1.0f, 48.0f) * 0.5f : 4.0f;
}

Vector3 PatchOrigin(const WaterfallGeometry& geometry, float half)
{
    return Center(geometry.receiver.left, geometry.receiver.right) + Vector3::UP * (half * 0.42f);
}

bool AddObstacle(GameObject& rock, const Vector3& origin, float half, asset::WaterfallFluidObstacle& out)
{
    const auto& pose = rock.transform;
    const Vector3 scale{std::abs(pose.worldScale.x), std::abs(pose.worldScale.y), std::abs(pose.worldScale.z)};
    const auto center = [&](const Vector3& local) {
        const auto scaled = Vector3{local.x * pose.worldScale.x, local.y * pose.worldScale.y, local.z * pose.worldScale.z};
        return (pose.worldPosition + pose.worldRotation * scaled - origin) / half;
    };
    const auto box = [&](const Vector3& size, const Vector3& offset, const math::Quaternion& rotation) {
        out.center = center(offset);
        out.rotation = rotation;
        out.halfSize = Vector3{size.x * scale.x, size.y * scale.y, size.z * scale.z} * (0.5f / half);
        return (std::min)({out.halfSize.x, out.halfSize.y, out.halfSize.z}) > 0.0f;
    };
    if (const auto* sphere = rock.GetComponent<SphereColliderComponent>(); sphere && sphere->enabled && !sphere->isTrigger) {
        out.center = center(sphere->center);
        out.sphereRadius = sphere->radius * (std::max)({scale.x, scale.y, scale.z}) / half;
        return out.sphereRadius > 0.0f;
    }
    if (const auto* oriented = rock.GetComponent<BoxColliderComponent>(); oriented && oriented->enabled && !oriented->isTrigger) {
        return box(oriented->size, oriented->center, pose.worldRotation);
    }
    if (const auto* aligned = rock.GetComponent<AabbColliderComponent>(); aligned && aligned->enabled && !aligned->isTrigger) {
        return box(aligned->size, aligned->center, math::Quaternion::Identity());
    }
    return false;
}

bool CaptureObstacles(Scene& scene, const WaterfallComponent& waterfall, const Vector3& origin, float half,
    std::vector<asset::WaterfallFluidObstacle>& out)
{
    if (waterfall.fluidRocks.size() > 16) {
        return false;
    }
    for (const auto& reference : waterfall.fluidRocks) {
        if (!reference.IsAssigned()) {
            continue;
        }
        auto* rock = reference.Resolve(scene);
        asset::WaterfallFluidObstacle obstacle;
        if (!rock || !rock->activeInHierarchy() || !AddObstacle(*rock, origin, half, obstacle)) {
            return false;
        }
        out.push_back(obstacle);
    }
    return true;
}

void StampObstacles(InputStamp& stamp, const std::vector<asset::WaterfallFluidObstacle>& obstacles)
{
    stamp.Add(obstacles.size());
    for (const auto& rock : obstacles) {
        stamp.AddVector(rock.center);
        stamp.AddVector(rock.halfSize);
        stamp.AddFloat(rock.sphereRadius);
        stamp.AddFloat(rock.rotation.x);
        stamp.AddFloat(rock.rotation.y);
        stamp.AddFloat(rock.rotation.z);
        stamp.AddFloat(rock.rotation.w);
    }
}

void StampSettings(InputStamp& stamp, const WaterfallComponent& waterfall)
{
    stamp.AddFloat(HalfSize(waterfall));
    stamp.Add(waterfall.fluidGrid);
    stamp.Add(waterfall.fluidEmission);
    stamp.Add(waterfall.fluidFrames);
}

/// @brief 滝の落ち口 (lip) と着水点 (foot) の位置と落差。
struct CurtainFall {
    Vector3 lip; ///< 落ち口の中心。
    Vector3 foot; ///< 着水点の中心。
    float height = 0.0f; ///< 落差 [m]。
};

/// @brief 流入口の位置・速度・向き・幅を、水の落下時間と向きから決めて input へ入れる。
/// @note 位置は流体領域の半幅を 1 とする座標へ直す。速度は、落ちる前の水平方向と、落下による鉛直方向を合わせたもの。
/// @return 流入口が流体領域の外へ出るときは error を書いて false。
bool PlanInlet(const WaterfallGeometry& geometry, const CurtainFall& fall, const Vector3& origin, float half,
    asset::WaterfallFluidBakeInput& input, std::string& error)
{
    const Vector3& lip = fall.lip;
    const Vector3& foot = fall.foot;
    const float height = fall.height;
    // 流入口の位置を、水の落下時間と向きから決める。位置は流体領域の半幅を 1 とする座標へ直す。
    const float sourceHeight = (std::min)(height * 0.83f, half * 0.94f);
    const float approach = std::sqrt(1.0f - sourceHeight / height);
    const auto heading = Vector3{foot.x - lip.x, 0.0f, foot.z - lip.z};
    const float run = heading.Length();
    const auto forward = heading.NormalizedOr(Vector3::FORWARD);
    const auto aligned = [&](Vector3 tangent) {
        tangent.y = 0.0f;
        const auto normalized = tangent.NormalizedOr(forward);
        return Vector3::Dot(normalized, forward) > 0.05f ? normalized : forward;
    };
    const float travel = std::sqrt(2.0f * height / GRAVITY);
    const float launch = std::clamp(geometry.source.velocity.Length() * travel, run * 0.55f, run * 1.45f);
    const auto from = aligned(lip - Center(geometry.source.insideLeft, geometry.source.insideRight)) * launch;
    const auto to = aligned(Center(geometry.receiver.insideLeft, geometry.receiver.insideRight) - foot) * (2.0f * run - launch);
    const float t = geometry.rockAttached ? 1.0f - sourceHeight / height : approach;
    const float left = 1.0f - t, blend = t * t * (3.0f - 2.0f * t);
    auto inlet = lip + heading * blend + from * (t * left * left) - to * (t * t * left);
    inlet.y = foot.y + sourceHeight;
    input.inlet = (inlet - origin) / half;
    if (std::abs(input.inlet.x) > 0.88f || std::abs(input.inlet.z) > 0.88f) {
        error = "The incoming curtain is outside the fluid region. Increase its size.";
        return false;
    }
    // 流入の速度・向き・幅を決める。速度は、落ちる前の水平方向と、落下による鉛直方向を合わせたもの。
    input.inletVelocity = (heading * (6.0f * t * left) + from * (left * (1.0f - 3.0f * t))
        + to * (t * (3.0f * t - 2.0f))) / (travel * half);
    input.inletVelocity.y = -std::sqrt(2.0f * GRAVITY * (height - sourceHeight)) / half;
    input.inletAxis = Vector3::Lerp(geometry.source.right - geometry.source.left,
        geometry.receiver.right - geometry.receiver.left, blend).NormalizedOr(Vector3::RIGHT);
    const float edge = 0.93f - (std::max)(std::abs(input.inlet.x), std::abs(input.inlet.z));
    const float width = std::lerp((geometry.source.right - geometry.source.left).Length(),
        (geometry.receiver.right - geometry.receiver.left).Length(), blend);
    input.inletHalfWidth = std::clamp(width * 0.5f / half, 0.025f, (std::max)(edge, 0.025f));
    return true;
}

/// @brief 領域の格子点ごとに地形の高さを標本化して、流体の地面として input へ入れ、署名へ混ぜる。
void SampleFluidGround(Scene& scene, const Vector3& origin, float half, asset::WaterfallFluidBakeInput& input,
    InputStamp& stamp)
{
    const auto terrains = scene.GetEntities<TerrainComponent>();
    input.ground.reserve(static_cast<std::size_t>(input.grid * input.grid));
    for (int z = 0; z < input.grid; ++z)
        for (int x = 0; x < input.grid; ++x) {
            const float worldX = origin.x + half * (2.0f * x / (input.grid - 1) - 1.0f);
            const float worldZ = origin.z + half * (2.0f * z / (input.grid - 1) - 1.0f);
            float heightSample = -2.0f;
            for (auto id : terrains) {
                const auto* tile = scene.GetGameObject(id);
                const auto* terrain = scene.GetComponent<TerrainComponent>(id);
                TerrainSurfaceSample sample;
                if (tile && tile->activeInHierarchy() && terrain->enabled
                    && TrySampleTerrainWorld(*terrain, tile->transform, worldX, worldZ, sample)) {
                    heightSample = (std::max)(heightSample, (sample.position.y - origin.y) / half);
                }
            }
            input.ground.push_back(heightSample);
            stamp.AddFloat(heightSample);
        }
}

bool Capture(Scene& scene, const WaterfallComponent& waterfall, const WaterfallGeometry& geometry,
    asset::WaterfallFluidBakeInput& out, std::string& error)
{
    // 滝の落差と格子・粒子・フレーム数を、許容範囲へ丸めて決める。落差が範囲外なら失敗にする。
    asset::WaterfallFluidBakeInput input;
    const float half = HalfSize(waterfall);
    CurtainFall fall;
    fall.lip = Center(geometry.source.left, geometry.source.right);
    fall.foot = Center(geometry.receiver.left, geometry.receiver.right);
    fall.height = fall.lip.y - fall.foot.y;
    if (!std::isfinite(fall.height) || fall.height < 0.3f || fall.height > 2000.0f
        || !std::isfinite((fall.lip - fall.foot).LengthSq())) {
        error = "The fluid bake needs a valid downhill connection.";
        return false;
    }
    const auto origin = PatchOrigin(geometry, half);
    input.grid = std::clamp(waterfall.fluidGrid, 24, 64);
    input.particlesPerSecond = std::clamp(waterfall.fluidEmission, 100, 3000);
    input.frameCount = std::clamp(waterfall.fluidFrames, 8, 120);
    input.gravity = GRAVITY / half;
    input.receiverHeight = (fall.foot.y - origin.y) / half;
    if (!PlanInlet(geometry, fall, origin, half, input, error)) {
        return false;
    }
    // 障害物の岩を集める。
    if (!CaptureObstacles(scene, waterfall, origin, half, input.obstacles)) {
        error = "Assign up to 16 active rocks with an enabled Sphere, Box, or AABB collider.";
        return false;
    }

    // 入力の内容から署名 (stamp) を作り、ベイク結果が古くなったかを判定できるようにする。
    InputStamp stamp;
    StampSettings(stamp, waterfall);
    stamp.AddVector(origin);
    stamp.AddVector(input.inlet);
    stamp.AddVector(input.inletVelocity);
    stamp.AddVector(input.inletAxis);
    stamp.AddFloat(input.inletHalfWidth);
    StampObstacles(stamp, input.obstacles);
    SampleFluidGround(scene, origin, half, input, stamp);
    input.stamp = stamp.value;
    out = std::move(input);
    error.clear();
    return true;
}

GameObject* MakeFluidPart(Scene& scene, GameObject& owner, WaterfallComponent& waterfall, const Vector3& origin)
{
    auto* part = scene.TryCreateGameObject("Waterfall 3D Fluid");
    if (!part) {
        return nullptr;
    }
    part->SetRuntimeGenerated(true);
    part->SetParent(owner);
    part->layer = owner.layer;
    SetWorldPose(*part, origin, math::Quaternion::Identity(), Vector3::ONE);
    part->AddComponent<WaterfallPart>({FLUID_PART});
    part->AddComponent<MeshRenderer>().castShadows = false;
    part->AddComponent<ProceduralMeshComponent>().materialPath = SURFACE_MATERIAL;
    waterfall.parts[FLUID_PART] = part->GetID();
    return part;
}
} // namespace

bool CaptureWaterfallFluidBake(Scene& scene, GameObject& owner, asset::WaterfallFluidBakeInput& out, std::string& error)
{
    WaterfallGeometry geometry;
    if (!ResolveWaterfallGeometry(scene, owner, geometry)) {
        error = "Connect an upstream Spline River and receiving water surface before baking.";
        return false;
    }
    return Capture(scene, *owner.GetComponent<WaterfallComponent>(), geometry, out, error);
}

namespace {
/// @brief 流体の表示用のパーツがあれば非表示にする。
void HideFluidPart(GameObject* part)
{
    if (part) {
        part->SetActive(false);
    }
}

/// @brief 入力の署名 (地形・設定・障害物) を作り、変わっていれば再生中のクリップを読み直す。
/// @note 入力を取り込めなければ fluidLoadFailed を立て、理由を fluidStatus へ書く。
void RefreshFluidClip(Scene& scene, WaterfallComponent& waterfall, GameObject* part,
    std::uint64_t terrainRevision, bool waterChanged)
{
    const float half = HalfSize(waterfall);
    const auto origin = PatchOrigin(waterfall.geometry, half);
    InputStamp revision;
    revision.Add(terrainRevision);
    StampSettings(revision, waterfall);
    std::vector<asset::WaterfallFluidObstacle> obstacles;
    const bool validObstacles = CaptureObstacles(scene, waterfall, origin, half, obstacles);
    revision.Add(validObstacles);
    StampObstacles(revision, obstacles);
    const auto assets = asset::AssetDatabase::Revision();
    if (!(waterChanged || waterfall.playingFluidClip != waterfall.fluidClip || revision.value != waterfall.fluidInputRevision
        || (waterfall.fluidLoadFailed && assets != waterfall.fluidAssetRevision))) {
        return;
    }
    HideFluidPart(part);
    waterfall.playingFluidClip = waterfall.fluidClip;
    waterfall.fluidInputRevision = revision.value;
    waterfall.fluidAssetRevision = assets;
    // 実行中かもしれない前のクリップ向けのジョブを捨てる。future を破棄してもジョブ自体は止まらず、ワーカーが最後まで走って結果が捨てられる (packaged_task の future はデストラクターで待たないので、メインスレッドは止まらない)。
    // 古いクリップの結果が新しいクリップのフレームとして混ざらないよう、ここで受け取り口を空にする。
    waterfall.fluidFrameJob = {};
    waterfall.fluidFrame = -1;
    waterfall.fluidFrameCount = 0;
    waterfall.fluidTime = 0.0f;
    waterfall.resolvedFluidPath = asset::ResolveAssetPath(waterfall.fluidClip);
    asset::WaterfallFluidBakeInput input;
    waterfall.fluidLoadFailed = !Capture(scene, waterfall, waterfall.geometry, input, waterfall.fluidStatus)
        || waterfall.resolvedFluidPath.empty();
    if (waterfall.fluidLoadFailed) {
        if (waterfall.fluidStatus.empty()) {
            waterfall.fluidStatus = "3D fluid clip is missing.";
        }
        return;
    }
    waterfall.fluidStamp = input.stamp;
    waterfall.fluidStatus = "Loading 3D fluid clip...";
}

/// @brief 読み込んだフレームの頂点と添字を、液面のメッシュへ書き込む。
void WriteFluidFrame(GameObject& part, const asset::WaterfallFluidFrame& frame, float half)
{
    // 呼ばれるスレッド: メインスレッドのみ。ProceduralMeshComponent の builder はレンダリング側へ渡る前の作業用バッファで、書き換えてよいのは更新中のメインスレッドだけ。
    // dirty を立てると、描画用の抽出 (Extraction) がメッシュを再アップロードする。frame 自体はワーカーから受け取り済みの自分のコピーなので、ここでの読み取りは競合しない。
    auto& mesh = *part.GetComponent<ProceduralMeshComponent>();
    mesh.builder.Clear();
    mesh.builder.Reserve(frame.vertices.size(), frame.indices.size());
    for (const auto& v : frame.vertices) {
        mesh.builder.AddVertex(v.position * half, v.normal, {v.position.x * 0.5f + 0.5f, v.position.y * 0.5f + 0.5f},
            {0.0f, 0.0f, v.coverage, 2.0f});
    }
    mesh.builder.Indices().assign(frame.indices.begin(), frame.indices.end());
    mesh.dirty = MeshDirty::All;
    part.GetComponent<WaterfallPart>()->pendingFarIndexStart = std::numeric_limits<std::uint32_t>::max();
}

/// @brief フレームの読み込みジョブが完了していれば結果を受け取り、液面のメッシュへ反映する。まだなら待たない。
/// @return 続けて次のフレームを要求してよいなら true。ジョブが未完了・フレームが壊れている・パーツを作れないときは false。
bool ReceiveFluidFrame(Scene& scene, GameObject& owner, WaterfallComponent& waterfall, GameObject*& part)
{
    // 呼ばれるスレッド: メインスレッド (シーン更新の中)。スレッドをまたいで共有するのは waterfall.fluidFrameJob (std::future) だけ。
    // future は「別のスレッドが後で書き込む 1 件の結果を、受け取り側が 1 回だけ取り出す箱」。書き込み側 (TaskSystem のワーカー) と読み取り側 (ここ) の同期は future の内部が担う。
    // そのためロックは要らず、ワーカーが書いた frame の中身は、get() が戻った時点で完全に見える (happens-before: 書き込みが読み取りより先に起きたと保証される関係)。
    // 用語: valid() は「未取得の結果を持っているか」。Submit した後・get() する前だけ true になる。
    // ジョブが無い (まだ何も要求していない、または受け取り済み) ときは、次のフレームを要求してよいので true を返す。
    if (!waterfall.fluidFrameJob.valid()) {
        return true;
    }
    // 待ち時間 0 の wait_for は「完了しているかの確認」だけで、眠らない。
    // ここで get() を呼ぶとワーカーの読み込み完了までメインスレッドが止まりフレームが落ちるので、未完了なら今フレームは諦めて次フレームに再確認する (ポーリング)。
    // 起こす側は存在しない。ワーカーが結果を書き終えたとき future の状態が ready になり、次にここへ来たメインスレッドがそれを見るだけ。
    if (waterfall.fluidFrameJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return false;
    }
    // 読み込みが終わったフレームを受け取る。壊れていれば非表示にして失敗を記録する。
    // ready を確認済みなので get() は待たずに戻る。結果は frame へ移動され、future は無効 (valid() が false) に戻る。
    // この時点からジョブの結果はメインスレッドだけが持つ。ワーカー側はもう触らないので、以降のメッシュ書き込みにロックは不要。
    // ワーカー側で例外が出たら get() がここへ再送する。LoadWaterfallFluidFrame は失敗を bool と frame.frame < 0 で表す作りで、通常は投げない。
    const auto frame = waterfall.fluidFrameJob.get();
    if (frame.frame < 0) {
        HideFluidPart(part);
        waterfall.fluidLoadFailed = true;
        waterfall.fluidStatus = "3D fluid clip is missing, invalid, or out of date. Bake it again.";
        return false;
    }
    // 液面のメッシュ用のパーツを用意する。シーンの空きが無ければ状態に記録する。
    const float half = HalfSize(waterfall);
    const auto origin = PatchOrigin(waterfall.geometry, half);
    if (!part) {
        part = MakeFluidPart(scene, owner, waterfall, origin);
    }
    if (!part) {
        waterfall.fluidStatus = "Insufficient scene capacity for the 3D liquid surface.";
        return false;
    }
    // パーツを配置し、フレームの頂点と添字をメッシュへ書き込む。
    part->SetActive(true);
    part->layer = owner.layer;
    SetWorldPose(*part, origin, math::Quaternion::Identity(), Vector3::ONE);
    WriteFluidFrame(*part, frame, half);
    // 再生中のフレームの情報を記録する。
    waterfall.fluidFrame = frame.frame;
    waterfall.fluidFrameCount = frame.frameCount;
    waterfall.fluidFps = frame.framesPerSecond;
    waterfall.fluidStatus = "Playing baked 3D fluid";
    return true;
}

}

void UpdateWaterfallFluid(Scene& scene, GameObject& owner, WaterfallComponent& waterfall,
    std::uint64_t terrainRevision, bool waterChanged, float dt)
{
    // 呼ばれるスレッド: メインスレッド (滝コンポーネントの更新)。ここで WaterfallComponent を触るのはメインスレッドだけで、ワーカーとの接点は末尾の TaskSystem::Submit と fluidFrameJob の受け取りだけ。
    // 流れ: 要求の確認 → クリップ更新の判定 → 前回のジョブの受け取り → 次フレームのジョブ投入。ジョブは常に最大 1 本しか走らせず、完了を受け取るまで次を投げない。
    // 流体の表示用のパーツを取り、要求が無いか、クリップが未設定のときは非表示にする。
    auto* part = scene.GetGameObject(waterfall.parts[FLUID_PART]);
    // fluidViewDemand は、描画の抽出段 (RequestWaterfallFluidForView) が書き、ここ (シーン更新) が読んで下ろす非 atomic の bool。同時に走らない前提で成り立つ。理由は RequestWaterfallFluidForView の冒頭を参照。
    const bool requested = std::exchange(waterfall.fluidViewDemand, false);
    if (waterfall.fluidClip.empty()) {
        HideFluidPart(part);
        waterfall.playingFluidClip.clear();
        waterfall.fluidStatus.clear();
        return;
    }
    if (!requested) {
        HideFluidPart(part);
        // 更新を延期した場合も、パッチがビュー内へ戻ったときに接続を照合する。
        if (waterChanged) {
            waterfall.playingFluidClip.clear();
        }
        return;
    }
    RefreshFluidClip(scene, waterfall, part, terrainRevision, waterChanged);
    if (waterfall.fluidLoadFailed) {
        return;
    }
    // 読み込み済みのフレームがあれば、表示用のパーツを有効にする。
    if (part && waterfall.fluidFrame >= 0) {
        part->SetActive(true);
    }
    // 再生時間を進め、クリップの長さでループさせる。
    if (waterfall.fluidFrameCount > 0 && std::isfinite(dt) && dt > 0.0f) {
        waterfall.fluidTime = std::fmod(waterfall.fluidTime + dt,
            static_cast<float>(waterfall.fluidFrameCount) / waterfall.fluidFps);
    }
    if (!ReceiveFluidFrame(scene, owner, waterfall, part)) {
        return;
    }
    // 経過時間から次に読むフレームを決め、変わっていれば非同期で読み込む。
    const int request = waterfall.fluidFrameCount > 0
        ? (std::min)(static_cast<int>(waterfall.fluidTime * waterfall.fluidFps), waterfall.fluidFrameCount - 1) : 0;
    if (request == waterfall.fluidFrame) {
        return;
    }
    // 読み込みをワーカーへ渡す。ラムダは path・stamp・request を値でコピーして持つので、ワーカーが走る間にメインスレッドが waterfall の文字列を書き換えても競合しない。
    // 参照 (waterfall など) を捕まえないのが重要。ジョブが走る時点でシーンが破棄・変更されている可能性があり、参照を持つと寿命切れの参照を読む。
    // 戻り値の frame は future を通じてメインスレッドへ渡る (ReceiveFluidFrame が受け取る)。
    waterfall.fluidFrameJob = TaskSystem::Submit([path = waterfall.resolvedFluidPath, stamp = waterfall.fluidStamp, request] {
        asset::WaterfallFluidFrame frame;
        static_cast<void>(asset::LoadWaterfallFluidFrame(path, stamp, request, frame));
        return frame;
    });
}

void RequestWaterfallFluidForView(Scene& scene, const renderer::Camera& camera, const math::Frustum& frustum, int height)
{
    // 呼ばれるスレッド: RenderSystem の抽出段 (スキニングの直後) から。シーン更新 (UpdateWaterfallFluid) と同時には走らない前提で、スレッド間の共有は無く、各滝へ「この画面で流体が見えるか」の要求フラグ (fluidViewDemand) を立てるだけ。
    // フラグは次の UpdateWaterfallFluid が std::exchange で読んで下ろす。書き手と読み手が同時に走らない (順番に呼ばれる) ので atomic にしていない。もし別スレッドで並走させるなら atomic か同期が要る。
    // 同時に走らないことの確認 (2026-12-10 に呼び出し元を調べた結果): 書き手は RenderSystem.cpp のビュー描画 (RequestWaterfallFluidForView の呼び出し) で、Rendering 配下にはビューの抽出を別スレッドへ流す処理 (TaskSystem・async・jthread) が無く、1 フレームの描画は呼び出したスレッドの上で直列に進む。
    // 読み手は SystemScheduler の Phase (RuntimeMeshSystem 経由) で、Phase は描画より前に直列に終わる (SystemScheduler::Update の説明を参照)。ワーカーで走るバッチはあっても、同じ Phase の中だけで、描画のビュー処理とは重ならない。
    // この前提を崩す変更 (描画の並列化、シーン更新と描画の重ね合わせ) を入れるときは、WaterfallComponent::fluidViewDemand を std::atomic<bool> にして、ここの書き込みと UpdateWaterfallFluid の std::exchange の両方の順序 (relaxed で足りる、ほかのデータの可視性を担わない) を決める。
    // 実行時の確認は入れていない: 読み手の Phase のシステムはワーカー上でも走りうるため「メインスレッド限定」の assert は誤りになり、スレッド ID を比べる既存の共通の仕組み (Core・Engine のヘッダーを検索したが無し) も無い。
    const float projection = std::abs(camera.GetProjectionMatrix().m[1][1]) * static_cast<float>(height);
    for (const auto id : scene.GetEntities<WaterfallComponent>()) {
        auto& waterfall = *scene.GetComponent<WaterfallComponent>(id);
        if (waterfall.fluidViewDemand || waterfall.fluidClip.empty() || !waterfall.prepared || !waterfall.valid) {
            continue;
        }
        const float half = HalfSize(waterfall);
        const float radius = half * 1.733f;
        const auto center = PatchOrigin(waterfall.geometry, half);
        const float depth = IsOrthographicProjection(camera.m_projection) ? 1.0f
            : (std::max)(Vector3::Dot(center - camera.m_position, camera.GetForward()) - radius, camera.m_near);
        waterfall.fluidViewDemand = radius * projection >= depth * 80.0f && frustum.IntersectsSphere(center, radius);
    }
}
} // namespace fbzz::scene
