/// @file    ScriptParticleProxy.hpp
/// @brief   Script から ParticleEmitter を操作するショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-01
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/VFX/Particles/ParticleTypes.hpp>
/// @note ParticleColorSpace は別ヘッダーに置く。ParticleGradient (Graphics/Frame/RenderData/Effects/ParticleCurve.hpp)
/// @note がメンバーに持つため、Script.hpp のプロキシ群より先に読まれる必要がある。
#include <Engine/Asset/VFX/Particles/ParticleColorSpace.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>
#include <string_view>

namespace fbzz::scene {

class Script;

/// @brief Script から ParticleEmitter を操作するショートハンド。
struct ScriptParticleProxy {
    Script* script = nullptr; ///< 粒子操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief 粒子の発生位置を設定する。
    /// @param[in] position 発生位置。
    FBZZ_ENGINE_API void SetEmitPosition(const math::Vector3& position) const;
    /// @brief 粒子の初速を設定する。
    /// @param[in] velocity 初速 [m/s]。
    FBZZ_ENGINE_API void SetEmitVelocity(const math::Vector3& velocity) const;
    /// @brief 初速のばらつきを設定する。
    /// @param[in] spread ばらつきの大きさ。
    FBZZ_ENGINE_API void SetVelocitySpread(float spread) const;
    /// @brief 粒子に掛ける重力加速度を設定する。
    /// @param[in] gravity 加速度 [m/s^2]。
    FBZZ_ENGINE_API void SetGravity(const math::Vector3& gravity) const;
    /// @brief 寿命の始めと終わりの粒子の色を設定する。
    /// @param[in] start 始めの色。
    /// @param[in] end 終わりの色。
    FBZZ_ENGINE_API void SetColor(const math::Vector4& start, const math::Vector4& end) const;
    /// @brief 寿命の始めと終わりの粒子の大きさを設定する。
    /// @param[in] start 始めの大きさ。
    /// @param[in] end 終わりの大きさ。
    FBZZ_ENGINE_API void SetSize(float start, float end) const;
    /// @brief 同時に存在できる粒子数の上限を設定する。
    /// @param[in] maxParticles 上限。
    FBZZ_ENGINE_API void SetMaxParticles(int maxParticles) const;
    /// @brief 再生の繰り返しと長さを設定する。
    /// @param[in] loop true なら繰り返す。
    /// @param[in] duration 1 回の再生時間 [s]。
    /// @param[in] clearOnStop true なら停止時に粒子を消す。
    FBZZ_ENGINE_API void SetPlayback(bool loop, float duration, bool clearOnStop = false) const;
    /// @brief 発生形状の種類を設定する。
    /// @param[in] shape 発生形状。
    FBZZ_ENGINE_API void SetShape(ParticleEmitterShape shape) const;
    /// @brief 球形の発生形状にする。
    /// @param[in] radius 半径 [m]。
    FBZZ_ENGINE_API void SetSphereShape(float radius) const;
    /// @brief 円錐形の発生形状にする。
    /// @param[in] radius 底面の半径 [m]。
    /// @param[in] angleDegrees 開き角 [度]。
    FBZZ_ENGINE_API void SetConeShape(float radius, float angleDegrees) const;
    /// @brief 直方体の発生形状にする。
    /// @param[in] extents 各軸の大きさ。
    FBZZ_ENGINE_API void SetBoxShape(const math::Vector3& extents) const;
    /// @brief FBX / Modelの頂点群からParticle形状を生成する。followSkinnedAnimation=trueなら同じGOのAnimator姿勢に追従する。
    /// @brief normalVelocity は表面法線方向へ与える初速 [m/s]。負値は表面へ向かう収束になる。
    /// @param[in] modelPath モデルのパス。
    /// @param[in] meshIndex メッシュの添字。負なら全体。
    /// @param[in] scale 形状の倍率。
    /// @param[in] followSkinnedAnimation true なら Animator の姿勢に追従する。
    FBZZ_ENGINE_API void SetMeshShape(std::string_view modelPath, int meshIndex = -1, float scale = 1.0f,
                      bool followSkinnedAnimation = false, float normalVelocity = 0.0f) const;
    /// @brief 法線初速だけを差し替える。崩壊の進行に合わせて «にじむ» から «噴き出す» へ
    /// @brief 変えるなど、形状を組み直さずに勢いだけ動かしたいときに使う。
    /// @param[in] normalVelocity 表面法線方向の初速 [m/s]。
    FBZZ_ENGINE_API void SetMeshShapeNormalVelocity(float normalVelocity) const;
    /// @brief 粒子の並べ替え方式を設定する。
    /// @param[in] sortMode 並べ替え方式。
    /// @note ブレンド・フリップブック・ソフトパーティクルなど «見た目» は .mat の
    /// @note [particle] が正本になったため、エミッター側からは触れない。
    FBZZ_ENGINE_API void SetSortMode(ParticleSortMode sortMode) const;
    /// @brief シミュレーションの実行経路 (CPU / GPU) を要求する。
    /// @param[in] simulationMode 要求する経路。
    FBZZ_ENGINE_API void SetSimulationMode(ParticleSimulationMode simulationMode) const;
    /// @brief シミュレーションを行う座標空間を設定する。
    /// @param[in] space 座標空間。
    FBZZ_ENGINE_API void SetSimulationSpace(ParticleSimulationSpace space) const;
    /// @brief 粒子の描画方式を設定する。
    /// @param[in] mode 描画方式。
    /// @param[in] stretchScale ストレッチ描画の倍率。
    FBZZ_ENGINE_API void SetRenderMode(ParticleRenderMode mode, float stretchScale = 1.0f) const;
    /// @brief 粒子の衝突を設定する。
    /// @param[in] mode 衝突の判定方式。
    /// @param[in] response 衝突時の応答。
    /// @param[in] radius 粒子の衝突半径 [m]。
    /// @param[in] bounciness 反発の強さ。
    FBZZ_ENGINE_API void SetCollision(ParticleCollisionMode mode, ParticleCollisionResponse response,
                      float radius = 0.05f, float bounciness = 0.5f) const;
    /// @brief 粒子の衝突の発生数を返す。
    [[nodiscard]] FBZZ_ENGINE_API int GetCollisionCount() const;
    /// @brief 移動距離に応じた発生数を設定する。
    /// @param[in] particlesPerMeter 1 m 移動あたりの発生数。
    FBZZ_ENGINE_API void SetRateOverDistance(float particlesPerMeter) const;
    /// @brief 再生開始時に粒子を溜めた状態から始めるかを設定する。
    /// @param[in] enabled true なら有効にする。
    FBZZ_ENGINE_API void SetPrewarm(bool enabled) const;
    /// @brief 誕生・消滅・衝突のときに起動するサブエミッターを設定する。
    /// @param[in] birthEmitter 誕生時のエミッター名。
    /// @param[in] deathEmitter 消滅時のエミッター名。
    /// @param[in] collisionEmitter 衝突時のエミッター名。
    /// @param[in] burstCount 1 回に出す数。
    FBZZ_ENGINE_API void SetSubEmitters(std::string_view birthEmitter, std::string_view deathEmitter,
                        std::string_view collisionEmitter, int burstCount = 1) const;
    /// @brief 速度の減衰を設定する。
    /// @param[in] damping 減衰の強さ。
    FBZZ_ENGINE_API void SetVelocityDamping(float damping) const;
    /// @brief 粒子の角速度の範囲を設定する。
    /// @param[in] minValue 最小値。
    /// @param[in] maxValue 最大値。
    FBZZ_ENGINE_API void SetAngularVelocity(float minValue, float maxValue) const;
    /// @brief ノイズモジュール (カールノイズ乱流)。strength 0 で無効。
    /// @param[in] strength 強さ。0 で無効。
    /// @param[in] frequency 空間周波数。
    /// @param[in] speed 変化の速さ。
    FBZZ_ENGINE_API void SetNoise(float strength, float frequency = 0.5f, float speed = 1.0f) const;
    /// @brief シーン内の FlowField から流れを受けるか
    /// @param[in] receive true なら FlowField の流れを受ける。
    FBZZ_ENGINE_API void SetReceiveFlowFields(bool receive) const;
    /// @brief 受け取る場をビットマスクで絞る。FlowField::channels と 1 ビットでも
    /// @brief 重なった場だけが効く。SetReceiveFlowFields(false) が優先される。
    /// @param[in] channels 受け取る場のビットマスク。
    FBZZ_ENGINE_API void SetFlowFieldChannels(uint32_t channels) const;

    /// @brief 同時に存在できる粒子数の上限を返す。
    [[nodiscard]] FBZZ_ENGINE_API int   GetMaxParticles() const;
    /// @brief 受け取る FlowField のチャンネルのビットマスクを返す。
    [[nodiscard]] FBZZ_ENGINE_API uint32_t GetFlowFieldChannels() const;

    /// @name CPU / GPU シミュレーション
    /// @note «要求» (SetSimulationMode) と «実際» (IsGpuSimulated) は別物。縮退条件に触れると
    /// @note 要求と無関係に CPU で回るため、両方を見ないと「GPU で捌けている」と誤認する。
    /// @{
    /// @brief エミッターに設定されている経路 (要求値)。エミッターが無ければ Cpu。
    [[nodiscard]] FBZZ_ENGINE_API ParticleSimulationMode GetSimulationMode() const;

    /// @brief 実際に GPU シミュレーションで回るか。ParticlePass と同じ判定を通す。
    [[nodiscard]] FBZZ_ENGINE_API bool IsGpuSimulated() const;

    /// @brief GPU に載らない理由。None なら GPU で回る。Cpu を指定しているだけなら
    /// @note NotRequested (縮退ではない)。エミッターが無い場合も NotRequested。
    /// @note .mat 由来の 3 条件 (flipbookFrameBlending / motionVectorFlipbook /
    /// @note selfShadowStrength) は素材解決 (最初の描画時) まで判定に入らないため、
    /// @note OnStart や 1 フレーム目の OnUpdate では「GPU で回る」と誤答することがある。
    [[nodiscard]] FBZZ_ENGINE_API ParticleGpuFallbackReason GetGpuFallbackReason() const;

    /// @brief 縮退の原因になっている設定名 ("trailEnabled" 等)。None のときは空文字列。
    /// @brief Editor / vfx.lint と同じ語なので、ログへ出せばそのまま突き合わせられる。
    [[nodiscard]] FBZZ_ENGINE_API const char* GetGpuFallbackField() const;

    /// @brief 「なぜ落ちたか」と「どうすれば GPU に載るか」まで含む説明。
    [[nodiscard]] FBZZ_ENGINE_API const char* GetGpuFallbackDescription() const;
    /// @}
};

} // namespace fbzz::scene
