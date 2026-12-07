/// @file    PlacementPoseCapture.cs
/// @brief   配置姿勢を同期的に捕捉する内部ヘルパーと値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

internal readonly record struct CapturedPlacementPose(Vector3 Position, Quaternion Rotation);

/// @note No user callback or mutation is invoked between the synchronous pose reads and creation.
/// @see Docs/design/script-transform-contract.md Accumulated signed scale and synchronized world pose.
internal static class PlacementPoseCapture
{
    const int MAX_ANCESTORS = 4096;
    internal static CapturedPlacementPose Capture(ScriptExecutionScope scope, GameObject anchor,
        Vector3 localOffset, Quaternion rotationOffset)
    {
        ArgumentNullException.ThrowIfNull(anchor);
        if (!localOffset.IsFinite || !rotationOffset.IsFinite
            || !float.IsFinite(rotationOffset.LengthSquared) || MathF.Abs(rotationOffset.LengthSquared - 1f) > 0.002f)
            throw new ArgumentOutOfRangeException(nameof(localOffset), "Offsets must be finite and rotationOffset must be a unit quaternion.");
        RequireObject(scope, anchor);
        Vector3 position = scope.Bridge.ReadPosition(scope, anchor.ObjectId, true);
        Quaternion rotation = scope.Bridge.ReadRotation(scope, anchor.ObjectId, true);
        if (!position.IsFinite || !rotation.IsFinite || !float.IsFinite(rotation.Length) || rotation.Length < Mathf.EPSILON)
            throw new InvalidOperationException("The anchor has an invalid world pose.");
        rotation = rotation.Normalized();
        if (localOffset.X != 0f || localOffset.Y != 0f || localOffset.Z != 0f)
        {
            List<Vector3> localScales = new();
            HashSet<ulong> visited = new();
            for (GameObject? current = anchor; current is not null; current = scope.Bridge.ReadParent(scope, current.ObjectId))
            {
                if (localScales.Count >= MAX_ANCESTORS || !visited.Add(current.ObjectId))
                    throw new InvalidOperationException("The anchor hierarchy is cyclic or too deep.");
                RequireObject(scope, current);
                Vector3 scale = scope.Bridge.ReadLocalScale(scope, current.ObjectId);
                if (!scale.IsFinite) throw new InvalidOperationException("The anchor hierarchy has invalid scale.");
                localScales.Add(scale);
            }
            Vector3 worldScale = Vector3.ONE;
            for (int index = localScales.Count - 1; index >= 0; --index)
            {
                Vector3 local = localScales[index];
                worldScale = new(worldScale.X * local.X, worldScale.Y * local.Y, worldScale.Z * local.Z);
            }
            position += rotation * new Vector3(localOffset.X * worldScale.X, localOffset.Y * worldScale.Y, localOffset.Z * worldScale.Z);
        }
        Quaternion finalRotation = (rotation * rotationOffset).Normalized();
        if (!position.IsFinite || !finalRotation.IsFinite)
            throw new InvalidOperationException("The captured placement pose is not finite.");
        return new(position, finalRotation);
    }
    static void RequireObject(ScriptExecutionScope scope, GameObject value)
    {
        if (value.SceneLifetime != scope.SceneLifetime || value.ObjectId == 0 || !scope.Bridge.IsAlive(scope, value.ObjectId))
            throw new InvalidOperationException("The anchor is unresolved, expired, or belongs to another scene.");
    }
}
