/// @file    ManagedNativeComponentKinds.inl
/// @brief   C# へ公開する Component 種別 (ManagedNativeComponentKind) と C++ の Component 型の対応表。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 使う側が FBZZ_MANAGED_COMPONENT_KIND(KindName, CppType, CsType) を定義して include し、使用後に undef する。
/// @note KindName は ManagedBridgeContract.inl の ManagedNativeComponentKind の列挙子名で、値は契約の enum から得る。
/// @note TRANSFORM (0) と UI (7) は Registry に型を持たないので載せない。行数は 契約の COUNT - 2 と一致させる (ManagedObjectControls.cpp が static_assert)。
/// @note 展開先は ManagedObjectControls::Component の switch・FlushScriptRemovals の remove 表・ComponentKindParityTests の公開表。
/// @note C# 側は Fbzz.ScriptGenerator が Fbzz.ScriptApi のビルド時にこの .inl を読み、NativeComponentFactory の型表・名前表・Create の switch を生成する。
/// @note CsType は Fbzz 名前空間の公開 facade 型名 (コンストラクターは (GameObject owner, ulong token))。C++ の展開は CsType を使わない。
/// @note 型を足すときは ManagedBridgeContract.inl に kind を足し、この表へ 1 行足し、C# の facade 型を足す。
/// @note 行は 1 行 1 エントリーで、コメント行は /// で始める (ジェネレーターが行単位で読む)。

FBZZ_MANAGED_COMPONENT_KIND(RIGID_BODY, RigidBodyComponent, RigidBody)
FBZZ_MANAGED_COMPONENT_KIND(BOX_COLLIDER, BoxColliderComponent, BoxCollider)
FBZZ_MANAGED_COMPONENT_KIND(SPHERE_COLLIDER, SphereColliderComponent, SphereCollider)
FBZZ_MANAGED_COMPONENT_KIND(CAPSULE_COLLIDER, CapsuleColliderComponent, CapsuleCollider)
FBZZ_MANAGED_COMPONENT_KIND(ANIMATOR, AnimatorComponent, Animator)
FBZZ_MANAGED_COMPONENT_KIND(AUDIO_SOURCE, AudioSourceComponent, AudioSource)
FBZZ_MANAGED_COMPONENT_KIND(CAMERA, CameraComponent, Camera)
FBZZ_MANAGED_COMPONENT_KIND(NAV_MESH_AGENT, NavMeshAgentComponent, NavMeshAgent)
FBZZ_MANAGED_COMPONENT_KIND(CHARACTER_CONTROLLER, CharacterControllerComponent, CharacterController)
FBZZ_MANAGED_COMPONENT_KIND(UI_TEXT, UIText, UIText)
FBZZ_MANAGED_COMPONENT_KIND(UI_IMAGE, UIImage, UIImage)
FBZZ_MANAGED_COMPONENT_KIND(UI_BUTTON, UIButton, UIButton)
FBZZ_MANAGED_COMPONENT_KIND(UI_CANVAS, UICanvas, Canvas)
FBZZ_MANAGED_COMPONENT_KIND(CYLINDER_COLLIDER, CylinderColliderComponent, CylinderCollider)
FBZZ_MANAGED_COMPONENT_KIND(AABB_COLLIDER, AabbColliderComponent, AabbCollider)
FBZZ_MANAGED_COMPONENT_KIND(MESH_COLLIDER, MeshColliderComponent, MeshCollider)
FBZZ_MANAGED_COMPONENT_KIND(CONVEX_HULL_COLLIDER, ConvexHullColliderComponent, ConvexHullCollider)
FBZZ_MANAGED_COMPONENT_KIND(TERRAIN_COLLIDER, TerrainColliderComponent, TerrainCollider)
FBZZ_MANAGED_COMPONENT_KIND(UI_SLIDER, UISlider, Slider)
FBZZ_MANAGED_COMPONENT_KIND(UI_TOGGLE, UIToggle, Toggle)
FBZZ_MANAGED_COMPONENT_KIND(UI_SCROLL_VIEW, UIScrollView, ScrollView)
FBZZ_MANAGED_COMPONENT_KIND(UI_TEXT_FIELD, UIInputField, TextField)
FBZZ_MANAGED_COMPONENT_KIND(UI_CANVAS_GROUP, UICanvasGroup, CanvasGroup)
FBZZ_MANAGED_COMPONENT_KIND(UI_DRAGGABLE, UIDragSource, Draggable)
FBZZ_MANAGED_COMPONENT_KIND(UI_DROP_TARGET, UIDropTarget, DropTarget)
FBZZ_MANAGED_COMPONENT_KIND(LIGHT, LightComponent, Light)
FBZZ_MANAGED_COMPONENT_KIND(PARTICLE_SYSTEM, ParticleEmitter, ParticleSystem)
FBZZ_MANAGED_COMPONENT_KIND(MATERIAL, MaterialComponent, Material)
FBZZ_MANAGED_COMPONENT_KIND(VFX, VFXComponent, VFX)
FBZZ_MANAGED_COMPONENT_KIND(SEQUENCE, SequencePlayerComponent, SequencePlayer)
FBZZ_MANAGED_COMPONENT_KIND(TERRAIN, TerrainComponent, Terrain)
FBZZ_MANAGED_COMPONENT_KIND(WATER, WaterComponent, Water)
FBZZ_MANAGED_COMPONENT_KIND(JOINT, JointComponent, Joint)
FBZZ_MANAGED_COMPONENT_KIND(LINE_RENDERER, LineRendererComponent, LineRenderer)
FBZZ_MANAGED_COMPONENT_KIND(SPRITE_RENDERER, SpriteRendererComponent, SpriteRenderer)
FBZZ_MANAGED_COMPONENT_KIND(SORTING_GROUP, SortingGroupComponent, SortingGroup)
FBZZ_MANAGED_COMPONENT_KIND(TRAIL, TrailComponent, TrailRenderer)
FBZZ_MANAGED_COMPONENT_KIND(MESH_TRAIL, MeshTrailComponent, MeshTrail)
FBZZ_MANAGED_COMPONENT_KIND(MESH_RENDERER, MeshRenderer, MeshRenderer)
FBZZ_MANAGED_COMPONENT_KIND(SKINNED_MESH_RENDERER, SkinnedMeshRenderer, SkinnedMeshRenderer)
FBZZ_MANAGED_COMPONENT_KIND(MOTION_WARP, MotionWarpComponent, MotionWarp)
FBZZ_MANAGED_COMPONENT_KIND(IK_SOLVER, IKSolverComponent, IKSolver)
FBZZ_MANAGED_COMPONENT_KIND(RAGDOLL, RagdollComponent, Ragdoll)
FBZZ_MANAGED_COMPONENT_KIND(SPRING_BONE, SpringBoneComponent, SpringBone)
FBZZ_MANAGED_COMPONENT_KIND(UI_ANIMATOR, UIAnimator, UIAnimator)
FBZZ_MANAGED_COMPONENT_KIND(NAV_MESH_PATROL, NavMeshPatrolComponent, NavMeshPatrol)
FBZZ_MANAGED_COMPONENT_KIND(SPLINE_FOLLOWER, SplineFollowerComponent, SplineFollower)
FBZZ_MANAGED_COMPONENT_KIND(CAMERA_SHAKE, CameraShakeComponent, CameraShake)
FBZZ_MANAGED_COMPONENT_KIND(VIRTUAL_CAMERA, VirtualCameraComponent, VirtualCamera)
FBZZ_MANAGED_COMPONENT_KIND(AUDIO_MIXER_SEND, AudioMixerSendComponent, AudioMixerSend)
FBZZ_MANAGED_COMPONENT_KIND(FLOW_FIELD, FlowField, FlowField)
FBZZ_MANAGED_COMPONENT_KIND(INSTANCED_MESH, InstancedMeshComponent, InstancedMeshes)
FBZZ_MANAGED_COMPONENT_KIND(WHEEL_COLLIDER, WheelColliderComponent, WheelCollider)
