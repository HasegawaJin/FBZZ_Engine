/// @file    FluidVolume.hpp
/// @brief   流体に浸かった剛体へ浮力・流れの抵抗を掛ける Volume。
/// @author  Hasegawa Jin
/// @date    2026-09-16
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Volumes/Volume.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <functional>
#include <memory>
#include <limits>
#include <unordered_map>

namespace fbzz::physics
{
    /// @brief 剛体ごとの、非トリガーコライダーの体積の合計 [m^3]。
    using BodyVolumeMap = std::unordered_map<const RigidBody*, float>;

    /// @brief 剛体ごとの «流体に浸かる大きさ» = 同じ体積を持つ球の半径 [m]。
    /// @note 球で近似する理由: Volume::Apply が受け取るのは RigidBody だけで、形状は分からない。
    /// @note 浮力に要るのは «どれだけ沈んだか» の割合なので、体積さえ合っていれば形は球で足りる。
    using BodyRadiusMap = std::unordered_map<const RigidBody*, float>;

    /// @brief 表に載っていない剛体に使う半径 [m]。
    constexpr float DEFAULT_BODY_RADIUS = 0.5f;

    /// @brief 体積表を等価球の半径表 r = cbrt(3V/4pi) へ直す。半径は 0.05〜50 m へクランプする。
    [[nodiscard]] FBZZ_PHYSICS_API std::shared_ptr<const BodyRadiusMap> MakeBodyRadii(const BodyVolumeMap& volumes);

    /// @brief FluidVolume 1 つぶんの入力。表面と流れは callback で受けるので、Physics は
    /// @brief 水面も格子も高さ場も知らない。
    struct FluidVolumeDesc
    {
        std::function<float(float worldX, float worldZ, float time)> surfaceHeight; ///< 変位後のワールド XZ と startTime から Tick で進めた時刻で、基準面に対する表面の高さ [m] を返す。空なら平らな面。
        /// @brief 変位後 worldXZ の水域所属。空なら halfX/halfZ の矩形を使う。
        /// @note shape は不変 snapshot から評価し、時刻は surfaceHeight と同じ Tick 時計を受ける。
        std::function<bool(float worldX, float worldZ, float time)> containsXZ; ///< 変位後のワールド XZ 座標が水域内かを判定する。空なら包絡矩形を使う。
        std::function<float(float worldX, float worldZ, float time)> depthLimitAt; ///< ワールド XZ の浮力限界深さ [m]。空なら depthLimit を使う。
        std::function<math::Vector3(const math::Vector3& worldPosition)> flowVelocity; ///< ワールド空間の流速 [m/s]。空なら流れなし。
        /// @brief ワールド空間の 3D 点を、サンプル位置ごとの力の対象から外すか判定する。
        /// @note allowProbeIntersection が true のとき、Contains は中心の位置だけでは候補を除外しない。Apply が中心と各サンプル位置を個別に調べる。
        std::function<bool(const math::Vector3& worldPosition)> pointAllowed; ///< 各サンプル位置が力を受ける領域に含まれるかを判定する。
        /// @brief 重心が所属の外にある剛体でも、各サンプル位置の所属を調べて力を加える。
        bool allowProbeIntersection = false; ///< 重心が領域の外にあっても、各サンプル位置の所属を調べるかどうか。

        math::Vector3 center = math::Vector3::ZERO; ///< 所属判定の軸平行包絡矩形の中心。y が表面の基準面。
        float halfX = 0.0f; ///< 流体領域の包絡矩形のワールド X 方向半幅 [m]。
        float halfZ = 0.0f; ///< 流体領域の包絡矩形のワールド Z 方向半幅 [m]。

        float buoyancy = 15.0f; ///< 完全に沈んだときの上向き加速度 [m/s^2]。
        float drag = 2.0f; ///< 流体中での速度減衰 [1/s]。流れがあるときは «流体に対する» 速度に掛かる。
        float depthLimit = 10.0f; ///< 浮力が届く表面からの深さ [m]。 上限を置く理由: 表面は厚みを持たない板なので、置いたままだと «表面の真下にある洞窟» の中まで浮力が届いてしまう。
        float startTime = 0.0f; ///< 表面の評価に渡す初期時刻 [秒]。Tick(dt) がここから進める。 Physics は Engine の Time を知らないので、時計の起点は呼び手が渡す。
        float surfaceHeightBound = std::numeric_limits<float>::infinity(); ///< surfaceHeight の絶対値の上限 [m]。不明なら無限大で早期判定を無効にする。

        std::shared_ptr<const BodyRadiusMap> radii; ///< 剛体ごとの等価球半径。複数の FluidVolume で共有できるよう shared_ptr で持つ。
    };

    /// @brief 包絡矩形・所属 callback・深さで切った流体。等価球の水平 4 点で表面と比べ、沈み率ぶんの揚力・
    ///        トルク・流れの抵抗を掛ける。
    /// @note 順序 3 で密度ベースの法則 (rho * g * V_sub) とコライダーごとの標本点へ置き換える予定。
    /// @see Docs/design/buoyancy.md
    class FluidVolume final : public Volume
    {
    public:
        /// @brief 流体領域の Volume を構築する。
        /// @param[in] desc 水面、流れ、所属、浮力の設定とコールバック。
        FBZZ_PHYSICS_API explicit FluidVolume(FluidVolumeDesc desc);

        /// @brief サンプル位置ごとの所属判定の前に、包絡矩形と鉛直方向の範囲で候補を絞り込む。
        /// @param[in] position ワールド座標の点。
        /// @return 候補として残すなら true。
        [[nodiscard]] FBZZ_PHYSICS_API bool Contains(const math::Vector3& position) const override;
        /// @brief 沈み率に応じた浮力、流れへの抵抗、回転の減衰を剛体へ加える。
        /// @param[in,out] body 流体の中にある剛体。
        /// @param[in] dt 未使用。
        FBZZ_PHYSICS_API void Apply(RigidBody& body, float dt) override;
        /// @brief 水面と流れのコールバックへ渡す時刻を進める。
        /// @param[in] dt 時間刻み [s]。
        FBZZ_PHYSICS_API void Tick(float dt) override;

    private:
        /// @brief 表面のワールド Y。
        /// @param[in] worldX ワールド X 座標。
        /// @param[in] worldZ ワールド Z 座標。
        /// @return その位置の水面のワールド Y。
        FBZZ_PHYSICS_API float SurfaceY(float worldX, float worldZ) const;
        /// @brief 位置ごとに浮力が届く深さの上限を求める。
        /// @param[in] worldX ワールド X 座標。
        /// @param[in] worldZ ワールド Z 座標。
        /// @return 表面からの深さの上限 [m]。depthLimitAt が未設定なら depthLimit。
        FBZZ_PHYSICS_API float DepthLimitAt(float worldX, float worldZ) const;
        /// @brief 剛体の等価球半径を求める。
        /// @param[in] body 対象の剛体。
        /// @return 半径 [m]。登録が無ければ DEFAULT_BODY_RADIUS。
        FBZZ_PHYSICS_API float RadiusOf(const RigidBody& body) const;

        FluidVolumeDesc m_desc; ///< 水面、流れ、所属と浮力を決める設定とコールバック。
        float m_maxRadius = DEFAULT_BODY_RADIUS; ///< 問い合わせ候補を広げるために保持する剛体の等価球半径の上限 [m]。
        float m_time = 0.0f; ///< 水面と流れのコールバックに渡す現在の時刻 [秒]。
    };
} // namespace fbzz::physics
