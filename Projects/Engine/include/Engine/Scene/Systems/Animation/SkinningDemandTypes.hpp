/// @file    SkinningDemandTypes.hpp
/// @brief   Scene のアニメーション診断と描画の需要観測が共有する値型。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <array>
#include <cstdint>
namespace fbzz::scene::skinning_demand_detail {
enum class Reason : uint32_t {
    COLOR, SHADOW, RAY, OBJECT_MASK, PROBE_GI,
    FIBER_OR_PROCEDURAL, MORPH_OR_BAKE, UNPROVEN_BOUNDS,
    MATERIAL_PROOF_PENDING, INPUT_PROOF_PENDING, INITIAL_OR_FAILED,
    UNSCOPED_OR_REENTRY, COUNT
};
inline constexpr uint32_t REASON_COUNT = static_cast<uint32_t>(Reason::COUNT);
inline constexpr std::array<const char*, REASON_COUNT> REASON_NAMES{
    "color", "shadow", "ray", "objectMask", "probeGi",
    "fiberOrProcedural", "morphOrBake", "unprovenBounds",
    "materialProofPending", "inputProofPending", "initialOrFailed", "unscopedOrReentry"
};
/// @brief 需要の理由に対応するビットを返す。
[[nodiscard]] constexpr uint32_t Bit(Reason reason) { return uint32_t{1} << static_cast<uint32_t>(reason); }
/// @note Renderer インスタンスの入力観測条件は重複する。型付きハンドルの有無だけではネイティブ資源の生存や入力の一致を判断できない。
enum class InputFlag : uint32_t {
    WEIGHT_MAP_PRESENT, APPLIED_MAP_PRESENT, BUFFER_VECTOR_PRESENT, LOGICAL_BUFFER_HANDLE_PRESENT,
    SELECTED_MORPH_PATH, SELECTED_SOURCE_DIFFERS_FROM_BASE, SELECTED_TARGET_PRESENT,
    WEIGHT_FINITE_NONZERO, WEIGHT_NONFINITE, APPLIED_WEIGHT_FINITE_NONZERO, APPLIED_WEIGHT_NONFINITE,
    REQUESTED_APPLIED_DIFFER, REQUESTED_APPLIED_BITWISE_DIFFER, SELECTED_TARGET_REQUESTED_NONZERO, SELECTED_TARGET_REQUESTED_NONFINITE,
    SELECTED_TARGET_APPLIED_NONZERO, SELECTED_TARGET_APPLIED_NONFINITE, VECTOR_PRESENCE_ONLY,
    CONTAINERS_WITHOUT_SELECTED_MORPH_OR_BAKE, MAPS_ALL_FINITE_ZERO,
    BONE_BAKE_ACTIVE, BONE_BAKE_WITH_SOURCE, BONE_BAKE_GPU_MODE, COUNT
};
inline constexpr uint32_t INPUT_FLAG_COUNT=static_cast<uint32_t>(InputFlag::COUNT);
static_assert(INPUT_FLAG_COUNT<=32);
inline constexpr std::array<const char*,INPUT_FLAG_COUNT> INPUT_NAMES{
    "weightMapPresent","appliedMapPresent","bufferVectorPresent","logicalBufferHandlePresent",
    "selectedMorphPath","selectedSourceDiffersFromBase","selectedTargetPresent",
    "weightFiniteNonzero","weightNonfinite","appliedWeightFiniteNonzero","appliedWeightNonfinite",
    "requestedAppliedDiffer","requestedAppliedBitwiseDiffer","selectedTargetRequestedNonzero","selectedTargetRequestedNonfinite",
    "selectedTargetAppliedNonzero","selectedTargetAppliedNonfinite","vectorPresenceOnly",
    "containersWithoutSelectedMorphOrBake","mapsAllFiniteZero",
    "boneBakeActive","boneBakeWithSource","boneBakeGpuMode"
};
/// @brief 入力観測フラグに対応するビットを返す。
[[nodiscard]] constexpr uint32_t InputBit(InputFlag flag) {return uint32_t{1}<<static_cast<uint32_t>(flag);}
/// @note スタック上の値のみ。件数は現在の Scene 内で数え、全体のフラグは候補を保守的に残す。
struct SceneDemandSnapshot {
    uint64_t sceneObjects=0; ///< Scene の個体の数。
    uint64_t animatorComponents=0; ///< Animator の数。
    uint64_t skinnedRendererComponents=0; ///< SkinnedMeshRenderer の数。
    uint64_t activeManagedScriptEntries=0; ///< 有効な managed Script の数。
    uint64_t activeReflectionProbes=0; ///< 有効な反射プローブの数。
    uint64_t activeReflectionSceneProbes=0; ///< Scene を撮影する有効な反射プローブの数。
    uint64_t activeLightProbeVolumes=0; ///< 有効なライトプローブボリュームの数。
    uint64_t activeLightProbeBakeConsumers=0; ///< ライトプローブの焼きでスキニング結果を使う個体の数。
    uint64_t activeInstancedComponents=0; ///< 有効なインスタンスメッシュの数。
    uint32_t globalReasons=0; ///< Scene 全体に共通する需要の理由 (REASON のビットの集合)。
    bool scopeActive=false; ///< 需要の観測範囲が有効か。
    bool shadowRequested=false; ///< 影の描画が要求されたか。
    bool rayRequested=false; ///< レイトレーシングが要求されたか。
};
/// @brief Renderer 1 つの需要の観測結果。
struct Observation {
    uint32_t reasons=0; ///< 需要の理由 (REASON のビットの集合)。
    uint32_t inputFlags=0; ///< 観測した入力の状態 (INPUT のビットの集合)。
    bool provisionalColorExcluded=false; ///< 色の描画からは仮に除外したか。
    bool conservativeNonColorRequired=false; ///< 色以外の用途で必要な可能性を保守的に残すか。
    /// @brief 理由が立っているか返す。
    /// @param[in] reason 調べる理由。
    [[nodiscard]] bool Has(Reason reason) const { return (reasons & Bit(reason)) != 0; }
    /// @brief 入力フラグが立っているか返す。
    /// @param[in] flag 調べる入力フラグ。
    [[nodiscard]] bool HasInput(InputFlag flag) const {return (inputFlags&InputBit(flag))!=0;}
};
}
