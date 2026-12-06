/// @file    SceneNavigationCodec.cpp
/// @brief   ナビゲーション Component の TOML 復元。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SceneNavigationCodec.hpp"
#include "SceneCodecSupport.hpp"
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSensorComponent.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>

namespace fbzz::scene::scene_codec {

using util::ArrToVec3;
using util::Vec3ToArr;

NavMeshPatrolComponent ReadNavMeshPatrolComponent(const toml::table& patrolTable)
{
    NavMeshPatrolComponent patrol{};
    const std::string mode = patrolTable["mode"].value_or(std::string{"Loop"});
    patrol.mode = mode == "PingPong"
        ? NavMeshPatrolComponent::Mode::PING_PONG : NavMeshPatrolComponent::Mode::LOOP;
    SceneReadReflector reflector(patrolTable);
    patrol.Reflect(reflector);
    if (patrol.pointSourceMode == ControlPointSourceMode::INLINE) {
        if (const auto* waypoints = patrolTable["waypoints"].as_array()) {
            for (const auto& node : *waypoints) {
                patrol.waypoints.push_back(ArrToVec3(node.as_array(), math::Vector3::ZERO));
            }
        }
        if (const auto* waits = patrolTable["waypointWaitTimes"].as_array()) {
            for (const auto& node : *waits) {
                patrol.waypointWaitTimes.push_back(static_cast<float>(node.value_or(0.0)));
            }
        }
        if (const auto* speeds = patrolTable["waypointSpeeds"].as_array()) {
            for (const auto& node : *speeds) {
                patrol.waypointSpeeds.push_back(static_cast<float>(node.value_or(0.0)));
            }
        }
    }
    return patrol;
}

void ReadNavigationComponents(GameObject& go, const toml::table& object)
{
    // navMesh は Bake で再生成するため needsBake=true で登録し非保存。
    {
        // 値の読み込みは Reflect() が担う。既定は NavMeshSurfaceComponent{} から来るので、
        // キーの無い古いシーンも構造体の既定で開く。
        // (maxClimb は既定 0.4。0 で読むと «段差を無視して繋がる» 旧 NavMesh の状態が
        // 固定され、しかも Inspector には 0 と出て設定として正しく見えてしまう。)
        if (const auto* surfTbl = object["NavMeshSurfaceComponent"].as_table()) {
            NavMeshSurfaceComponent surface{};
            DeserializeReflected(*surfTbl, surface);
            // ベイク結果 (navMesh) は保存しないので、開いた直後は «設定はあるが面が無い»。
            // シーンを開いたら必ず焼き直す。
            surface.needsBake = true;
            go.AddComponent<NavMeshSurfaceComponent>(std::move(surface));
        }
    }

    {
        const toml::table* modTbl = object["NavMeshModifierComponent"].as_table();
        if (modTbl) {
            NavMeshModifierComponent modifier{};
            modifier.enabled = (*modTbl)["enabled"].value_or(true);
            modifier.mode    = static_cast<NavMeshModifierMode>(
                static_cast<uint8_t>((*modTbl)["mode"].value_or(int64_t{0})));
            modifier.areaType = static_cast<int>((*modTbl)["areaType"].value_or(int64_t{0}));
            go.AddComponent<NavMeshModifierComponent>(std::move(modifier));
        }
    }

    ReadComponentReflected<NavMeshAgentComponent>(go, object, "NavMeshAgentComponent");

    ReadComponentReflected<NavMeshOffMeshLinkComponent>(go, object, "NavMeshOffMeshLinkComponent");

    if (const auto* patrolTable = object["NavMeshPatrolComponent"].as_table()) {
        go.AddComponent<NavMeshPatrolComponent>(ReadNavMeshPatrolComponent(*patrolTable));
    }

    ReadComponentReflected<NavMeshSensorComponent>(go, object, "NavMeshSensorComponent");
}

void WriteNavigationComponents(GameObject& go, toml::table& goTbl, Scene& scene)
{
    // NavMeshSurfaceComponent — Bake 設定のみ保存。navMesh は再 Bake で再生成するため非保存。
    WriteComponentReflected<NavMeshSurfaceComponent>(go, goTbl, "NavMeshSurfaceComponent");

    WriteComponentReflected<NavMeshModifierComponent>(go, goTbl, "NavMeshModifierComponent");

    // NavMeshAgentComponent — 移動パラメータのみ保存。目的地・パス等はランタイム状態のため非保存。
    WriteComponentReflected<NavMeshAgentComponent>(go, goTbl, "NavMeshAgentComponent");

    // NavMeshOffMeshLinkComponent — 非連続ポリゴン接続の設計値のみ保存する。Bake 後の
    // 内部接続は navMesh と同じランタイム生成物なので、Prefab/Scene には編集可能な
    // 端点・方向・通過条件だけを永続化する。
    WriteComponentReflected<NavMeshOffMeshLinkComponent>(go, goTbl, "NavMeshOffMeshLinkComponent");

    // NavMeshPatrolComponent — ウェイポイント・巡回設定を保存。進行状態はランタイムのため非保存。
    if (auto* patrol = go.GetComponent<NavMeshPatrolComponent>()) {
        toml::table patrolTbl;
        SceneWriteReflector patrolWriter(patrolTbl, &scene);
        patrol->Reflect(patrolWriter);
        patrolTbl.insert("mode",     patrol->mode == NavMeshPatrolComponent::Mode::PING_PONG ? "PingPong" : "Loop");
        if (patrol->pointSourceMode == ControlPointSourceMode::INLINE) {
            toml::array waypoints;
            for (const auto& waypoint : patrol->waypoints) {
                waypoints.push_back(Vec3ToArr(waypoint));
            }
            patrolTbl.insert("waypoints", std::move(waypoints));
            toml::array waits;
            for (float wait : patrol->waypointWaitTimes) {
                waits.push_back(static_cast<double>(wait));
            }
            patrolTbl.insert("waypointWaitTimes", std::move(waits));
            toml::array speeds;
            for (float speed : patrol->waypointSpeeds) {
                speeds.push_back(static_cast<double>(speed));
            }
            patrolTbl.insert("waypointSpeeds", std::move(speeds));
        }
        goTbl.insert("NavMeshPatrolComponent", std::move(patrolTbl));
    }

    // NavMeshSensorComponent — 検知設定のみ保存。検知状態はランタイムのため非保存。
    WriteComponentReflected<NavMeshSensorComponent>(go, goTbl, "NavMeshSensorComponent");
}

} // namespace fbzz::scene::scene_codec
