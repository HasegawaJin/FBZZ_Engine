/// @file    VFXLineSystem.cpp
/// @brief   VFX Line の端点の解決・形の生成・帯メッシュと per-instance パラメーターの書き込み
/// @author  Hasegawa Jin
/// @date    2026-09-12
#include <Core/Logger/Logger.hpp>
#include <Engine/Scene/Systems/VFX/VFXLineSystem.hpp>

#include <Math/Noise/CurlNoise.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/ProceduralMeshComponent.hpp>
#include <Engine/Scene/Components/VFX/VFXLineComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Systems/VFX/VFXSystem.hpp>
#include <Engine/Scene/Systems/Animation/AnimatorSystem.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/VFX/VFXLineGeometry.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace fbzz::scene {
namespace {

math::Vector3 DivideSafe(const math::Vector3& value, const math::Vector3& scale)
{
    const auto divide = [](float a, float b) { return std::fabs(b) > 1.0e-6f ? a / b : 0.0f; };
    return { divide(value.x, scale.x), divide(value.y, scale.y), divide(value.z, scale.z) };
}

/// @note 線を出さないフレームは帯を畳む。前の形が残って «消したのに光っている» にならないように。
void Hide(GameObject& go)
{
    if (auto* procedural = go.GetComponent<ProceduralMeshComponent>()) {
        procedural->enabled = false;
    }
}

/// @brief 線の両端点を解決する。実体を指していて見つからない端点があれば true を返す。
/// @note 実体を指していて見つからないときだけ «消えた» とみなす (最初から座標指定は消えない)。
bool ResolveLineEndpoints(Scene& scene, const VFXLineComponent& line, const Transform& tf,
                          math::Vector3& from, math::Vector3& to)
{
    bool missing = false;
    from = tf.worldPosition + line.fromOffset;
    if (line.fromEntity.IsAssigned()) {
        if (GameObject* target = line.fromEntity.Resolve(scene); target && target->activeInHierarchy()) {
            from = target->transform.worldPosition + line.fromOffset;
        }
        else {
            missing = true;
        }
    }
    to = tf.worldPosition
        + tf.worldRotation * math::Vector3{ line.toPoint.x * tf.worldScale.x, line.toPoint.y * tf.worldScale.y,
                                            line.toPoint.z * tf.worldScale.z };
    if (line.toEntity.IsAssigned()) {
        if (GameObject* target = line.toEntity.Resolve(scene); target && target->activeInHierarchy()) {
            to = target->transform.worldPosition;
        }
        else {
            missing = true;
        }
    }
    return missing;
}

/// @brief 時間を進める。電撃は一定間隔 (strikeRate) で打ち直しの番号を進める。
void AdvanceLineClock(VFXLineComponent& line, float dt)
{
    line.time += dt;
    line.strikeClock += dt;
    if (line.mode == VFXLineMode::Lightning && line.strikeRate > 0.0f) {
        const float interval = 1.0f / line.strikeRate;
        if (line.strikeClock >= interval) {
            line.strikeClock = std::fmod(line.strikeClock, interval);
            ++line.strikeIndex;
        }
    }
}

/// @brief 電撃かビームの形を strands へ生成する。電撃は打ち直しの番号から乱数のシードを決める。
void GenerateLineStrands(const VFXLineComponent& line, const math::Vector3& from, const math::Vector3& to,
                         std::vector<VFXLineStrand>& strands)
{
    if (line.mode == VFXLineMode::Lightning) {
        const std::uint32_t strikeSeed =
            math::PcgHash(static_cast<std::uint32_t>(line.seed) * 9781u + line.strikeIndex * 6271u);
        GenerateLightning(line, from, to, strikeSeed, line.time, strands);
    } else {
        GenerateBeam(line, from, to, line.time, strands);
    }
}

/// @brief 生成した線を描画するため、ProceduralMeshComponent を用意して材質のパスを揃える。
ProceduralMeshComponent& PrepareLineMesh(GameObject& go, const VFXLineComponent& line)
{
    auto* procedural = go.GetComponent<ProceduralMeshComponent>();
    if (procedural == nullptr) {
        procedural = &go.AddComponent<ProceduralMeshComponent>();
    }
    procedural->enabled = true;
    procedural->materialPath = line.materialPath;
    return *procedural;
}

/// @brief 中心線だけを builder へ積む。帯へ広げるのは VS (VFXLine.hlsl) で、描いているビューのカメラへ向ける。
/// @note NORMAL = 線の向き / TANGENT.x = 半幅 / UV = (進み, 左右) / COLOR = 本流と枝の明るさ
void BuildLineStrips(MeshBuilder& builder, const VFXLineComponent& line, const Transform& tf,
                     const std::vector<VFXLineStrand>& strands)
{
    builder.Clear();
    const math::Quaternion inverseRotation = tf.worldRotation.Inverse();
    const float halfWidth = (std::max)(line.width, 0.0f) * 0.5f;
    for (const VFXLineStrand& strand : strands) {
        const std::size_t count = strand.points.size();
        if (count < 2) {
            continue;
        }
        const math::Vector4 tint{ strand.brightness, strand.brightness, strand.brightness, 1.0f };
        std::uint32_t previous = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(count - 1);
            const math::Vector3& ahead = strand.points[(std::min)(i + 1, count - 1)];
            const math::Vector3& behind = strand.points[i > 0 ? i - 1 : 0];
            MeshVertex left{};
            left.position = DivideSafe(inverseRotation * (strand.points[i] - tf.worldPosition), tf.worldScale);
            left.normal = DivideSafe(inverseRotation * (ahead - behind), tf.worldScale);
            left.tangent = { halfWidth * strand.width * (strand.startTaper + (strand.endTaper - strand.startTaper) * t),
                             0.0f, 0.0f };
            left.uv = { t, 0.0f };
            left.color = tint;
            MeshVertex right = left;
            right.uv = { t, 1.0f };
            const std::uint32_t index = builder.AddVertex(left);
            builder.AddVertex(right);
            if (i > 0) {
                builder.AddTriangle(previous, previous + 1, index);
                builder.AddTriangle(previous + 1, index + 1, index);
            }
            previous = index;
        }
    }
}

/// @brief 色と時刻を per-instance の上書きで渡す (同じ .mat を共有する線どうしが汚し合わない)。
void ApplyLineMaterial(GameObject& go, const VFXLineComponent& line)
{
    auto* material = go.GetComponent<MaterialComponent>();
    if (material == nullptr) {
        material = &go.AddComponent<MaterialComponent>();
    }
    const float brightness = VFXLineBrightness(line, line.time, line.strikeIndex, line.strikeClock);
    auto materialEdit = material->BeginAuthoringEdit();
    auto& materialValues = materialEdit.Draft();
    materialValues.paramOverrides["albedo"] = { line.color.x, line.color.y, line.color.z, line.color.w };
    materialValues.paramOverrides["coreColor"] = { line.coreColor.x, line.coreColor.y, line.coreColor.z, line.coreColor.w };
    materialValues.paramOverrides["intensity"] = { (std::max)(line.intensity, 0.0f) * brightness };
    materialValues.paramOverrides["phase"] = { line.time };
    materialValues.paramOverrides["coreWidth"] = { line.coreWidth };
    materialValues.paramOverrides["breakup"] = { line.breakup };
    materialValues.paramOverrides["pulseSpeed"] = { line.pulseSpeed };
    materialValues.paramOverrides["pulseDensity"] = { line.pulseDensity };
    if (materialEdit.Commit(*material) == asset::detail::MaterialAuthoringCommitResult::CONFLICT) {
        FBZZ_LOG_WARN("VFX line material parameters conflicted with a newer edit.");
    }
}

} // namespace

ComponentAccess VFXLineSystem::GetAccess() const
{
    return ComponentAccess{}.Unrestricted();
}

OrderingHints VFXLineSystem::GetOrder() const
{
    // 端点は «今フレームのワールド位置»。VFXSystem が生存窓で有効 / 無効を決めた後に形を作る。
    return OrderingHints{}.After<VFXSystem>().After<AnimatorSystem>().After<TransformLateUpdate>();
}

void VFXLineSystem::Update(SystemContext& ctx)
{
    if (ctx.scene.GetEntities<VFXLineComponent>().empty()) {
        return;
    }
    FlushWorldTransforms(ctx.scene);
    const float dt = (std::max)(ctx.deltaTime, 0.0f);
    // ラインごとに、端点の解決 → 形状 (電撃かビーム) の生成 → メッシュの組み立て → 材質の上書きを行う。
    std::vector<VFXLineStrand> strands;
    for (const EntityID id : ctx.scene.GetEntities<VFXLineComponent>()) {
        GameObject* go = ctx.scene.GetGameObject(id);
        VFXLineComponent* linePtr = ctx.scene.GetComponent<VFXLineComponent>(id);
        if (go == nullptr || linePtr == nullptr) {
            continue;
        }
        VFXLineComponent& line = *linePtr;
        // 無効なラインは非表示にして飛ばす。
        if (!go->activeInHierarchy() || !line.enabled) {
            Hide(*go);
            continue;
        }

        // 端点を解決する。見つからない端点があり、消す設定なら非表示にして飛ばす。
        const Transform& tf = go->transform;
        math::Vector3 from;
        math::Vector3 to;
        const bool missing = ResolveLineEndpoints(ctx.scene, line, tf, from, to);
        if (missing && line.disableWhenEndpointMissing) {
            Hide(*go);
            continue;
        }

        AdvanceLineClock(line, dt);
        GenerateLineStrands(line, from, to, strands);
        ProceduralMeshComponent& procedural = PrepareLineMesh(*go, line);
        BuildLineStrips(procedural.builder, line, tf, strands);
        procedural.dirty = MeshDirty::All;
        ApplyLineMaterial(*go, line);
    }
}

} // namespace fbzz::scene
