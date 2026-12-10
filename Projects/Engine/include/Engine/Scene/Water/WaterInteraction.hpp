/// @file    WaterInteraction.hpp
/// @brief   水中接触の数値イベント・局所濁り・少数の再利用粒子を管理する。
/// @author  Hasegawa Jin
/// @date    2026-10-09
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Reflection/References/Entity.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::scene {
class Scene;
/// @note 波紋の CPU 近傍と GPU テクスチャで共有する解像度。
inline constexpr uint32_t kWaterRippleTextureSize = 128;
/// @note Scene の構造変更境界で処理する水しぶきを予約する。
FBZZ_ENGINE_API void QueueWaterSplash(Scene& scene, EntityID owner, const math::Vector3& worldPos, float intensity);
struct IReflector;
struct WaterComponent;
struct WaterInteractionSceneStore;

inline constexpr std::size_t WATER_INTERACTION_MAX_PENDING = 32;
inline constexpr std::size_t WATER_INTERACTION_MAX_ACTIVE = 32;
inline constexpr std::size_t WATER_INTERACTION_MAX_PARTICLES = 64;
inline constexpr std::size_t WATER_INTERACTION_MAX_TRACKED_BODIES = 128;
inline constexpr std::size_t WATER_INTERACTION_MAX_OWNERS = 256;
inline constexpr const char* WATER_BUBBLE_MATERIAL =
    "guid:219450eba3664e06b0294f27376b0d3f|Assets/Materials/Water/WaterBubbles.mat";
inline constexpr const char* WATER_SEDIMENT_MATERIAL =
    "guid:8d8c0b099aae44f3b9a30db32f1faf92|Assets/Materials/Water/WaterSediment.mat";

enum class WaterInteractionKind : uint8_t { SURFACE_FOAM = 0, BUBBLES = 1, SEDIMENT = 2 };

/// @brief ワールド空間の制作時インパルス。位置と半径は [m]、速度は [m/s]。
struct WaterInteractionImpulse {
    WaterInteractionKind kind = WaterInteractionKind::BUBBLES; ///< 干渉の種類。
    math::Vector3 worldPosition{}; ///< 発生位置 (ワールド空間 [m])。
    math::Vector3 worldVelocity{}; ///< 発生時の速度 (ワールド空間 [m/s])。
    float radius = 0.25f; ///< 影響の半径 [m]。
    float strength = 0.5f; ///< 強さ。散乱や泡の量に掛かる倍率。
    float lifetime = 2.0f; ///< 効果の寿命 [s]。
    bool emitSurfaceRipple = true; ///< 水面に波紋も出すか。
};

/// @brief 水面ごとの水との干渉 (泡・泡立ち・堆積物) の設定。
/// @note 速度は [m/s]、間隔と寿命は [s]、帯は [m]。時間・速度・寿命は正の有限値であること。
struct WaterInteractionSettings {
    bool enabled = true; ///< 干渉全体を有効にするか。
    bool bubblesEnabled = true; ///< 泡を出すか。
    bool foamEnabled = true; ///< 水面の泡立ちを出すか。
    bool sedimentEnabled = true; ///< 堆積物の拡散雲を出すか。
    float minimumMotionSpeed = 1.5f; ///< 動きを検出する最小の速度 [m/s]。
    float motionInterval = 0.25f; ///< 同じ物体から動きの効果を出す最小の間隔 [s]。
    float surfaceBand = 0.6f; ///< 水面から水中側へ測った、干渉を検出する深さの帯 [m]。
    float sedimentMinimumSpeed = 1.0f; ///< 堆積物を巻き上げる最小の速度 [m/s]。
    float sedimentInterval = 0.4f; ///< 同じ物体から堆積物を出す最小の間隔 [s]。
    float bubbleLifetime = 2.0f; ///< 泡の寿命 [s]。
    float sedimentLifetime = 5.0f; ///< 堆積物の拡散雲の寿命 [s]。
    math::Vector3 sedimentScattering = {0.16f, 0.10f, 0.045f}; ///< 堆積物の散乱係数 (RGB、[1/m])。0 以上 1000 以下。
    std::string bubbleMaterialPath = WATER_BUBBLE_MATERIAL; ///< 泡の描画に使うマテリアルの参照。
    std::string sedimentMaterialPath = WATER_SEDIMENT_MATERIAL; ///< 堆積物の描画に使うマテリアルの参照。
    /// @brief 保存と Inspector に使う設定項目を反射する。
    /// @param[in,out] reflector 反射の書き込み先 / 読み込み元。
    FBZZ_ENGINE_API void Reflect(IReflector& reflector);
};

/// @brief 不変の拡散雲データ。密度は散乱係数 [1/m] に掛ける倍率。
struct WaterInteractionPlume {
    WaterInteractionKind kind = WaterInteractionKind::SEDIMENT; ///< 干渉の種類。
    math::Vector3 worldPosition{}; ///< 雲の中心 (ワールド空間 [m])。
    math::Vector3 worldVelocity{}; ///< 雲の移動速度 (ワールド空間 [m/s])。
    math::Vector3 scattering{}; ///< 散乱係数 (RGB、[1/m])。density を掛けて使う。
    float radius = 0.25f; ///< 雲の半径 [m]。
    float density = 0.0f; ///< 散乱係数へ掛ける密度の倍率。
    float age = 0.0f; ///< 発生してからの経過時間 [s]。
    float lifetime = 2.0f; ///< 寿命 [s]。age がこれに達すると消える。
};

/// @brief 描画側が保持するのは値のみ。Scene、GameObject、Physics、RHI の参照を含まない。
struct WaterInteractionFrame {
    uint64_t sceneGeneration = 0; ///< 描画側で作り直しを検出する Scene の世代番号。
    EntityID owner = EntityID::INVALID; ///< 水面を所有する個体。
    uint64_t ownerLifetime = 0; ///< 所有コンポーネントの寿命識別値。ID の再利用と区別する。
    uint64_t revision = 0; ///< 内容が変わるたびに進む版番号。
    std::vector<WaterInteractionPlume> plumes; ///< 描画する拡散雲。
};

/// @brief 水面の発生源 1 つの追跡状態。
struct WaterInteractionEmitterState {
    EntityID id = EntityID::INVALID; ///< 発生源の個体。
    uint64_t lifetime = 0; ///< 発生源の寿命識別値。ID の再利用と区別する。
};

/// @brief 水面が所有する一時状態。反射、保存、複製の対象外。
struct WaterInteractionRuntime {
    uint64_t sceneGeneration = 0; ///< 描画側へ渡す世代を検出する Scene の世代番号。
    EntityID owner = EntityID::INVALID; ///< 水面を所有する個体。
    uint64_t ownerLifetime = 0; ///< 所有コンポーネントの寿命識別値。
    uint64_t revision = 0; ///< 内容が変わるたびに進む版番号。
    std::vector<WaterInteractionImpulse> pending; ///< 次のクリーンアップで処理する、予約済みのインパルス。
    std::vector<WaterInteractionPlume> active; ///< 現在生きている拡散雲。
    std::array<WaterInteractionEmitterState, 2> emitters{}; ///< 干渉を起こした 2 つの発生源の追跡状態。
    std::shared_ptr<const WaterInteractionFrame> snapshot; ///< 描画側へ渡した最新の不変スナップショット。
    std::shared_ptr<WaterInteractionSceneStore> sceneStore; ///< Scene 全体で共有する、所有者ごとの追跡状態の格納先。
};

/// @return 入力が無効、水面が無効または除外対象、あるいは容量不足なら false。待ち行列は未変更。
/// @note この入口では値だけを記録し、構造変更は Cleanup で行う。
FBZZ_ENGINE_API bool QueueWaterInteraction(Scene& scene, EntityID owner, const WaterInteractionImpulse& impulse);

/// @brief 検証済みの波紋や水しぶきの位置を既存の水面へ投影し、泡を記録する。
FBZZ_ENGINE_API bool QueueWaterSurfaceInteraction(Scene& scene, EntityID owner, math::Vector3 worldPosition, float strength);

/// @brief 水中の剛体 1 つの、その物理ステップでの動き。
struct WaterMotionSample {
    EntityID body = EntityID::INVALID; ///< 動いている剛体。
    math::Vector3 worldPosition; ///< 泡を出すワールド座標。
    math::Vector3 worldVelocity; ///< 剛体のワールド速度 [m/s]。
    float dt = 0.0f; ///< 経過時間 [s]。
    bool nearSurface = false; ///< 水面の帯の中か。true なら泡ではなく水面の泡立ちを出す。
    bool emitSurfaceRipple = true; ///< 水面の泡立ちに波紋を伴わせるか。
};

/// @brief WaterSystem の剛体走査で所有者と剛体の寿命を追跡し、泡の発生頻度を制限する。
FBZZ_ENGINE_API void SupplyWaterMotionImpulse(Scene& scene, EntityID owner, const WaterMotionSample& motion);

/// @brief 追跡済み剛体の現在の固定ステップ接触を記録する。所有者や Scene の走査は不要。
FBZZ_ENGINE_API void SupplyWaterGroundContact(Scene& scene, EntityID body,
    math::Vector3 worldPoint, math::Vector3 worldNormal, float approachSpeed = 0.0f);

/// @brief 固定ステップの時間を累積する。接触は直列 Cleanup で失効し、追いつき処理中のステップでも有効。
FBZZ_ENGINE_API void BeginWaterInteractionPhysicsStep(Scene& scene, float fixedDt);

/// @brief 通常の描画入力の受け渡し時にランタイム値をコピーする。
FBZZ_ENGINE_API std::shared_ptr<const WaterInteractionFrame> WaterInteractionSnapshot(const WaterComponent& water);

/// @brief 制作データの複製で一時状態を消去し、別の所有者が生成した個体を保持する。
FBZZ_ENGINE_API void ResetWaterInteractionRuntime(WaterComponent& water);

/// @brief Scene の直列な非アクティブ化処理で、生成済みエミッターと一時データを破棄する。
FBZZ_ENGINE_API void ClearWaterInteractions(Scene& scene);
}
