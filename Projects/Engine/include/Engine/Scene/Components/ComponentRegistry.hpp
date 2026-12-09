/// @file    ComponentRegistry.hpp
/// @brief   コンポーネント型とEditor／永続化メタデータの単一登録表。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Engine/Scene/Components/ComponentMetadata.hpp>

#include "Engine/Scene/Components/Geometry/MeshRenderer.hpp"
#include "Engine/Scene/Components/Geometry/MaterialComponent.hpp"
#include "Engine/Scene/Components/Particles/ParticleEmitter.hpp"
#include "Engine/Asset/VFX/Fields/FlowField.hpp"
#include "Engine/Scene/Components/Environment/WeatherComponent.hpp"
#include "Engine/Scene/Components/Physics/ColliderComponent.hpp"
#include "Engine/Scene/Components/Physics/WheelColliderComponent.hpp"
#include "Engine/Scene/Components/Physics/RigidBodyComponent.hpp"
#include "Engine/Scene/Components/Physics/JointComponent.hpp"
#include "Engine/Scene/Components/Physics/ClothComponent.hpp"
#include "Engine/Scene/Components/Physics/VolumeComponent.hpp"
#include "Engine/Scene/Components/Lighting/LightComponent.hpp"
#include "Engine/Scene/Components/Camera/CameraComponent.hpp"
#include "Engine/Scene/Components/Audio/AudioSourceComponent.hpp"
#include "Engine/Scene/Components/Audio/AudioListenerComponent.hpp"
#include "Engine/Scene/Components/Geometry/LODGroupComponent.hpp"
#include "Engine/Scene/Components/Environment/SkyRenderer.hpp"
#include "Engine/Scene/Components/Environment/SunMoonRenderer.hpp"
#include "Engine/Scene/Components/Animation/AnimatorComponent.hpp"
#include "Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp"
#include "Engine/Scene/Components/Animation/BoneComponent.hpp"
#include "Engine/Scene/Components/UI/UICanvas.hpp"
#include "Engine/Scene/Components/UI/UICanvasGroup.hpp"
#include "Engine/Scene/Components/UI/UIImage.hpp"
#include "Engine/Scene/Components/UI/UIButton.hpp"
#include "Engine/Scene/Components/UI/UIText.hpp"
#include "Engine/Scene/Components/UI/UILayoutGroup.hpp"
#include "Engine/Scene/Components/UI/UIAnimator.hpp"
#include "Engine/Scene/Components/Rendering/DecalComponent.hpp"
#include "Engine/Scene/Components/Environment/EnvironmentLightComponent.hpp"
#include "Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp"
#include "Engine/Scene/Components/Rendering/PostProcessVolumeComponent.hpp"
#include "Engine/Scene/Components/Animation/IKSolverComponent.hpp"
#include "Engine/Scene/Components/Animation/SpringBoneComponent.hpp"
#include "Engine/Scene/Components/Physics/RagdollComponent.hpp"
#include "Engine/Scene/Components/Animation/MotionWarpComponent.hpp"
#include "Engine/Scene/Components/Physics/CharacterControllerComponent.hpp"
#include "Engine/Scene/Components/Terrain/TerrainComponent.hpp"
#include "Engine/Scene/Components/Terrain/TerrainGridComponent.hpp"
#include "Engine/Scene/Components/Water/WaterComponent.hpp"
#include "Engine/Scene/Components/Water/WaterZoneComponent.hpp"
#include "Engine/Scene/Components/Water/WaterExclusionComponent.hpp"
#include "Engine/Scene/Components/Water/WaterfallComponent.hpp"
#include "Engine/Scene/Components/World/WorldPartitionComponent.hpp"
#include "Engine/Scene/Components/World/WorldPcgAuthoringComponent.hpp"
#include "Engine/Scene/Components/Gameplay/TargetPointComponent.hpp"
#include "Engine/Scene/Components/Environment/VolumetricCloudComponent.hpp"
#include "Engine/Scene/Components/VFX/TrailComponent.hpp"
#include "Engine/Scene/Components/VFX/MeshTrailComponent.hpp"
#include "Engine/Scene/Components/Gameplay/LifetimeComponent.hpp"
#include "Engine/Scene/Components/VFX/VFXScreenEffect.hpp"
#include "Engine/Scene/Components/VFX/VFXComponent.hpp"
#include "Engine/Scene/Components/VFX/VFXElement.hpp"
#include "Engine/Scene/Components/VFX/VFXBeamComponent.hpp"
#include "Engine/Scene/Components/VFX/VFXLineComponent.hpp"
#include "Engine/Scene/Components/VFX/VFXAudioEnvelope.hpp"
#include "Engine/Scene/Components/Gameplay/PresentationComponents.hpp"
#include "Engine/Scene/Components/Physics/ConstraintComponents.hpp"
#include "Engine/Scene/Components/Geometry/SplineComponents.hpp"
#include "Engine/Scene/Components/Camera/CameraRigComponents.hpp"
#include "Engine/Scene/Components/UI/UIControls.hpp"
#include "Engine/Scene/Components/Audio/AudioSpatialComponents.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshPatrolComponent.hpp"
#include "Engine/Scene/Components/Navigation/NavMeshSensorComponent.hpp"
#include "Engine/Scene/Components/AI/BehaviorTreeComponent.hpp"
#include "Engine/Scene/Components/Geometry/ProceduralMeshComponent.hpp"
#include "Engine/Scene/Components/Animation/SequencePlayerComponent.hpp"
#include "Engine/Scene/Components/VFX/FiberComponent.hpp"
#include "Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp"
#include "Engine/Scene/Components/VFX/FiberInteractorComponent.hpp"
#include "Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp"
#include "Engine/Scene/Scripting/ScriptComponent.hpp"

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

namespace fbzz::scene {

/// @brief C++20 の文字列 NTTP。型名と表示名を登録型そのものへ保持する。
template<size_t N>
struct ComponentString {
    char value[N]{}; ///< 文字列の本体 (終端の NUL を含む)。

    /// @brief 文字列リテラルから作る。
    /// @param[in] text 型名または表示名の文字列リテラル。
    constexpr ComponentString(const char (&text)[N])
    {
        for (size_t i = 0; i < N; ++i) {
            value[i] = text[i];
        }
    }
};

/// @brief 1 コンポーネント分の登録情報。単純型は Automatic を選ぶだけで全標準経路へ接続される。
template<typename T,
         ComponentCategory CategoryValue,
         ComponentString SerializedName,
         ComponentString DisplayName,
         ComponentInspectorMode InspectorModeValue = ComponentInspectorMode::Automatic,
         ComponentSerializationMode SerializationModeValue = ComponentSerializationMode::Automatic,
         bool AddableValue = true>
struct ComponentRegistration {
    using Type = T;
    static constexpr bool hasReflect = requires(T& component, IReflector& reflector) { ///< T が Reflect(IReflector&) を持つか。
        component.Reflect(reflector);
    };
    static_assert(InspectorModeValue != ComponentInspectorMode::Automatic
                  || (hasReflect && std::is_copy_constructible_v<T> && std::is_copy_assignable_v<T>),
                  "Automatic Inspector requires Reflect() and a copyable component");
    static_assert(SerializationModeValue != ComponentSerializationMode::Automatic
                  || (hasReflect && std::is_default_constructible_v<T> && std::is_move_constructible_v<T>),
                  "Automatic serialization requires Reflect(), default construction, and move construction");
    static constexpr ComponentCategory category = CategoryValue; ///< 登録するコンポーネントの分類。
    static constexpr ComponentInspectorMode inspectorMode = InspectorModeValue; ///< Inspector の描画の方式。
    static constexpr ComponentSerializationMode serializationMode = SerializationModeValue; ///< 保存と読み込みの方式。
    static constexpr bool addable = AddableValue; ///< Inspector から追加できるか。
    static constexpr const char* serializedName = SerializedName.value; ///< 保存に使う型名。
    static constexpr const char* displayName = DisplayName.value; ///< Inspector に表示する名前。
};

#define FBZZ_COMPONENT(Type, Category, DisplayName) \
    ComponentRegistration<Type, ComponentCategory::Category, #Type, DisplayName>

#define FBZZ_CUSTOM_COMPONENT(Type, Category, DisplayName) \
    ComponentRegistration<Type, ComponentCategory::Category, #Type, DisplayName, \
        ComponentInspectorMode::Custom, ComponentSerializationMode::Custom>

#define FBZZ_AUTO_INSPECTOR_COMPONENT(Type, Category, DisplayName) \
    ComponentRegistration<Type, ComponentCategory::Category, #Type, DisplayName, \
        ComponentInspectorMode::Automatic, ComponentSerializationMode::Custom>

#define FBZZ_INTERNAL_COMPONENT(Type, DisplayName) \
    ComponentRegistration<Type, ComponentCategory::Internal, #Type, DisplayName, \
        ComponentInspectorMode::Hidden, ComponentSerializationMode::Custom, false>

/// @brief 登録順は Scene の SoA tuple の並びに影響するため、既存順を維持する。
/// @note 新しい単純型は FBZZ_COMPONENT を 1 行追加すれば、標準の追加・Inspector・保存経路へ入る。
using ComponentRegistry = std::tuple<
#define FBZZ_COMPONENT_FIRST(Kind, Type, ...) __VA_ARGS__
#define FBZZ_COMPONENT_ENTRY(Kind, Type, ...) , __VA_ARGS__
#include "ComponentRegistry.inl"
#undef FBZZ_COMPONENT_ENTRY
#undef FBZZ_COMPONENT_FIRST
>;

template<typename Registry>
struct ComponentTypeList;

/// @brief 登録情報の tuple から、型だけの tuple を取り出す。
template<typename... Registrations>
struct ComponentTypeList<std::tuple<Registrations...>> {
    using Type = std::tuple<typename Registrations::Type...>;
};

/// @brief Scene ストレージと既存 API が参照する純粋な型リストは Registry から自動生成する。
using ComponentList = typename ComponentTypeList<ComponentRegistry>::Type;

/// @brief 登録されたコンポーネントを順に処理する。
/// @param[in] fn 型と登録情報をテンプレート引数で受け取る呼び出し可能オブジェクト。
template<typename Fn, typename... Registrations>
constexpr void ForEachRegisteredComponentImpl(Fn&& fn, std::tuple<Registrations...>*)
{
    (fn.template operator()<typename Registrations::Type, Registrations>(), ...);
}

/// @brief Editor / Serializer が同じ登録情報を型安全に反復する入口。
template<typename Fn>
constexpr void ForEachRegisteredComponent(Fn&& fn)
{
    ForEachRegisteredComponentImpl(std::forward<Fn>(fn), static_cast<ComponentRegistry*>(nullptr));
}

#undef FBZZ_INTERNAL_COMPONENT
#undef FBZZ_AUTO_INSPECTOR_COMPONENT
#undef FBZZ_CUSTOM_COMPONENT
#undef FBZZ_COMPONENT

} // namespace fbzz::scene
