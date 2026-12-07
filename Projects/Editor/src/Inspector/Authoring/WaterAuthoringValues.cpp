/// @file    WaterAuthoringValues.cpp
/// @brief   Waterの作者設定だけを移し、別ownerの実行状態を混入させない。
/// @author  Hasegawa Jin
/// @date    2026-10-09
#include <Editor/Inspector/Authoring/WaterAuthoringValues.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>

namespace fbzz::editor {
void CopyWaterAuthoringValues(scene::WaterComponent& target, const scene::WaterComponent& source)
{
    target.enabled = source.enabled;
    target.resolutionX = source.resolutionX;
    target.resolutionZ = source.resolutionZ;
    target.extentX = source.extentX;
    target.extentZ = source.extentZ;
    target.surfaceShape = source.surfaceShape;
    target.splinePoints = source.splinePoints;
    target.pointSourceMode = source.pointSourceMode;
    target.pointRuntimeMode = source.pointRuntimeMode;
    target.pointBindings = source.pointBindings;
    target.lakePlaneHeight = source.lakePlaneHeight;
    target.bakedSplinePoints = source.bakedSplinePoints;
    target.bakedInputSignature = source.bakedInputSignature;
    target.bakedSourceMode = source.bakedSourceMode;
    target.bakedSurfaceShape = source.bakedSurfaceShape;
    target.bakedLakePlaneHeight = source.bakedLakePlaneHeight;
    target.bakedAdapterVersion = source.bakedAdapterVersion;
    target.bakeValid = source.bakeValid;
    target.splineSamplesPerSegment = source.splineSamplesPerSegment;
    target.splineMeshCellSize = source.splineMeshCellSize;
    target.chunkCount = source.chunkCount;
    target.cameraFocusedGrid = source.cameraFocusedGrid;
    target.nearCellSize = source.nearCellSize;
    target.adaptivePatchLod = source.adaptivePatchLod;
    target.lodPatchResolution = source.lodPatchResolution;
    target.lodMaxDepth = source.lodMaxDepth;
    target.lodMaxPatches = source.lodMaxPatches;
    target.lodTargetPixels = source.lodTargetPixels;
    target.lodNearDistance = source.lodNearDistance;
    target.lodNearCellSize = source.lodNearCellSize;
    target.lodMorphEnabled = source.lodMorphEnabled;
    target.lodMorphTransitionWidth = source.lodMorphTransitionWidth;
    target.farOceanEnabled = source.farOceanEnabled;
    target.farOceanCoverageScale = source.farOceanCoverageScale;
    target.farOceanRippleFadeDistance = source.farOceanRippleFadeDistance;
    target.horizonMaterialReceiver = source.horizonMaterialReceiver;
    target.horizonMaterialAtStart = source.horizonMaterialAtStart;
    target.horizonMaterialBlendLength = source.horizonMaterialBlendLength;
    target.materialPath = source.materialPath;
    target.wavesAssetRef = source.wavesAssetRef;
    target.waveAuthoring = source.waveAuthoring;
    target.enableGerstnerWaves = source.enableGerstnerWaves;
    target.waveAmplitudeScale = source.waveAmplitudeScale;
    target.buoyancyEnabled = source.buoyancyEnabled;
    target.buoyancy = source.buoyancy;
    target.waterDrag = source.waterDrag;
    target.buoyancyDepth = source.buoyancyDepth;
    target.waveAttenuationDepth = source.waveAttenuationDepth;
    target.splashEnabled = source.splashEnabled;
    target.interactionSettings = source.interactionSettings;
}

void ApplyWaterAuthoringValues(scene::WaterComponent& target, const scene::WaterComponent& values)
{
    CopyWaterAuthoringValues(target, values);
    const auto volumeHandle = target.volumeHandle;
    target.ResetSurfaceRuntimeState();
    target.volumeHandle = volumeHandle;
    target.meshDirty = target.foamDirty = target.texDirty = true;
}

scene::WaterComponent CaptureWaterAuthoringValues(const scene::WaterComponent& source)
{
    scene::WaterComponent values;
    CopyWaterAuthoringValues(values, source);
    return values;
}
} // namespace fbzz::editor
