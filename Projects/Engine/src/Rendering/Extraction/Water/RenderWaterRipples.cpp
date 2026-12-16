/// @file    RenderWaterRipples.cpp
/// @brief   波紋の変化検出と波紋テクスチャの焼き直し。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RenderWaterResources.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <vector>

namespace fbzz::scene::water_render_detail {

namespace {

uint64_t ComputeRippleInputSignature(const WaterComponent& water, const math::Matrix4& surfaceToWorld,
    const math::Vector2& localExtent)
{
    uint64_t signature = ::fbzz::util::FBZZ_STABLE_HASH_BASIS;
    const auto mix = [&signature](float value) {
        signature ^= std::bit_cast<uint32_t>(value);
        signature *= ::fbzz::util::FNV1A_64_PRIME;
    };
    for (const auto& row : surfaceToWorld.m) for (float value : row) mix(value);
    mix(localExtent.x);
    mix(localExtent.y);
    signature ^= water.ripples.size();
    signature *= ::fbzz::util::FNV1A_64_PRIME;
    for (const auto& ripple : water.ripples) {
        mix(ripple.center.x);
        mix(ripple.center.y);
        mix(ripple.radius);
        mix(ripple.width);
        mix(ripple.amplitude);
        mix(ripple.meshFade);
    }
    return signature;
}

/// @brief 振幅のある波紋と、波が届く距離の範囲 (内側と外側の半径の 2 乗)。
struct RippleBounds {
    const WaterRipple* ripple = nullptr;
    float innerSquared = 0.0f;
    float outerSquared = 0.0f;
    bool bounded = false; ///< 範囲を安全に求められたか。false なら距離で除外せず全画素で評価する。
};

/// @brief 有効な波紋の抽出: 振幅のある波紋だけを集め、波が届く距離の範囲 (内側と外側の半径) を求める。
/// 範囲を安全に求められない波紋は、距離で除外せず全画素で評価する。
std::vector<RippleBounds> CollectActiveRipples(const WaterComponent& water)
{
    std::vector<RippleBounds> activeRipples;
    activeRipples.reserve(water.ripples.size());
    for (const auto& ripple : water.ripples) {
        if (ripple.amplitude <= 0.0f) {
            continue;
        }
        const float width = (std::max)(ripple.width, 1.0e-4f);
        const float inner = (std::max)(0.0f, ripple.radius - width * 6.0f - width * 16.0f);
        const float outer = (std::max)(0.0f, ripple.radius + width * 16.0f);
        const float innerSquared = inner * inner;
        const float outerSquared = outer * outer;
        const bool bounded = std::numeric_limits<float>::is_iec559
            && std::numeric_limits<float>::digits == 24 && std::isfinite(innerSquared)
            && std::isfinite(outerSquared) && std::isfinite(ripple.radius) && std::isfinite(ripple.width);
        activeRipples.push_back({&ripple, innerSquared, outerSquared, bounded});
    }
    return activeRipples;
}

/// @brief 波紋テクスチャの画素を焼く。
class RippleBaker {
public:
    RippleBaker(WaterRippleState& state, const WaterComponent& water, const math::Matrix4& surfaceToWorld,
        const math::Vector2& localExtent)
        : m_state(state), m_surfaceToWorld(surfaceToWorld), m_localExtent(localExtent),
          m_activeRipples(CollectActiveRipples(water))
    {
    }

    /// @brief 画素ごとに波紋の寄与 (法線のずれと頂点の変位) を足し合わせ、RGB へ符号化する。
    void Run()
    {
        m_state.bakedPixels.assign(static_cast<size_t>(m_state.width) * static_cast<size_t>(m_state.height) * 4u, 128u);
        const float inverseHeightScale = 1.0f / kWaterRippleHeightScale;
        for (uint32_t y = 0; y < m_state.height; ++y) {
            for (uint32_t x = 0; x < m_state.width; ++x) {
                const auto worldXZ = WorldAt(x, y);
                math::Vector2 normalOffset = math::Vector2::ZERO;
                float height = 0.0f;
                AccumulateRipples(worldXZ, normalOffset, height);

                const size_t pixelOffset = (static_cast<size_t>(y) * m_state.width + x) * 4u;
                auto& pixels = m_state.bakedPixels;
                pixels[pixelOffset + 0] = static_cast<uint8_t>(math::Clamp01(0.5f + normalOffset.x * 0.5f) * 255.0f);
                pixels[pixelOffset + 1] = static_cast<uint8_t>(math::Clamp01(0.5f + normalOffset.y * 0.5f) * 255.0f);
                pixels[pixelOffset + 2] =
                    static_cast<uint8_t>(math::Clamp01(0.5f + height * inverseHeightScale * 0.5f) * 255.0f);
                pixels[pixelOffset + 3] = 255u;
            }
        }
    }

private:
    /// @brief 画素からワールド XZ への変換: 波紋の放出側と同じテクセル中心の式を使う。
    math::Vector2 WorldAt(uint32_t x, uint32_t y) const
    {
        const math::Vector2 uv = {
            (static_cast<float>(x) + 0.5f) / static_cast<float>(m_state.width),
            (static_cast<float>(y) + 0.5f) / static_cast<float>(m_state.height)
        };
        // EmitWaterRipple と同じテクセル中心の対応式と演算順でサンプルする。
        const auto point = m_surfaceToWorld * math::Vector4{(uv.x - 0.5f) * m_localExtent.x,
            0.0f, (uv.y - 0.5f) * m_localExtent.y, 1.0f};
        return math::Vector2{point.x, point.z};
    }

    /// @brief 1 画素のワールド XZ に対する、各波紋の法線のずれと頂点の変位の合計を求める。
    void AccumulateRipples(const math::Vector2& worldXZ, math::Vector2& normalOffset, float& height) const
    {
        for (const auto& bounds : m_activeRipples) {
            const auto& ripple = *bounds.ripple;
            const math::Vector2 rippleOffset = worldXZ - ripple.center;
            const float distanceSquared = rippleOffset.LengthSq();
            /// @see https://learn.microsoft.com/en-us/cpp/c-runtime-library/data-type-constants IEEE float range; WaterComponent::WaterRippleWave remains authoritative.
            if (bounds.bounded && std::isfinite(distanceSquared)
                && (distanceSquared < bounds.innerSquared || distanceSquared > bounds.outerSquared)) {
                continue;
            }
            const float distance = std::sqrt(distanceSquared);
            if (distance <= math::EPSILON) {
                continue;
            }

            const float wave = WaterComponent::WaterRippleWave(ripple, distance) * ripple.amplitude;
            normalOffset += (rippleOffset / distance) * wave;
            height += wave * ripple.meshFade * kWaterRippleHeightAmplitude;
        }
    }

    WaterRippleState& m_state; ///< 焼き先の波紋の状態。
    const math::Matrix4& m_surfaceToWorld; ///< 水面のローカルからワールドへの行列。
    const math::Vector2& m_localExtent; ///< 水面のローカル範囲。
    std::vector<RippleBounds> m_activeRipples; ///< 振幅のある波紋と、届く距離の範囲。
};

/// @note RGB は法線 XY と正規化した頂点変位。meshFade は頂点変位にだけ掛ける。
/// @note 距離をワールド XZ で測り、断面は CPU と同じ WaterComponent::WaterRippleWave で評価する。
void BakeRipplePixels(WaterRippleState& state, const WaterComponent& water, const math::Matrix4& surfaceToWorld,
    const math::Vector2& localExtent)
{
    FBZZ_PROFILE_SCOPE("WaterRipple::Bake");
    RippleBaker(state, water, surfaceToWorld, localExtent).Run();
}

void UploadRippleTexture(WaterRippleState& state, renderer::ResourceManager& resources)
{
    FBZZ_PROFILE_SCOPE("WaterRipple::Upload");
    if (!resources.Get(state.texture)) {
        state.texture = resources.RenderTargets().CreateDynamicTexture(state.width, state.height, renderer::DynamicTextureFormat::RGBA8);
    }
    auto* currentTexture = resources.Get(state.texture);
    const bool updated = currentTexture && currentTexture->UpdateRegion(0, 0, state.width, state.height,
        state.bakedPixels.data(), state.width * 4u);
    if (!updated) {
        if (state.texture.IsValid()) {
            resources.Release(state.texture);
        }
        state.texture = resources.Textures().Create(state.bakedPixels.data(), state.width, state.height);
    }
    state.signatureValid = resources.Get(state.texture) != nullptr;
}

}

void UpdateRippleState(WaterRippleState& state, const WaterComponent& water,
    const Transform& transform, renderer::ResourceManager& resources)
{
    const auto surfaceToWorld = transform.GetWorldMatrix();
    const auto localExtent = WaterSurfaceLocalExtent(water, WaterSurfaceReadView::SIMULATION);
    const uint64_t signature = ComputeRippleInputSignature(water, surfaceToWorld, localExtent);
    // 波紋は全ビュー共通のワールド座標で扱い、入力が同じなら焼き込み済みテクスチャを再利用する。
    if (state.signatureValid && state.inputSignature == signature && resources.Get(state.texture)) {
        state.dirty = false;
        return;
    }

    BakeRipplePixels(state, water, surfaceToWorld, localExtent);
    UploadRippleTexture(state, resources);
    state.inputSignature = signature;
    state.dirty = !state.signatureValid;
    state.previousBakeHadRipples = !water.ripples.empty();
}

}
