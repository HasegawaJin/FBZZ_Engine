/// @file    RenderConstants.hpp
/// @brief   描画パスからシェーダーへ渡す定数バッファ (機能別ヘッダーの集約)。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/RenderData/RenderInputsFwd.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/RenderPassInjectionPoint.hpp>

#include <Graphics/Renderer/View/Camera.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/View/Lighting/LightSystem.hpp>
#include <Graphics/RenderGraph/RenderGraph.hpp>
#include <Graphics/Renderer/View/RenderSettings.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/View/Lighting/RenderEnvironment.hpp>
#include <Graphics/Pipeline/Resources/EnvironmentResources.hpp>
#include <Graphics/Pipeline/Resources/PassResources.hpp>
#include <Graphics/Pipeline/Culling/OcclusionCuller.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/PunctualShadowConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/ShadowConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/FroxelFogConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/AtmosphereConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/AdvancedGraphicsConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/SelectionConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/DecalConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/ParticleConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/TrailConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/TerrainConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/WaterConstantsCB.hpp>



namespace fbzz::renderer {


struct RenderPassContext;

/// @note 機能別の定義は Constants/ に分けた。この集約ヘッダーは分けたすべてを include し、
/// @note 既存の include を変えずに使えるようにしている。新しい参照側は必要な Constants/*.hpp だけを include すること。
/// @note 公開ヘッダーに置く理由: Particle / Trail / Terrain / Water は «エンジンが埋める»
/// @note 定数バッファを持ち、材質の b2 とは別枠。src/ に閉じると、マテリアルプレビュー等
/// @note «本編と同じ絵を焼きたい» 側が写しを持つしかなく、正本が 2 つに分かれる。

}
