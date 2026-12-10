/// @file    RenderEnvironmentClouds.cpp
/// @brief   雲レイヤーとシーンの風から描画定数を組み立てる。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include "RenderEnvironmentExtraction.hpp"
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp>
#include <Engine/Scene/Fields/FlowFieldFrame.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>

namespace fbzz::scene::environment_extraction_detail {

namespace {

VolumetricCloudComponent* FindActiveCloud(const RenderViewInputs& context)
{
    for (EntityID entity : context.scene.GetEntities<VolumetricCloudComponent>()) {
        auto* cloud = context.scene.GetComponent<VolumetricCloudComponent>(entity);
        const GameObject* owner = context.scene.GetGameObject(entity);
        if (cloud && cloud->enabled && owner && owner->activeInHierarchy()) {
            return cloud;
        }
    }
    return nullptr;
}

/// @brief 雲を流す向き (XZ 平面の単位ベクトル) と速さ。
struct CloudWind {
    math::Vector2 direction; ///< XZ 平面の単位ベクトル。
    float speed;             ///< 流れる速さ。
};

/// @brief 雲の風を決める。環境流が有効ならその向きと速さ、無効ならコンポーネント固有の値。
CloudWind ResolveCloudWind(const RenderViewInputs& context, const VolumetricCloudComponent& cloud)
{
    // 環境流があれば雲もその向き・その速さで流す (XZ 平面へ射影)。
    // 粒子と雲の流れを 1 か所で揃えるため。環境流は SceneEnvironment が正本で、
    // 粒子が受けるものとまったく同じ値を見ている。
    // 環境流が無効なシーンは従来どおりコンポーネント固有の windDirection / windSpeed。
    CloudWind result{ cloud.windDirection.Normalized(), cloud.windSpeed };
    const AmbientWind& sceneWind = context.scene.FlowFrame().ambient;
    if (!sceneWind.active) {
        return result;
    }
    const float horizontalWindLength = std::sqrt(sceneWind.direction.x * sceneWind.direction.x
                                + sceneWind.direction.z * sceneWind.direction.z);
    if (horizontalWindLength > 1.0e-4f) {
        result.direction = { sceneWind.direction.x / horizontalWindLength, sceneWind.direction.z / horizontalWindLength };
    }
    // 倍率ではなく m/s。雲の高さでどれだけ乗るかは windResponse が決める。
    result.speed = sceneWind.speed * math::Clamp01(cloud.windResponse);
    return result;
}

/// @brief 雲の層の高さ・濃さ・ノイズ・風・ステップ数を定数へ詰める。
void FillCloudShapeConstants(renderer::RenderCloudConstants& constants, const VolumetricCloudComponent& cloud,
    const CloudWind& wind, float time)
{
    const float topHeight = cloud.bottomHeight + (std::max)(cloud.thickness, 1.0f);
    constants.cloudLayer = {
        cloud.bottomHeight,
        topHeight,
        (std::max)(cloud.density, 0.0f),
        math::Clamp01(cloud.coverage)
    };
    // Inspector は「大きさ [m]」で持ち、シェーダーが要る world→noise スケールへここで直す。
    const float cloudSize  = math::Clamp(cloud.cloudSize, 50.0f, 100000.0f);
    const float detailSize = math::Clamp(cloud.detailSize, 1.0f, cloudSize);
    constants.cloudNoise = {
        1.0f / cloudSize,
        // シェーダー内で 1/cloudSize と掛けて 1/detailSize になる
        cloudSize / detailSize,
        time,
        (std::max)(cloud.maxDistance, 100.0f)
    };
    constants.cloudWind = {
        wind.direction.x,
        wind.speed,
        wind.direction.y,
        static_cast<float>(std::clamp(cloud.stepCount, 8, 96))
    };
}

/// @brief 雲の光の吸収・散乱・色・距離フェードを定数へ詰める。
void FillCloudShadingConstants(renderer::RenderCloudConstants& constants, const VolumetricCloudComponent& cloud)
{
    constants.cloudLighting = {
        (std::max)(cloud.lightAbsorption, 0.0f),
        (std::max)(cloud.ambientStrength, 0.0f),
        (std::max)(cloud.silverLining, 0.0f),
        math::Clamp01(cloud.lightShaftStrength)
    };
    constants.cloudAlbedo = {
        cloud.albedo.x, cloud.albedo.y, cloud.albedo.z,
        math::Clamp01(cloud.ambientGradient)
    };
    constants.cloudWeather = {
        1.0f / math::Clamp(cloud.weatherSize, 100.0f, 1000000.0f),
        math::Clamp01(cloud.weatherAmount),
        math::Clamp01(cloud.detailStrength),
        (std::max)(cloud.evolutionSpeed, 0.0f)
    };
    constants.cloudShading = {
        math::Clamp(cloud.extinction, 0.001f, 0.5f),
        (std::max)(cloud.sunIntensity, 0.0f),
        math::Clamp01(cloud.powderStrength),
        math::Clamp01(cloud.multiScatter)
    };
    constants.cloudProfile = {
        math::Clamp(cloud.bottomSoftness, 0.01f, 0.9f),
        math::Clamp(cloud.topSoftness, 0.01f, 0.9f),
        math::Clamp(cloud.anisotropy, 0.0f, 0.95f),
        static_cast<float>(cloud.lightStepCount < 1 ? 1
                         : (cloud.lightStepCount > 8 ? 8 : cloud.lightStepCount))
    };
    const float maxDistance = (std::max)(cloud.maxDistance, 100.0f);
    constants.cloudRange = {
        math::Clamp(cloud.minDistance, 0.0f, maxDistance),
        (std::max)(cloud.fadeDistance, 1.0f),
        math::Clamp01(cloud.horizonFade),
        0.0f
    };
    constants.cloudSunTint = { cloud.sunTint.x, cloud.sunTint.y, cloud.sunTint.z, 0.0f };
    constants.cloudAmbTint = { cloud.ambientTint.x, cloud.ambientTint.y, cloud.ambientTint.z, 0.0f };
}

} // namespace

void ExtractCloud(const RenderViewInputs& context, renderer::RenderEnvironmentInput& environment)
{
    auto* cloud = FindActiveCloud(context);
    if (!cloud) {
        return;
    }
    const CloudWind wind = ResolveCloudWind(context, *cloud);

    renderer::RenderCloudConstants constants{};
    FillCloudShapeConstants(constants, *cloud, wind, context.time);
    FillCloudShadingConstants(constants, *cloud);

    environment.cloud = constants;
    environment.cloudEnabled = true;
    environment.cloudHalfResolution = cloud->halfResolution;
}

} // namespace fbzz::scene::environment_extraction_detail
