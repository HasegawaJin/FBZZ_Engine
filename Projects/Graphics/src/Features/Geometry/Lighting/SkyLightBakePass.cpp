/// @file    SkyLightBakePass.cpp
/// @brief   空キューブを畳み込み、記録済みの拡散光・鏡面反射を対で公開する。
/// @author  Hasegawa Jin
/// @date    2026-07-01
#include <Graphics/Features/Geometry/Lighting/SkyCapture.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <atomic>
#include <cstdint>
#include <memory>

namespace fbzz::renderer {

namespace {
/// 畳み込みの設定。irradiance (拡散反射用の、全方向からの光の平均) は 32 px で足りる、なだらかなキューブマップ。
/// prefilter (鏡面反射用に、粗さごとにぼかしたキューブマップ) は 128 px で 5 段の mip (粗さの段階)、サンプル数は 128。
constexpr uint32_t IRRADIANCE_SIZE = 32;
constexpr uint32_t PREFILTER_SIZE = 128;
constexpr uint32_t PREFILTER_MIPS = 5;
constexpr uint32_t SAMPLE_COUNT = 128;

/// @brief 結果を待たずに照会し、完成した組だけを次の照明入力にする。
/// @return 記録中の要求が残っていなければ true。
bool PublishCompletedBake(EnvironmentResources& env, ResourceManager& resources)
{
    // GPU で畳み込みが終わったかを確かめ、終わっていれば結果を環境リソースへ公開する関数。待たずに状況だけを照会する。まだ終わっていなければ false。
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

    // 結果を公開する。古い組は退役 (後で破棄) させ、新しい組を現役にする。作れていなかったときは、まだ使える組が無ければ、もう一度焼くよう印を立てる。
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

void ExecuteSkyLightBakePass(const ViewCore& core, const RenderEnvironmentState& environment)
{
    // 空のキューブを畳み込み (IBL 用の拡散・鏡面テクスチャを作り) 、その結果を公開するパス。SkyCapture が撮った後に呼ばれる。
    // 畳み込みは重いので、このフレームの命令の末尾へ記録して実行する。
    auto* env = environment.environmentResources;
    if (!env) {
        return;
    }
    ResourceManager& resourceManager = core.Resources();
    if (!PublishCompletedBake(*env, resourceManager)) {
        return;
    }
    const auto target = core.Owner<SkyResources>().skyEnvCubeRT;
    if (!env->needsConvolution || !target) {
        return;
    }

    // フレーム末尾へ記録し、走行ビューの同期操作と古い照明を使う描画を先に通す。
    // 通常のテクスチャ表は変更せず、照明専用の表へ不変な新しい組を登録する。
    // 結果を受け取る入れ物 (pending) を作って環境リソースに登録し、畳み込みが必要という印を下ろす。
    auto pending = std::make_shared<SkyLightingBakeResult>();
    auto lifetime = std::make_shared<const SkyLightingBakeLifetime>();
    pending->lifetime = lifetime;
    env->pendingSkyLighting = pending;
    env->needsConvolution = false;
    // フレーム末尾で実行する畳み込みの処理 (ラムダ)。
    auto bake = [&resourceOps = core.ResourceOps(), &resources = resourceManager, target, lifetime,
        pendingResult = std::weak_ptr(pending), epoch = resourceManager.Lifetime().CurrentEpoch(),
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
        // 退役した古い組を解放し、新しい組を畳み込んで登録する。
        resources.Release(retiredIrradiance);
        resources.Release(retiredPrefilter);
        std::unique_ptr<ITexture> irradiance;
        std::unique_ptr<ITexture> prefilter;
        if (resourceOps.BakeSkyLight(target, resources,
                {IRRADIANCE_SIZE, PREFILTER_SIZE, PREFILTER_MIPS, SAMPLE_COUNT}, irradiance, prefilter) && irradiance && prefilter) {
            result->irradiance = resources.Textures().RegisterSkyLighting(std::move(irradiance));
            result->prefilter = resources.Textures().RegisterSkyLighting(std::move(prefilter));
        }
        result->recorded.store(true, std::memory_order_release);
    };
    if (!RecordFrameTailOperation(core.Commands(), bake)) {
        // 単一スレッド実装はその場で完了させ、同じビューでこれまでどおり結果を使う。
        bake();
        PublishCompletedBake(*env, resourceManager);
    }
}

} // namespace fbzz::renderer
