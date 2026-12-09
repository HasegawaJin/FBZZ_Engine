/// @file    NavMeshSensorComponent.hpp
/// @brief   視野角・視認距離・遮蔽判定 (Line of Sight) で対象を検知する簡易 AI センサー。
/// @author  Hasegawa Jin
/// @date    2026-06-17
///
/// @note 検知ロジックを NavMeshSensorSystem に切り出し、同 GO の NavMeshAgentComponent と
/// @note 自動連携できるようにする。
#pragma once
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <string>

namespace fbzz::scene {

/// @brief 視界と聴覚で対象を検知するセンサー。
struct NavMeshSensorComponent {
    float viewDistance = 10.0f; ///< この距離を超えると検知しない [m]
    float viewAngleDeg = 90.0f; ///< 視野角 (左右合計) [deg]。360 で全方位
    std::string targetTag = "Player"; ///< 検知対象を探すタグ (親ごと無効な物は除く)。空文字なら検知しない。
    /// @note true のとき Physics::World::Raycast で遮蔽物の有無を確認する。
    /// @note false の場合は距離・角度のみで判定する (壁越しでも検知する簡易モード)。
    bool useLineOfSight = true; ///< 対象の検出に遮蔽物の有無も確認するかどうか。
    bool autoChase = true; ///< true のとき検知した瞬間に同 GO の NavMeshAgentComponent::SetTarget() を呼ぶ。
    float chaseRepathInterval = 0.4f; ///< autoChase 時に NavMeshAgentComponent::SetTarget へ渡す再パス間隔

    float memoryTime = 0.0f; ///< 見失った後もこの秒数だけ targetVisible=true を維持する（0 = 即座にクリア）。
    float scanInterval = 0.0f; ///< 検知チェックの頻度 [s]。0 = 毎フレーム。パフォーマンス調整に使う。
    float heightThreshold = 0.0f; ///< 検知対象との Y 座標差がこの値を超えると検知しない [m]。0 = 無制限。

    bool enabled = true; ///< 対象検出のためのセンサー更新を行うかどうか。

    /// @name ランタイム状態 (NavMeshSensorSystem が管理。非永続化)
    /// @{
    bool targetVisible = false; ///< 直近のセンサー更新で対象を視認できたかどうか。
    EntityID detectedTarget = EntityID::INVALID; ///< 直近の検出で選んだ対象のシーン内 ID。未検出なら INVALID。
    math::Vector3 lastKnownTargetPos = math::Vector3::ZERO; ///< 最後に検出できた対象のワールド位置 [m]。
    /// @}
    /// @name ランタイム (NavMeshSensorSystem が管理)
    /// @{
    float memoryTimer = 0.0f; ///< 見失い後の残り記憶時間 [s]
    float scanTimer   = 0.0f; ///< 次のスキャンまでの残り時間 [s]

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "NavMesh Sensor"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", enabled);
        r.Field("viewDistance", viewDistance);
        r.Field("viewAngleDeg", viewAngleDeg);
        r.Field("targetTag", targetTag);
        r.Field("useLineOfSight", useLineOfSight);
        r.Field("autoChase",           autoChase);
        r.Field("chaseRepathInterval", chaseRepathInterval);
        r.Field("memoryTime",          memoryTime);
        r.Field("scanInterval",        scanInterval);
        r.Field("heightThreshold",     heightThreshold);
    }
    /// @}
};

}
