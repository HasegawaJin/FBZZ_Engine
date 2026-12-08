/// @file    AiCrowdQueries.cs
/// @brief   Small caller-owned motion cue queries over the cached managed crowd snapshot.
/// @author  Hasegawa Jin
/// @date    2026-10-11
using System;

namespace Fbzz.AI;

/// @brief 観測者の近くで動いている個体 1 体分の情報。CopyNearestMoving が書き出す。
public struct AiCrowdMotionCue
{
    /// @brief スナップショット内での個体の添字。
    public int Index;
    /// @brief Position は個体のワールド座標の位置 [m]。
    /// Velocity は個体のワールド座標の速度 [m/s]。
    public Vector3 Position, Velocity;
    /// @brief 個体の行動モード。
    public AiCrowdMode Mode;
    /// @brief その個体で直近のステップに発生した出来事。
    public AiCrowdEvents Events;
    /// @brief 個体の恐怖の強さ。
    public float Fear;
    /// @brief 観測者から個体までの距離の 2 乗 [m^2]。
    public double DistanceSquared;
}

/// @brief AiCrowd のスナップショットに対する、割り当てのない読み取り専用の問い合わせ。
public static class AiCrowdQueries
{
    /// @brief 観測者に近い順に、動いている個体を最大 16 体まで書き出す。有効な個体の数と出力先の長さに比例する計算量なので、魚 1 匹ごとではなく合図を出す周期で呼ぶ。
    /// @param snapshot AiCrowd.Snapshot で得た個体のスナップショット。ACTIVE で位置と速度が有限な個体だけが対象。
    /// @param observer 観測者のワールド座標 [m]。有限であること。
    /// @param maximumDistance この距離 [m] 以内の個体だけを対象にする。0 以上で有限であること。
    /// @param output 出力先。1 から 16 の長さが必要で、使わなかった末尾は変更されない。
    /// @param minimumSpeed この速さ [m/s] 未満の個体は「動いていない」とみなして除く。0 以上で有限であること。
    /// @return 書き出した件数。距離の近い順で、同じ距離ならスロット順。引数が不正なら 0。
    /// @note O(snapshot length times output length), output is limited to 16 cues. Run at the cue cadence rather than once for every fish.
    /// @note Pure managed snapshot query; no allocation, Scene getter, native call, or retained borrowed span.
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Coordinate = "world", ParameterUnits = new[] { "maximumDistance=m", "minimumSpeed=m_per_s" })]
    public static int CopyNearestMoving(ReadOnlySpan<AiCrowdAgent> snapshot, Vector3 observer,
        float maximumDistance, Span<AiCrowdMotionCue> output, float minimumSpeed = 0.02f)
    {
        if (!observer.IsFinite || !float.IsFinite(maximumDistance) || maximumDistance < 0 ||
            !float.IsFinite(minimumSpeed) || minimumSpeed < 0 || output.Length > 16 || output.IsEmpty) return 0;
        double limit = (double)maximumDistance * maximumDistance, minimum = (double)minimumSpeed * minimumSpeed;
        int count = 0;
        for (int index = 0; index < snapshot.Length; ++index) {
            ref readonly AiCrowdAgent agent = ref snapshot[index];
            if ((agent.Flags & AiCrowdFlags.ACTIVE) == 0 || !agent.Position.IsFinite || !agent.Velocity.IsFinite) continue;
            double speed = (double)agent.Velocity.X * agent.Velocity.X + (double)agent.Velocity.Y * agent.Velocity.Y + (double)agent.Velocity.Z * agent.Velocity.Z;
            if (speed < minimum || speed == 0) continue;
            double dx = (double)agent.Position.X - observer.X, dy = (double)agent.Position.Y - observer.Y, dz = (double)agent.Position.Z - observer.Z;
            double distance = dx * dx + dy * dy + dz * dz;
            if (distance > limit) continue;
            int slot = count;
            while (slot > 0 && distance < output[slot - 1].DistanceSquared) --slot;
            if (slot >= output.Length) continue;
            int end = Math.Min(count, output.Length - 1);
            for (int moved = end; moved > slot; --moved) output[moved] = output[moved - 1];
            output[slot] = new() { Index = index, Position = agent.Position, Velocity = agent.Velocity, Mode = agent.Mode,
                Events = agent.Events, Fear = agent.Fear, DistanceSquared = distance };
            count = Math.Min(count + 1, output.Length);
        }
        return count;
    }
}
