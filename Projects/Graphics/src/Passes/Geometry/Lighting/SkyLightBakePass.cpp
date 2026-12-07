/// @file    SkyLightBakePass.cpp
/// @brief   空キューブを畳み込み、記録済みの拡散光・鏡面反射を対で公開する。
/// @author  Hasegawa Jin
/// @date    2026-07-01
#include <Graphics/Passes/Geometry/Lighting/SkyCapture.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/RendererFactory.hpp>
#include <Graphics/Renderer/Resources/Textures/ITexture.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <atomic>
#include <cstdint>
#include <memory>

namespace fbzz::renderer {

struct SkyLightingBakeLifetime {};

struct SkyLightingBakeResult {
    ResourceHandle<TextureTag> irradiance; ///< 畳み込みで作った拡散光のキューブ。失敗時は無効。
    ResourceHandle<TextureTag> prefilter; ///< 畳み込みで作った鏡面反射のキューブ。失敗時は無効。
    std::atomic<bool> recorded{false}; ///< 両ハンドルを書き終えた描画スレッドが公開する完了フラグ。
    std::weak_ptr<const SkyLightingBakeLifetime> lifetime; ///< 中断で未提出の命令が消えたことを検出する。
};

namespace {
constexpr uint32_t IRRADIANCE_SIZE = 32;
constexpr uint32_t PREFILTER_SIZE = 128;
constexpr uint32_t PREFILTER_MIPS = 5;
constexpr uint32_t SAMPLE_COUNT = 128;

/// @brief 結果を待たずに照会し、完成した組だけを次の照明入力にする。
/// @return 記録中の要求が残っていなければ true。
bool PublishCompletedBake(EnvironmentResources& env, ResourceManager& resources)
{
    auto& pending = env.pendingSkyLighting;
    if (!pending) {
        return true;
    }

    if (!pending->recorded.load(std::memory_order_acquire)) {
        if (!pending->lifetime.expired()) {
            return false;
        }
        // フレーム中断で記録前の命令が消えたときは、消費した空の署名を再試行する。
        // 最後の命令参照が完了直後に消える場合もあるため、完了フラグをもう一度読む。
        if (!pending->recorded.load(std::memory_order_acquire)) {
            pending.reset();
            env.MarkDirty();
            return true;
        }
    }

    // 退役予定だった組は、このベイク命令の先頭で破棄済み。
    env.retiredSkyIrradiance = {};
    env.retiredSkyPrefilter = {};
    if (pending->irradiance && pending->prefilter) {
        env.retiredSkyIrradiance = env.skyIrradiance;
        env.retiredSkyPrefilter = env.skyPrefilter;
        env.skyIrradiance = pending->irradiance;
        env.skyPrefilter = pending->prefilter;
        env.prefilteredMipCount = PREFILTER_MIPS;
        env.immutableIblOwner = &resources;
        env.immutableIblEpoch = resources.Lifetime().CurrentEpoch();
        env.immutableIrradiance = env.skyIrradiance;
        env.immutablePrefilter = env.skyPrefilter;
    } else if (!env.HasBakedTextures()) {
        env.MarkDirty();
    }
    pending.reset();
    return true;
}
}

void ExecuteSkyLightBakePass(RenderPassContext& ctx)
{
    auto* env = ctx.environmentResources;
    if (!env) {
        return;
    }
    if (!PublishCompletedBake(*env, ctx.resources)) {
        return;
    }
    const auto target = ctx.handles.skyEnvCubeRT;
    if (!env->needsConvolution || !target) {
        return;
    }

    // フレーム末尾へ記録し、走行ビューの同期操作と古い照明を使う描画を先に通す。
    // 通常のテクスチャ表は変更せず、照明専用の表へ不変な新しい組を登録する。
    auto pending = std::make_shared<SkyLightingBakeResult>();
    auto lifetime = std::make_shared<const SkyLightingBakeLifetime>();
    pending->lifetime = lifetime;
    env->pendingSkyLighting = pending;
    env->needsConvolution = false;
    auto bake = [&renderer = ctx.renderer, &resources = ctx.resources, target, lifetime,
        pendingResult = std::weak_ptr(pending), epoch = ctx.resources.Lifetime().CurrentEpoch(),
        retiredIrradiance = env->retiredSkyIrradiance, retiredPrefilter = env->retiredSkyPrefilter] {
        FBZZ_PROFILE_SCOPE("SkyLightBake::Convolution");
        (void)lifetime;
        // 未提出の間に環境が破棄された場合は、その資源管理器を参照しない。
        auto result = pendingResult.lock();
        if (!result) {
            return;
        }
        if (!epoch.IsCurrent(resources)) {
            result->recorded.store(true, std::memory_order_release);
            return;
        }
        resources.Release(retiredIrradiance);
        resources.Release(retiredPrefilter);
        std::unique_ptr<ITexture> irradiance;
        std::unique_ptr<ITexture> prefilter;
        if (renderer.BakeSkyLight(target, resources, IRRADIANCE_SIZE, PREFILTER_SIZE, PREFILTER_MIPS,
                SAMPLE_COUNT, irradiance, prefilter) && irradiance && prefilter) {
            result->irradiance = resources.Textures().RegisterSkyLighting(std::move(irradiance));
            result->prefilter = resources.Textures().RegisterSkyLighting(std::move(prefilter));
        }
        result->recorded.store(true, std::memory_order_release);
    };
    if (!RecordFrameTailOperation(ctx.renderer, bake)) {
        // 単一スレッド実装はその場で完了させ、同じビューでこれまでどおり結果を使う。
        bake();
        PublishCompletedBake(*env, ctx.resources);
    }
}

} // namespace fbzz::renderer
