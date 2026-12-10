/// @file    VolumeFlipbookFluid.cpp
/// @brief   3D 流体 → Volume Flipbook Baker の入力への変換と、裏で 1 コマずつ解くストリーム
/// @author  Hasegawa Jin
/// @date    2026-09-11
#include <Engine/Fluid/Flipbook/VolumeFlipbookFluid.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace fbzz::asset {

namespace {

constexpr int MIN_STREAM_RESOLUTION = 8;
constexpr int MAX_STREAM_RESOLUTION = 128;
constexpr float MIN_FRAME_SECONDS = 1.0e-4f;
constexpr int MAX_STREAM_SUBSTEPS = 16;
constexpr float MIN_TEMPERATURE_FOR_NORMALIZATION = 1.0e-4f;

/// @brief 周囲のセルに粒子の量、色、速度を加算する。中心と半径はセル単位。
void AccumulateLiquidParticle(const fluid::FluidLiquidSolver::Particle& particle, const math::Vector3& center,
    float radius, float amount, PackedFluidVolume& volume, std::vector<float>& weights)
{
    const int resolution = volume.resolution;
    const int minX = (std::max)(0, static_cast<int>(std::floor(center.x - radius)));
    const int maxX = (std::min)(resolution - 1, static_cast<int>(std::ceil(center.x + radius)));
    const int minY = (std::max)(0, static_cast<int>(std::floor(center.y - radius)));
    const int maxY = (std::min)(resolution - 1, static_cast<int>(std::ceil(center.y + radius)));
    const int minZ = (std::max)(0, static_cast<int>(std::floor(center.z - radius)));
    const int maxZ = (std::min)(resolution - 1, static_cast<int>(std::ceil(center.z + radius)));
    const float inverseRadius = 1.0f / radius;
    for (int z = minZ; z <= maxZ; ++z) {
        for (int y = minY; y <= maxY; ++y) {
            for (int x = minX; x <= maxX; ++x) {
                const float dx = (static_cast<float>(x) - center.x) * inverseRadius;
                const float dy = (static_cast<float>(y) - center.y) * inverseRadius;
                const float dz = (static_cast<float>(z) - center.z) * inverseRadius;
                const float normalizedDistanceSquared = dx * dx + dy * dy + dz * dz;
                if (normalizedDistanceSquared >= 1.0f) {
                    continue;
                }
                const float kernel = 1.0f - normalizedDistanceSquared;
                const float falloff = kernel * kernel * kernel * amount;
                const std::size_t index = static_cast<std::size_t>(x)
                    + static_cast<std::size_t>(resolution) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(resolution) * z);
                volume.medium[index].x += falloff;
                volume.medium[index].z += falloff * particle.colorKey;
                volume.velocity[index].x += falloff * particle.vx;
                volume.velocity[index].y += falloff * particle.vy;
                volume.velocity[index].z += falloff * particle.vz;
                weights[index] += falloff;
            }
        }
    }
}

} // namespace

void PackFluidVolume(const fluid::FluidGasSolver& solver, const FluidVolumeScale& scale, PackedFluidVolume& out)
{
    const int n = solver.SizeX();
    const std::size_t cells = static_cast<std::size_t>(n) * static_cast<std::size_t>(n) * static_cast<std::size_t>(n);
    const std::vector<float>& density = solver.Density();
    const std::vector<float>& temperature = solver.Temperature();
    const std::vector<float>& vx = solver.VelocityX();
    const std::vector<float>& vy = solver.VelocityY();
    const std::vector<float>& vz = solver.VelocityZ();
    const std::vector<float>& colorKey = solver.ColorKey();
    if (n <= 0 || solver.SizeY() != n || solver.SizeZ() != n || density.size() < cells || temperature.size() < cells
        || vx.size() < cells || vy.size() < cells || vz.size() < cells) {
        out.resolution = 0;
        out.medium.clear();
        out.velocity.clear();
        return;
    }

    out.resolution = n;
    out.medium.resize(cells);
    out.velocity.resize(cells);
    const bool hasKey = colorKey.size() >= cells;
    for (std::size_t i = 0; i < cells; ++i) {
        out.medium[i] = { (std::max)(density[i], 0.0f) * scale.density,
                          (std::max)(temperature[i], 0.0f) * scale.temperature,
                          hasKey ? colorKey[i] : 0.0f, 0.0f };
        out.velocity[i] = { vx[i], vy[i], vz[i], 0.0f };
    }
}

void PackLiquidVolume(const fluid::FluidLiquidSolver& solver, int resolution, float radiusScale, float lifetime,
                      PackedFluidVolume& out)
{
    constexpr int MAX_LIQUID_VOLUME_RESOLUTION = 256;
    const int n = std::clamp(resolution, 1, MAX_LIQUID_VOLUME_RESOLUTION);
    const std::size_t cells = static_cast<std::size_t>(n) * static_cast<std::size_t>(n) * static_cast<std::size_t>(n);
    out.resolution = n;
    out.medium.assign(cells, { 0.0f, 0.0f, 0.0f, 0.0f });
    out.velocity.assign(cells, { 0.0f, 0.0f, 0.0f, 0.0f });
    std::vector<float> weights(cells, 0.0f);

    // bake 空間 [-1,1] の 1 辺を n セルに割る。セル中心は (i + 0.5) / n * 2 - 1。
    constexpr float INVERSE_BAKE_EXTENT = 0.5f;
    constexpr float MIN_RADIUS_SCALE = 0.5f;
    constexpr float CELL_CENTER_OFFSET = 0.5f;
    const float cellsPerUnit = static_cast<float>(n) * INVERSE_BAKE_EXTENT;
    const float radius = solver.ParticleRadius() * (std::max)(radiusScale, MIN_RADIUS_SCALE);
    // 低い解像度 (プレビューや 16³) では粒子がセルより小さく、そのまま塗ると 1 セルにも
    //       届かず液体が丸ごと消えるため、半径をセル 1 つ分弱まで広げ、広げた分だけ量を
    //       減らして体積を保つ。
    constexpr float MIN_SPLAT_CELLS = 0.75f;
    for (const fluid::FluidLiquidSolver::Particle& particle : solver.Particles()) {
        // 寿命がある飛沫は細りながら消える。いきなり消すとコマ間でポツポツ抜けて見える (2D と同じ)。
        const float life = lifetime > 0.0f ? std::clamp(1.0f - particle.age / lifetime, 0.0f, 1.0f) : 1.0f;
        if (life <= 0.0f) {
            continue;
        }
        const float trueRadius = radius * std::sqrt(life) * cellsPerUnit;
        const float splatRadius = (std::max)(trueRadius, MIN_SPLAT_CELLS);
        const float shrink = trueRadius / splatRadius;
        const float amount = shrink * shrink * shrink;
        const math::Vector3 center{
            (particle.x + 1.0f) * cellsPerUnit - CELL_CENTER_OFFSET,
            (particle.y + 1.0f) * cellsPerUnit - CELL_CENTER_OFFSET,
            (particle.z + 1.0f) * cellsPerUnit - CELL_CENTER_OFFSET,
        };
        AccumulateLiquidParticle(particle, center, splatRadius, amount, out, weights);
    }
    for (std::size_t i = 0; i < cells; ++i) {
        // 量を減らした粒の縁は重みが極小になる。閾値で切ると «密度はあるのに液体でないセル» ができる。
        if (weights[i] <= 0.0f) {
            continue;
        }
        out.medium[i].w = 1.0f;
        const float inverse = 1.0f / weights[i];
        out.medium[i].z = std::clamp(out.medium[i].z * inverse, 0.0f, 1.0f);
        out.velocity[i].x *= inverse;
        out.velocity[i].y *= inverse;
        out.velocity[i].z *= inverse;
    }
}

float FluidRecipeTemperatureScale(const fluid::FluidRecipe& recipe)
{
    float peak = 0.0f;
    for (const fluid::FluidSource& source : recipe.sources) {
        if (source.enabled) {
            peak = (std::max)(peak, source.temperature);
        }
    }
    return peak > MIN_TEMPERATURE_FOR_NORMALIZATION ? 1.0f / peak : 1.0f;
}

FluidVolumeStream::~FluidVolumeStream()
{
    Close();
}

bool FluidVolumeStream::Open(const fluid::FluidRecipe& recipe, int resolution, float frameDt, float densityScale,
                             std::string& outError)
{
    Close();
    m_recipe = recipe;
    m_resolution = std::clamp(resolution, MIN_STREAM_RESOLUTION, MAX_STREAM_RESOLUTION);
    m_stepPlan.frameDt = (std::max)(frameDt, MIN_FRAME_SECONDS);
    m_stepPlan.substeps = std::clamp(recipe.output.substeps, 1, MAX_STREAM_SUBSTEPS);
    m_stepPlan.warmupFrames = fluid::FluidWarmupFrames(recipe.output.warmup, m_stepPlan.frameDt);
    m_scale.density = (std::max)(densityScale, 0.0f);
    m_scale.temperature = FluidRecipeTemperatureScale(recipe);
    if (IsLiquidKind(recipe.kind)) {
        m_liquid = std::make_unique<fluid::FluidLiquidSolver>();
        m_liquidRadiusScale = recipe.render.liquidRadiusScale;
        m_liquidLifetime = recipe.liquid.particleLifetime;
    } else {
        m_solver = std::make_unique<fluid::FluidGasSolver>();
    }
    m_advancedFrames = -1;
    (void)outError;
    return true;
}

void FluidVolumeStream::Cancel() noexcept
{
    // 走っているワーカーへ「途中でやめて」と伝える。待たない。
    // 呼ばれるスレッド: メインスレッド (ソルバーの切り替え・終了処理・デストラクターの Close から)。
    // 立てるフラグは Request ごとに作る shared_ptr の atomic<bool>。ワーカー側は SolveFrame のサブステップごとに読む。
    // 合図だけを運び、フラグの前後で他のデータを受け渡さないので memory_order_relaxed (原子性だけ必要) で足りる。
    // ワーカーが気付くのが少し遅れても、次のサブステップで止まるだけで害は無い。
    // @see https://en.cppreference.com/w/cpp/atomic/memory_order std::memory_order
    // noexcept にしているのは、デストラクターから呼ばれる Close の途中で例外が飛んで終了処理が壊れるのを防ぐため。
    if (m_cancel) {
        m_cancel->store(true, std::memory_order_relaxed);
    }
}

void FluidVolumeStream::Close()
{
    // ワーカーを止めて、ソルバーを破棄する。デストラクターもここを通る。
    // 呼ばれるスレッド: メインスレッド (Request / Poll と同じスレッド。この 3 つは同じスレッドからだけ呼ぶ約束なので、m_job にロックは要らない)。
    // 順序が大事: 先にワーカーを止めて終わるのを待ち、その後でソルバーを reset する。ワーカーは SolveFrame の中で m_solver / m_liquid を使っているので、逆にすると、ワーカーが解放済みのソルバーを触る (use-after-free)。
    // 用語: join に相当する待ちは future::wait。std::async が返した future は、ワーカーが終わるまで wait で眠って待つ。
    // 1. 中止の合図を出す。96^3 の 1 コマは数秒かかるので、合図なしで待つと終了のたびに UI が止まる。サブステップの境目で気付いたワーカーが空のボリュームを返して終わる。
    Cancel();
    if (m_job.valid()) {
        // 2. ワーカーの終了を待つ。待ちを起こすのはワーカーの終了そのもの (future の状態が ready になる)。これが済むまでは m_solver などを触ってはいけない。
        // wait が返った時点で、ワーカーが行ったソルバーへの書き込みは全てこのスレッドから見える (future による happens-before)。
        m_job.wait();
    }
    // 3. 結果 (空のボリューム) は使わず、future を空にして valid() を false に戻す。以降 Request を受け付ける。
    m_job = {};
    m_cancel.reset();
    m_solver.reset();
    m_liquid.reset();
    m_advancedFrames = -1;
}

bool FluidVolumeStream::Request(int frame)
{
    // frame コマ目の計算をワーカーへ頼む。待たずにすぐ戻る。結果は Poll で受け取る。
    // 呼ばれるスレッド: メインスレッド。ワーカーを起動する側なので、ここから先 SolveFrame が別のスレッドで走る。
    // m_job.valid() が true の間は、ワーカーが m_solver / m_liquid / m_advancedFrames を触っている最中。そのため何もせず false を返す。これが「同時に 1 本のワーカーしか走らせない」ことを保証し、ソルバーにロックが要らない理由になっている。
    if (!IsOpen() || m_job.valid()) {
        return false;
    }
    frame = (std::max)(frame, 0);
    const bool restart = m_advancedFrames < 0 || frame + 1 < m_advancedFrames;
    // 旗をコマごとに作り直す。前のコマへの Cancel が次のコマまで残って «頼んだそばから畳まれる» のを防ぐ。
    // 中止の旗は shared_ptr にして、メインスレッド (m_cancel) とワーカー (ラムダが値で持つ) の両方が持つ。
    // 先に片方が Close などで m_cancel を reset しても、ワーカーが持つ側が生きているので、旗が解放済みメモリにならない (寿命は参照が残る限り延びる)。
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    m_cancel = cancel;
    // ワーカーを起動する。std::launch::async は「必ず新しいスレッドで今すぐ動かす」指定 (指定を省くと呼び出しが遅延実行になり得る)。
    // TaskSystem のプールを使わず専用のスレッドにしているのは、1 コマが数秒かかり、プールのワーカーを長く占有して他のジョブ (アセット読み込み等) を止めてしまうため。
    // ラムダは this を持つ。this が生きている間は m_job.wait() で必ず待つ (Close とデストラクター) ので、ワーカーが破棄済みのオブジェクトを触ることは無い。
    // frame と restart は値のコピーで、メインスレッドが後で何を変えても影響を受けない。
    // @see https://en.cppreference.com/w/cpp/thread/async std::async
    m_job = std::async(std::launch::async, [this, frame, restart, cancel]() {
        // このスレッドを TaskSystem に「外部ワーカー」として登録する。スレッド数の統計や、ワーカーでしてはいけない処理の検査が、このスレッドも対象にできるようにするため。スコープを抜けると登録が外れる。
        TaskSystem::ExternalWorkerScope workerScope(TaskSystem::ExternalWorkerCategory::VolumeFluid);
        return SolveFrame(frame, restart, *cancel);
    });
    return true;
}

void FluidVolumeStream::ResetSolver()
{
    // ソルバーを初期状態へ戻す。呼ばれるスレッド: ワーカー (SolveFrame の restart 時)。
    // m_advancedFrames を最初に -1 へ書くのは、この後ウォームアップ中に中止されても「再開点は無効」と記録を残すため。メインスレッドはワーカーが走っている間これを読まないので、atomic は不要。
    m_advancedFrames = -1;
    if (m_liquid) {
        m_liquid->Reset(m_recipe, /*volumetric=*/true);
        return;
    }
    m_solver->Reset(m_recipe, m_resolution, m_resolution, m_resolution);
}

PackedFluidVolume FluidVolumeStream::SolveFrame(int frame, bool restart, const std::atomic<bool>& cancelled)
{
    // 要求されたコマまでソルバーを進め、結果をボリュームへ詰めて返す。
    // 呼ばれるスレッド: Request が起動したワーカー (std::async のスレッド)。同時に走るワーカーは 1 本だけ。
    // 触るメンバー (m_solver・m_liquid・m_advancedFrames・m_stepPlan など) は、ワーカーが走っている間はこのスレッドだけが触る。メインスレッドは Request を拒否し Poll で wait_for(0) するだけなので、ロックは要らない。
    // 共有しているのは cancelled フラグだけ。結果は戻り値として future を通してメインスレッドへ渡る。
    // 1 サブステップぶんソルバーを進める。TryAdvanceFluidFrames が積分の細かい刻みごとに呼ぶ。
    // ここで cancelled を確認するので、サブステップ 1 回ぶん (最悪でも数百ミリ秒) の遅れで停止要求に応えられる。false を返すと、呼ぶ側が計算を打ち切る。
    const auto advanceStep = [this, &cancelled](float stepDt) {
        // 中止の旗の読み取り。メインスレッドの Cancel が立てる。合図だけを運ぶので relaxed で足りる (理由は Cancel を参照)。
        if (cancelled.load(std::memory_order_relaxed)) {
            return false;
        }
        if (m_liquid) {
            m_liquid->Advance(stepDt);
        } else {
            m_solver->Advance(stepDt);
        }
        return true;
    };

    if (restart) {
        // 初期状態へ戻したら、ウォームアップを終えるまで再開点を確定しない。
        // 前のコマより手前へ戻る要求、または最初の要求。これまでの計算結果は使えないので、初期状態から数え直す。
        ResetSolver();
        if (!fluid::TryAdvanceFluidFrames(m_stepPlan, m_stepPlan.warmupFrames, advanceStep)) {
            return {};
        }
        m_advancedFrames = 0;
    }

    // 要求したコマを解き切った場合だけ再開点を更新する。
    const int targetFrames = frame + 1;
    if (!fluid::TryAdvanceFluidFrames(m_stepPlan, targetFrames - m_advancedFrames, advanceStep)) {
        // 中止されたか途中で失敗した。ソルバーの内部状態は中途半端なので、再開点を無効にして、次の Request で頭から解き直させる。
        m_advancedFrames = -1;
        return {};
    }
    m_advancedFrames = targetFrames;

    // ここから先は中止されない短い処理 (格子への詰め込み)。volume はこのスレッドのローカル変数で、return した時点で future に移動され、以降は受け取った側だけが持つ。
    PackedFluidVolume volume;
    if (m_liquid) {
        PackLiquidVolume(*m_liquid, m_resolution, m_liquidRadiusScale, m_liquidLifetime, volume);
    } else {
        PackFluidVolume(*m_solver, m_scale, volume);
    }
    volume.frame = frame;
    return volume;
}

bool FluidVolumeStream::Poll(PackedFluidVolume& out)
{
    // ワーカーの結果が出ていれば out へ受け取る。待たない。
    // 呼ばれるスレッド: メインスレッド (毎フレームのポーリング)。
    // 起こす仕組みは使わない。ワーカーが終わると future が ready になり、次にここへ来たメインスレッドがそれを見つける。
    // 待ち時間 0 の wait_for は「終わっているか」の確認だけで、眠らない。未完了のまま get() を呼ぶと、数秒かかる計算の間メインスレッドが止まってフレームが落ちる。
    if (!m_job.valid() || m_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return false;
    }
    // ready を確認済みなので get() は待たずに戻る。結果が移動され、future は無効 (valid() が false) になって、次の Request を受け付けられるようになる。
    // この時点でワーカーはもう終わっている。ソルバーの状態は再びメインスレッドだけが触れる (次の Request まで誰も触らない)。
    PackedFluidVolume volume = m_job.get();
    // 畳まれたワーカーの空手形。out を潰すと今出している絵まで消える。
    if (volume.frame < 0) {
        return false;
    }
    out = std::move(volume);
    return true;
}

} // namespace fbzz::asset
