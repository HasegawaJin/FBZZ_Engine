/// @file    SlowReleaseComponent.cs
/// @brief   個体を作ると裏のスレッドが短い間だけ動き、このアセンブリの解放を遅らせる。
/// @author  Hasegawa Jin
/// @date    2026-12-25
using System;
using System.Threading;
using Fbzz;
namespace ManagedFixtures;
public sealed class SlowReleaseComponent : Script
{
    const int HOLD_MILLISECONDS = 500;

    public SlowReleaseComponent() => new Thread(Hold) { IsBackground = true }.Start();

    /// @note このメソッドを実行しているスレッドがある間、アセンブリは片付かない。
    static void Hold()
    {
        Thread.Sleep(HOLD_MILLISECONDS);
        GC.KeepAlive(typeof(SlowReleaseComponent));
    }
}
