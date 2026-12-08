/// @file    ScriptTime.cs
/// @brief   Script 用の時間サービス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @brief 時間サービス。Script.Time から取得する。
public sealed class ScriptTime
{
    internal ScriptTime(ScriptBinding owner) { m_owner = owner; }
    readonly ScriptBinding m_owner;
    /// @note Update / LateUpdate はフレーム差、FixedUpdate と物理通知は固定時間差。それ以外の callback は拒否する。
    [ApiContract(Units = "s", Coordinate = "not_applicable", Failure = "exception_outside_update_or_physics_notification; frame_delta_for_Update_LateUpdate; fixed_delta_for_FixedUpdate_and_collision_trigger", Read = "time")]
    public float DeltaSeconds
   {
        get
        {
            ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
            if (scope.Callback is not (ScriptCallback.UPDATE or ScriptCallback.FIXED_UPDATE or ScriptCallback.LATE_UPDATE
                or ScriptCallback.ON_COLLISION_ENTER or ScriptCallback.ON_COLLISION_STAY or ScriptCallback.ON_COLLISION_EXIT
                or ScriptCallback.ON_TRIGGER_ENTER or ScriptCallback.ON_TRIGGER_STAY or ScriptCallback.ON_TRIGGER_EXIT))
                throw new InvalidOperationException("DeltaSeconds requires an update or physics callback.");
            return scope.Bridge.DeltaSeconds(scope);
        }
    }
}
