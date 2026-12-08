/// @file    ScriptInput.cs
/// @brief   Script 用の入力サービス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Globalization;
using System.Text;

namespace Fbzz;

/// @brief 入力サービス。Script.Input から取得する。
public sealed class ScriptInput
{
    internal ScriptInput(ScriptBinding owner) { m_owner = owner; }
    readonly ScriptBinding m_owner;
    /// @brief キーが押されている間 true。
    /// @param key 対象のキー。
    public bool GetKey(KeyCode key) => Read(key, ScriptInputValue.HELD);
    /// @brief キーが押された瞬間に true。
    /// @param key 対象のキー。
    public bool GetKeyDown(KeyCode key) => Read(key, ScriptInputValue.DOWN);
    /// @brief キーが離された瞬間に true。
    /// @param key 対象のキー。
    public bool GetKeyUp(KeyCode key) => Read(key, ScriptInputValue.UP);
    /// @brief パッドの低域・高域モーターを指定時間動かす。同じパッドへの次の要求で強さと残り時間を更新する。
    /// @param[in] lowFrequency 低域モーターの強さ（0～1）。
    /// @param[in] highFrequency 高域モーターの強さ（0～1）。
    /// @param[in] durationSeconds 実時間の秒数。0 は停止。
    /// @param[in] pad 接続スロット（0～3）。-1 は最初に接続されているパッド。
    /// @note 未接続またはゲームが入力フォーカスを持たないときは振動を開始しない。
    [ApiContract(Summary = "Replace a gamepad's timed low/high motor pulse. Zero duration stops it.", Call = "live",
        Purity = ApiPurity.ENGINE, RunModes = new[] { "Play" }, ParameterUnits = new[] { "lowFrequency=normalized_0_to_1", "highFrequency=normalized_0_to_1", "durationSeconds=s" },
        ParameterHelp = new[] { "pad=XInput slot 0..3, or -1 for first connected." }, Failure = "invalid_range_or_scope_throws; disconnected_or_unfocused_start_is_ignored")]
    public void SetVibration(float lowFrequency, float highFrequency, float durationSeconds, int pad = -1)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        if (ScriptLifecycleContract.GetExecutionPolicy(scope.Callback) != "live")
        {
            throw new InvalidOperationException("Gamepad vibration requires a live gameplay callback.");
        }
        if (!float.IsFinite(lowFrequency) || lowFrequency is < 0 or > 1)
        {
            throw new ArgumentOutOfRangeException(nameof(lowFrequency));
        }
        if (!float.IsFinite(highFrequency) || highFrequency is < 0 or > 1)
        {
            throw new ArgumentOutOfRangeException(nameof(highFrequency));
        }
        if (!float.IsFinite(durationSeconds) || durationSeconds < 0)
        {
            throw new ArgumentOutOfRangeException(nameof(durationSeconds));
        }
        if (pad is < -1 or > 3)
        {
            throw new ArgumentOutOfRangeException(nameof(pad));
        }

        scope.Bridge.SetVibration(scope, lowFrequency, highFrequency, durationSeconds, pad);
    }

    /// @brief 指定パッドの両モーターを直ちに止める。フォーカス喪失後の停止も受け付ける。
    /// @param[in] pad 接続スロット（0～3）。-1 は最初に接続されているパッド。
    [ApiContract(Summary = "Stop both gamepad motors immediately.", Call = "live", Purity = ApiPurity.ENGINE,
        RunModes = new[] { "Play" }, ParameterHelp = new[] { "pad=XInput slot 0..3, or -1 for first connected." }, Failure = "invalid_pad_or_scope_throws")]
    public void StopVibration(int pad = -1) => SetVibration(0f, 0f, 0f, pad);
    /// @return 現在の設定に登録されたボタンの非所有ハンドル。未登録名は名前付き例外。
    /// @note callback 内で取得・使用する。cache する場合は Connect で取得し、使用時に最新の設定を再検証する。
    [ApiContract(Summary = "Resolve a button name in the current input settings.", Call = "input", Purity = ApiPurity.ENGINE,
        Failure = "unknown_button_name_throws_with_discovery_hint; invalid_scope_throws", Lifetime = "non_owning_action_name; current_callback_revalidates_mapping",
        ParameterHelp = new[] { "name=Case-sensitive button name in the current InputActionMap." })]
    public ButtonAction Button(string name)
    {
        if (!HasButton(name)) throw InputActionAccess.Unknown(name, false);
        return new ButtonAction(name);
    }
    /// @return 現在の設定に登録された軸の非所有ハンドル。未登録名は名前付き例外。
    /// @note callback 内で取得・使用する。cache する場合は Connect で取得し、使用時に最新の設定を再検証する。
    [ApiContract(Summary = "Resolve an axis name in the current input settings.", Call = "input", Purity = ApiPurity.ENGINE,
        Failure = "unknown_axis_name_throws_with_discovery_hint; invalid_scope_throws", Lifetime = "non_owning_action_name; current_callback_revalidates_mapping",
        ParameterHelp = new[] { "name=Case-sensitive axis name in the current InputActionMap." })]
    public AxisAction Axis(string name)
    {
        if (!HasAxis(name)) throw InputActionAccess.Unknown(name, true);
        return new AxisAction(name);
    }
    /// @note 押下状態に依存せず、現在の InputActionMap に同名ボタンがあれば true。未登録名は false。
    [ApiContract(Summary = "Check whether the current input settings define a button.", Call = "input", Purity = ApiPurity.ENGINE,
        Failure = "unknown_button_name_returns_false; empty_name_or_invalid_scope_throws")]
    public bool HasButton(string name) => HasAction(name, ScriptInputQuery.BUTTON_EXISTS);
    /// @note 入力値に依存せず、現在の InputActionMap に同名軸があれば true。未登録名は false。
    [ApiContract(Summary = "Check whether the current input settings define an axis.", Call = "input", Purity = ApiPurity.ENGINE,
        Failure = "unknown_axis_name_returns_false; empty_name_or_invalid_scope_throws")]
    public bool HasAxis(string name) => HasAction(name, ScriptInputQuery.AXIS_EXISTS);
    /// @return 実行中の設定に登録されたボタン名の snapshot。登録順で返し、後の設定変更には追従しない。
    [ApiContract(Summary = "Read the current button names in registration order.", Call = "input", Purity = ApiPurity.ENGINE,
        Failure = "invalid_scope_or_malformed_snapshot_throws", Lifetime = "managed_snapshot_of_current_mapping")]
    public string[] GetButtonNames() => ReadNames(ScriptInputQuery.BUTTON_NAMES);
    /// @return 実行中の設定に登録された軸名の snapshot。登録順で返し、後の設定変更には追従しない。
    [ApiContract(Summary = "Read the current axis names in registration order.", Call = "input", Purity = ApiPurity.ENGINE,
        Failure = "invalid_scope_or_malformed_snapshot_throws", Lifetime = "managed_snapshot_of_current_mapping")]
    public string[] GetAxisNames() => ReadNames(ScriptInputQuery.AXIS_NAMES);
    /// @return 登録順の全件を返す。不足時は Required と Written=0、output は未変更。未使用の末尾は保持する。
    [ApiContract(Summary = "Copy all button names in registration order into caller storage using bounded transport packets.", Call = "input", Purity = ApiPurity.ENGINE,
        Failure = "insufficient_capacity_returns_required_and_written_zero_without_output_changes", Lifetime = "managed_snapshot_of_current_mapping")]
    public CollectionReadResult GetButtonNames(Span<string?> output) => ReadNames(ScriptInputQuery.BUTTON_NAMES, output);
    /// @return 登録順の全件を返す。不足時は Required と Written=0、output は未変更。未使用の末尾は保持する。
    [ApiContract(Summary = "Copy all axis names in registration order into caller storage using bounded transport packets.", Call = "input", Purity = ApiPurity.ENGINE,
        Failure = "insufficient_capacity_returns_required_and_written_zero_without_output_changes", Lifetime = "managed_snapshot_of_current_mapping")]
    public CollectionReadResult GetAxisNames(Span<string?> output) => ReadNames(ScriptInputQuery.AXIS_NAMES, output);
    bool HasAction(string name, ScriptInputQuery query)
    {
        ArgumentException.ThrowIfNullOrEmpty(name);
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.HasInputAction(scope, name, (uint)query);
    }
    string[] ReadNames(ScriptInputQuery query)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.ReadInputNames(scope, (uint)query);
    }
    CollectionReadResult ReadNames(ScriptInputQuery query, Span<string?> output)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.ReadInputNames(scope, (uint)query, output);
    }
    bool Read(KeyCode key, ScriptInputValue state)
    {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.ReadKey(scope, key, (uint)state);
    }
}
