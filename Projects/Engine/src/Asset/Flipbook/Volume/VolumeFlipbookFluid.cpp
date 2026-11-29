/// @file    VolumeFlipbookFluid.cpp
/// @brief   3D 流体 → Volume Flipbook Baker の入力への変換と、裏で 1 コマずつ解くストリーム
/// @author  Hasegawa Jin
/// @date    2026-09-11
#include <Engine/Asset/Flipbook/Volume/VolumeFlipbookFluid.hpp>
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
    if (recipe.kind == fluid::FluidKind::Liquid) {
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
    if (m_cancel) {
        m_cancel->store(true, std::memory_order_relaxed);
    }
}

void FluidVolumeStream::Close()
{
    Cancel();
    if (m_job.valid()) {
        m_job.wait();
    }
    m_job = {};
    m_cancel.reset();
    m_solver.reset();
    m_liquid.reset();
    m_advancedFrames = -1;
}

bool FluidVolumeStream::Request(int frame)
{
    if (!IsOpen() || m_job.valid()) {
        return false;
    }
    frame = (std::max)(frame, 0);
    const bool restart = m_advancedFrames < 0 || frame + 1 < m_advancedFrames;
    // 旗をコマごとに作り直す。前のコマへの Cancel が次のコマまで残って «頼んだそばから畳まれる» のを防ぐ。
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    m_cancel = cancel;
    m_job = std::async(std::launch::async, [this, frame, restart, cancel]() {
        TaskSystem::ExternalWorkerScope workerScope(TaskSystem::ExternalWorkerCategory::VolumeFluid);
        return SolveFrame(frame, restart, *cancel);
    });
    return true;
}

void FluidVolumeStream::ResetSolver()
{
    m_advancedFrames = -1;
    if (m_liquid) {
        m_liquid->Reset(m_recipe, /*volumetric=*/true);
        return;
    }
    m_solver->Reset(m_recipe, m_resolution, m_resolution, m_resolution);
}

PackedFluidVolume FluidVolumeStream::SolveFrame(int frame, bool restart, const std::atomic<bool>& cancelled)
{
    const auto advanceStep = [this, &cancelled](float stepDt) {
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
        ResetSolver();
        if (!fluid::TryAdvanceFluidFrames(m_stepPlan, m_stepPlan.warmupFrames, advanceStep)) {
            return {};
        }
        m_advancedFrames = 0;
    }

    // 要求したコマを解き切った場合だけ再開点を更新する。
    const int targetFrames = frame + 1;
    if (!fluid::TryAdvanceFluidFrames(m_stepPlan, targetFrames - m_advancedFrames, advanceStep)) {
        m_advancedFrames = -1;
        return {};
    }
    m_advancedFrames = targetFrames;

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
    if (!m_job.valid() || m_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return false;
    }
    PackedFluidVolume volume = m_job.get();
    // 畳まれたワーカーの空手形。out を潰すと今出している絵まで消える。
    if (volume.frame < 0) {
        return false;
    }
    out = std::move(volume);
    return true;
}

} // namespace fbzz::asset
