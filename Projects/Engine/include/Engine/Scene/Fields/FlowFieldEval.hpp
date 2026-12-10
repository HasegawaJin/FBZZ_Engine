/// @file    FlowFieldEval.hpp
/// @brief   流れの場の解決・サンプル・粒子への適用。式は ParticleGpuSim.cs.hlsl と対。
/// @author  Hasegawa Jin
/// @date    2026-09-11

/// @note 描画パスの private ヘッダー (RenderPasses/Geometry/ParticleForces.hpp) から
/// @note Scene/Fields/ へ移した。WaterSystem / VolumetricCloudPass が «描画パスの内部» を
/// @note include していた依存の逆立ちを断つため。
/// @see Docs/design/flow-field.md
#pragma once
#include <Engine/Api.hpp>
#include "Engine/Asset/VFX/Fields/FlowField.hpp"
#include <cstdint>
#include <functional>
#include <span>
#include <vector>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::fluid { struct VectorFieldAsset; }

namespace fbzz::scene {

class Scene;
struct Transform;
struct ParticleEmitter;
struct FlowFieldFrame;

/// @brief 1 フレーム分に解決した流れ 1 本 (ワールド空間へ解決済み)。
/// @brief シーンに置いた FlowField と、エミッターが内蔵する流れの両方がこの形になる。
struct ActiveFlowField {
    math::Vector3 position; ///< 場の中心 (ワールド空間 [m])。
    float         radius; ///< 影響の半径 [m]。
    math::Vector3 direction; ///< Uniform: 流向 / Vortex: 回転軸 (正規化済み)
    float         strength; ///< 流速 [m/s] (Baked のみ無次元の倍率)
    FlowFieldType type; ///< 場の種類。
    float         falloffPower; ///< 距離による減衰の冪。
    float         noiseFrequency; ///< ノイズの空間周波数 [1/m]。
    float         noiseSpeed; ///< ノイズが時間で進む速さ。
    uint32_t      channels; ///< ParticleEmitter::flowFieldChannels と AND を取る

    /// @name Baked 型のときだけ使う
    /// @{
    const fluid::VectorFieldAsset* vectorField = nullptr;
    math::Quaternion inverseRotation{}; ///< ワールド → 場のローカルへ戻す逆回転。場を回して置けるようにするため。
    math::Vector3    extents = { 1.0f, 1.0f, 1.0f }; ///< 場のローカル空間での半寸法 [m]。
    /// @}

    float waterSwellAmplitude = 0.0f; ///< 水面専用の振幅と波長 [m]。媒質速度の評価には使わない。
    float waterSwellWavelength = 32.0f; ///< 水面専用の波長 [m]。
};

/// @brief 流れがこのエミッターに作用するか。
[[nodiscard]] FBZZ_ENGINE_API bool AffectsEmitter(const ActiveFlowField& field, uint32_t emitterChannels);

/// @brief ワールド球と流れの有効範囲の交差。無限の場と不明な Bounds は残す。
[[nodiscard]] FBZZ_ENGINE_API bool FlowIntersectsSphere(const ActiveFlowField& field, const math::Vector3& center, float radius);

/// @note CPU 評価と GPU 転送の受信条件。力・変形への変換は各消費者が行う。
/// @see Docs/design/flow-field.md
struct FlowReceiver {
    bool enabled = true; ///< この受信者が流れを受けるか。
    uint32_t channels = 0xffffffffu; ///< 受け付ける流れのチャンネルのビットマスク。
    /// @brief 流れを受け付けるか。有効で、チャンネルが一致するときだけ受ける。
    /// @param[in] field 判定する流れ。
    [[nodiscard]] FBZZ_ENGINE_API bool Accepts(const ActiveFlowField& field) const;
    /// @note radius < 0 は境界不明として空間カリングを省略する。
    [[nodiscard]] FBZZ_ENGINE_API bool Intersects(const ActiveFlowField& field, const math::Vector3& center, float radius) const;
    /// @brief 位置での流れの合計 (媒質の速度) を求める。
    /// @param[in] position 評価するワールド位置 [m]。
    /// @param[in] fields そのフレームに有効な流れ。
    /// @param[in] time 評価時刻 [s]。
    /// @param[out] covered null でなければ、どれかの場が位置を覆ったか。
    /// @return 受け付けた流れの合計速度 [m/s]。
    [[nodiscard]] FBZZ_ENGINE_API math::Vector3 Sample(const math::Vector3& position, std::span<const ActiveFlowField> fields,
                                     float time, bool* covered = nullptr) const;
};

/// @note 戻り値は frame.fields を借用する。環境風を別経路で適用する描画は includeAmbient=false を指定する。
[[nodiscard]] FBZZ_ENGINE_API std::span<const ActiveFlowField> SelectFlowFields(const FlowFieldFrame& frame, bool includeAmbient = true);
/// @note 配列の寿命と時刻を固定する。受信無効・マスク 0 では空の関数を返す。
[[nodiscard]] FBZZ_ENGINE_API std::function<math::Vector3(const math::Vector3&)> MakeFlowSampler(
    const FlowFieldFrame& frame, FlowReceiver receiver, float time, bool includeAmbient = true);

/// @return 場の流速の保守的上限 [m/s]。GPU 粒子の次フレームの Bounds に使う。
[[nodiscard]] FBZZ_ENGINE_API float FlowSpeedBound(const ActiveFlowField& field);

/// @brief 設定 1 本をワールド空間の ActiveFlowField へ解決する。
/// @param[in] origin,rotation «この流れをどの座標系で置くか» を呼び出し側が決めて渡す。
[[nodiscard]] FBZZ_ENGINE_API ActiveFlowField ResolveFlowField(const FlowFieldSettings& settings,
                                               const math::Vector3&    origin,
                                               const math::Quaternion& rotation);

/// @brief シーン上の有効な FlowField をワールド空間へ解決して out へ集める。
/// @note カメラを引数に取らない。場はカメラに属さないので、カリングマスクで絞ると
/// @note «Scene View でレイヤーを隠すと粒子の動きが変わる» が起きる (flow-field.md §5)。
FBZZ_ENGINE_API void GatherFlowFields(Scene& scene, std::vector<ActiveFlowField>& out);

/// @brief 1 点の媒質速度 [m/s] を返す純関数。**この式が場の定義そのもの**。

/// @param[out] covered 非 null なら «この点を覆う場が 1 本でもあったか» を返す。
/// @note 各原始要素の «速度» を足し合わせるだけ。力にするのは消費者の仕事。
/// @note 式は ParticleGpuSim.cs.hlsl の SampleFlow と一致させること。
[[nodiscard]] FBZZ_ENGINE_API math::Vector3 SampleFlow(const math::Vector3& position,
                                       std::span<const ActiveFlowField> fields,
                                       uint32_t channels, float time,
                                       bool* covered = nullptr);

/// @brief このエミッターに効く流れを 1 本のリストへまとめる。すべて **ワールド空間** で解決する。

/// @note ワールドに揃えるのは、混在していると simulationSpace = Local のエミッターを
/// @note 傾けたときに内蔵の流れだけが一緒に傾くため。
/// @note receiveFlowFields が効くのはシーン側だけ。内蔵の流れは «このエミッターの運動»。
FBZZ_ENGINE_API void ResolveEmitterForces(const ParticleEmitter& emitter, const Transform& tf,
                          const std::vector<ActiveFlowField>& sceneFields,
                          std::vector<ActiveFlowField>& outFields, bool useGpuBounds = false);

/// @brief 流れへの緩和の 1 ステップぶんの条件。
struct FlowRelaxation {
    float dt;       ///< ステップの時間 [s]。
    float time;     ///< 場を評価する時刻 [s]。
    float coupling; ///< 結合係数 [1/s]。ParticleEmitter::flowCoupling に Drag over Lifetime カーブの現在値を掛けたもの。
};

/// @brief 流れへ粒子速度を緩和させる。**v += (v_flow − v) · coupling · dt**。
/// @param[in] relaxation 時間刻み・評価時刻・結合係数。
/// @note 式は ParticleGpuSim.cs.hlsl の ApplyFlowFields と一致させること (Baked を除く。あちらはアトラス常駐分だけが GPU で効く)。
/// @note 重力はここに含めない。媒質の運動ではなく加速度なので ParticleEmitter::gravity が別に積分する (flow-field.md §3)。
/// @warning **場に覆われていない点では何もしない。** «場が無い» は «流速 0 の静止した空気» ではなく «媒質について何も言っていない» と読む。0 へ緩和させると場を 1 つ置いただけで半径の外の粒子も一斉に減速する。空気抵抗が欲しければ «半径 0・strength 0 の Uniform» を置く (flow-field.md §3)。
FBZZ_ENGINE_API void ApplyFlowFields(const std::vector<ActiveFlowField>& fields,
                     uint32_t             emitterChannels,
                     const math::Vector3& position,
                     math::Vector3&       velocity,
                     const FlowRelaxation& relaxation);

}
