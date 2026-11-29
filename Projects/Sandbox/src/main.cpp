/// @file    main.cpp
/// @brief   Engine・Graphics・Physics・Fluid を一つずつ動かす実習用 Sandbox。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#include <Core/Logger/Logger.hpp>
#include <Engine/Core/Platform/Application.hpp>
#include <Engine/Core/Platform/IModule.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Util/Files/FileSystem.hpp>
#include <Fluid/Solver/FluidSolver.hpp>
#include <Graphics/Renderer/Diagnostics/DebugDraw.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/View/Camera.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/Shapes/SphereCollider.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace fbzz::sandbox {
namespace {

using math::Quaternion;
using math::Vector3;
using math::Vector4;
using renderer::DebugDraw;

constexpr Vector3 UP{0.0f, 1.0f, 0.0f};
constexpr Vector3 SENSOR_CENTER{0.0f, 1.0f, 0.0f};
constexpr Vector3 PROBE_START{1.5f, 1.0f, 1.5f};
constexpr float SENSOR_RADIUS = 1.0f;
constexpr float ORBIT_RADIUS = 2.2f;
constexpr float MOON_RADIUS = 0.75f;
constexpr int SMOKE_CELLS = 32;
constexpr float SMOKE_HALF_WIDTH = 1.0f;
constexpr float MAX_UPDATE_SECONDS = 0.05f;
constexpr Vector4 CYAN{0.12f, 0.83f, 0.91f, 1.0f};
constexpr Vector4 AMBER{1.0f, 0.69f, 0.23f, 1.0f};

/// @brief Scene が所有する親・衛星・月の Transform を更新する。
class OrbitScene {
public:
    OrbitScene()
    {
        m_satellite.SetParent(m_arm);
        m_satellite.transform.position = {ORBIT_RADIUS, 0.0f, 0.0f};
        m_moon.SetParent(m_satellite);
        m_moon.transform.position = {MOON_RADIUS, 0.0f, 0.0f};
        Update(0.0f);
    }

    /// @brief ローカル回転を変え、描画側へ渡すワールド姿勢を確定する。
    /// @param[in] elapsedSeconds リセットからの経過時間 [秒]。
    void Update(float elapsedSeconds)
    {
        m_arm.transform.rotation = Quaternion::FromAxisAngle(UP, elapsedSeconds);
        m_satellite.transform.rotation = Quaternion::FromAxisAngle(UP, elapsedSeconds * 2.5f);
        scene::FlushWorldTransforms(m_scene);
    }

    [[nodiscard]] const Vector3& Center() const { return m_arm.transform.worldPosition; }
    [[nodiscard]] const Vector3& Satellite() const { return m_satellite.transform.worldPosition; }
    [[nodiscard]] const Vector3& Moon() const { return m_moon.transform.worldPosition; }

private:
    scene::Scene m_scene; ///< この実験の GameObject を所有するシーン。
    scene::GameObject& m_arm = m_scene.CreateGameObject("Orbit Pivot"); ///< 回転する親。Scene から借りる。
    scene::GameObject& m_satellite = m_scene.CreateGameObject("Satellite"); ///< 親に追従する子。Scene から借りる。
    scene::GameObject& m_moon = m_scene.CreateGameObject("Moon"); ///< 衛星の周りを回る孫。Scene から借りる。
};

struct SphereCheck {
    physics::AABB sensor; ///< 固定した球のワールド境界。
    physics::AABB probe; ///< 動かした球のワールド境界。
    bool boundsOverlap; ///< 広域判定の候補に残る場合は true。
    bool spheresTouch; ///< 球の表面が接するか重なる場合は true。
};

/// @brief エンジンの AABB 判定と、球同士の距離による厳密な判定を比較する。
/// @param[in] probeCenter 操作する球の中心 [m、ワールド座標]。
[[nodiscard]] SphereCheck CheckSpheres(const Vector3& probeCenter)
{
    physics::SphereCollider sensor(SENSOR_RADIUS);
    physics::SphereCollider probe(SENSOR_RADIUS);
    sensor.Update(SENSOR_CENTER, Quaternion::Identity());
    probe.Update(probeCenter, Quaternion::Identity());

    const auto sensorBounds = sensor.GetAABB();
    const auto probeBounds = probe.GetAABB();
    const Vector3 delta = probeCenter - SENSOR_CENTER;
    constexpr float RADIUS_SUM = SENSOR_RADIUS * 2.0f;
    const float distanceSquared = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
    return {sensorBounds, probeBounds, sensorBounds.Overlaps(probeBounds),
            distanceSquared <= RADIUS_SUM * RADIUS_SUM};
}

/// @brief 2D 煙の発生源を配置し、もう一度初期状態から解けるようにする。
/// @param[in,out] gas 密度・速度格子と時刻を所有するソルバー。
void ResetSmoke(fluid::FluidGasSolver& gas)
{
    fluid::FluidRecipe recipe;
    fluid::FluidSource source;
    source.center = {0.0f, -0.64f, 0.0f};
    source.density = 5.0f;
    recipe.sources.push_back(source);
    gas.Reset(recipe, SMOKE_CELLS, SMOKE_CELLS, 1);
}

/// @brief 同じ描画入口で三つの実験を切り替える。
enum class Lab { ORBIT, COLLISION, SMOKE };

class Sandbox final : public core::IModule {
public:
    Sandbox(core::Application& app, renderer::ResourceManager& resources)
        : m_app(app), m_renderer(app.GetRenderer()), m_resources(resources) {}

    bool OnInit() override
    {
        SelectLab(Lab::ORBIT);
        return true;
    }

    void OnUpdate(float dt) override
    {
        using input::Input;
        using input::KeyCode;

        if (Input::PhysicalKeyDown(KeyCode::KEY_1)) {
            SelectLab(Lab::ORBIT);
        } else if (Input::PhysicalKeyDown(KeyCode::KEY_2)) {
            SelectLab(Lab::COLLISION);
        } else if (Input::PhysicalKeyDown(KeyCode::KEY_3)) {
            SelectLab(Lab::SMOKE);
        }
        if (m_lab != Lab::COLLISION && Input::PhysicalKeyDown(KeyCode::SPACE)) {
            m_paused = !m_paused;
            UpdateTitle();
        }
        if (Input::PhysicalKeyDown(KeyCode::R)) {
            SelectLab(m_lab);
        }

        const float stepSeconds = std::min(dt, MAX_UPDATE_SECONDS);
        if (m_lab == Lab::COLLISION) {
            // 2D の操作入力を地面の XZ 平面に割り当てる。
            const float horizontal = static_cast<float>(Input::PhysicalKeyHeld(KeyCode::RIGHT))
                                   - static_cast<float>(Input::PhysicalKeyHeld(KeyCode::LEFT));
            const float depth = static_cast<float>(Input::PhysicalKeyHeld(KeyCode::UP))
                              - static_cast<float>(Input::PhysicalKeyHeld(KeyCode::DOWN));
            constexpr float PROBE_SPEED = 2.5f;
            constexpr float PROBE_LIMIT = 3.0f;
            m_probeCenter.x = std::clamp(m_probeCenter.x + horizontal * PROBE_SPEED * stepSeconds,
                                         -PROBE_LIMIT, PROBE_LIMIT);
            m_probeCenter.z = std::clamp(m_probeCenter.z + depth * PROBE_SPEED * stepSeconds,
                                         -PROBE_LIMIT, PROBE_LIMIT);
        }
        if (m_paused) {
            return;
        }

        // 更新で値を確定させ、描画は結果の可視化だけを受け持つ。
        if (m_lab == Lab::ORBIT) {
            m_time += stepSeconds;
            m_orbit.Update(m_time);
        } else if (m_lab == Lab::SMOKE) {
            m_gas.Advance(stepSeconds);
        }
    }

    void OnLateUpdate(float) override {}
    void OnShutdown() override {}

    void OnRender() override
    {
        const uint32_t width = m_app.GetWindowWidth();
        const uint32_t height = m_app.GetWindowHeight();
        if (width == 0 || height == 0) {
            return;
        }

        // 煙は格子を正面から、軌道と球は距離が分かる斜め上から見る。
        renderer::Camera camera;
        camera.m_aspect = static_cast<float>(width) / static_cast<float>(height);
        camera.m_fovY = 42.0f;
        if (m_lab == Lab::SMOKE) {
            const float distance = 3.3f / std::min(1.0f, camera.m_aspect);
            camera.m_position = {0.0f, 0.0f, -distance};
            camera.LookAt({0.0f, 0.0f, 0.0f});
        } else {
            camera.m_position = {4.8f, 5.0f, -7.0f};
            camera.LookAt({0.0f, 0.65f, 0.0f});
        }

        // IRenderer が 1 フレームを開き、DebugDraw が線と面をまとめて提出する。
        m_renderer.BeginFrame();
        m_renderer.Clear({0.018f, 0.042f, 0.073f, 1.0f});
        m_renderer.ClearDepth();
        DebugDraw::BeginFrame(m_renderer, m_resources, camera.GetGpuViewProjection());
        switch (m_lab) {
        case Lab::ORBIT:
            DrawOrbit();
            break;
        case Lab::COLLISION:
            DrawCollision();
            break;
        case Lab::SMOKE:
            DrawSmoke();
            break;
        }
        DebugDraw::Flush();
        m_renderer.EndFrame();
    }

private:
    /// @brief 選択した実験を初期値へ戻す。
    /// @param[in] lab 開始する実験。
    void SelectLab(Lab lab)
    {
        m_lab = lab;
        m_time = 0.0f;
        m_paused = false;
        if (lab == Lab::ORBIT) {
            m_orbit.Update(0.0f);
        } else if (lab == Lab::COLLISION) {
            m_probeCenter = PROBE_START;
        } else {
            ResetSmoke(m_gas);
        }
        UpdateTitle();
        FBZZ_LOG_INFO("Sandbox lab selected: %d", static_cast<int>(lab) + 1);
    }

    void UpdateTitle() const
    {
        constexpr const wchar_t* LAB_NAMES[] = {L"1 Transform", L"2 Collision / Arrows move", L"3 Smoke"};
        std::wstring title = L"FBZZ Sandbox  |  ";
        title += LAB_NAMES[static_cast<int>(m_lab)];
        title += L"  |  1-3: switch  R: reset";
        if (m_lab != Lab::COLLISION) {
            title += m_paused ? L"  Space: resume" : L"  Space: pause";
        }
        m_app.GetWindow().SetTitle(title);
    }

    void DrawOrbit()
    {
        const Vector3 center = m_orbit.Center();
        const Vector3 satellite = m_orbit.Satellite();
        const Vector3 moon = m_orbit.Moon();

        // Scene が確定したワールド姿勢を、主軌道と副軌道の中心・現在位置として渡す。
        const renderer::DebugOrbit satelliteOrbit{
            .center = center,
            .target = satellite,
            .normal = UP,
            .radius = ORBIT_RADIUS,
            .guideColor = {0.10f, 0.35f, 0.47f, 1.0f},
            .targetColor = CYAN,
            .markerRadius = 0.24f,
        };
        const renderer::DebugOrbit moonOrbit{
            .center = satellite,
            .target = moon,
            .normal = UP,
            .radius = MOON_RADIUS,
            .guideColor = {0.49f, 0.32f, 0.13f, 1.0f},
            .targetColor = AMBER,
            .markerRadius = 0.13f,
        };
        DebugDraw::Orbit(m_renderer, satelliteOrbit);
        DebugDraw::Orbit(m_renderer, moonOrbit);
        DebugDraw::Sphere(m_renderer, center, 0.33f, {0.93f, 0.97f, 1.0f, 1.0f});
    }

    void DrawCollision()
    {
        const SphereCheck check = CheckSpheres(m_probeCenter);
        Vector4 probeColor = CYAN;
        if (check.spheresTouch) {
            probeColor = {1.0f, 0.29f, 0.35f, 1.0f};
        } else if (check.boundsOverlap) {
            probeColor = AMBER;
        }

        // 二つのワイヤー球と外接箱を一緒に見れば、候補だけ重なる状態が見える。
        DebugDraw::Sphere(m_renderer, SENSOR_CENTER, SENSOR_RADIUS, {0.92f, 0.95f, 1.0f, 1.0f});
        DebugDraw::Sphere(m_renderer, m_probeCenter, SENSOR_RADIUS, probeColor);
        DebugDraw::Box(m_renderer, check.sensor.Center(), check.sensor.Extents(), Vector4{0.26f, 0.37f, 0.52f, 1.0f});
        DebugDraw::Box(m_renderer, check.probe.Center(), check.probe.Extents(), probeColor);
    }

    void DrawSmoke()
    {
        // ソルバーが所有する配列を参照し、セルの密度を面の明るさで読む。
        const auto& density = m_gas.Density();
        const float cellSize = m_gas.CellSize();
        for (int y = 0; y < m_gas.SizeY(); ++y) {
            for (int x = 0; x < m_gas.SizeX(); ++x) {
                const float amount = std::clamp(density[m_gas.Index(x, y, 0)] * 0.85f, 0.0f, 1.0f);
                if (amount < 0.005f) {
                    continue;
                }

                const float left = -SMOKE_HALF_WIDTH + static_cast<float>(x) * cellSize;
                const float bottom = -SMOKE_HALF_WIDTH + static_cast<float>(y) * cellSize;
                const Vector3 corners[] = {{left, bottom, 0.0f}, {left + cellSize, bottom, 0.0f},
                    {left + cellSize, bottom + cellSize, 0.0f}, {left, bottom + cellSize, 0.0f}};
                const Vector4 color{amount * amount, 0.62f * amount, 0.86f * amount, 1.0f};
                DebugDraw::FilledPolygon(m_renderer, corners, 4, color);
            }
        }
        DebugDraw::Box(m_renderer, {}, {SMOKE_HALF_WIDTH, SMOKE_HALF_WIDTH, 0.0f},
                       Vector4{0.30f, 0.47f, 0.61f, 1.0f});
    }

    core::Application& m_app; ///< Window と Renderer を所有する Application への借用。
    renderer::IRenderer& m_renderer; ///< フレーム提出に使う描画インターフェースへの借用。
    renderer::ResourceManager& m_resources; ///< 描画資源の管理器への借用。
    Lab m_lab = Lab::ORBIT; ///< 現在の実験。
    OrbitScene m_orbit; ///< 軌道実験用の Scene と姿勢。
    Vector3 m_probeCenter = PROBE_START; ///< 操作する球のワールド中心 [m]。
    fluid::FluidGasSolver m_gas; ///< サンプル用 2D 煙の密度と速度。
    float m_time = 0.0f; ///< 軌道のリセットからの経過時間 [秒]。
    bool m_paused = false; ///< 軌道と煙の時刻を固定する場合は true。
};

/// @brief Window や GPU を作らず、実習の計算と CPU 側の型の使い方を検証する。
[[nodiscard]] int VerifyExamples()
{
    OrbitScene orbit;
    const Vector3 start = orbit.Satellite();
    orbit.Update(1.0f);
    const Vector3 moonOffset = orbit.Moon() - orbit.Satellite();
    if (std::abs(moonOffset.Length() - MOON_RADIUS) > 0.001f
        || (orbit.Satellite() - start).Length() < 0.1f) {
        std::fputs("Transform exercise failed\n", stderr);
        return 1;
    }

    const SphereCheck candidate = CheckSpheres(PROBE_START);
    const SphereCheck contact = CheckSpheres(SENSOR_CENTER);
    const SphereCheck separate = CheckSpheres(SENSOR_CENTER + Vector3{3.0f, 0.0f, 0.0f});
    if (!candidate.boundsOverlap || candidate.spheresTouch || !contact.spheresTouch || separate.boundsOverlap) {
        std::fputs("Collision exercise failed\n", stderr);
        return 1;
    }

    fluid::FluidGasSolver gas;
    ResetSmoke(gas);
    gas.Advance(1.0f / 30.0f);
    if (gas.SizeX() != SMOKE_CELLS || !std::isfinite(gas.TotalDensity()) || gas.TotalDensity() <= 0.0f) {
        std::fputs("Smoke exercise failed\n", stderr);
        return 1;
    }
    ResetSmoke(gas);
    if (gas.Time() != 0.0f || gas.TotalDensity() != 0.0f) {
        std::fputs("Smoke reset failed\n", stderr);
        return 1;
    }

    std::puts("Sandbox examples verified (transform, collision, smoke)");
    return 0;
}

} // namespace

/// @brief 起動モードを確認し、Sandbox のアプリケーションを開始する。
/// @param[in] argc 実行ファイル名を含む引数の個数。
/// @param[in] argv コマンドライン引数。--verify はウィンドウのない確認を行う。
int Run(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--verify") {
        return VerifyExamples();
    }

    // 作業ディレクトリをビルド時に実行用 Assets を配置した場所へ揃える。
    std::error_code error;
    std::filesystem::current_path(util::FileSystem::GetExecutableDirectory(), error);
    if (error) {
        FBZZ_LOG_ERROR("Sandbox could not locate its runtime assets: %s", error.message().c_str());
        return 1;
    }

    auto& app = core::Application::Get();
    const core::Window::Config window{L"FBZZ Sandbox", 1280, 760};
    if (!app.Init(window)) {
        app.Shutdown();
        return 1;
    }

    // このスコープが ResourceManager を所有し、Application と Sandbox へ借用を渡す。
    renderer::ResourceManager resources(app.GetRenderer());
    app.SetResourceManager(&resources);
    {
        Sandbox sandbox(app, resources);
        app.Run(sandbox);
    }
    app.Shutdown();
    return 0;
}

} // namespace fbzz::sandbox

int main(int argc, char** argv)
{
    return fbzz::sandbox::Run(argc, argv);
}
