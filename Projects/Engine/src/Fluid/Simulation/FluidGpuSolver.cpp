/// @file    FluidGpuSolver.cpp
/// @brief   気体の格子ソルバーの GPU 版
/// @author  Hasegawa Jin
/// @date    2026-09-11
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Engine/Fluid/Simulation/FluidGpuSolver.hpp>

#include <Fluid/Stepping/FluidGpuStep.hpp>
#include <Engine/Asset/Fluid/Import/FluidSourceMaskLoader.hpp>
#include <Fluid/Stepping/FluidStepping.hpp>
#include <Engine/Fluid/Flipbook/VolumeFlipbookFluid.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Util/Files/EngineAssetPath.hpp>
#include <Core/Util/PathUtil.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace fbzz::asset {
namespace {

constexpr const char* kKernelPaths[] = {
    "Assets/Shaders/Bake/Fluid/FluidClear.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidInject.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidForces.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidCurl.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidConfine.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidDivergence.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidJacobi.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidProject.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidAdvectVelocity.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidAdvectScalar.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidCorrect.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidOutput.cs.hlsl",
    "Assets/Shaders/Bake/Fluid/FluidSolid.cs.hlsl",
};

/// @note FluidGpuCommon.hlsli の FluidPassConstants と 1:1。
struct alignas(16) PassConstants {
    float advectSign; ///< 移流の向きの符号。
    float pad[3]; ///< 16 バイト境界へ揃える予約。
};

}

bool FluidGpuSolver::Initialize(renderer::ResourceManager& resources, const fluid::FluidRecipe& recipe, int resolution,
                                float frameDt, float densityScale, std::string& outError)
{
    if (!IsGasKind(recipe.kind)) {
        outError = "Only gas recipes (kind = gas) can be solved in 3D.";
        return false;
    }
    // 作成元が変わるときは旧 Manager へ資源を返し、新しい Manager の持ち主として登録し直す。
    m_ready = false;
    if (m_resourceOwner != resources.GetInstanceId()) {
        DetachFromOwner();
        m_resourceOwner = resources.GetInstanceId();
        resources.Lifetime().RegisterResourceOwner(*this);
    }

    static_assert(sizeof(kKernelPaths) / sizeof(kKernelPaths[0]) == KernelCount,
                  "kKernelPaths must correspond 1:1 with the Kernel order.");
    for (std::size_t i = 0; i < KernelCount; ++i) {
        if (!m_kernels[i].IsValid()) {
            m_kernels[i] = resources.Shaders().Load(
                util::path_util::ToUtf8(util::ResolveEngineAssetPath(kKernelPaths[i])));
        }
        if (!m_kernels[i].IsValid()) {
            outError = std::string("Cannot load the fluid compute shader: ") + kKernelPaths[i];
            m_ready = false;
            return false;
        }
    }

    const int clampedResolution = std::clamp(resolution, 16, 192);
    if (clampedResolution != m_resolution) {
        ReleaseTextures();
        const auto n = static_cast<std::uint32_t>(clampedResolution);
        const auto create = [&](auto& texture) {
            texture = resources.RenderTargets().CreateComputeTexture3D(n, n, n);
            return texture.IsValid();
        };
        bool ok = true;
        for (auto& texture : m_velocity) {
            ok &= create(texture);
        }
        for (auto& texture : m_scalars) {
            ok &= create(texture);
        }
        for (auto& texture : m_pressure) {
            ok &= create(texture);
        }
        for (auto& texture : m_fuelColor) {
            ok &= create(texture);
        }
        ok &= create(m_expansion);
        ok &= create(m_aux);
        ok &= create(m_solid);
        if (!ok) {
            ReleaseTextures();
            outError = "Cannot create the fluid 3D texture (this backend is unsupported or VRAM is insufficient).";
            m_ready = false;
            return false;
        }
        m_resolution = clampedResolution;
    }
    BuildMaskAtlas(resources, recipe);

    const std::size_t constantCount = static_cast<std::size_t>(kMaxFramesPerTick) * kMaxSubsteps;
    m_stepConstants.resize(constantCount);
    for (auto& constants : m_stepConstants)
        if (!constants.IsValid()) {
            constants = resources.Buffers().CreateConstant(sizeof(fluid::FluidGpuStepConstants));
        }
    if (!m_forwardConstants.IsValid()) {
        m_forwardConstants = resources.Buffers().CreateConstant(sizeof(PassConstants));
        const PassConstants forward{ 1.0f, { 0.0f, 0.0f, 0.0f } };
        resources.Update(m_forwardConstants.Get(), &forward, sizeof(forward));
    }
    if (!m_backwardConstants.IsValid()) {
        m_backwardConstants = resources.Buffers().CreateConstant(sizeof(PassConstants));
        const PassConstants backward{ -1.0f, { 0.0f, 0.0f, 0.0f } };
        resources.Update(m_backwardConstants.Get(), &backward, sizeof(backward));
    }
    if (!m_outputConstants.IsValid()) {
        m_outputConstants = resources.Buffers().CreateConstant(sizeof(fluid::FluidGpuStepConstants));
    }

    // 確保に失敗しても size() は増えるので、ここで確かめないと «半端に成功» のまま
    // m_ready = true まで進む。無効な定数バッファは束縛が飛ばされ、直前のパスが b0 に残した
    // 別物の定数でシェーダーが走る (= 解像度すら別の値で読む)。落とすなら開く前に落とす。
    const bool constantsReady =
        std::all_of(m_stepConstants.begin(), m_stepConstants.end(),
                    [](const ConstantHandle& handle) { return handle.IsValid(); })
        && m_forwardConstants.IsValid() && m_backwardConstants.IsValid() && m_outputConstants.IsValid();
    if (!constantsReady) {
        outError = "Cannot create the fluid solver constant buffer.";
        return false;
    }

    m_recipe = recipe;
    m_frameDt = (std::max)(frameDt, 1.0e-4f);
    m_substeps = std::clamp(recipe.output.substeps, 1, kMaxSubsteps);
    // Jacobi は SOR より収束が遅い。CPU と同じ反復回数では圧力が抜けきらず、煙が膨らんで見える。
    m_pressureIterations = std::clamp(recipe.gas.pressureIterations * 2, 20, 400);
    m_densityScale = (std::max)(densityScale, 0.0f);
    m_temperatureScale = FluidRecipeTemperatureScale(recipe);
    m_warmupFrames = fluid::FluidWarmupFrames(recipe.output.warmup, m_frameDt);
    m_ready = true;
    Restart();
    return true;
}

void FluidGpuSolver::ReleaseTextures()
{
    const auto release = [](auto& texture) { texture.Reset(); };
    for (auto& texture : m_velocity) {
        release(texture);
    }
    for (auto& texture : m_scalars) {
        release(texture);
    }
    for (auto& texture : m_pressure) {
        release(texture);
    }
    for (auto& texture : m_fuelColor) {
        release(texture);
    }
    release(m_expansion);
    release(m_aux);
    release(m_solid);
    release(m_maskAtlas);
    m_resolution = 0;
}

void FluidGpuSolver::BuildMaskAtlas(renderer::ResourceManager& resources, const fluid::FluidRecipe& recipe)
{
    m_maskAtlas.Reset();
    const std::vector<std::string> paths = fluid::FluidGpuMaskPaths(recipe);
    if (paths.empty()) {
        return;
    }

    constexpr int kTile = fluid::kFluidSourceMaskSize;
    constexpr int kColumns = fluid::kFluidSourceMaskAtlasColumns;
    constexpr int kAtlasSize = kTile * kColumns;
    // 読めなかったタイル・使わないタイルは 1 (白)。SampleFluidSourceMask の «無効なら 1» と同じく板の形に湧く。
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(kAtlasSize) * kAtlasSize * 4u, 255u);
    const std::size_t tileCount = (std::min)(paths.size(), static_cast<std::size_t>(kColumns * kColumns));
    for (std::size_t tile = 0; tile < tileCount; ++tile) {
        fluid::FluidSourceMask mask;
        std::string error;
        if (!LoadFluidSourceMask(paths[tile], mask, &error) || !mask.IsValid()) {
            FBZZ_LOG_WARN("FluidGpuSolver: cannot read the mask, so emitting in a slab shape (%s): %s", paths[tile].c_str(),
                          error.c_str());
            continue;
        }
        const std::size_t x0 = (tile % kColumns) * kTile;
        const std::size_t y0 = (tile / kColumns) * kTile;
        for (std::size_t y = 0; y < static_cast<std::size_t>(kTile); ++y) {
            for (std::size_t x = 0; x < static_cast<std::size_t>(kTile); ++x) {
                const float value = std::clamp(mask.values[y * kTile + x], 0.0f, 1.0f);
                rgba[((y0 + y) * kAtlasSize + x0 + x) * 4u] = static_cast<std::uint8_t>(value * 255.0f + 0.5f);
            }
        }
    }
    m_maskAtlas = resources.Textures().Create(rgba.data(), kAtlasSize, kAtlasSize);
    if (!m_maskAtlas.IsValid())
        FBZZ_LOG_WARN("FluidGpuSolver: cannot create the mask atlas, so Texture sources emit in a slab shape");
}

FluidGpuSolver::FluidGpuSolver() = default;

FluidGpuSolver::~FluidGpuSolver()
{
    DetachFromOwner();
}

void FluidGpuSolver::CreateResources(renderer::ResourceManager&)
{
}

void FluidGpuSolver::DetachFromOwner()
{
    if (m_resourceOwner == 0) {
        return;
    }
    // 持ち主が先に破棄されていれば FindOwner は null を返し、資源は破棄側で返却済みである。
    if (auto* owner = renderer::ResourceLifetime::FindOwner(m_resourceOwner)) {
        owner->Lifetime().UnregisterResourceOwner(*this);
    }
    ReleaseAllHandles();
    m_resourceOwner = 0;
}

void FluidGpuSolver::Release(renderer::ResourceManager&)
{
    ReleaseAllHandles();
}

void FluidGpuSolver::ReleaseResources(renderer::ResourceManager&)
{
    ReleaseAllHandles();
}

void FluidGpuSolver::ReleaseAllHandles()
{
    ReleaseTextures();
    m_stepConstants.clear();
    m_forwardConstants = {};
    m_backwardConstants = {};
    m_outputConstants = {};
    m_kernels = {};
    m_ready = false;
}

void FluidGpuSolver::Restart()
{
    m_time = 0.0f;
    m_steppedFrames = 0;
    m_needsClear = true;
    m_currentVelocity = 0;
    m_currentPressure = 0;
}

void FluidGpuSolver::BeginTick()
{
    m_nextStepConstant = 0;
    m_framesThisTick = 0;
    m_dispatchesThisTick = 0;
}

int FluidGpuSolver::DispatchesPerFrame() const
{
    // 1 刻みの内訳: 固体/注入/力 3 + 渦度 2 + 発散 1 + 圧力 m_pressureIterations + 投影/移流/補正 8。
    constexpr int kFixedPerStep = 14;
    return (std::max)(m_substeps, 1) * (kFixedPerStep + (std::max)(m_pressureIterations, 0));
}

void FluidGpuSolver::Run(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                         renderer::ResourceHandle<renderer::ShaderTag> shader, ConstantHandle constants,
                         std::initializer_list<TextureBinding> inputs, std::initializer_list<TextureBinding> outputs,
                         ConstantHandle passConstants)
{
    renderer::ComputeCall call;
    call.shader = shader;
    call.constantBuffers[renderer::cb::FLUID_STEP] = constants;
    call.constantBuffers[renderer::cb::FLUID_PASS] = passConstants;
    for (const auto& input : inputs) {
        call.srvInputs[input.slot] = input.texture;
    }
    for (const auto& output : outputs) {
        call.uavOutputs[output.slot] = output.texture;
    }
    call.dispatchX = call.dispatchY = call.dispatchZ = (static_cast<std::uint32_t>(m_resolution) + 3u) / 4u;
    renderer.Dispatch(call, resources);
}

bool FluidGpuSolver::StepFrame(renderer::IRenderer& renderer, renderer::ResourceManager& resources)
{
    if (m_resourceOwner != resources.GetInstanceId()
        || !m_ready || m_nextStepConstant + static_cast<std::size_t>(m_substeps) > m_stepConstants.size()) {
        return false;
    }
    // 1 コマ目は予算を超えても必ず通す (通さないと «永久に追いつかない» になる)。2 コマ目からは
    // 本数とコマ数の両方で止める。止めても呼び手は次の Tick で続きを解くので、絵が遅れるだけで済む。
    if (m_framesThisTick > 0) {
        if (m_framesThisTick >= kMaxFramesPerTick) {
            return false;
        }
        if (m_dispatchesThisTick + DispatchesPerFrame() > kDispatchBudgetPerTick) {
            return false;
        }
    }
    if (m_needsClear) {
        // 作ったばかりの 3D テクスチャの中身は未定義。場は 0 から始める。
        const ConstantHandle constants = m_stepConstants[m_nextStepConstant];
        const fluid::FluidGpuStepConstants cleared =
            fluid::PackFluidGpuStep(m_recipe, m_resolution, 0.0f, 0.0f, m_densityScale, m_temperatureScale);
        resources.Update(constants, &cleared, sizeof(cleared));
        Run(renderer, resources, m_kernels[Clear], constants,
            {}, {
                { renderer::uav::FLUID_CLEAR_OUT0, m_velocity[0] },
                { renderer::uav::FLUID_CLEAR_OUT1, m_velocity[1] }
            });
        Run(renderer, resources, m_kernels[Clear], constants,
            {}, {
                { renderer::uav::FLUID_CLEAR_OUT0, m_scalars[0] },
                { renderer::uav::FLUID_CLEAR_OUT1, m_scalars[1] }
            });
        Run(renderer, resources, m_kernels[Clear], constants,
            {}, {
                { renderer::uav::FLUID_CLEAR_OUT0, m_scalars[2] },
                { renderer::uav::FLUID_CLEAR_OUT1, m_scalars[3] }
            });
        Run(renderer, resources, m_kernels[Clear], constants,
            {}, {
                { renderer::uav::FLUID_CLEAR_OUT0, m_pressure[0] },
                { renderer::uav::FLUID_CLEAR_OUT1, m_pressure[1] }
            });
        Run(renderer, resources, m_kernels[Clear], constants,
            {}, {
                { renderer::uav::FLUID_CLEAR_OUT0, m_fuelColor[0] },
                { renderer::uav::FLUID_CLEAR_OUT1, m_fuelColor[1] }
            });
        Run(renderer, resources, m_kernels[Clear], constants,
            {}, {
                { renderer::uav::FLUID_CLEAR_OUT0, m_aux }
            });
        m_needsClear = false;
    }
    const float stepDt = m_frameDt / static_cast<float>(m_substeps);
    for (int step = 0; step < m_substeps; ++step) {
        Step(renderer, resources, stepDt);
    }
    ++m_steppedFrames;
    ++m_framesThisTick;
    m_dispatchesThisTick += DispatchesPerFrame();
    return true;
}

void FluidGpuSolver::Step(renderer::IRenderer& renderer, renderer::ResourceManager& resources, float dt)
{
    const ConstantHandle constants = m_stepConstants[m_nextStepConstant++];
    const fluid::FluidGpuStepConstants packed =
        fluid::PackFluidGpuStep(m_recipe, m_resolution, m_time, dt, m_densityScale, m_temperatureScale);
    resources.Update(constants, &packed, sizeof(packed));

    std::size_t current = m_currentVelocity;
    TextureHandle velocity = m_velocity[current];
    TextureHandle spare = m_velocity[1 - current];
    const auto swapVelocity = [&]() {
        current = 1 - current;
        velocity = m_velocity[current];
        spare = m_velocity[1 - current];
    };

    // 固体は刻みの頭に 1 回だけ作り、以降の段はすべて同じものを見る (段ごとに作ると動く障害物の位置が段でずれる)。
    // 障害物が無ければ全セル 0 になり、以降の段は障害物を足す前と同じ結果を出す。
    Run(renderer, resources, m_kernels[Solid], constants,
        {}, {
            { renderer::uav::FLUID_SOLID_SOLID_OUT, m_solid }
        });
    // Inject の t3 を空のまま Dispatch させない。白ならどのタイルを引いてもマスク 1 = 板の形。
    const TextureHandle masks = m_maskAtlas.IsValid() ? m_maskAtlas.Get() : resources.Textures().GetWhite();

    // 注入 + 燃焼: 今の場 (scalars[0]) → 注入後 (scalars[1])。速度も発生源の流速へ寄せる。
    Run(renderer, resources, m_kernels[Inject], constants,
        {
            { renderer::srv::FLUID_INJECT_SCALARS_IN, m_scalars[0] },
            { renderer::srv::FLUID_INJECT_VELOCITY_IN, velocity },
            { renderer::srv::FLUID_INJECT_SOLID_IN, m_solid },
            { renderer::srv::FLUID_INJECT_SOURCE_MASKS, masks },
            { renderer::srv::FLUID_INJECT_FUEL_COLOR_IN, m_fuelColor[0] }
        }, {
            { renderer::uav::FLUID_INJECT_SCALARS_OUT, m_scalars[1] },
            { renderer::uav::FLUID_INJECT_VELOCITY_OUT, spare },
            { renderer::uav::FLUID_INJECT_EXPANSION_OUT, m_expansion },
            { renderer::uav::FLUID_INJECT_FUEL_COLOR_OUT, m_fuelColor[1] }
        });
    swapVelocity();
    Run(renderer, resources, m_kernels[Forces], constants,
        {
            { renderer::srv::FLUID_FORCES_VELOCITY_IN, velocity },
            { renderer::srv::FLUID_FORCES_SCALARS_IN, m_scalars[1] }
        }, {
            { renderer::uav::FLUID_FORCES_VELOCITY_OUT, spare }
        });
    swapVelocity();
    if (packed.vorticity > 0.0f) {
        Run(renderer, resources, m_kernels[Curl], constants,
            {
                { renderer::srv::FLUID_CURL_VELOCITY_IN, velocity }
            }, {
                { renderer::uav::FLUID_CURL_CURL_OUT, m_aux }
            });
        Run(renderer, resources, m_kernels[Confine], constants,
            {
                { renderer::srv::FLUID_CONFINE_VELOCITY_IN, velocity },
                { renderer::srv::FLUID_CONFINE_CURL_IN, m_aux }
            }, {
                { renderer::uav::FLUID_CONFINE_VELOCITY_OUT, spare }
            });
        swapVelocity();
    }

    // 圧力投影。前の刻みの圧力を初期値に残す (warm start) と、同じ反復回数でも収束が進む。
    Run(renderer, resources, m_kernels[Divergence], constants,
        {
            { renderer::srv::FLUID_DIVERGENCE_VELOCITY_IN, velocity },
            { renderer::srv::FLUID_DIVERGENCE_EXPANSION_IN, m_expansion },
            { renderer::srv::FLUID_DIVERGENCE_SOLID_IN, m_solid }
        }, {
            { renderer::uav::FLUID_DIVERGENCE_DIVERGENCE_OUT, m_aux }
        });
    for (int iteration = 0; iteration < m_pressureIterations; ++iteration) {
        Run(renderer, resources, m_kernels[Jacobi], constants,
            {
                { renderer::srv::FLUID_JACOBI_PRESSURE_IN, m_pressure[m_currentPressure] },
                { renderer::srv::FLUID_JACOBI_DIVERGENCE_IN, m_aux },
                { renderer::srv::FLUID_JACOBI_SOLID_IN, m_solid }
            }, {
                { renderer::uav::FLUID_JACOBI_PRESSURE_OUT, m_pressure[1 - m_currentPressure] }
            });
        m_currentPressure = 1 - m_currentPressure;
    }
    Run(renderer, resources, m_kernels[Project], constants,
        {
            { renderer::srv::FLUID_PROJECT_VELOCITY_IN, velocity },
            { renderer::srv::FLUID_PROJECT_PRESSURE_IN, m_pressure[m_currentPressure] },
            { renderer::srv::FLUID_PROJECT_SOLID_IN, m_solid }
        }, {
            { renderer::uav::FLUID_PROJECT_VELOCITY_OUT, spare }
        });
    swapVelocity();

    // 移流は投影後の速度で運ぶ (CPU と同じ)。スカラーは MacCormack で往復させ、補正して今の場へ戻す。
    Run(renderer, resources, m_kernels[AdvectScalar], constants,
        {
            { renderer::srv::FLUID_ADVECT_SCALAR_FIELD_IN, m_scalars[1] },
            { renderer::srv::FLUID_ADVECT_SCALAR_VELOCITY_IN, velocity }
        }, {
            { renderer::uav::FLUID_ADVECT_SCALAR_FIELD_OUT, m_scalars[2] }
        },
        m_forwardConstants);
    if (packed.sharp != 0u) {
        Run(renderer, resources, m_kernels[AdvectScalar], constants,
            {
                { renderer::srv::FLUID_ADVECT_SCALAR_FIELD_IN, m_scalars[2] },
                { renderer::srv::FLUID_ADVECT_SCALAR_VELOCITY_IN, velocity }
            }, {
                { renderer::uav::FLUID_ADVECT_SCALAR_FIELD_OUT, m_scalars[3] }
            },
                m_backwardConstants);
    }
    Run(renderer, resources, m_kernels[Correct], constants,
        {
            { renderer::srv::FLUID_CORRECT_ORIGINAL_IN, m_scalars[1] },
            { renderer::srv::FLUID_CORRECT_FORWARD_IN, m_scalars[2] },
            { renderer::srv::FLUID_CORRECT_BACKWARD_IN, packed.sharp != 0u ? m_scalars[3] : m_scalars[2] },
            { renderer::srv::FLUID_CORRECT_VELOCITY_IN, velocity },
            { renderer::srv::FLUID_CORRECT_SOLID_IN, m_solid }
        }, {
            { renderer::uav::FLUID_CORRECT_FIELD_OUT, m_scalars[0] }
        });

    // 燃料の色も燃料と同じ速度・同じ往復で運ぶ (Correct の z の規則がそのまま燃料の散逸規則になる)。
    // 作業場は scalars[2]/[3] を借用する。直前の Correct で用済みで、専用に 2 枚増やすと 192³ で 100 MB 余分に要る。
    Run(renderer, resources, m_kernels[AdvectScalar], constants,
        {
            { renderer::srv::FLUID_ADVECT_SCALAR_FIELD_IN, m_fuelColor[1] },
            { renderer::srv::FLUID_ADVECT_SCALAR_VELOCITY_IN, velocity }
        }, {
            { renderer::uav::FLUID_ADVECT_SCALAR_FIELD_OUT, m_scalars[2] }
        },
        m_forwardConstants);
    if (packed.sharp != 0u) {
        Run(renderer, resources, m_kernels[AdvectScalar], constants,
            {
                { renderer::srv::FLUID_ADVECT_SCALAR_FIELD_IN, m_scalars[2] },
                { renderer::srv::FLUID_ADVECT_SCALAR_VELOCITY_IN, velocity }
            }, {
                { renderer::uav::FLUID_ADVECT_SCALAR_FIELD_OUT, m_scalars[3] }
            },
                m_backwardConstants);
    }
    Run(renderer, resources, m_kernels[Correct], constants,
        {
            { renderer::srv::FLUID_CORRECT_ORIGINAL_IN, m_fuelColor[1] },
            { renderer::srv::FLUID_CORRECT_FORWARD_IN, m_scalars[2] },
            { renderer::srv::FLUID_CORRECT_BACKWARD_IN, packed.sharp != 0u ? m_scalars[3] : m_scalars[2] },
            { renderer::srv::FLUID_CORRECT_VELOCITY_IN, velocity },
            { renderer::srv::FLUID_CORRECT_SOLID_IN, m_solid }
        }, {
            { renderer::uav::FLUID_CORRECT_FIELD_OUT, m_fuelColor[0] }
        });

    Run(renderer, resources, m_kernels[AdvectVelocity], constants,
        {
            { renderer::srv::FLUID_ADVECT_VELOCITY_VELOCITY_IN, velocity },
            { renderer::srv::FLUID_ADVECT_VELOCITY_SOLID_IN, m_solid }
        }, {
            { renderer::uav::FLUID_ADVECT_VELOCITY_VELOCITY_OUT, spare }
        });
    swapVelocity();

    m_currentVelocity = current;
    m_time += dt;
}

void FluidGpuSolver::WriteVolumes(renderer::IRenderer& renderer, renderer::ResourceManager& resources,
                                  TextureHandle medium, TextureHandle velocity)
{
    if (m_resourceOwner != resources.GetInstanceId()
        || !m_ready || !medium.IsValid() || !velocity.IsValid()) {
        return;
    }
    const fluid::FluidGpuStepConstants packed =
        fluid::PackFluidGpuStep(m_recipe, m_resolution, m_time, 0.0f, m_densityScale, m_temperatureScale);
    resources.Update(m_outputConstants.Get(), &packed, sizeof(packed));
    Run(renderer, resources, m_kernels[Output], m_outputConstants,
        {
            { renderer::srv::FLUID_OUTPUT_SCALARS_IN, m_scalars[0] },
            { renderer::srv::FLUID_OUTPUT_VELOCITY_IN, m_velocity[m_currentVelocity] }
        }, {
            { renderer::uav::FLUID_OUTPUT_MEDIUM_OUT, medium },
            { renderer::uav::FLUID_OUTPUT_VELOCITY_OUT, velocity }
        });
}

}
