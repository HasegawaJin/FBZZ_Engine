/// @file    RenderObjectBounds.cpp
/// @brief   描画物のワールド境界 (球と箱) の計算。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#include "RenderObjectBounds.hpp"
#include "RenderObjectQueries.hpp"
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace fbzz::scene {

bool IsReliableOccluder(const renderer::Mesh& mesh)
{
    if (mesh.boundsRadius <= 0.0f) {
        return false;
    }

    // 立方体で 0.577、球で 1.0。板・壁・棒はこれを大きく下回る。
    // 0.40 は「立方体は通し、厚み比 1:4 を超える扁平は落とす」あたりの線。
    constexpr float kMinFillRatio = 0.40f;
    const float minExtent = std::min({ mesh.boundsExtents.x,
                                       mesh.boundsExtents.y,
                                       mesh.boundsExtents.z });
    return minExtent / mesh.boundsRadius >= kMinFillRatio;
}

renderer::WorldBounds ComputeWorldBounds(const Transform& tf, const renderer::Mesh& mesh, float padding)
{
    const math::Matrix4 world = tf.GetWorldMatrix();
    return ComputeWorldBounds(world, ComputeWorldBoundsScale(world), mesh, padding);
}

float ComputeWorldBoundsScale(const math::Matrix4& world)
{
    // 各軸の最大ノルムを使うと、非一様・負スケールでも境界球が小さくなり過ぎない。
    const float sx = std::sqrt(world.m[0][0]*world.m[0][0] + world.m[1][0]*world.m[1][0] + world.m[2][0]*world.m[2][0]);
    const float sy = std::sqrt(world.m[0][1]*world.m[0][1] + world.m[1][1]*world.m[1][1] + world.m[2][1]*world.m[2][1]);
    const float sz = std::sqrt(world.m[0][2]*world.m[0][2] + world.m[1][2]*world.m[1][2] + world.m[2][2]*world.m[2][2]);
    return std::max({ sx, sy, sz });
}

namespace {

/// @note 物体ごとに毎フレーム引くので、キーの文字列を呼び出しのたびに作らない。
const std::string LEAF_WIND_STRENGTH = "leafWindStrength"; ///< 葉の風の強さのパラメーター名。

/// @brief 材質の風強度を読み、設定がない場合と無効な値を区別せず空値に戻す。
/// @param[in] parameters 材質原本またはスロット上書きのパラメーター。
template<class ParameterMap>
std::optional<float> ReadLeafWindStrength(const ParameterMap& parameters)
{
    const auto found = parameters.find(LEAF_WIND_STRENGTH);
    if (found == parameters.end() || found->second.size() != 1) {
        return std::nullopt;
    }
    const float strength = static_cast<float>(found->second.front());
    if (!std::isfinite(strength)) {
        return std::nullopt;
    }
    return strength;
}

/// @brief 同じ材質原本の風強度を形状抽出とコールバック後の境界確認で共有する。
/// @param[in] source 読み取り中の有効な材質スナップショット。
float GetDefaultLeafWindStrength(const asset::MaterialAsset::AuthoringSnapshotPtr& source)
{
    using Snapshot = asset::MaterialAsset::AuthoringSnapshotPtr;
    struct CachedStrength {
        std::weak_ptr<Snapshot::element_type> owner; ///< 元スナップショットの所有者識別。原本を延命しない。
        float value = 0.0f; ///< 元材質の風強度。
    };
    constexpr size_t CACHE_CAPACITY = 257;
    static thread_local std::array<CachedStrength, CACHE_CAPACITY> cache;
    auto& entry = cache[std::hash<Snapshot>{}(source) % cache.size()];
    if (!entry.owner.owner_before(source) && !source.owner_before(entry.owner)) {
        return entry.value;
    }

    // 原本がホットリロードされれば同じハンドルでも所有者が変わる。
    const auto& data = source->Data();
    const auto strength = data.integerParams.contains(LEAF_WIND_STRENGTH)
        ? ReadLeafWindStrength(data.integerParams) : ReadLeafWindStrength(data.params);
    entry = {source, strength.value_or(0.0f)};
    return entry.value;
}

} // namespace

float ComputeLeafWindBoundsPadding(const GameObject& go, size_t slotCount)
{
    const auto* component = const_cast<GameObject&>(go).GetComponent<MaterialComponent>();
    if (!component) {
        return 0.0f;
    }
    // ここではコールバックを呼ばないので、材質の値は借用で足りる。共有参照の数を物体ごとに増減させない。
    static const asset::MaterialAsset::AuthoringSnapshotPtr NO_SOURCE;
    float maximumStrength = 0.0f;
    for (size_t index = 0; index < slotCount; ++index) {
        const auto& slot = component->SlotAt(index);
        const auto* material = asset::AssetManager::Get<asset::MaterialAsset>(slot.GetMaterialAsset());
        const auto& source = material ? material->BorrowAuthoring() : NO_SOURCE;
        const auto& values = slot.Authoring();
        bool known = source || (values.materialPath.empty() && !values.materialAsset.IsValid());
        float strength = source ? GetDefaultLeafWindStrength(source) : 0.0f;
        // 車両材質や Editor の上書きは、そのフレームに公開された値で既定値を置き換える。
        const auto apply = [&](const auto& parameters) {
            if (!parameters.empty()) {
                if (const auto value = ReadLeafWindStrength(parameters)) {
                    strength = *value;
                    known = true;
                }
            }
        };
        apply(values.presentationParamDefaults);
        apply(values.paramOverrides);
        apply(values.integerParamOverrides);
        if (!known) {
            return -1.0f;
        }
        maximumStrength = (std::max)(maximumStrength, strength);
    }
    // |gust| ≤ 1、|flutter| ≤ 0.5 なので局所の葉の変位は 2 × strength 未満。シェーダーの変形後にワールドスケールを掛ける。
    /// @see Assets/Shaders/Rendering/LeafWind.hlsli の FbzzLeafWind の変位。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-sin HLSL の正弦関数の値域。
    const auto& scale = go.transform.worldScale;
    const float padding = maximumStrength * 2.0f * (std::max)({std::abs(scale.x), std::abs(scale.y), std::abs(scale.z)});
    return std::isfinite(padding) ? padding : -1.0f;
}

renderer::WorldBounds ComputeWorldBounds(const math::Matrix4& world, float maximumScale,
                               const renderer::Mesh& mesh, float padding)
{
    // ローカル空間バウンディング球中心をワールド空間に変換する。
    // 行列は列ベクトル規則 (M * v) なので:
    // wx = m[0][0]*bx + m[0][1]*by + m[0][2]*bz + m[0][3]
    const float bx = mesh.boundsCenter.x;
    const float by = mesh.boundsCenter.y;
    const float bz = mesh.boundsCenter.z;
    const math::Vector3 worldCenter = {
        world.m[0][0]*bx + world.m[0][1]*by + world.m[0][2]*bz + world.m[0][3],
        world.m[1][0]*bx + world.m[1][1]*by + world.m[1][2]*bz + world.m[1][3],
        world.m[2][0]*bx + world.m[2][1]*by + world.m[2][2]*bz + world.m[2][3],
    };

    return { worldCenter, mesh.boundsRadius * maximumScale + (padding > 0.0f ? padding : 0.0f) };
}

math::Vector3 ComputeWorldExtents(const math::Matrix4& world, const renderer::Mesh& mesh)
{
    // 境界球の半径は、箱の中心から最も遠い頂点までの距離なので、箱の角までの距離を超えない。
    // 超えていれば、箱が未計算か、球だけが後から広げられている。箱で判定すると見えている物を消すおそれがあるため、未確定として返す。
    constexpr float ROUNDING_TOLERANCE = 1.0e-4f; // 半径と角の距離を別々に丸めた差を許す割合。
    const float radius = mesh.boundsRadius * (1.0f - ROUNDING_TOLERANCE);
    const math::Vector3& local = mesh.boundsExtents;
    const bool boxReachesSphere = radius > 0.0f && local.LengthSq() >= radius * radius;
    if (!boxReachesSphere) {
        return renderer::UNKNOWN_BOUNDS_EXTENTS;
    }

    // 回転した箱を軸に平行な箱で包み直す。各ワールド軸への伸びは、ローカル 3 軸の寄与の絶対値の和になる。
    /// @see https://zeux.io/2010/10/17/aabb-from-obb-with-component-wise-abs/ AABB from OBB with component-wise abs
    const auto extent = [&](int row) {
        return std::abs(world.m[row][0]) * local.x + std::abs(world.m[row][1]) * local.y + std::abs(world.m[row][2]) * local.z;
    };
    return {extent(0), extent(1), extent(2)};
}

namespace {

/// @brief 骨から作った球があれば、それをワールド球として書く。
/// @return 骨の球を使えたら true。使えなければ false で、呼び出し側がバインドポーズの球へ進む。
bool TryAnimatorSkinnedBounds(const GameObject& go, const SkinnedMeshRenderer& smr, float padding,
                              renderer::WorldBounds& outBounds)
{
    // 骨から作った球があればそちらを使う。ComputeBindPoseBounds はバインドポーズの submesh バウンズを Renderer の Transform で運ぶだけで骨の移動を見ないため、Script が骨を数十 m 動かす構成では球がバインドポーズの場所に取り残され部位ごとに明滅する。
    // Animator が持つのは骨の広がりだけで周囲のジオメトリは submesh のバインド半径ぶん外へ出るため、この Renderer が描く submesh の最大値を肉の厚みとして足す。
    // GetComponent に const 版が無いので剥がす。ここは読むだけ。
    const auto [object, animator] = FindAnimatorOwner(const_cast<GameObject&>(go));
    if (!animator || animator->skinnedBoundsRadius <= 0.0f) {
        return false;
    }

    float flesh = 0.0f;
    for (size_t slot = 0; slot < smr.SubmeshCount(); ++slot) {
        if (const renderer::Mesh* meshPtr = smr.SubmeshMesh(slot)) {
            flesh = (std::max)(flesh, meshPtr->boundsRadius);
        }
    }

    // 球は Animator の owner のローカル空間にある。運ぶのもその Transform。
    const math::Matrix4 world = object->transform.GetWorldMatrix();
    const math::Vector3& c = animator->skinnedBoundsCenter;
    outBounds.center = {
        world.m[0][0]*c.x + world.m[0][1]*c.y + world.m[0][2]*c.z + world.m[0][3],
        world.m[1][0]*c.x + world.m[1][1]*c.y + world.m[1][2]*c.z + world.m[1][3],
        world.m[2][0]*c.x + world.m[2][1]*c.y + world.m[2][2]*c.z + world.m[2][3],
    };
    outBounds.radius = (animator->skinnedBoundsRadius + flesh) * ComputeWorldBoundsScale(world) + (std::max)(padding, 0.0f);
    return true;
}

/// @brief この Renderer が描く submesh のバインドポーズ球を、半径重みで平均した中心と全体を包む半径へ合成する。
/// @return 描く submesh が無ければ false。
bool ComputeBindPoseBounds(const GameObject& go, const SkinnedMeshRenderer& smr, float padding,
                           renderer::WorldBounds& outBounds)
{
    const Transform& tf = go.transform;
    bool hasBounds = false;
    math::Vector3 weightedCenter = math::Vector3::ZERO;
    float totalWeight = 0.0f;
    math::Matrix4 world;
    float maximumScale = 0.0f;

    // 各 submesh のワールド球を半径重みで平均し、最後に全 submesh を包む半径へ拡張する。毎フレーム CPU スキニングして厳密 bounds を取ると頂点数に比例して重いため、視錐台外の遠いキャラクターを安く除外できる保守的なバインドポーズ球を使う。
    // この Renderer が描く submesh だけを包む。ノードごとに子 GameObject へ分けた構成ではモデル全体の球はどの子にとっても過大になり画面外の部位のぶんまで視錐台に残るため、カリングの単位は「実際に描くもの」に揃える。
    for (size_t slot = 0; slot < smr.SubmeshCount(); ++slot) {
        const renderer::Mesh* meshPtr = smr.SubmeshMesh(slot);
        if (!meshPtr || meshPtr->boundsRadius <= 0.0f) {
            continue;
        }
        if (!hasBounds) {
            world = tf.GetWorldMatrix();
            maximumScale = ComputeWorldBoundsScale(world);
        }
        const renderer::WorldBounds bounds = ComputeWorldBounds(world, maximumScale, *meshPtr);
        const float weight = (std::max)(bounds.radius, 0.001f);
        weightedCenter = weightedCenter + bounds.center * weight;
        totalWeight += weight;
        hasBounds = true;
    }

    if (!hasBounds || totalWeight <= 0.0f) {
        return false;
    }

    outBounds.center = weightedCenter * (1.0f / totalWeight);
    outBounds.radius = 0.0f;
    // この Renderer が描く submesh だけを包む。モデル全体で取ると、ノードごとに子 GameObject へ分けた構成では過大な球になり画面外の部位のぶんまで視錐台に残るため、カリングの単位は「実際に描くもの」に揃える。
    for (size_t slot = 0; slot < smr.SubmeshCount(); ++slot) {
        const renderer::Mesh* meshPtr = smr.SubmeshMesh(slot);
        if (!meshPtr || meshPtr->boundsRadius <= 0.0f) {
            continue;
        }
        const renderer::WorldBounds bounds = ComputeWorldBounds(world, maximumScale, *meshPtr);
        const math::Vector3 delta = bounds.center - outBounds.center;
        outBounds.radius = (std::max)(outBounds.radius, delta.Length() + bounds.radius);
    }

    // 余白は submesh ごとではなく合成後の球へ 1 回だけ足す。ComputeWorldBounds へ渡して submesh 単位で足すと、合成時の「中心距離 + 半径」に padding が二重・三重で積み上がる。
    if (padding > 0.0f) {
        outBounds.radius += padding;
    }
    return true;
}

} // namespace

bool ComputeSkinnedWorldBounds(const GameObject& go,
                               const SkinnedMeshRenderer& smr,
                               renderer::WorldBounds& outBounds,
                               float padding)
{
    if (!smr.model) {
        return false;
    }
    const float windPadding = ComputeLeafWindBoundsPadding(go, smr.SubmeshCount());
    if (windPadding < 0.0f) {
        return false;
    }
    padding = (std::max)(padding, 0.0f) + windPadding;

    if (TryAnimatorSkinnedBounds(go, smr, padding, outBounds)) {
        return true;
    }
    return ComputeBindPoseBounds(go, smr, padding, outBounds);
}

} // namespace fbzz::scene
