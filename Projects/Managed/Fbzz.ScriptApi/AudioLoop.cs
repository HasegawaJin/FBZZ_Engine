/// @file    AudioLoop.cs
/// @brief   Script 専用の独立ループと、その設定値型。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;
namespace Fbzz;

/// @brief 所有 Script が管理する独立したループ音のハンドル。
/// @note 所属 Script 専用の独立ループ。無効化・破棄・リロードで失効する。保存はしない。
public sealed class AudioLoop
{
    internal long Handle;
    internal ScriptAudio? Owner;
    /// @brief ループ音のハンドルがまだ有効か。所有 Script の無効化・破棄・リロードで false になる。
    public bool IsValid => Owner is not null && Owner.LoopIsValid(this);
}

/// @brief ループ音を新規に作るときの設定。default のまま渡すと既定値 (Loop / SE / 1 / 2 / 22) が使われる。
public readonly struct AudioLoopSettings
{
    /// @brief ループ音の設定を作る。
    /// @param label 識別用の表示名。
    /// @param bus 出力先ミキサーバスの名前。
    /// @param spatialBlend 2D と 3D の混ぜ具合。0 で 2D、1 で完全な 3D。
    /// @param minDistance 距離減衰が始まる距離 [m]。
    /// @param maxDistance 距離減衰を評価する最遠距離 [m]。
    public AudioLoopSettings(string label = "Loop", string bus = "SE", float spatialBlend = 1f, float minDistance = 2f, float maxDistance = 22f)
    { Label = label; Bus = bus; SpatialBlend = spatialBlend; MinDistance = minDistance; MaxDistance = maxDistance; m_initialized = true; }
    readonly bool m_initialized;
    /// @brief 識別用の表示名。
    public string Label { get; }
    /// @brief 出力先ミキサーバスの名前。
    public string Bus { get; }
    /// @brief 2D と 3D の混ぜ具合。0 で 2D、1 で完全な 3D。
    public float SpatialBlend { get; }
    /// @brief 距離減衰が始まる距離 [m]。
    public float MinDistance { get; }
    /// @brief 距離減衰を評価する最遠距離 [m]。
    public float MaxDistance { get; }
    internal AudioLoopSettings Effective => m_initialized ? this : new("Loop", "SE", 1f, 2f, 22f);
}
