/// @file    WaterComponent.cpp
/// @brief   WaterComponent のうち、反射と実行時状態の破棄など呼び出し頻度の低い処理の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-06

#include <Engine/Scene/Components/Water/WaterComponent.hpp>

#include <Engine/Scene/Water/Surface/WaterZoneSnapshot.hpp>
#include <Fluid/Fields/VectorFieldAsset.hpp>

#include <algorithm>
#include <cmath>

namespace fbzz::scene {

void WaterWaveAuthoring::Reflect(IReflector& r)
{
    static constexpr const char* PRESETS[] = {"Authored", "Calm", "Gentle", "Offshore", "Storm"};
    static constexpr const char* RIPPLE_MODES[] = {"Material / Flow", "Material / Flow (Legacy)", "Manual"};
    int presetValue = static_cast<int>(preset);
    int rippleValue = static_cast<int>(rippleMode);
    r.Enum("preset", presetValue, PRESETS);
    r.Field("overrideHeading", overrideHeading);
    r.Field("headingDegrees", headingDegrees);
    r.FloatRange("spreadDegrees", spreadDegrees, -1.0f, 360.0f);
    r.Field("secondaryHeadingDegrees", secondaryHeadingDegrees);
    r.FloatRange("secondaryStrength", secondaryStrength, 0.0f, 1.0f);
    r.FloatRange("speedMultiplier", speedMultiplier, 0.0f, 2.0f);
    r.Enum("rippleMode", rippleValue, RIPPLE_MODES);
    r.Field("rippleHeadingDegrees", rippleHeadingDegrees);
    preset = static_cast<WaterSeaPreset>((std::clamp)(presetValue, 0, 4));
    rippleMode = static_cast<WaterRippleDirectionMode>((std::clamp)(rippleValue, 0, 2));
}

void WaterComponent::ResetSurfaceRuntimeState()
{
    depthField.reset();
    simulationDepthField.reset();
    simulationWaveAttenuationDepth = 0.0f;
    waterfallSeams = {};
    simulationWaterfallSeams = {};
    horizonWaveSeams = {};
    simulationHorizonWaveSeams = {};
    splineSnapshot.reset();
    zoneSnapshot.reset();
    simulationZoneSnapshot.reset();
    exclusionSnapshot.reset();
    simulationExclusionSnapshot.reset();
    exclusionSnapshotAttemptSignature = 0;
    exclusionSnapshotAttempted = false;
    simulationSplineSnapshot.reset();
    simulationTransform = Transform{};
    simulationSurfaceShape = WaterSurfaceShape::RECTANGLE;
    simulationZoneSurfaceSelected = false;
    zoneSurfaceSelected = false;
    simulationSurfacePublished = false;
    simulationReadEnabled = false;
    simulationZoneOwner = {};
    zoneOwner = {};
    splineSnapshotAttemptSignature = 0;
    splineSnapshotAttempted = false;
    m_waveCacheValid = false;
    volumeHandle = {};
}

float WaterComponent::WaveMeshFade(float wavelength, math::Vector2 cell)
{
    const float c = (std::max)(cell.x, cell.y);
    if (c <= 0.0f) {
        return 1.0f;
    }
    // smoothstep(2, 3.5, 1 波長あたりのセル数)。下限 2.0 は Nyquist。
    const float t = math::Clamp01((wavelength / c - 2.0f) / 1.5f);
    return t * t * (3.0f - 2.0f * t);
}

float WaterComponent::WaterBakedDisplacement(const WaterSurfaceFlow& flow, float baseX, float baseZ)
{
    if (flow.vectorField == nullptr || flow.vectorField->Empty()) {
        return 0.0f;
    }
    if (std::abs(flow.height) <= 0.0001f) {
        return 0.0f;
    }
    const math::Vector3 toPoint = { baseX - flow.center.x, flow.planeOffsetY,
                                    baseZ - flow.center.y };
    const math::Vector3 local = flow.inverseRotation * toPoint;
    const math::Vector3 uvw = { local.x / flow.extents.x * 0.5f + 0.5f,
                                local.y / flow.extents.y * 0.5f + 0.5f,
                                local.z / flow.extents.z * 0.5f + 0.5f };
    if (uvw.x < 0.0f || uvw.x > 1.0f || uvw.y < 0.0f || uvw.y > 1.0f
        || uvw.z < 0.0f || uvw.z > 1.0f) {
        return 0.0f;
    }

    const math::Vector3& assetMin = flow.vectorField->boundsMin;
    const math::Vector3& assetMax = flow.vectorField->boundsMax;
    const math::Vector3 samplePoint = {
        assetMin.x + (assetMax.x - assetMin.x) * uvw.x,
        assetMin.y + (assetMax.y - assetMin.y) * uvw.y,
        assetMin.z + (assetMax.z - assetMin.z) * uvw.z };
    const math::Vector3 world =
        (flow.inverseRotation.Conjugate() * flow.vectorField->SampleLocal(samplePoint))
        * flow.speed;
    const float speedSq = world.x * world.x + world.z * world.z;
    return -(std::min)(speedSq / 19.6f, std::abs(flow.height));
}

math::Vector2 WaterComponent::HorizontalDisplacementAt(math::Vector2 undisplaced, float time,
    WaterSurfaceReadView view) const
{
    if (!enableGerstnerWaves) {
        return math::Vector2::ZERO;
    }
    PrepareWaveCache(view);
    return ResolvedHorizontalDisplacementAt(undisplaced, time, view);
}

void WaterComponent::Reflect(IReflector& r)
{
    // 変更の有無を後で判定するため、編集前の値を控える。
    r.Field("enabled", enabled);
    const uint32_t oldResolutionX = resolutionX;
    const uint32_t oldResolutionZ = resolutionZ;
    const uint32_t oldChunkCount  = chunkCount;
    const bool oldAdaptivePatchLod = adaptivePatchLod;
    const bool oldFarOceanEnabled = farOceanEnabled;
    const uint32_t oldPatchResolution = lodPatchResolution;
    const float oldExtentX = extentX;
    const float oldExtentZ = extentZ;
    const WaterSurfaceShape oldSurfaceShape = surfaceShape;
    const std::uint32_t oldSplineSamplesPerSegment = splineSamplesPerSegment;
    const float oldSplineMeshCellSize = splineMeshCellSize;
    const std::vector<WaterSplinePoint> oldSplinePoints = splinePoints;
    const auto oldLakeIslandPoints = lakeIslandPoints;
    const ControlPointSourceMode oldPointSourceMode = pointSourceMode;
    const ControlPointRuntimeMode oldPointRuntimeMode = pointRuntimeMode;
    const std::vector<WaterControlPointBinding> oldPointBindings = pointBindings;
    const float oldLakePlaneHeight = lakePlaneHeight;
    const std::vector<WaterSplinePoint> oldBakedSplinePoints = bakedSplinePoints;
    const std::uint64_t oldBakedInputSignature = bakedInputSignature;
    const ControlPointSourceMode oldBakedSourceMode = bakedSourceMode;
    const WaterSurfaceShape oldBakedSurfaceShape = bakedSurfaceShape;
    const float oldBakedLakePlaneHeight = bakedLakePlaneHeight;
    const std::uint32_t oldBakedAdapterVersion = bakedAdapterVersion;
    const bool oldBakeValid = bakeValid;
    const std::string oldMaterialPath = materialPath;

    // IReflector は uint32_t 非対応のため int 経由で編集・保存する。
    int resX = static_cast<int>((std::clamp)(resolutionX, 1u, 512u));
    int resZ = static_cast<int>((std::clamp)(resolutionZ, 1u, 512u));
    int chunks = static_cast<int>((std::clamp)(chunkCount, 1u, 64u));
    int patchResolution = static_cast<int>((std::clamp)(lodPatchResolution, 2u, 64u));
    int maxDepth = static_cast<int>((std::clamp)(lodMaxDepth, 0u, 10u));
    int maxPatches = static_cast<int>((std::clamp)(lodMaxPatches, 1u, 4096u));
    // 格子の解像度・LOD・遠景の海の設定。
    r.Field("resolutionX", resX);
    r.Field("resolutionZ", resZ);
    r.Field("chunkCount", chunks);
    r.Field("cameraFocusedGrid", cameraFocusedGrid);
    r.Field("nearCellSize", nearCellSize);
    r.Field("adaptivePatchLod", adaptivePatchLod);
    r.Field("lodPatchResolution", patchResolution);
    r.Field("lodMaxDepth", maxDepth);
    r.Field("lodMaxPatches", maxPatches);
    r.Field("lodTargetPixels", lodTargetPixels);
    r.Field("lodNearDistance", lodNearDistance);
    r.Field("lodNearCellSize", lodNearCellSize);
    r.Field("lodMorphEnabled", lodMorphEnabled);
    r.Field("lodMorphTransitionWidth", lodMorphTransitionWidth);
    r.RefField("horizonMaterialReceiver", horizonMaterialReceiver, "WaterComponent");
    r.Field("horizonMaterialAtStart", horizonMaterialAtStart);
    r.FloatRange("horizonMaterialBlendLength", horizonMaterialBlendLength, 0.1f, 10000.0f);
    r.Tooltip("World meters measured upstream from the selected river endpoint.");
    r.Field("farOceanEnabled", farOceanEnabled);
    r.Field("farOceanCoverageScale", farOceanCoverageScale);
    r.Field("farOceanRippleFadeDistance", farOceanRippleFadeDistance);
    // 水面の範囲と形状、スプラインの制御点とベイク結果の設定。
    r.Field("extentX", extentX);
    r.Field("extentZ", extentZ);
    int shapeValue = static_cast<int>(surfaceShape);
    r.Enum("surfaceShape", shapeValue, WATER_SURFACE_SHAPE_NAMES.names);
    surfaceShape = shapeValue < 0 || shapeValue > 2
        ? static_cast<WaterSurfaceShape>(0xffu) : static_cast<WaterSurfaceShape>(shapeValue);
    ReflectControlPointSourceMode(r, "pointSourceMode", pointSourceMode);
    ReflectControlPointRuntimeMode(r, "pointRuntimeMode", pointRuntimeMode);
    r.FloatRange("lakePlaneHeight", lakePlaneHeight, -1000000.0f, 1000000.0f);
    ReflectWaterControlPointBindings(r, pointBindings);
    ReflectWaterControlPointValues(r, "bakedSplinePoints", bakedSplinePoints);
    ReflectWaterLakeIslandPoints(r, lakeIslandPoints);
    ReflectControlPointSignature(r, "bakedInputSignature", bakedInputSignature);
    ReflectControlPointSourceMode(r, "bakedSourceMode", bakedSourceMode);
    int bakedShapeValue = static_cast<int>(bakedSurfaceShape);
    r.Enum("bakedSurfaceShape", bakedShapeValue, WATER_SURFACE_SHAPE_NAMES.names);
    bakedSurfaceShape = bakedShapeValue < 0 || bakedShapeValue > 2
        ? static_cast<WaterSurfaceShape>(0xffu) : static_cast<WaterSurfaceShape>(bakedShapeValue);
    r.Field("bakedLakePlaneHeight", bakedLakePlaneHeight);
    ReflectControlPointVersion(r, "bakedAdapterVersion", bakedAdapterVersion);
    r.Field("bakeValid", bakeValid);
    // 制御点がインラインのときだけ、スプラインの点と湖の島の点を読み書きする。
    if (pointSourceMode == ControlPointSourceMode::INLINE) {
        const std::size_t requestedSplinePointCount = r.BeginObjectList("splinePoints", splinePoints.size());
        if (requestedSplinePointCount <= WATER_SPLINE_MAX_CONTROL_POINTS
            || requestedSplinePointCount == splinePoints.size()) {
            splinePoints.resize(requestedSplinePointCount);
        }
        std::uint32_t nextPointID = 1;
        for (std::size_t i = 0; i < splinePoints.size(); ++i) {
            auto& point = splinePoints[i];
            if (point.id == 0) {
                while (nextPointID != 0 && std::any_of(splinePoints.begin(), splinePoints.end(),
                    [nextPointID](const WaterSplinePoint& candidate) { return candidate.id == nextPointID; })) {
                    ++nextPointID;
                }
                if (nextPointID != 0) {
                    point.id = nextPointID++;
                }
            }
            r.BeginObjectElement(i);
            point.Reflect(r);
            r.EndObjectElement();
        }
        const std::size_t removedSplinePoint = r.EndObjectList();
        if (removedSplinePoint < splinePoints.size()) {
            splinePoints.erase(splinePoints.begin() + static_cast<std::ptrdiff_t>(removedSplinePoint));
        }
        std::size_t movedFrom = 0;
        std::size_t movedTo = 0;
        if (r.ObjectListMove(movedFrom, movedTo) && movedFrom < splinePoints.size()
            && movedTo < splinePoints.size() && movedFrom != movedTo) {
            WaterSplinePoint movedPoint = std::move(splinePoints[movedFrom]);
            splinePoints.erase(splinePoints.begin() + static_cast<std::ptrdiff_t>(movedFrom));
            splinePoints.insert(splinePoints.begin() + static_cast<std::ptrdiff_t>(movedTo), std::move(movedPoint));
        }
    }
    int samplesPerSegment = static_cast<int>((std::clamp)(splineSamplesPerSegment, 1u,
        WATER_SPLINE_MAX_SAMPLES_PER_SEGMENT));
    r.Field("splineSamplesPerSegment", samplesPerSegment);
    splineSamplesPerSegment = static_cast<std::uint32_t>((std::clamp)(samplesPerSegment, 1,
        static_cast<int>(WATER_SPLINE_MAX_SAMPLES_PER_SEGMENT)));
    r.FloatRange("splineMeshCellSize", splineMeshCellSize, 0.05f, 100.0f);
    // マテリアル・波・浮力・水しぶきの設定。
    r.Field("materialPath", materialPath);
    r.Field("wavesAssetRef", wavesAssetRef);
    r.Field("enableGerstnerWaves", enableGerstnerWaves);
    r.Field("waveAmplitudeScale", waveAmplitudeScale);
    r.BeginObject("waveAuthoring");
    waveAuthoring.Reflect(r);
    r.EndObject();
    r.Field("buoyancyEnabled", buoyancyEnabled);
    r.Field("buoyancy", buoyancy);
    r.Field("waterDrag", waterDrag);
    r.Field("buoyancyDepth", buoyancyDepth);
    r.Field("waveAttenuationDepth", waveAttenuationDepth);
    r.Field("splashEnabled", splashEnabled);
    r.BeginObject("interactionSettings");
    interactionSettings.Reflect(r);
    r.EndObject();

    // 整数の編集値を範囲へ丸めて反映する。
    resolutionX = static_cast<uint32_t>((std::clamp)(resX, 1, 512));
    resolutionZ = static_cast<uint32_t>((std::clamp)(resZ, 1, 512));
    chunkCount  = static_cast<uint32_t>((std::clamp)(chunks, 1, 64));
    lodPatchResolution = 2;
    while (lodPatchResolution < static_cast<uint32_t>((std::clamp)(patchResolution, 2, 64))) {
        lodPatchResolution *= 2;
    }
    lodMaxDepth = static_cast<uint32_t>((std::clamp)(maxDepth, 0, 10));
    lodMaxPatches = static_cast<uint32_t>((std::clamp)(maxPatches, 1, 4096));
    lodTargetPixels = (std::clamp)(lodTargetPixels, 1.0f, 64.0f);
    lodNearDistance = (std::clamp)(lodNearDistance, 0.0f, 10000.0f);
    lodNearCellSize = (std::clamp)(lodNearCellSize, 0.25f, 100.0f);
    lodMorphTransitionWidth = std::isfinite(lodMorphTransitionWidth)
        ? (std::clamp)(lodMorphTransitionWidth, 0.05f, 1.0f) : 0.25f;
    farOceanCoverageScale = std::isfinite(farOceanCoverageScale)
        ? (std::clamp)(farOceanCoverageScale, 1.0f, 2.0f) : 1.05f;
    farOceanRippleFadeDistance = std::isfinite(farOceanRippleFadeDistance)
        ? (std::clamp)(farOceanRippleFadeDistance, 0.1f, 1000.0f) : 4.0f;
    extentX = (std::clamp)(extentX, 0.1f, 10000.0f);
    extentZ = (std::clamp)(extentZ, 0.1f, 10000.0f);
    splineMeshCellSize = std::isfinite(splineMeshCellSize)
        ? (std::clamp)(splineMeshCellSize, 0.05f, 100.0f) : 2.0f;
    nearCellSize = (std::clamp)(nearCellSize, 0.25f, 10.0f);
    waveAmplitudeScale = (std::max)(waveAmplitudeScale, 0.0f);
    buoyancyDepth      = std::isfinite(buoyancyDepth) ? (std::max)(buoyancyDepth, 0.0f) : 0.0f;
    waveAttenuationDepth = std::isfinite(waveAttenuationDepth)
        ? (std::max)(waveAttenuationDepth, 0.0f) : 0.0f;
    // 固定格子の分割と Adaptive LOD の設定は、どちらも描画メッシュと泡の再生成につながる。
    // 編集前の値と比べ、メッシュ・テクスチャ・泡・ベイクの作り直しが要るかを判定して dirty フラグを立てる。
    const bool fixedGridChanged = resolutionX != oldResolutionX || resolutionZ != oldResolutionZ
        || chunkCount != oldChunkCount || extentX != oldExtentX || extentZ != oldExtentZ;
    const bool patchSettingsChanged = adaptivePatchLod != oldAdaptivePatchLod
        || farOceanEnabled != oldFarOceanEnabled || lodPatchResolution != oldPatchResolution;
    if (fixedGridChanged || patchSettingsChanged) {
        meshDirty = true;
        foamDirty = true;
    }
    if (materialPath != oldMaterialPath) {
        texDirty = true;
        foamDirty = true;
    }
    // スプラインは形状と点の入力元を先に照合し、そこに差がないときだけベイク済みの点を比較する。
    const auto splineGeometryChanged = [&] {
        if (surfaceShape != oldSurfaceShape || splineSamplesPerSegment != oldSplineSamplesPerSegment
            || splineMeshCellSize != oldSplineMeshCellSize) {
            return true;
        }
        if (splinePoints != oldSplinePoints || lakeIslandPoints != oldLakeIslandPoints
            || pointSourceMode != oldPointSourceMode || pointRuntimeMode != oldPointRuntimeMode
            || pointBindings != oldPointBindings || lakePlaneHeight != oldLakePlaneHeight) {
            return true;
        }
        if (bakedSplinePoints != oldBakedSplinePoints || bakedInputSignature != oldBakedInputSignature
            || bakedSourceMode != oldBakedSourceMode) {
            return true;
        }
        return bakedSurfaceShape != oldBakedSurfaceShape || bakedLakePlaneHeight != oldBakedLakePlaneHeight
            || bakedAdapterVersion != oldBakedAdapterVersion || bakeValid != oldBakeValid;
    };
    if (splineGeometryChanged()) {
        meshDirty = true;
        foamDirty = true;
    }
}

}
