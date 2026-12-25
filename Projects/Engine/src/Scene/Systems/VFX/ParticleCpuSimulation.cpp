/// @file    ParticleCpuSimulation.cpp
/// @brief   描画回数に依存しない粒子の CPU 更新・スクラブ・ループ検証。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Engine/Scene/Systems/VFX/ParticleSimulationRuntime.hpp>
#include "Engine/Scene/Scene.hpp"
#include <Engine/Scene/Rendering/SceneRenderResources.hpp>
#include <Graphics/RHI/Resources/OwnedResource.hpp>
#include "ParticlePlayback.hpp"
#include "ParticleRandom.hpp"
#include "Engine/Scene/Hierarchy/Transform.hpp"
#include "Engine/Scene/Components/Particles/ParticleEmitter.hpp"
#include "Engine/Asset/VFX/Fields/FlowField.hpp"
#include "Engine/Scene/Components/Particles/ParticleGpuSimulation.hpp"
#include "Engine/Scene/Components/Geometry/MeshRenderer.hpp"
#include "Engine/Scene/Components/Animation/AnimatorComponent.hpp"
#include "Engine/Asset/AssetManager.hpp"
#include "Engine/Asset/Material/MaterialAsset.hpp"
#include "Fluid/Fields/VectorFieldAsset.hpp"
#include <Engine/Scene/Components/Particles/ParticleEmitterSpace.hpp>
#include <Engine/Scene/Fields/FlowFieldEval.hpp>
#include <Engine/Scene/Fields/FlowFieldFrame.hpp>
#include "Engine/Asset/Model/Model.hpp"
#include <Core/Logger/Logger.hpp>
#include <Physics/World/World.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>


#include "ParticleSimulationHelpers.hpp"
namespace fbzz::scene {
namespace particle_simulation_detail {
using namespace particle_runtime_detail;
/// @brief .mat の blend_mode をパーティクルの合成モードへ。パーティクルは半透明前提で PSO が
/// @brief 3 種類しか無いので、Opaque が来たら加算へ倒す («板が並ぶ» より気付きやすい)。
ParticleBlendMode ParticleBlendFromMaterial(renderer::BlendMode blend)
{
    switch (blend) {
    case renderer::BlendMode::ALPHA_BLEND:
        return ParticleBlendMode::Alpha;
    case renderer::BlendMode::PREMULTIPLIED:
        return ParticleBlendMode::Premultiplied;
    default:
        return ParticleBlendMode::Additive;
    }
}

asset::AssetHandle<asset::MaterialAsset> AcquireParticleMaterial(ParticleEmitter& emitter)
{
    static const std::string FALLBACK_PATH(PARTICLE_FALLBACK_MATERIAL);
    const std::string& path = emitter.settings.materialPath.empty() ? FALLBACK_PATH : emitter.settings.materialPath;
    ParticleMaterialReference& reference = emitter.runtime.materialReference;

    // 読めなかった結果も控える。読めた材質は、明示的な Unload で実体だけが消えていないかを確かめる。
    const auto current = asset::AssetCacheStamp::Current();
    const bool sameSource = reference.path == path && reference.stamp == current;
    if (sameSource && (!reference.handle.IsValid() || asset::AssetManager::Get(reference.handle))) {
        return reference.handle;
    }
    reference = {path, current, asset::AssetManager::Load<asset::MaterialAsset>(path)};
    return reference.handle;
}

void SyncParticleMaterialSettings(ParticleEmitter& emitter)
{
    emitter.settings.duration = (std::max)(emitter.settings.duration, 0.0f);
    emitter.settings.startDelay = (std::max)(emitter.settings.startDelay, 0.0f);
    emitter.settings.sizeCurvePower = (std::max)(emitter.settings.sizeCurvePower, 0.001f);
    emitter.settings.colorCurvePower = (std::max)(emitter.settings.colorCurvePower, 0.001f);
    emitter.settings.flowCoupling = (std::max)(emitter.settings.flowCoupling, 0.0f);
    if (const auto snapshot = asset::ReadMaterialAuthoring(AcquireParticleMaterial(emitter))) {
        const auto* mat = &snapshot->Data();
            // .mat の [params] albedo を色調整として引き継ぐ。
            // オーサリング値は sRGB なので、他の色と同じくリニアへ揃えて渡す。
            math::Vector4 tint{ 1.0f, 1.0f, 1.0f, 1.0f };
            if (const auto param = mat->params.find("albedo"); param != mat->params.end()) {
                const auto& values = param->second;
                // float / float2 / float3 / float4 が同じ形式で入る。足りない成分は既定のまま。
                if (values.size() > 0) {
                    tint.x = values[0];
                }
                if (values.size() > 1) {
                    tint.y = values[1];
                }
                if (values.size() > 2) {
                    tint.z = values[2];
                }
                if (values.size() > 3) {
                    tint.w = values[3];
                }
            }
            emitter.runtime.materialTint = ParticleSrgbToLinear(tint);

            // 見た目一式を .mat から «読む»。settings はシーン保存対象なので書き戻さない
            // («触っていないのに保存内容が変わる» / «Inspector で変えても戻る» が起きる)。
            emitter.runtime.material      = mat->particle;
            emitter.runtime.resolvedBlend = ParticleBlendFromMaterial(mat->blendMode);
            // アトラス分割は 0 だと UV 矩形が発散する。.mat は手書きできるのでここで丸める。
            emitter.runtime.material.flipbook.spriteColumns =
                (std::max)(emitter.runtime.material.flipbook.spriteColumns, 1);
            emitter.runtime.material.flipbook.spriteRows =
                (std::max)(emitter.runtime.material.flipbook.spriteRows, 1);

    } else {
        emitter.runtime.material = asset::ParticleMaterialSettings{};
        emitter.runtime.resolvedBlend = ParticleBlendMode::Additive;
        emitter.runtime.materialTint = {1, 1, 1, 1};
    }
}

float Clamp01(float value)
{
    return (std::max)(0.0f, (std::min)(value, 1.0f));
}

/// @brief 粒子の軌跡を一定間隔でサンプリングして履歴へ積む。
/// @brief [0] を最新として後ろへずらす。点数が最大 8 と小さいので、リングバッファではなく
/// @brief 素直なシフトにする (描画側が「新しい順」を仮定でき、読み手が追いやすい)。
void AppendParticleTrailPoint(const ParticleEmitter& emitter, Particle& particle, float dt)
{
    if (!emitter.settings.trail.trailEnabled) {
        particle.trailCount = 0;
        return;
    }
    const int capacity = std::clamp(emitter.settings.trail.trailPointCount, 1, kMaxParticleTrailPoints);
    particle.trailSampleTimer += dt;
    // 間隔 0 を許すと 1 フレームに何度も積んで履歴が一瞬で埋まるため下限を切る。
    const float interval = (std::max)(emitter.settings.trail.trailSampleInterval, 0.001f);
    if (particle.trailSampleTimer < interval) {
        return;
    }
    particle.trailSampleTimer = 0.0f;

    for (int index = (std::min)(static_cast<int>(particle.trailCount), capacity - 1); index > 0; --index) {
        particle.trailPoints[static_cast<std::size_t>(index)] =
            particle.trailPoints[static_cast<std::size_t>(index - 1)];
    }
    particle.trailPoints[0] = particle.position;
    if (particle.trailCount < capacity) {
        particle.trailCount = static_cast<uint8_t>(particle.trailCount + 1);
    }
}

/// @brief 粒子ごとの色ゆらぎ倍率を 1 粒子ぶん引く。RGB を各チャンネル独立に [1-v, 1+v] 倍して
/// @brief 群れの単調さを崩す。alpha は返さない (フェード制御なのでゆらすと消え際が汚くなる)。
/// @brief 色ではなく倍率を返すのは、グラデーション使用時に色が毎フレーム作り直されるため
/// @brief (スポーン時に焼き込むと翌フレームには消える)。
/// @brief CPU/GPU どちらのスポーン経路からも同じ乱数列で呼ぶので結果は決定論的に一致する。
math::Vector3 NextColorVariation(ParticleEmitter& emitter)
{
    const float variation = Clamp01(emitter.settings.colorVariation);
    if (variation <= 0.0f) {
        return { 1.0f, 1.0f, 1.0f };
    }
    const auto jitter = [&emitter, variation]() {
        return (std::max)(0.0f, 1.0f + RandomSigned01(emitter) * variation);
    };
    const float scaleR = jitter();
    const float scaleG = jitter();
    const float scaleB = jitter();
    return { scaleR, scaleG, scaleB };
}

/// @brief 寿命 t における粒子色をリニアで求める。グラデーション経路と start/end 経路の
/// @brief どちらでも、色空間変換とゆらぎの適用順序を 1 か所に集める。
/// @brief 散らすと (以前そうだったように) 更新ループだけがゆらぎを取りこぼす。
/// @brief 発生量の時間倍率。emitRate へ掛ける。
/// @brief 粒の寿命ではなく再生時刻で引く — これはエミッターの «出し方» であって粒の性質ではない。
[[nodiscard]] float EmitRateCurveScale(const ParticleEmitter& emitter)
{
    if (!emitter.settings.useEmitRateCurve) {
        return 1.0f;
    }
    const float span = (std::max)(emitter.settings.duration, 0.0001f);
    float t = emitter.runtime.playTime / span;
    // loop するエミッターは 1 周ごとに同じ形を繰り返す。
    if (emitter.settings.loop) {
        t -= std::floor(t);
    }
    return (std::max)(emitter.settings.emitRateCurve.Evaluate(Clamp01(t)), 0.0f);
}

/// @brief 粒の «速さ» を speedRange で正規化した 0..1。
/// @brief Local 空間では velocity もローカル量なので、エミッターをスケールすると読みが変わる。
[[nodiscard]] float NormalizedParticleSpeed(const ParticleEmitter& emitter, const Particle& particle)
{
    const float range = (std::max)(emitter.settings.speedRange, 0.0001f);
    return Clamp01(particle.velocity.Length() / range);
}

math::Vector4 EvaluateParticleColorLinear(const ParticleEmitter& emitter,
                                          const Particle& particle, float normalizedAge)
{
    math::Vector4 color = emitter.settings.useColorGradient
        ? emitter.runtime.runtimeGradient.EvaluateLinear(normalizedAge)
        : ParticleSrgbToLinear(math::Vector4::Lerp(particle.startColor, particle.endColor,
                                        std::pow(normalizedAge, emitter.settings.colorCurvePower)));
    color.x *= particle.colorScale.x;
    color.y *= particle.colorScale.y;
    color.z *= particle.colorScale.z;
    // 速さによる色。寿命の色へ «乗算» する。置き換えると、跳ね返って減速した粒だけ
    // 寿命の色を失う。
    if (emitter.settings.useSpeedColorGradient) {
        const math::Vector4 tint = emitter.settings.speedColorGradient.EvaluateLinear(
            NormalizedParticleSpeed(emitter, particle));
        color.x *= tint.x;
        color.y *= tint.y;
        color.z *= tint.z;
        color.w *= tint.w;
    }
    return color;
}

math::Vector3 RandomUnitVector(ParticleEmitter& emitter)
{
    constexpr float PI = 3.14159265358979323846f;
    const float z = RandomSigned01(emitter);
    const float a = Random01(emitter) * PI * 2.0f;
    const float r = std::sqrt((std::max)(0.0f, 1.0f - z * z));
    return { r * std::cos(a), z, r * std::sin(a) };
}

struct SpriteFrameState {
    math::Vector4 currentRect;
    math::Vector4 nextRect;
    float blend = 0.0f;
};

math::Vector4 SpriteRectForFrame(int frame, int columns, int rows)
{
    const int x = frame % columns;
    const int y = frame / columns;
    const float invColumns = 1.0f / static_cast<float>(columns);
    const float invRows = 1.0f / static_cast<float>(rows);
    return { static_cast<float>(x) * invColumns, static_cast<float>(y) * invRows,
             static_cast<float>(x + 1) * invColumns, static_cast<float>(y + 1) * invRows };
}

SpriteFrameState ComputeSpriteFrameState(const ParticleEmitter& emitter, float normalizedAge,
                                         float ageSeconds = 0.0f, float spriteSeed = 0.0f)
{
    // コマ選びの規則は EvaluateFlipbookFrame が正本。.mat Inspector のプレビューも同じ関数を
    // 呼ぶので、ここで独自に丸めると «プレビューとゲームで 1 コマずれる» になる。
    const asset::ParticleFlipbookSettings& flipbook = emitter.runtime.material.flipbook;
    const asset::FlipbookFrameSample sample =
        asset::EvaluateFlipbookFrame(flipbook, normalizedAge, ageSeconds, spriteSeed);
    const int columns = (std::max)(flipbook.spriteColumns, 1);
    const int rows    = (std::max)(flipbook.spriteRows, 1);
    SpriteFrameState state;
    state.currentRect = SpriteRectForFrame(sample.frame, columns, rows);
    state.nextRect    = SpriteRectForFrame(sample.nextFrame, columns, rows);
    state.blend       = sample.blend;
    return state;
}

math::Vector4 ComputeSpriteRect(const ParticleEmitter& emitter, float normalizedAge,
                                float ageSeconds = 0.0f, float spriteSeed = 0.0f)
{
    return ComputeSpriteFrameState(emitter, normalizedAge, ageSeconds, spriteSeed).currentRect;
}

const AnimatorComponent* FindParticleAnimator(GameObject& object)
{
    // VFX Graphの生成Particleはownerの子になるため、Skinned Mesh spawnは祖先Animatorも参照する。
    for (GameObject* current = &object; current != nullptr; current = current->GetParent())
        if (const auto* animator = current->GetComponent<AnimatorComponent>()) {
            return animator;
        }
    return nullptr;
}

/// @brief メッシュ 1 本の頂点と三角形を、MeshSurface 用の点群へ連結する。
/// @note 壊れた三角形 (添字が範囲外) はその面だけ落とす。
void AppendMeshShape(ParticleRuntime& runtime, const renderer::Mesh& mesh)
{
    // サブメッシュを 1 本の頂点列へ連結するので、三角形の添字はこの分だけずらす。
    const uint32_t vertexBase = static_cast<uint32_t>(runtime.meshShapeVertices.size());

    if (!mesh.cpuSkinnedVertices.empty()) {
        runtime.meshShapeVertices.reserve(
            runtime.meshShapeVertices.size() + mesh.cpuSkinnedVertices.size());
        for (const renderer::SkinnedVertex& vertex : mesh.cpuSkinnedVertices) {
            MeshShapeVertex cached{};
            cached.position = vertex.position;
            cached.normal = vertex.normal;
            cached.skinned = true;
            for (int influence = 0; influence < 4; ++influence) {
                cached.boneIndices[influence] = vertex.boneIndices[influence];
                cached.boneWeights[influence] = vertex.boneWeights[influence];
            }
            runtime.meshShapeVertices.push_back(cached);
        }
    } else {
        runtime.meshShapeVertices.reserve(
            runtime.meshShapeVertices.size() + mesh.cpuVertices.size());
        for (const renderer::Vertex& vertex : mesh.cpuVertices) {
            MeshShapeVertex cached{};
            cached.position = vertex.position;
            cached.normal = vertex.normal;
            runtime.meshShapeVertices.push_back(cached);
        }
    }

    const uint32_t appended =
        static_cast<uint32_t>(runtime.meshShapeVertices.size()) - vertexBase;
    if (appended == 0 || mesh.cpuIndices.size() < 3) {
        return;
    }

    runtime.meshShapeTriangles.reserve(
        runtime.meshShapeTriangles.size() + mesh.cpuIndices.size() / 3);
    for (size_t i = 0; i + 2 < mesh.cpuIndices.size(); i += 3) {
        MeshShapeTriangle triangle{};
        bool inRange = true;
        for (int corner = 0; corner < 3; ++corner) {
            const uint32_t localIndex = mesh.cpuIndices[i + corner];
            if (localIndex >= appended) {
                inRange = false;
                break;
            }
            triangle.indices[corner] = vertexBase + localIndex;
        }
        // 壊れたインデックス 1 本で形状全体を捨てるより、その面だけ落として続ける。
        if (inRange) {
            runtime.meshShapeTriangles.push_back(triangle);
        }
    }
}

/// @brief 三角形ごとの累積面積を求める。面積が実質ゼロなら三角形を捨てて、頂点一様抽選へ落とす。
void AccumulateMeshShapeAreas(ParticleRuntime& runtime)
{
    float totalArea = 0.0f;
    for (MeshShapeTriangle& triangle : runtime.meshShapeTriangles) {
        const math::Vector3& a = runtime.meshShapeVertices[triangle.indices[0]].position;
        const math::Vector3& b = runtime.meshShapeVertices[triangle.indices[1]].position;
        const math::Vector3& c = runtime.meshShapeVertices[triangle.indices[2]].position;
        totalArea += math::Vector3::Cross(b - a, c - a).Length() * 0.5f;
        triangle.cumulativeArea = totalArea;
    }
    // 面積が実質ゼロ (退化三角形しかない) なら面積抽選は成立しない。頂点一様抽選へ落とす。
    if (totalArea <= 1.0e-12f) {
        runtime.meshShapeTriangles.clear();
    }
}

/// @brief FBX / Model の頂点を MeshSurface Shape 用の軽量な点群へ変換する。
/// @note AssetManager の Model 所有権を侵さず、スポーンごとのモデル走査も避けるための複製。
/// @note 作り直しの根拠: settings.meshShapePath または settings.meshShapeIndex が、前回キャッシュした値
/// @note (runtime.loadedMeshShapePath / loadedMeshShapeIndex) と変わったとき。変わらなければ何もしない。
/// @note shape が MeshSurface でなければ何もしない (モデルを読まない)。
/// @note 呼び出しは更新の同期段 (ParticleSimulationSystem の先頭と SimulateCpuEmitter の先頭) に限る。
/// @note SampleMeshShapePoint などの標本化からは呼ばず、同期済みの点群を読むだけにする。
void SyncMeshShapePoints(ParticleEmitter& emitter)
{
    if (emitter.settings.shape != ParticleEmitterShape::MeshSurface) {
        return;
    }
    if (emitter.runtime.loadedMeshShapePath == emitter.settings.meshShapePath
        && emitter.runtime.loadedMeshShapeIndex == emitter.settings.meshShapeIndex) {
        return;
    }

    emitter.runtime.meshShapeVertices.clear();
    emitter.runtime.meshShapeTriangles.clear();
    emitter.runtime.loadedMeshShapePath = emitter.settings.meshShapePath;
    emitter.runtime.loadedMeshShapeIndex = emitter.settings.meshShapeIndex;
    if (emitter.settings.meshShapePath.empty()) {
        return;
    }

    const asset::Model* model = asset::AssetManager::LoadAndGet<asset::Model>(emitter.settings.meshShapePath);
    if (!model) {
        return;
    }

    if (emitter.settings.meshShapeIndex >= 0) {
        const size_t meshIndex = static_cast<size_t>(emitter.settings.meshShapeIndex);
        if (meshIndex < model->meshes.size() && model->meshes[meshIndex]) {
            AppendMeshShape(emitter.runtime, *model->meshes[meshIndex]);
        }
    } else {
        for (const auto& mesh : model->meshes) {
            if (mesh) {
                AppendMeshShape(emitter.runtime, *mesh);
            }
        }
    }
    AccumulateMeshShapeAreas(emitter.runtime);
}

/// @brief 面積の累積分布を 1 回の乱数で引く。三角形が無いときは呼ばない。
const MeshShapeTriangle& PickMeshShapeTriangle(ParticleEmitter& emitter)
{
    const std::vector<MeshShapeTriangle>& triangles = emitter.runtime.meshShapeTriangles;
    const float target = Random01(emitter) * triangles.back().cumulativeArea;
    const auto found = std::lower_bound(
        triangles.begin(), triangles.end(), target,
        [](const MeshShapeTriangle& triangle, float value) { return triangle.cumulativeArea < value; });
    return found == triangles.end() ? triangles.back() : *found;
}

/// @brief GPU スキニングと同じ 4 ウェイト線形ブレンドを CPU 側の発生点にだけ適用する。
/// @brief 粒子本体は GPU シミュレーションのまま、読み戻しなしで SkinnedAnimation へ追従できる。
/// @brief 法線を w=0 で流すのは逆転置行列を Animator が持たないため。ボーン行列は回転と平行移動が
/// @brief 主なので、平行移動だけ落とせば向きは十分合う。
void SkinMeshShapeVertex(const MeshShapeVertex& vertex, const AnimatorComponent& animator,
                         math::Vector3& outPosition, math::Vector3& outNormal)
{
    math::Vector3 position = math::Vector3::ZERO;
    math::Vector3 normal = math::Vector3::ZERO;
    float totalWeight = 0.0f;
    for (int influence = 0; influence < 4; ++influence) {
        const float weight = vertex.boneWeights[influence];
        const size_t boneIndex = static_cast<size_t>(vertex.boneIndices[influence]);
        if (weight <= 0.0f || boneIndex >= animator.boneMatrices.size()) {
            continue;
        }
        const math::Matrix4& bone = animator.boneMatrices[boneIndex];
        const math::Vector4 skinnedPosition =
            bone * math::Vector4{ vertex.position.x, vertex.position.y, vertex.position.z, 1.0f };
        const math::Vector4 skinnedNormal =
            bone * math::Vector4{ vertex.normal.x, vertex.normal.y, vertex.normal.z, 0.0f };
        position = position
            + math::Vector3{ skinnedPosition.x, skinnedPosition.y, skinnedPosition.z } * weight;
        normal = normal
            + math::Vector3{ skinnedNormal.x, skinnedNormal.y, skinnedNormal.z } * weight;
        totalWeight += weight;
    }
    if (totalWeight <= 0.0001f) {
        outPosition = vertex.position;
        outNormal = vertex.normal;
        return;
    }
    outPosition = position * (1.0f / totalWeight);
    outNormal = normal * (1.0f / totalWeight);
}

bool SampleMeshShapePoint(ParticleEmitter& emitter, const AnimatorComponent* animator,
                          math::Vector3& outPoint, math::Vector3& outNormal)
{
    if (emitter.runtime.meshShapeVertices.empty()) {
        return false;
    }

    const bool skin = emitter.settings.meshShapeFollowSkinnedAnimation
        && animator != nullptr && !animator->boneMatrices.empty();
    const auto resolveVertex = [&](const MeshShapeVertex& vertex,
                                   math::Vector3& position, math::Vector3& normal) {
        if (skin && vertex.skinned) {
            SkinMeshShapeVertex(vertex, *animator, position, normal);
            return;
        }
        position = vertex.position;
        normal = vertex.normal;
    };

    if (!emitter.runtime.meshShapeTriangles.empty()) {
        const MeshShapeTriangle& triangle = PickMeshShapeTriangle(emitter);
        // 三角形内部の一様分布。(u, v) が外側へ出たら折り返す — sqrt を使う定番より
        // 分岐 1 つ分安く、乱数の消費が 2 回で固定される。
        float u = Random01(emitter);
        float v = Random01(emitter);
        if (u + v > 1.0f) {
            u = 1.0f - u;
            v = 1.0f - v;
        }
        const float w = 1.0f - u - v;

        math::Vector3 position0, position1, position2;
        math::Vector3 normal0, normal1, normal2;
        resolveVertex(emitter.runtime.meshShapeVertices[triangle.indices[0]], position0, normal0);
        resolveVertex(emitter.runtime.meshShapeVertices[triangle.indices[1]], position1, normal1);
        resolveVertex(emitter.runtime.meshShapeVertices[triangle.indices[2]], position2, normal2);
        outPoint = position0 * w + position1 * u + position2 * v;
        outNormal = (normal0 * w + normal1 * u + normal2 * v).NormalizedOr(math::Vector3::UP);
    } else {
        // インデックスを持たないメッシュは面を組めない。従来どおり頂点を一様に引く。
        const size_t lastIndex = emitter.runtime.meshShapeVertices.size() - 1;
        const size_t index = (std::min)(
            static_cast<size_t>(Random01(emitter) * static_cast<float>(emitter.runtime.meshShapeVertices.size())),
            lastIndex);
        resolveVertex(emitter.runtime.meshShapeVertices[index], outPoint, outNormal);
        outNormal = outNormal.NormalizedOr(math::Vector3::UP);
    }

    // meshShapeScale は位置にだけ掛ける。法線は向きしか表さないので、
    // ここで掛けると負のスケール指定で «内向き» に反転してしまう。
    outPoint = outPoint * emitter.settings.meshShapeScale;
    return true;
}

GameObject* FindInSubtree(GameObject& root, const std::string& objectName)
{
    if (root.name == objectName) {
        return &root;
    }
    for (int index = 0; index < root.GetChildCount(); ++index)
        if (GameObject* child = root.GetChild(index))
            if (GameObject* found = FindInSubtree(*child, objectName)) {
                return found;
            }
    return nullptr;
}

/// @brief SubEmitter へイベント数分のスポーンを積む。参照切れは VFX の縮退として無視する。
/// @brief subEmitterScopeRoot が有効ならその GameObject 配下だけを名前で探す (VFXSystem が配る)。
/// @brief .vfx の中の GO は同じ名前を名乗るので、シーン全体で引くと隣のインスタンスを掴む。
/// @brief origin / velocity は «発火元の粒子» のワールド位置と速度。これを渡さないと受け側は
/// @brief 自分の emitPosition からしか湧けず、«斬った位置で火花» / «消えた場所から煙» が作れない。
void QueueSubEmitter(Scene& scene, const ParticleEmitter& emitter,
                     const std::string& objectName, int count,
                     const math::Vector3& origin, const math::Vector3& velocity)
{
    if (objectName.empty() || count <= 0) {
        return;
    }
    GameObject* target = nullptr;
    if (GameObject* scopeRoot = scene.GetGameObject(emitter.settings.subEmitterScopeRoot)) {
        target = FindInSubtree(*scopeRoot, objectName);
    }
    else
        // シーン上の手置き Emitter は従来どおり全体から引く
        target = scene.Find(objectName);
    if (target == nullptr) {
        return;
    }
    auto* targetEmitter = target->GetComponent<ParticleEmitter>();
    if (targetEmitter == nullptr) {
        return;
    }
    // 受け側が一度も回らない構成 (GPU 縮退・非アクティブ・maxParticles = 0) では
    // 消費されないまま積まれ続ける。1 フレームで出せる上限を超えたら黙って捨てる
    // (出せない数を覚えておいても絵には出ず、リストだけが伸びる)。
    if (static_cast<int>(targetEmitter->runtime.injectedSpawns.size())
        >= (std::max)(targetEmitter->settings.maxParticles, 1)) {
        return;
    }
    targetEmitter->runtime.injectedSpawns.push_back({ origin, velocity, count });
}

/// 粒子の衝突解決に使う、物理ワールドと作業領域。
struct ParticleCollisionEnv {
    const physics::World& world; ///< 球キャストを行う物理ワールド。
    Scene& scene; ///< SubEmitter の発火先を持つ Scene。
    std::optional<physics::SphereCastBatch>& sphereCasts; ///< 球キャストの準備済み束。初回の Physics 衝突で作る。
    const physics::ColliderFilter& filter; ///< 衝突するコライダーの絞り込み。
};

/// @brief Particle 1個のPhysics/Plane衝突を解決し、Kill応答ならtrueを返す。
/// @brief filter は Physics 衝突のレイヤー/トリガー絞り込み。粒子ごとに組むと std::function の
/// @brief 生成がループ内に入るので、呼び出し側 (エミッター単位) が 1 本作って回す。
bool ResolveParticleCollision(ParticleEmitter& emitter, Particle& particle,
                              const math::Vector3& nextPosition, const ParticleCollisionEnv& env)
{
    const physics::World& world = env.world;
    Scene& scene = env.scene;
    std::optional<physics::SphereCastBatch>& sphereCasts = env.sphereCasts;
    const physics::ColliderFilter& filter = env.filter;
    physics::RaycastHit hit{};
    bool collided = false;
    math::Vector3 hitPoint = nextPosition;
    math::Vector3 hitNormal = math::Vector3::UP;

    if (emitter.settings.collisionMode == ParticleCollisionMode::Plane) {
        if (nextPosition.y - emitter.settings.collisionRadius <= emitter.settings.collisionPlaneY) {
            collided = true;
            hitPoint = { nextPosition.x, emitter.settings.collisionPlaneY + emitter.settings.collisionRadius, nextPosition.z };
        }
    } else if (emitter.settings.collisionMode == ParticleCollisionMode::Physics) {
        const math::Vector3 travel = nextPosition - particle.position;
        const float distance = travel.Length();
        if (distance > 1.0e-5f) {
            const math::Vector3 direction = travel * (1.0f / distance);
            if (!sphereCasts) {
                sphereCasts.emplace(world.Query().PrepareSphereCasts());
            }
            collided = sphereCasts->Cast(particle.position,
                (std::max)(emitter.settings.collisionRadius, 0.0f), direction, distance, hit, filter);
            if (collided) {
                hitPoint = hit.point + hit.normal * emitter.settings.collisionRadius;
                hitNormal = hit.normal;
            }
        }
    }

    if (!collided) {
        particle.position = nextPosition;
        return false;
    }

    ++emitter.runtime.collisionCountThisFrame;
    // 発火元は «当たった点» と «跳ね返る前の速度»。跳ね返り後を渡すと、火花が壁から
    // 離れる向きに寄って «削れて飛んだ» ように見えない。
    QueueSubEmitter(scene, emitter, emitter.settings.collisionSubEmitter,
                    emitter.settings.subEmitterBurstCount, hitPoint, particle.velocity);
    if (emitter.settings.collisionResponse == ParticleCollisionResponse::Kill) {
        return true;
    }

    particle.position = hitPoint;
    if (emitter.settings.collisionResponse == ParticleCollisionResponse::Stop) {
        particle.velocity = math::Vector3::ZERO;
        return false;
    }

    const float normalVelocity = math::Vector3::Dot(particle.velocity, hitNormal);
    particle.velocity = (particle.velocity - hitNormal * (2.0f * normalVelocity))
        * Clamp01(emitter.settings.collisionBounciness);
    particle.velocity = particle.velocity
        * (std::max)(0.0f, 1.0f - emitter.settings.collisionDamping);
    return false;
}

/// @brief 発生形状ごとに、粒子の発生位置と、形状が与える初速を決める。
/// @note CPU (SpawnParticle) と GPU (InitGpuSpawnEntry) が同じ式・同じ乱数消費順を共有する。
/// transformPoint / transformVector は、シミュレーション空間 (CPU) またはワールド (GPU) への変換。
template<class PointFn, class VectorFn>
void ApplyEmitterShape(ParticleEmitter& emitter, const AnimatorComponent* animator,
                       const PointFn& transformPoint, const VectorFn& transformVector,
                       math::Vector3& position, math::Vector3& shapeVelocity)
{
    switch (emitter.settings.shape) {
    // 球: 球内の一様な位置と、中心から外へ向かう速度。
    case ParticleEmitterShape::Sphere: {
        const math::Vector3 dir = RandomUnitVector(emitter);
        const float radius = (std::max)(emitter.settings.sphereRadius, 0.0f) * std::cbrt(Random01(emitter));
        position = position + transformVector(dir * radius);
        shapeVelocity = transformVector(dir * emitter.settings.velocitySpread);
        break;
    }
    // 円錐: 底面の円盤上の位置と、開き角の内側へ向かう速度。
    case ParticleEmitterShape::Cone: {
        constexpr float DEG_TO_RAD = 3.14159265358979323846f / 180.0f;
        const float angle = (std::max)(emitter.settings.coneAngleDegrees, 0.0f) * DEG_TO_RAD;
        const float theta = Random01(emitter) * angle;
        const float phi = Random01(emitter) * 3.14159265358979323846f * 2.0f;
        const float radius = (std::max)(emitter.settings.coneRadius, 0.0f) * std::sqrt(Random01(emitter));
        const math::Vector3 localOffset = {
            std::cos(phi) * radius,
            0.0f,
            std::sin(phi) * radius
        };
        position = position + transformVector(localOffset);
        const math::Vector3 localShapeVelocity = {
            std::sin(theta) * std::cos(phi) * emitter.settings.velocitySpread,
            std::cos(theta) * emitter.settings.velocitySpread,
            std::sin(theta) * std::sin(phi) * emitter.settings.velocitySpread
        };
        shapeVelocity = transformVector(localShapeVelocity);
        break;
    }
    // 箱: 範囲内の一様な位置。
    case ParticleEmitterShape::Box: {
        const math::Vector3 localOffset = {
            RandomSigned01(emitter) * emitter.settings.boxExtents.x,
            RandomSigned01(emitter) * emitter.settings.boxExtents.y,
            RandomSigned01(emitter) * emitter.settings.boxExtents.z
        };
        position = position + transformVector(localOffset);
        break;
    }
    // メッシュ表面: 表面上の点と、法線方向の速度。
    case ParticleEmitterShape::MeshSurface: {
        math::Vector3 meshPoint;
        math::Vector3 meshNormal;
        if (SampleMeshShapePoint(emitter, animator, meshPoint, meshNormal)) {
            position = transformPoint(emitter.settings.emitPosition + meshPoint);
            shapeVelocity = transformVector(meshNormal * emitter.settings.meshShapeNormalVelocity);
        }
        break;
    }
    case ParticleEmitterShape::Point:
    default:
        break;
    }
}

/// @brief 初速のばらつきを 3 軸へ等方に掛けた、発生側のローカル初速を返す。
/// @note 1 軸でも欠けると、その向きへ出すエミッターで分散がゼロになり全粒子が同じ速度で進む硬い前線になる。
/// 方向そのものは Sphere/Cone の shapeVelocity が持つので、ここは揺らぎだけを担当する。
/// GPU 経路 (InitGpuSpawnEntry) と必ず同じ式・同じ乱数消費順にすること。
math::Vector3 JitteredEmitVelocity(ParticleEmitter& emitter)
{
    const float rx = RandomSigned01(emitter) * emitter.settings.velocitySpread;
    const float ry = RandomSigned01(emitter) * emitter.settings.velocitySpread;
    const float rz = RandomSigned01(emitter) * emitter.settings.velocitySpread;
    return {
        emitter.settings.emitVelocity.x + rx,
        emitter.settings.emitVelocity.y + ry,
        emitter.settings.emitVelocity.z + rz
    };
}

/// @brief エミッターの移動を初速へ引き継ぐ (移動する剣・ロケットの火花が置き去りにならない)。
/// @note Local では親の移動が描画時の変換で既に乗るので、World のときだけ加算する。CPU / GPU 共通。
math::Vector3 AddInheritedEmitterVelocity(const ParticleEmitter& emitter, const math::Vector3& velocity)
{
    if (emitter.settings.inheritVelocity != 0.0f
        && emitter.settings.simulationSpace == ParticleSimulationSpace::World) {
        return velocity + emitter.runtime.emitterVelocity * Clamp01(emitter.settings.inheritVelocity);
    }
    return velocity;
}

/// @brief ばらつきを掛けた寿命を返す (下限 0.001 秒)。
float RandomizedLifetime(ParticleEmitter& emitter)
{
    return (std::max)(0.001f, emitter.settings.lifetime
        * (1.0f + RandomSigned01(emitter) * Clamp01(emitter.settings.lifetimeRandom)));
}

/// @brief CPU 粒子の初速を求める。発生側の初速 + 形状の初速 + エミッターの移動 + 発火元の粒子の速度の割合。
/// @note 発火元の粒子の速度は «割合» で継ぐ。丸ごと継ぐと親と同じ向きへ流れるだけになり、
/// 火花が «弾けた» ように見えない (既定 0 = 継がない)。
template<class VectorFn>
math::Vector3 ComputeSpawnVelocity(ParticleEmitter& emitter, const Transform& transform,
                                   const ParticleInjectedSpawn* injected,
                                   const math::Vector3& shapeVelocity, const VectorFn& transformVector)
{
    math::Vector3 velocity = transformVector(JitteredEmitVelocity(emitter));
    velocity = velocity + shapeVelocity;
    velocity = AddInheritedEmitterVelocity(emitter, velocity);
    if (injected != nullptr && emitter.settings.subEmitterInheritVelocity != 0.0f) {
        const math::Vector3 inherited =
            injected->velocity * Clamp01(emitter.settings.subEmitterInheritVelocity);
        const bool localSpace = emitter.settings.simulationSpace == ParticleSimulationSpace::Local;
        velocity = velocity
            + (localSpace ? InverseTransformEmitterVector(transform, inherited) : inherited);
    }
    return velocity;
}

/// @brief 色・大きさ・回転・寿命など、粒子の初期値を設定する。乱数の消費順は GPU 経路と独立。
void InitSpawnAttributes(ParticleEmitter& emitter, Particle& p, const ParticleInjectedSpawn* injected)
{
    p.color = emitter.settings.colorStart;
    p.size  = emitter.settings.sizeStart;
    p.age   = 0.0f;
    const float startRotation = Random01(emitter) * 3.14159265358979323846f * 2.0f;
    p.rotation = emitter.settings.randomStartRotation ? startRotation : 0.0f;
    p.angularVelocity = emitter.settings.angularVelocityMin
        + (emitter.settings.angularVelocityMax - emitter.settings.angularVelocityMin) * Random01(emitter);
    p.spriteSeed = Random01(emitter);
    p.lifetime = RandomizedLifetime(emitter);
    if (injected && std::isfinite(injected->lifetime) && injected->lifetime > 0.0f) {
        p.lifetime = injected->lifetime;
    }
    p.startSize = emitter.settings.sizeStart;
    p.endSize = emitter.settings.sizeEnd;
    p.startColor = emitter.settings.colorStart;
    p.endColor = emitter.settings.colorEnd;
    p.colorScale = NextColorVariation(emitter);
    p.color = EvaluateParticleColorLinear(emitter, p, 0.0f);
}

/// @brief 初期の年齢が付いているなら、その年齢までの位置・速度・色・大きさを解析的に進める。
/// @note Prewarmは開始時点の寿命分布を作る。逐次更新を避け、重力下の解析解で初期状態を近似する。
/// 近似に使うのは内蔵の Wind 力 (＝重力) だけ。渦や速度場まで解析解にはできないので、
/// それらが主役のエミッターでは prewarm の分布が実際の流れとずれる。
void PrewarmParticle(ParticleEmitter& emitter, Particle& p, float initialAge)
{
    p.age = (std::max)(0.0f, (std::min)(initialAge, p.lifetime * 0.999f));
    if (p.age <= 0.0f) {
        return;
    }
    const math::Vector3 gravity = emitter.settings.GravityAcceleration();
    p.position = p.position + p.velocity * p.age + gravity * (0.5f * p.age * p.age);
    p.velocity = p.velocity + gravity * p.age;
    p.rotation += p.angularVelocity * p.age;
    const float normalizedAge = Clamp01(p.age / p.lifetime);
    p.color = EvaluateParticleColorLinear(emitter, p, normalizedAge);
    const float sizeT = emitter.settings.useSizeCurve
        ? Clamp01(emitter.settings.sizeCurve.Evaluate(normalizedAge))
        : std::pow(normalizedAge, emitter.settings.sizeCurvePower);
    p.size = p.startSize + (p.endSize - p.startSize) * sizeT;
}

/// @brief injected: SubEmitter が渡してきた «発火元» (無ければ nullptr)。位置は発生原点として
/// @brief 据え、速度は subEmitterInheritVelocity の割合だけ初速へ足す。
void SpawnParticle(ParticleEmitter& emitter, const Transform& transform,
                   const AnimatorComponent* animator, float initialAge = 0.0f,
                   const ParticleInjectedSpawn* injected = nullptr)
{
    Particle p;
    const bool localSpace = emitter.settings.simulationSpace == ParticleSimulationSpace::Local;
    const auto transformPoint = [&](const math::Vector3& value) {
        return localSpace ? value : TransformEmitterPoint(transform, value);
    };
    const auto transformVector = [&](const math::Vector3& value) {
        return localSpace ? value : TransformEmitterVector(transform, value);
    };
    p.position = transformPoint(emitter.settings.emitPosition);
    // 発火元の位置を発生原点へ据える。«置き換え» を Shape より前に済ませるのは、
    // Shape のばらつきをこの点の周りに乗せるため (後で上書きすると 1 点から出る糸になる)。
    if (injected != nullptr) {
        p.position = localSpace
            ? InverseTransformEmitterPoint(transform, injected->position)
            : injected->position;
    }
    math::Vector3 shapeVelocity = math::Vector3::ZERO;

    // 発生形状ごとに、粒子の発生位置と、形状が与える初速を決める。
    ApplyEmitterShape(emitter, animator, transformPoint, transformVector, p.position, shapeVelocity);
    p.velocity = ComputeSpawnVelocity(emitter, transform, injected, shapeVelocity, transformVector);
    InitSpawnAttributes(emitter, p, injected);
    PrewarmParticle(emitter, p, initialAge);
    const SpriteFrameState sprite = ComputeSpriteFrameState(
        emitter, Clamp01(p.age / p.lifetime), p.age, p.spriteSeed);
    p.uvRect = sprite.currentRect;
    p.nextUvRect = sprite.nextRect;
    p.spriteBlend = sprite.blend;
    emitter.runtime.particles.push_back(std::move(p));
}

/// @brief CPU の SpawnParticle と同じ Shape/Spread ロジックで GpuSpawnEntry を初期化する
void InitGpuSpawnEntry(GpuSpawnEntry& entry, ParticleEmitter& emitter, const Transform& transform,
                       const AnimatorComponent* animator)
{
    entry.position = TransformEmitterPoint(transform, emitter.settings.emitPosition);
    math::Vector3 shapeVelocity = math::Vector3::ZERO;

    // CPU 経路と同じ式で、発生形状ごとの位置と初速を決める。
    ApplyEmitterShape(emitter, animator,
        [&](const math::Vector3& value) { return TransformEmitterPoint(transform, value); },
        [&](const math::Vector3& value) { return TransformEmitterVector(transform, value); },
        entry.position, shapeVelocity);

    // SpawnParticle と同一の 3 軸等方ジッター。乱数の消費順まで揃えないと
    // CPU/GPU を切り替えただけで見た目が変わってしまう。
    entry.velocity        = TransformEmitterVector(transform, JitteredEmitVelocity(emitter));
    entry.velocity        = entry.velocity + shapeVelocity;
    // inheritVelocity は CPU 経路 (SpawnParticle) と同じ条件・同じ式でここに足す。
    // CS 側の変更は不要で、GpuSpawnEntry.velocity に加算済みの値が入る。
    entry.velocity        = AddInheritedEmitterVelocity(emitter, entry.velocity);
    // 寿命・大きさ・色・回転など、GPU へ渡す粒子の初期値を設定する。
    entry.lifetime        = RandomizedLifetime(emitter);
    entry.size            = emitter.settings.sizeStart;
    entry.colorStart      = emitter.settings.colorStart;
    // 乱数列上の位置は従来の ApplyColorVariation 呼び出しと同じに保つ
    // (動かすと同じ seed から出る粒子の並びが変わる)。
    const math::Vector3 variation = NextColorVariation(emitter);
    entry.colorScale      = { variation.x, variation.y, variation.z, 0.0f };
    entry.spriteSeed      = Random01(emitter);
    entry.uvRect          = ComputeSpriteRect(emitter, 0.0f, 0.0f, entry.spriteSeed);
    const float startRotation = Random01(emitter) * 6.28318530717958647692f;
    entry.rotation        = emitter.settings.randomStartRotation ? startRotation : 0.0f;
    entry.angularVelocity = emitter.settings.angularVelocityMin
        + (emitter.settings.angularVelocityMax - emitter.settings.angularVelocityMin) * Random01(emitter);
}

/// カリング用の境界球を広げていく作業状態。入力に非有限値があれば uncertain を立てる。
struct BoundsBuilder {
    const ParticleEmitterSettings& settings; ///< エミッターの設定。
    const Transform& transform; ///< エミッターの変換。
    bool localSpace; ///< Local シミュレーションか。
    bool uncertain = false; ///< 非有限値が混ざり、境界を保証できないか。
    math::Vector3 center; ///< 境界球の中心。
    double radius = 0.01; ///< 境界球の半径。
    double padding = 0.0; ///< 余白。
    double axisX = 0.0; ///< 軸ごとの拡大率 X。
    double axisY = 0.0; ///< 軸ごとの拡大率 Y。
    double stretchLength = 0.0; ///< ストレッチの基本長。
    double stretchVelocity = 0.0; ///< ストレッチの速度係数。

    BoundsBuilder(const ParticleEmitter& emitter, const Transform& tf)
        : settings(emitter.settings), transform(tf),
          localSpace(emitter.settings.simulationSpace == ParticleSimulationSpace::Local)
    {
        center = TransformEmitterPoint(transform, settings.emitPosition);
        if (!FinitePoint(center)) {
            uncertain = true;
            center = FinitePoint(transform.worldPosition) ? transform.worldPosition : math::Vector3{};
        }
        padding = (std::max)(FiniteValue(settings.culling.cullingBoundsPadding), 0.0);
        axisX = (std::max)(FiniteValue(settings.sizeAxisScale.x), 0.0001);
        axisY = (std::max)(FiniteValue(settings.sizeAxisScale.y), 0.0001);
        stretchLength = (std::max)(FiniteValue(settings.stretchedLengthScale), 0.0);
        stretchVelocity = (std::max)(FiniteValue(settings.stretchedVelocityScale), 0.0);
    }

    /// @brief 3 成分が有限か。
    static bool FinitePoint(const math::Vector3& point)
    {
        return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
    }
    /// @brief 有限ならその値、そうでなければ fallback を返し、不確定の印を立てる。
    double FiniteValue(float value, double fallback = 0.0)
    {
        if (std::isfinite(value)) {
            return static_cast<double>(value);
        }
        uncertain = true;
        return fallback;
    }
    /// @brief 2 点間の距離。非有限なら 0 を返し、不確定の印を立てる。
    double Distance(const math::Vector3& first, const math::Vector3& second)
    {
        if (!FinitePoint(first) || !FinitePoint(second)) {
            uncertain = true;
            return 0.0;
        }
        // 有限でも遠い座標は Vector3::LengthSq() でオーバーフローし得るため、倍精度で差を求める。
        const double x = static_cast<double>(first.x) - second.x;
        const double y = static_cast<double>(first.y) - second.y;
        const double z = static_cast<double>(first.z) - second.z;
        return std::sqrt(x * x + y * y + z * z);
    }
    /// @brief シミュレーション空間の点をワールドへ直す。
    math::Vector3 WorldPoint(const math::Vector3& point) const
    {
        return localSpace ? TransformEmitterPoint(transform, point) : point;
    }
    /// @brief 大きさ size・速さ speed の粒子の板が覆う半径。
    double CardRadius(float size, double speed)
    {
        double stretch = 1.0;
        if (settings.renderMode == ParticleRenderMode::StretchedBillboard && speed > 1.0e-4) {
            stretch = stretchLength + speed * stretchVelocity;
        }
        // ParticleCommon は正方形を回転してから軸別に拡大するため、最大軸長の √2 / 2 倍で全回転を覆う。
        return std::abs(FiniteValue(size)) * 0.7071067811865476
            * (std::max)(axisX, axisY * stretch);
    }
    /// @brief 点 point を中心から extent の広がりで含むように半径を広げる。
    void Include(const math::Vector3& point, double extent)
    {
        radius = (std::max)(radius, Distance(point, center) + extent + padding);
    }
};

/// @brief 粒子が 1 つでもあるとき、実際の粒子と軌跡の点を囲むように境界球を広げる。
void IncludeLiveParticles(const ParticleEmitter& emitter, BoundsBuilder& b)
{
    const auto& settings = b.settings;
    const math::Vector3 first = b.WorldPoint(emitter.runtime.particles.front().position);
    if (BoundsBuilder::FinitePoint(first)) {
        b.center = first;
    }
    else {
        b.uncertain = true;
    }
    const double widthScale = settings.trail.trailEnabled
        ? (std::max)(1.0, std::abs(b.FiniteValue(settings.trail.trailWidthScale))) : 1.0;
    const int historyLimit = std::clamp(settings.trail.trailPointCount, 1, kMaxParticleTrailPoints);
    for (const Particle& particle : emitter.runtime.particles) {
        double speed = 0.0;
        if (settings.renderMode == ParticleRenderMode::StretchedBillboard) {
            const math::Vector3 velocity = b.localSpace
                ? TransformEmitterVector(b.transform, particle.velocity) : particle.velocity;
            speed = b.Distance(velocity, {});
        }
        const double bodyRadius = b.CardRadius(particle.size, speed);
        double historyRadius = bodyRadius * widthScale;
        if (settings.trail.trailEnabled && settings.trail.trailRibbon) {
            const double configuredWidth = b.FiniteValue(settings.trail.trailRibbonWidth);
            const double width = configuredWidth > 0.0 ? configuredWidth : std::abs(b.FiniteValue(particle.size));
            // リボンの半幅にマイター上限 2 を掛ける。BuildRibbonMiterNormals は 1 / cos を 2 以下に制限する。
            historyRadius = width * widthScale;
        }
        b.Include(b.WorldPoint(particle.position), settings.trail.trailEnabled
            ? (std::max)(bodyRadius, historyRadius) : bodyRadius);
        if (!settings.trail.trailEnabled) {
            continue;
        }
        const int used = (std::min)(static_cast<int>(particle.trailCount), historyLimit);
        for (int point = 0; point < used; ++point) {
            b.Include(b.WorldPoint(particle.trailPoints[static_cast<std::size_t>(point)]), historyRadius);
        }
    }
}

/// @brief 発生形状の最大半径。
double EmitterShapeRadius(const ParticleEmitter& emitter, BoundsBuilder& b)
{
    const auto& settings = b.settings;
    double shapeRadius = 0.0;
    if (settings.shape == ParticleEmitterShape::Sphere) {
        shapeRadius = std::abs(b.FiniteValue(settings.sphereRadius));
    }
    if (settings.shape == ParticleEmitterShape::Cone) {
        shapeRadius = std::abs(b.FiniteValue(settings.coneRadius));
    }
    if (settings.shape == ParticleEmitterShape::Box) {
        shapeRadius = b.Distance(settings.boxExtents, {});
    }
    if (settings.shape == ParticleEmitterShape::MeshSurface) {
        for (const auto& vertex : emitter.runtime.meshShapeVertices) {
            shapeRadius = (std::max)(shapeRadius, b.Distance(vertex.position, {}));
        }
    }
    return shapeRadius;
}

/// @brief 速度カーブの最大倍率。カーブを使わなければ 1。
double MaxVelocityCurveScale(const ParticleEmitterSettings& settings, BoundsBuilder& b)
{
    if (!settings.useVelocityCurve) {
        return 1.0;
    }
    double travelScale = 0.0;
    const auto count = (std::min)(settings.velocityCurve.keyCount,
        static_cast<uint32_t>(settings.velocityCurve.keys.size()));
    for (uint32_t key = 0; key < count; ++key) {
        travelScale = (std::max)(travelScale, b.FiniteValue(settings.velocityCurve.keys[key].value));
    }
    return travelScale;
}

/// @brief 粒子が空 (または CPU から読めない GPU プール) のとき、負スケールも考慮した発生・移動範囲で半径を広げる。
void IncludeEmissionRange(const ParticleEmitter& emitter, BoundsBuilder& b)
{
    const auto& settings = b.settings;
    const Transform& transform = b.transform;
    const double transformScale = (std::max)({std::abs(b.FiniteValue(transform.worldScale.x)),
        std::abs(b.FiniteValue(transform.worldScale.y)), std::abs(b.FiniteValue(transform.worldScale.z))});
    const double shapeRadius = EmitterShapeRadius(emitter, b);
    const double lifetime = (std::max)(b.FiniteValue(settings.lifetime), 0.0)
        * (1.0 + std::clamp(b.FiniteValue(settings.lifetimeRandom), 0.0, 1.0));
    const double speed = b.Distance(settings.emitVelocity, {})
        + std::sqrt(3.0) * std::abs(b.FiniteValue(settings.velocitySpread))
        + std::abs(b.FiniteValue(settings.inheritVelocity)) * b.Distance(emitter.runtime.emitterVelocity, {})
        + b.Distance(settings.gravity, {}) * lifetime;
    const double travelScale = MaxVelocityCurveScale(settings, b);
    const float size = static_cast<float>((std::max)(std::abs(b.FiniteValue(settings.sizeStart)),
        std::abs(b.FiniteValue(settings.sizeEnd))));
    const double positionScale = b.localSpace ? transformScale : 1.0;
    b.radius += shapeRadius * transformScale + speed * lifetime * travelScale * positionScale + b.CardRadius(size, speed) + b.padding;
    // GPU の流れは実際の発生・履歴の位置を読み戻しなしで囲んでいるため、その境界を保持する。
    if (emitter.runtime.gpuInitialized && !emitter.runtime.gpuClearPending
        && emitter.runtime.flowMinimumAge < emitter.runtime.flowMaxLifetime) {
        const double flowSpeed = (std::max)(b.FiniteValue(emitter.runtime.flowSpeedBound), speed);
        b.Include(emitter.runtime.flowBoundsCenter, (std::max)(b.FiniteValue(emitter.runtime.flowBoundsRadius), 0.0)
            + b.CardRadius(size, flowSpeed));
    }
}

/// @brief GPU パーティクル: バッファ初期化・スポーン・CS Dispatch・DrawInstanced
void UpdateParticleBounds(ParticleEmitter& emitter, const Transform& transform)
{
    BoundsBuilder b(emitter, transform);
    if (!emitter.runtime.particles.empty()) {
        IncludeLiveParticles(emitter, b);
    } else {
        IncludeEmissionRange(emitter, b);
    }
    // 不正な入力では有限の境界球を使い、NaN によりエミッター全体がカリングされるのを防ぐ。
    const double maximumRadius = (std::numeric_limits<float>::max)();
    const bool radiusOverflow = !std::isfinite(b.radius) || b.radius * 1.00001 + 1.0e-4 > maximumRadius;
    const bool unbounded = b.uncertain || radiusOverflow;
    emitter.runtime.boundsCenter = radiusOverflow ? math::Vector3{} : b.center;
    emitter.runtime.boundsRadius = unbounded
        ? static_cast<float>(maximumRadius)
        : static_cast<float>((std::min)(b.radius * 1.00001 + 1.0e-4, maximumRadius));
}

/// CPU シミュレーション 1 ステップの入力。
struct CpuSimulationStep {
    const Transform& transform; ///< エミッターの変換。
    const AnimatorComponent* animator; ///< メッシュ発生用のアニメーター。無ければ null。
    float dt; ///< このステップの経過秒。
    float time; ///< 現在時刻 (秒)。
    uint64_t frameCount; ///< 現在のフレーム番号。lastCpuSimulationFrame に刻み、同一フレームの二重更新を防ぐ。
    const std::vector<ActiveFlowField>& flowFields; ///< シーンの流れの場。
    const physics::World& world; ///< 衝突を解決する物理ワールド。
    Scene& scene; ///< SubEmitter の発火先を持つ Scene。
    std::optional<physics::SphereCastBatch>& sphereCasts; ///< 球キャストの準備済み束。エミッター間で使い回す。
};

/// @brief 粒子 1 個のワールド位置。保持しているのはシミュレーション空間の値で、Local なら世界の値ではない。
math::Vector3 ParticleWorldPosition(const ParticleEmitter& emitter, const Transform& tf, const Particle& particle)
{
    return emitter.settings.simulationSpace == ParticleSimulationSpace::Local
        ? TransformEmitterPoint(tf, particle.position) : particle.position;
}

/// @brief 粒子 1 個のワールド速度。SubEmitter へ «発火元» として渡すときに使う。
math::Vector3 ParticleWorldVelocity(const ParticleEmitter& emitter, const Transform& tf, const Particle& particle)
{
    return emitter.settings.simulationSpace == ParticleSimulationSpace::Local
        ? TransformEmitterVector(tf, particle.velocity) : particle.velocity;
}

/// @brief 直前に発生した粒子を元に、誕生時の SubEmitter を積む。
void QueueBirthSubEmitter(ParticleEmitter& emitter, const CpuSimulationStep& step)
{
    if (emitter.settings.birthSubEmitter.empty() || emitter.runtime.particles.empty()) {
        return;
    }
    const Particle& spawned = emitter.runtime.particles.back();
    QueueSubEmitter(step.scene, emitter, emitter.settings.birthSubEmitter,
                    emitter.settings.subEmitterBurstCount,
                    ParticleWorldPosition(emitter, step.transform, spawned),
                    ParticleWorldVelocity(emitter, step.transform, spawned));
}

/// @brief 外から注入された粒子を、容量の範囲で発生させる。
/// @note 注入されたスポーンはレート/バーストより先に消費する。後回しにすると「斬った
/// 位置の火花」が maxParticles 到達で黙って落ちる。イベントで 1 度だけ出る粒の
/// 欠落は、常時湧く粒より目立つため。
/// ループ中に injectedSpawns から消さない: SpawnParticle → QueueBirthSubEmitter が自分自身を
/// birthSubEmitter として積み返すことがあり、走査中の push_back で参照が無効化
/// されるため、添字で回して最後にまとめて消す。
void SpawnInjectedParticles(ParticleEmitter& emitter, const CpuSimulationStep& step, int particleCapacity)
{
    for (std::size_t index = 0; index < emitter.runtime.injectedSpawns.size(); ++index) {
        const ParticleInjectedSpawn injected = emitter.runtime.injectedSpawns[index];
        for (int spawn = 0; spawn < injected.count
             && static_cast<int>(emitter.runtime.particles.size()) < particleCapacity; ++spawn) {
            SpawnParticle(emitter, step.transform, step.animator, 0.0f, &injected);
            QueueBirthSubEmitter(emitter, step);
        }
    }
    emitter.runtime.injectedSpawns.clear();
}

/// @brief 保留中のバーストを発生させる。プリウォーム中なら、ランダムな年齢を付ける。
void SpawnBurstParticles(ParticleEmitter& emitter, const CpuSimulationStep& step, int particleCapacity)
{
    const int burstCount = (std::max)(emitter.runtime.burstPending, 0);
    for (int index = 0; index < burstCount
         && static_cast<int>(emitter.runtime.particles.size()) < particleCapacity; ++index) {
        const float warmAge = emitter.runtime.prewarmSpawnPending > 0
            ? Random01(emitter) * (std::min)(
                emitter.settings.duration > 0.0f ? emitter.settings.duration : emitter.settings.lifetime,
                emitter.settings.lifetime)
            : 0.0f;
        SpawnParticle(emitter, step.transform, step.animator, warmAge);
        if (emitter.runtime.prewarmSpawnPending > 0) {
            --emitter.runtime.prewarmSpawnPending;
        }
        QueueBirthSubEmitter(emitter, step);
    }
    emitter.runtime.burstPending = 0;
}

/// @brief 発生率と時間から端数を貯め、1 を超えるたびに粒子を 1 つ発生させる。容量が満杯なら端数を捨てる。
void SpawnByEmitRate(ParticleEmitter& emitter, const CpuSimulationStep& step, bool canEmit, int particleCapacity)
{
    if (static_cast<int>(emitter.runtime.particles.size()) >= particleCapacity) {
        emitter.runtime.emitAccum = 0.0f;
    } else if (canEmit) {
        emitter.runtime.emitAccum += emitter.settings.emitRate * emitter.runtime.lodRateScale
            * EmitRateCurveScale(emitter) * step.dt;
    }
    while (emitter.runtime.emitAccum >= 1.0f
           && static_cast<int>(emitter.runtime.particles.size()) < particleCapacity) {
        emitter.runtime.emitAccum -= 1.0f;
        SpawnParticle(emitter, step.transform, step.animator);
        QueueBirthSubEmitter(emitter, step);
    }
    if (static_cast<int>(emitter.runtime.particles.size()) >= particleCapacity) {
        emitter.runtime.emitAccum = 0.0f;
    }
}

/// @brief 注入 → バースト → 発生率の順にこのステップの粒子を発生させる。何も発生しないなら端数を捨てる。
void EmitParticles(ParticleEmitter& emitter, const CpuSimulationStep& step)
{
    const int particleCapacity = (std::max)(emitter.settings.maxParticles, 0);
    const bool canEmit = emitter.runtime.emitThisFrame;
    if (canEmit || emitter.runtime.burstPending > 0 || !emitter.runtime.injectedSpawns.empty()) {
        SpawnInjectedParticles(emitter, step, particleCapacity);
        SpawnBurstParticles(emitter, step, particleCapacity);
        SpawnByEmitRate(emitter, step, canEmit, particleCapacity);
    } else {
        emitter.runtime.emitAccum = 0.0f;
        emitter.runtime.burstPending = 0;
    }
}

/// @brief Physics 衝突で見るコライダーの絞り込みを作る。エミッター単位で 1 本作って粒子数ぶん回す。
physics::ColliderFilter MakeCollisionFilter(std::uint32_t collisionLayerMask)
{
    return [collisionLayerMask](const physics::ColliderInstance& instance) {
        // トリガーは «通過を検知する体積» で、跳ね返る面ではない。素通しにしないと
        // 見えない判定ボリュームの表面で火花が止まる。
        if (instance.isTrigger) {
            return false;
        }
        if (instance.layer < 0 || instance.layer > 31) {
            return true;
        }
        return (collisionLayerMask & (1u << static_cast<unsigned>(instance.layer))) != 0u;
    };
}

/// @brief 重力と流れの場を速度へ加える。
/// @note 流れはすべてワールドで効く。乱流・周回・放射・焼いた場・シーンの場が 1 本の
/// 評価器を通るので、種類ごとに «どの空間で効くか» を覚える必要が無い。
/// 順序は GPU (ParticleGpuSim.cs.hlsl) と同じ «重力 → 緩和»。
void ApplyForcesToParticle(const ParticleEmitter& emitter, const CpuSimulationStep& step,
                           const std::vector<ActiveFlowField>& emitterForces,
                           Particle& particle, float coupling)
{
    const Transform& tf = step.transform;
    const float dt = step.dt;
    if (emitter.settings.simulationSpace == ParticleSimulationSpace::Local) {
        const math::Vector3 worldPosition = TransformEmitterPoint(tf, particle.position);
        math::Vector3 worldVelocity = TransformEmitterVector(tf, particle.velocity);
        worldVelocity = worldVelocity + emitter.settings.gravity * dt;
        ApplyFlowFields(emitterForces, emitter.settings.flowFieldChannels,
                        worldPosition, worldVelocity, {dt, step.time, coupling});
        particle.velocity = InverseTransformEmitterVector(tf, worldVelocity);
    } else {
        particle.velocity = particle.velocity + emitter.settings.gravity * dt;
        ApplyFlowFields(emitterForces, emitter.settings.flowFieldChannels,
                        particle.position, particle.velocity, {dt, step.time, coupling});
    }
}

/// @brief 粒子を nextPosition へ動かし、衝突を解決する。Kill 応答ならtrueを返す。
/// @note Local では粒子をワールドへ写して衝突を解決し、結果をシミュレーション空間へ戻す。
bool MoveParticleWithCollision(ParticleEmitter& emitter, const CpuSimulationStep& step,
                               const ParticleCollisionEnv& env, Particle& particle,
                               const math::Vector3& nextPosition)
{
    const Transform& tf = step.transform;
    if (emitter.settings.simulationSpace != ParticleSimulationSpace::Local
        || emitter.settings.collisionMode == ParticleCollisionMode::None) {
        return ResolveParticleCollision(emitter, particle, nextPosition, env);
    }
    Particle worldParticle = particle;
    worldParticle.position = TransformEmitterPoint(tf, particle.position);
    worldParticle.velocity = TransformEmitterVector(tf, particle.velocity);
    const bool killed = ResolveParticleCollision(
        emitter, worldParticle, TransformEmitterPoint(tf, nextPosition), env);
    particle.position = InverseTransformEmitterPoint(tf, worldParticle.position);
    particle.velocity = InverseTransformEmitterVector(tf, worldParticle.velocity);
    return killed;
}

/// @brief 年齢に応じた回転・スプライト・色・大きさ・軌跡を更新する。
void UpdateParticleAppearance(const ParticleEmitter& emitter, Particle& particle,
                              float normalizedAge, float dt)
{
    // 回転カーブは角速度への時間倍率。勢いよく回り始めて減速する破片が作れる。
    particle.rotation += particle.angularVelocity * dt
        * (emitter.settings.useRotationCurve
               ? emitter.settings.rotationCurve.Evaluate(normalizedAge) : 1.0f);
    const SpriteFrameState sprite = ComputeSpriteFrameState(
        emitter, normalizedAge, particle.age, particle.spriteSeed);
    particle.uvRect = sprite.currentRect;
    particle.nextUvRect = sprite.nextRect;
    particle.spriteBlend = sprite.blend;
    particle.color = EvaluateParticleColorLinear(emitter, particle, normalizedAge);
    const float sizeT = emitter.settings.useSizeCurve
        ? Clamp01(emitter.settings.sizeCurve.Evaluate(normalizedAge))
        : std::pow(normalizedAge, emitter.settings.sizeCurvePower);
    particle.size = particle.startSize + (particle.endSize - particle.startSize) * sizeT;
    // 速さによる大きさ。火花が «速いほど大きく (= 長く) 見える» を作る。
    if (emitter.settings.useSpeedSizeCurve) {
        particle.size *= (std::max)(emitter.settings.speedSizeCurve.Evaluate(
            NormalizedParticleSpeed(emitter, particle)), 0.0f);
    }
}

/// @brief 粒子 1 個を 1 ステップ進める。寿命切れか衝突で Kill されたら false を返す。
bool AdvanceParticle(ParticleEmitter& emitter, const CpuSimulationStep& step,
                     const std::vector<ActiveFlowField>& emitterForces,
                     const ParticleCollisionEnv& env, Particle& particle)
{
    const float dt = step.dt;
    particle.age += dt;
    if (particle.age >= particle.lifetime) {
        ++emitter.runtime.deathCountThisFrame;
        // 消えた «その場所» と最後の速度。これが無いと煙が発生源へ戻って湧く。
        QueueSubEmitter(step.scene, emitter, emitter.settings.deathSubEmitter,
                        emitter.settings.subEmitterBurstCount,
                        ParticleWorldPosition(emitter, step.transform, particle),
                        ParticleWorldVelocity(emitter, step.transform, particle));
        return false;
    }
    const float normalizedAge = Clamp01(particle.age / (std::max)(particle.lifetime, 0.001f));
    // Drag over Lifetime カーブは flowCoupling への時間倍率。
    const float dragScale = emitter.settings.useDragCurve
        ? (std::max)(emitter.settings.dragCurve.Evaluate(normalizedAge), 0.0f) : 1.0f;
    ApplyForcesToParticle(emitter, step, emitterForces, particle, emitter.settings.flowCoupling * dragScale);
    const float velocityScale = emitter.settings.useVelocityCurve
        ? (std::max)(emitter.settings.velocityCurve.Evaluate(normalizedAge), 0.0f) : 1.0f;
    const math::Vector3 nextPosition = particle.position + particle.velocity * (dt * velocityScale);
    if (MoveParticleWithCollision(emitter, step, env, particle, nextPosition)) {
        return false;
    }
    UpdateParticleAppearance(emitter, particle, normalizedAge, dt);
    AppendParticleTrailPoint(emitter, particle, dt);
    return true;
}

/// @note world が null なら物理衝突を解決しない。Scene の更新と検証ツールは同じ CPU 経路を使う。
void SimulateCpuEmitter(ParticleEmitter& emitter, const CpuSimulationStep& step)
{
    // 同期段。Inspect / Scrub などシステムの外から直接入る経路でも、点群を先に揃える。
    SyncMeshShapePoints(emitter);
    emitter.runtime.lastCpuSimulationFrame = step.frameCount;
    emitter.runtime.collisionCountThisFrame = 0;
    emitter.runtime.deathCountThisFrame = 0;
    EmitParticles(emitter, step);

    // このエミッターに効く力をワールド空間で 1 回だけ解決する
    // (粒子ごとに解決すると同じ計算を粒子数ぶん繰り返すことになる)。
    std::vector<ActiveFlowField> emitterForces;
    ResolveEmitterForces(emitter, step.transform, step.flowFields, emitterForces);

    const physics::ColliderFilter collisionFilter = MakeCollisionFilter(emitter.settings.collisionLayerMask);
    const ParticleCollisionEnv env{step.world, step.scene, step.sphereCasts, collisionFilter};
    auto& particles = emitter.runtime.particles;
    auto survivor = particles.begin();
    for (auto it = particles.begin(); it != particles.end(); ++it) {
        if (!AdvanceParticle(emitter, step, emitterForces, env, *it)) {
            continue;
        }
        if (survivor != it) {
            *survivor = std::move(*it);
        }
        ++survivor;
    }
    particles.erase(survivor, particles.end());
    UpdateParticleBounds(emitter, step.transform);
}
}
using namespace particle_simulation_detail;
void UpdateParticleCpuSimulation(Scene& scene, physics::World& world, float deltaTime, float time, uint64_t frameCount)
{
    // 場はカメラに属さない。Scene のフレームキャッシュを 3 経路 (CPU 更新・エディタの
    // スクラブ・描画パス) で共有し、simulationMode やビューで軌道が割れないようにする。
    const auto flowSnapshot = scene.FlowFrame().fields;
    const std::vector<ActiveFlowField>& flowFields = *flowSnapshot;
    std::optional<physics::SphereCastBatch> sphereCasts;
    for (EntityID id : scene.GetEntities<ParticleEmitter>()) {
        auto* emitter = scene.GetComponent<ParticleEmitter>(id);
        GameObject* gameObject = scene.GetGameObject(id);
        if (!emitter || !gameObject || !gameObject->activeInHierarchy()
            || !emitter->settings.enabled
            || CanUseGpuSimulation(emitter->settings, &emitter->runtime.material)) {
            continue;
        }
        // GPU指定を一時的にCPUへ縮退した場合、制約解除後に古いGPU粒子が復活しないよう履歴を破棄する。
        if (emitter->settings.simulationMode == ParticleSimulationMode::Gpu) {
            emitter->runtime.gpuClearPending = true;
        }
        // 発生側は ParticleSimulationSystem が止めるが、粒子の更新はこちら。
        // 見ないと «発生は止まるのに既存の粒子は動き続ける» 中途半端な一時停止になる。
        if (emitter->settings.culling.pauseWhenCulled && emitter->runtime.isCulledThisFrame) {
            continue;
        }
        if (emitter->runtime.lastCpuSimulationFrame == frameCount) {
            continue;
        }
        const auto* animator = FindParticleAnimator(*gameObject);
        // VFX Editor のプレビュー速度 (一時停止 / スロー / 倍速) をエミッター単位で dt へ注入する。
        const float scaledDt = deltaTime * emitter->GetEditorTimeScale(frameCount);
        SimulateCpuEmitter(*emitter, CpuSimulationStep{gameObject->transform, animator, scaledDt, time,
                           frameCount, flowFields, world, scene, sphereCasts});
    }
}

/// @brief Atlas 各コマの可視画素率 frameCoverage を見て、粒子が 1 つでも見えているかを返す。
/// @param[in] frameCoverage 空なら粒子の有無 (大きさ・α) だけを検査する。
bool HasVisibleParticle(const ParticleEmitter& emitter, std::span<const float> frameCoverage,
                        int columns, int rows)
{
    for (const Particle& particle : emitter.runtime.particles) {
        if (particle.size <= 0.0f || particle.color.w <= 0.01f) {
            continue;
        }
        if (frameCoverage.empty()) {
            return true;
        }
        const auto coverageOf = [&](const math::Vector4& uvRect) {
            const int column = std::clamp(static_cast<int>(std::lround(uvRect.x * columns)), 0, columns - 1);
            const int row = std::clamp(static_cast<int>(std::lround(uvRect.y * rows)), 0, rows - 1);
            const std::size_t index = static_cast<std::size_t>(row * columns + column);
            return index < frameCoverage.size() ? frameCoverage[index] : 0.0f;
        };
        const float coverage = coverageOf(particle.uvRect) * (1.0f - particle.spriteBlend)
            + coverageOf(particle.nextUvRect) * particle.spriteBlend;
        if (coverage * particle.color.w > 0.001f) {
            return true;
        }
    }
    return false;
}

bool InspectParticleEmitterLoop(const ParticleEmitterTarget& target,
                                int fps, int cycles, std::span<const float> frameCoverage,
                                ParticleLoopInspection& out)
{
    Scene& scene = target.scene;
    GameObject& gameObject = target.gameObject;
    ParticleEmitter& emitter = target.emitter;
    out = {};
    if (fps <= 0 || cycles <= 0 || emitter.settings.duration <= 0.0f || !emitter.settings.loop
        || emitter.settings.simulationMode != ParticleSimulationMode::Cpu) {
        return false;
    }
    out.fps = fps;
    const float dt = 1.0f / static_cast<float>(fps);
    const int cycleFrames = (std::max)(1, static_cast<int>(std::lround(emitter.settings.duration * fps)));
    const int totalFrames = cycleFrames * cycles;
    const int columns = (std::max)(emitter.runtime.material.flipbook.spriteColumns, 1);
    const int rows = (std::max)(emitter.runtime.material.flipbook.spriteRows, 1);
    const auto flowSnapshot = scene.FlowFrame().fields;
    const std::vector<ActiveFlowField>& flowFields = *flowSnapshot;
    const auto* animator = FindParticleAnimator(gameObject);
    emitter.ResetPlayback();
    emitter.runtime.lastPlaybackFrame = UINT64_MAX;
    std::optional<physics::SphereCastBatch> sphereCasts;
    for (int frame = 0; frame < totalFrames; ++frame) {
        const float time = static_cast<float>(frame + 1) * dt;
        (void)AdvanceParticleEmitterPlaybackAtFrame(emitter, gameObject.transform, dt,
                                                     static_cast<std::uint64_t>(frame));
        SimulateCpuEmitter(emitter, CpuSimulationStep{gameObject.transform, animator, dt, time,
                           static_cast<std::uint64_t>(frame), flowFields, target.world, scene, sphereCasts});
        ++out.sampledFrames;
        if (HasVisibleParticle(emitter, frameCoverage, columns, rows)) {
            continue;
        }
        ++out.emptyFrames;
        if (out.firstEmptyFrame < 0) {
            out.firstEmptyFrame = frame;
        }
        const int phase = frame % cycleFrames;
        if (phase <= 1 || phase >= cycleFrames - 2) {
            ++out.boundaryEmptyFrames;
        }
    }
    return true;
}

void ScrubParticleEmitterForEditor(const ParticleEmitterTarget& subject,
                                   float targetTime, float time, uint64_t frameCount)
{
    Scene& scene = subject.scene;
    GameObject& gameObject = subject.gameObject;
    ParticleEmitter& emitter = subject.emitter;
    // 巻き戻し。randomState が randomSeed に戻るため、同じ targetTime へのスクラブは常に同じ結果になる。
    emitter.ResetPlayback();

    // GPU 粒子は CS 側バッファの履歴を任意時刻へ巻き戻せないため、リスタートのみで返す。
    if (CanUseGpuSimulation(emitter.settings, &emitter.runtime.material)) {
        // 直後の Prewarm 一括投入でスクラブ結果が壊れないようにする
        emitter.runtime.prewarmed = true;
        return;
    }

    // 固定ステップで決定論的に早送りする。上限を設けて極端な値でエディターが固まるのを防ぐ。
    constexpr int SCRUB_FPS = 60;
    constexpr float FIXED_STEP = 1.0f / static_cast<float>(SCRUB_FPS);
    constexpr float MAX_SCRUB_SECONDS = 60.0f;
    const float target = (std::min)((std::max)(targetTime, 0.0f), MAX_SCRUB_SECONDS);

    const auto flowSnapshot = scene.FlowFrame().fields;
    const std::vector<ActiveFlowField>& flowFields = *flowSnapshot;
    const auto* animator = FindParticleAnimator(gameObject);

    // 累積 float 時刻から最後の刻みを切ると発生量の境界を取りこぼす。整数フレームと端数に分ける。
    int wholeSteps = std::isfinite(target)
        ? static_cast<int>(static_cast<double>(target) * SCRUB_FPS) : 0;
    // 31/60 秒など float に丸めると境界の直前になる値も、同じ整数フレームへ戻す。
    if (target == static_cast<float>(static_cast<double>(wholeSteps + 1) / SCRUB_FPS)) {
        ++wholeSteps;
    }
    std::optional<physics::SphereCastBatch> sphereCasts;
    const auto simulateStep = [&](float step) {
        (void)StepParticleEmitterPlayback(emitter, gameObject.transform, step);
        SimulateCpuEmitter(emitter, CpuSimulationStep{gameObject.transform, animator, step, time,
                           frameCount, flowFields, subject.world, scene, sphereCasts});
    };
    for (int index = 0; index < wholeSteps; ++index) {
        simulateStep(FIXED_STEP);
    }
    const float remainder = target - static_cast<float>(static_cast<double>(wholeSteps) / SCRUB_FPS);
    if (remainder > 0.0f) {
        simulateStep(remainder);
    }

    // スクラブ後に Prewarm の一括投入や同フレームの通常再生が重なって状態を壊さないようにする。
    emitter.runtime.prewarmed              = true;
    emitter.runtime.lastPlaybackFrame      = frameCount;
    emitter.runtime.lastCpuSimulationFrame = frameCount;
}
}
