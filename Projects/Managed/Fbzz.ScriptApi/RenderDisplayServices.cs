/// @file    RenderDisplayServices.cs
/// @brief   Play の runtime 描画設定と host 表示要求を扱う型付きサービス。
/// @author  Hasegawa Jin
/// @date    2026-10-06
using System;
namespace Fbzz;
/// @brief 描画品質のプリセット。LOW から ULTRA の順に高品質。
public enum RenderQuality { LOW = 0, MEDIUM = 1, HIGH = 2, ULTRA = 3 }
/// @brief 画面解像度 (幅 × 高さ [pixel])。
public readonly record struct DisplayResolution(int Width, int Height);
/// @brief Play 中の描画設定の読み書き。設定は Play 専用の複製にだけ作用し、Editor の設定を変えない。
public sealed class ScriptRender
{
    const int CUSTOM_POST_PROCESS_PARAMETER_COUNT = 8;

    readonly ScriptBinding m_owner;
    internal ScriptRender(ScriptBinding owner) { m_owner = owner; }
    /// @brief selector 列挙から Render の selector を呼ぶ。サービス番号・素の番号・読み取りかは契約 (ManagedServiceSelectors.inl) から決まる。
    NativeServiceResult Call(RenderSelector selector, ReadOnlySpan<float> values = default, long integer = 0,
        ReadOnlySpan<string> text = default)
        => RuntimeServiceCall.Invoke(m_owner, selector, integer, values, text);
    /// @brief 有限な 1 つの数値を書き込む selector を呼ぶ。
    void Set(RenderSelector selector, float value)
    {
        if (!float.IsFinite(value))
            throw new ArgumentOutOfRangeException(nameof(value));
        Call(selector, [value]);
    }
    /// @note 利用不可 context の getter は既定値を偽造しない。全設定は Play の専用 copy にだけ作用する。
    [ApiContract(Read = "query", RunModes = new[] { "Edit", "Play" }, Summary = "Reports whether a real Play render-settings copy is registered; unavailable getters do not fabricate defaults.")]
    public bool IsAvailable => Call(RenderSelector.GET_IS_AVAILABLE).Flag;
    /// @brief 最終的な明るさの倍率。ネイティブ側で 0.1 〜 4 に丸められる。
    [ApiContract(Read = "query", Write = "live", Units = "multiplier", RunModes = new[] { "Play" }, Summary = "Reads or changes final brightness multiplier, clamped to0.1..4 by native settings.")]
    public float Brightness { get => Call(RenderSelector.GET_BRIGHTNESS).Scalar; set => Set(RenderSelector.SET_BRIGHTNESS, value); }
    /// @brief ブルームの強さの倍率 (0 〜 2)。ブルームの有効・無効とは独立。
    [ApiContract(Read = "query", Write = "live", Units = "multiplier", RunModes = new[] { "Play" }, Summary = "Changes the0..2 bloom preference multiplier independently of enabling the bloom pass.")]
    public float BloomScale { get => Call(RenderSelector.GET_BLOOM_SCALE).Scalar; set => Set(RenderSelector.SET_BLOOM_SCALE, value); }
    /// @brief ゲームの内部描画解像度の倍率 (0.5 〜 2)。出力と UI はビューポートの大きさのまま。
    [ApiContract(Read = "query", Write = "live", Units = "ratio", RunModes = new[] { "Play" }, Summary = "Changes internal game render scale0.5..2; output and UI remain at the viewport size.")]
    public float RenderScale { get => Call(RenderSelector.GET_RENDER_SCALE).Scalar; set => Set(RenderSelector.SET_RENDER_SCALE, value); }
    /// @brief 実際のゲームビューポートと RenderScale から決まる内部描画の幅 [pixel]。Editor ウィンドウの幅ではない。
    [ApiContract(Read = "query", Units = "pixels", RunModes = new[] { "Play" }, Summary = "Resolves internal width from the actual game viewport and runtime scale, not the Editor window.")]
    public int RenderWidth => Call(RenderSelector.GET_RENDER_WIDTH).Int32;
    /// @brief 内部描画の高さ [pixel]。
    [ApiContract(Read = "query", Units = "pixels", RunModes = new[] { "Play" })]
    public int RenderHeight => Call(RenderSelector.GET_RENDER_HEIGHT).Int32;
    /// @brief 描画品質のプリセット。範囲外の値は ArgumentOutOfRangeException。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public RenderQuality Quality {
        get => (RenderQuality)Call(RenderSelector.GET_QUALITY).Int32;
        set
        {
            if ((uint)value > 3)
                throw new ArgumentOutOfRangeException(nameof(value));
            Set(RenderSelector.SET_QUALITY, (int)value);
        }
    }
    /// @brief 影を描くか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool ShadowsEnabled { get => Call(RenderSelector.GET_SHADOWS_ENABLED).Flag; set => Set(RenderSelector.SET_SHADOWS_ENABLED, value ? 1 : 0); }
    /// @brief シャドウアトラスの解像度 [pixel]。整数のまま渡され、ネイティブ側で 512 〜 8192 に丸められる (2 の冪への丸めはしない)。0 以下は ArgumentOutOfRangeException。
    [ApiContract(Read = "query", Write = "live", Units = "pixels", RunModes = new[] { "Play" }, Summary = "Changes atlas resolution using an exact integer; native clamps512..8192 without power-of-two rounding.")]
    public int ShadowResolution
    {
        get => Call(RenderSelector.GET_SHADOW_RESOLUTION).Int32;
        set
        {
            if (value <= 0)
                throw new ArgumentOutOfRangeException(nameof(value));
            Call(RenderSelector.SET_SHADOW_RESOLUTION, integer: value);
        }
    }
    /// @brief シャドウのカスケード数。どんな整数も 1 〜 4 に丸められる。
    [ApiContract(Read = "query", Write = "live", Units = "count", RunModes = new[] { "Play" }, Summary = "Changes cascade count using an exact integer; every int clamps to1..4 without float transport.")]
    public int ShadowCascades { get => Call(RenderSelector.GET_SHADOW_CASCADES).Int32; set => Call(RenderSelector.SET_SHADOW_CASCADES, integer: value); }
    /// @brief スクリーンスペース反射を有効にするか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool SSR { get => Call(RenderSelector.GET_SSR).Flag; set => Set(RenderSelector.SET_SSR, value ? 1 : 0); }
    /// @brief GTAO (地平線ベースの環境遮蔽) を有効にするか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool GTAO { get => Call(RenderSelector.GET_GTAO).Flag; set => Set(RenderSelector.SET_GTAO, value ? 1 : 0); }
    /// @brief SSAO (スクリーンスペース環境遮蔽) を有効にするか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool SSAO { get => Call(RenderSelector.GET_SSAO).Flag; set => Set(RenderSelector.SET_SSAO, value ? 1 : 0); }
    /// @brief TAA (時間方向のアンチエイリアス) を有効にするか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool TAA { get => Call(RenderSelector.GET_TAA).Flag; set => Set(RenderSelector.SET_TAA, value ? 1 : 0); }
    /// @brief FXAA (ポストプロセスのアンチエイリアス) を有効にするか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool FXAA { get => Call(RenderSelector.GET_FXAA).Flag; set => Set(RenderSelector.SET_FXAA, value ? 1 : 0); }
    /// @brief ブルームを有効にするか。強さは BloomScale で別に決まる。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool Bloom { get => Call(RenderSelector.GET_BLOOM).Flag; set => Set(RenderSelector.SET_BLOOM, value ? 1 : 0); }
    /// @brief モーションブラーを有効にするか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool MotionBlur { get => Call(RenderSelector.GET_MOTION_BLUR).Flag; set => Set(RenderSelector.SET_MOTION_BLUR, value ? 1 : 0); }
    /// @brief ボリュームライト (光の筋) を有効にするか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool VolumetricLight { get => Call(RenderSelector.GET_VOLUMETRIC_LIGHT).Flag; set => Set(RenderSelector.SET_VOLUMETRIC_LIGHT, value ? 1 : 0); }
    /// @brief コンタクトシャドウ (接触部の細かい影) を有効にするか。
    [ApiContract(Read = "query", Write = "live", RunModes = new[] { "Play" })]
    public bool ContactShadow { get => Call(RenderSelector.GET_CONTACT_SHADOW).Flag; set => Set(RenderSelector.SET_CONTACT_SHADOW, value ? 1 : 0); }

    /// @brief Play シーンの同名カスタムポストプロセスに、指定したスロットの値を上書きする。
    /// @param[in] effectName プロファイルなどに設定した効果名。大文字・小文字を区別する。
    /// @param[in] parameterIndex 0〜3 は HLSL の customParameters、4〜7 は customParameters2 の各成分。
    /// @param[in] value シェーダーへ渡す有限値。単位と範囲はシェーダーの契約に従う。
    /// @note ビューで同名効果が有効になったときに適用する。解除またはシーン破棄まで保持する。
    [ApiContract(Call = "live", RunModes = new[] { "Play" },
        Failure = "invalid_name_or_index_or_nonfinite_value_throws; invalid_scope_throws",
        Summary = "Overrides one shader slot (0..7) on every resolved, case-sensitive matching effect in the Play scene until cleared or the scene ends.")]
    public void SetCustomPostProcessParameter(string effectName, int parameterIndex, float value)
    {
        ValidateCustomPostProcessParameter(effectName, parameterIndex);
        if (!float.IsFinite(value))
            throw new ArgumentOutOfRangeException(nameof(value));

        Call(RenderSelector.SET_CUSTOM_POST_PROCESS_PARAMETER, [value], parameterIndex, [effectName]);
    }

    /// @brief Play シーンの指定スロットの上書きを解除し、描画時に合成された値へ戻す。
    /// @param[in] effectName 上書き解除の対象となる効果名。大文字・小文字を区別する。
    /// @param[in] parameterIndex 解除するスロット番号 (0〜7)。
    [ApiContract(Call = "live", RunModes = new[] { "Play" },
        Failure = "invalid_name_or_index_throws; invalid_scope_throws",
        Summary = "Clears one runtime shader slot override and restores the resolved value. Clearing an unset override has no effect.")]
    public void ClearCustomPostProcessParameter(string effectName, int parameterIndex)
    {
        ValidateCustomPostProcessParameter(effectName, parameterIndex);
        Call(RenderSelector.CLEAR_CUSTOM_POST_PROCESS_PARAMETER, integer: parameterIndex, text: [effectName]);
    }

    static void ValidateCustomPostProcessParameter(string effectName, int parameterIndex)
    {
        ArgumentException.ThrowIfNullOrEmpty(effectName);
        if ((uint)parameterIndex >= CUSTOM_POST_PROCESS_PARAMETER_COUNT)
            throw new ArgumentOutOfRangeException(nameof(parameterIndex));
    }
}
/// @brief ゲームを表示しているウィンドウとモニターの情報の読み取りと、解像度・フルスクリーン・垂直同期の変更要求。変更はスタンドアロンのウィンドウだけに効き、Editor では受け付けない。
public sealed class ScriptDisplay
{
    readonly ScriptBinding m_owner;
    internal ScriptDisplay(ScriptBinding owner) { m_owner = owner; }
    NativeServiceResult Call(DisplaySelector selector, long integer = 0)
        => RuntimeServiceCall.Invoke(m_owner, selector, integer);
    /// @brief 実行中のスタンドアロンのウィンドウが、表示の変更を受け付けるか。Editor では false。
    [ApiContract(Read = "query", ReadRunModes = new[] { "Edit", "Play" }, Summary = "Reports whether a live standalone window host accepts game display changes; false in the Editor.")]
    public bool CanChangeWindow => Call(DisplaySelector.GET_CAN_CHANGE_WINDOW).Flag;
    /// @brief ウィンドウのクライアント領域の実際の幅 [pixel]。ウィンドウ作成前は 0。
    [ApiContract(Read = "query", Units = "pixels", ReadRunModes = new[] { "Edit", "Play" }, Summary = "Reads actual host window client width; zero before window creation.")]
    public int ClientWidth => Call(DisplaySelector.GET_CLIENT_WIDTH).Int32;
    /// @brief ウィンドウのクライアント領域の実際の高さ [pixel]。
    [ApiContract(Read = "query", Units = "pixels", ReadRunModes = new[] { "Edit", "Play" })]
    public int ClientHeight => Call(DisplaySelector.GET_CLIENT_HEIGHT).Int32;
    /// @brief モニターの解像度 [pixel]。
    [ApiContract(Read = "query", Units = "pixels", ReadRunModes = new[] { "Edit", "Play" })]
    public DisplayResolution MonitorSize {
        get { NativeServiceResult result = Call(DisplaySelector.GET_MONITOR_SIZE); return new(result.Int32, checked(int.Parse(result.Text[0], System.Globalization.CultureInfo.InvariantCulture))); }
    }
    /// @brief ウィンドウの実際の状態がフルスクリーンか。要求を覚えているだけの値ではない。
    [ApiContract(Read = "query", ReadRunModes = new[] { "Edit", "Play" }, Summary = "Reads the actual host window mode rather than a synthetic remembered request.")]
    public bool IsFullscreen => Call(DisplaySelector.GET_IS_FULLSCREEN).Flag;
    /// @brief 垂直同期が有効か。
    [ApiContract(Read = "query", ReadRunModes = new[] { "Edit", "Play" })]
    public bool VSync => Call(DisplaySelector.GET_VSYNC).Flag;
    /// @return Editor は false。true は所有 host の安全な frame 境界で適用する要求を受理したこと。
    [ApiContract(Call = "live", RunModes = new[] { "Play" }, Failure = "false_if_editor_or_host_unavailable; accepted_intent_dropped_if_scene_lifetime_ends; invalid_scope_throws", Summary = "Queues borderless fullscreen/windowed for the next safe host frame; Editor window changes are unavailable.")]
    public bool TrySetFullscreen(bool value) => Call(DisplaySelector.TRY_SET_FULLSCREEN, value ? 1 : 0).Flag;
    /// @brief ウィンドウの解像度を変更する。
    /// @param width 幅 [pixel]。0 以下は ArgumentOutOfRangeException。
    /// @param height 高さ [pixel]。0 以下は ArgumentOutOfRangeException。
    /// @return Editor や、ホストが使えないときは false。コールバック内ではサイズ変更しない。
    [ApiContract(Call = "live", ParameterUnits = new[] { "width=pixels", "height=pixels" }, RunModes = new[] { "Play" }, Failure = "false_if_editor_or_host_unavailable; no_resize_inside_callback; invalid_dimensions_throws")]
    public bool TrySetResolution(int width, int height) {
        if (width <= 0 || height <= 0) throw new ArgumentOutOfRangeException(nameof(width));
        return RuntimeServiceCall.Invoke(m_owner, DisplaySelector.TRY_SET_RESOLUTION, width,
            text: [height.ToString(System.Globalization.CultureInfo.InvariantCulture)]).Flag;
    }
    /// @brief スタンドアロンの表示で垂直同期を切り替える要求を出す。Editor の利用者の設定は変えない。
    /// @param value true で有効。
    /// @return Editor や、ホストが使えないときは false。
    [ApiContract(Call = "live", RunModes = new[] { "Play" }, Failure = "false_if_editor_or_host_unavailable", Summary = "Queues standalone presentation VSync; does not change the Editor user's presentation preference.")]
    public bool TrySetVSync(bool value) => Call(DisplaySelector.TRY_SET_VSYNC, value ? 1 : 0).Flag;
    /// @note NativeBridge の scoped snapshot/page decoder に委譲し、短い caller buffer は Required/Written=0・出力未変更。
    [ApiContract(Call = "read", RunModes = new[] { "Edit", "Play" }, Failure = "insufficient_capacity_required_written0_output_unchanged; malformed_snapshot_throws_output_unchanged", Summary = "Captures actual monitor modes once and copies the complete ordered result to caller storage; short output and unused tail remain unchanged.")]
    public CollectionReadResult GetResolutions(Span<DisplayResolution> buffer) {
        ScriptExecutionScope scope = ScriptApiRuntime.RequireScope(m_owner);
        return scope.Bridge.ReadDisplayResolutions(scope, m_owner.GameObject.ObjectId, buffer);
    }
}
