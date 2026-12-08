/// @file    FootIK.cs
/// @brief   足接地と腰補正を調整し、実際の補正量を照会する公開 SDK。
/// @author  Hasegawa Jin
/// @date    2026-11-03
namespace Fbzz;

/// @brief 距離は world m、時間は s。new() は腰を人工的に下げない標準設定。
public struct FootIKSettings
{
    /// @brief 腰の高さを接地に合わせて補正するか。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool AdjustHip;
    /// @brief Animator の IK 重みを IK の強さに掛けるか。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool UseAnimatorIKWeight;
    /// @brief 接地レイの始点を足から上へ置く距離 (脚の長さに対する倍率)。0 から 2。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="leg_length_ratio")]
    public float RayUpRatio;
    /// @brief 接地レイを下へ伸ばす距離 (脚の長さに対する倍率)。0 から 4。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="leg_length_ratio")]
    public float RayDownRatio;
    /// @brief 接地位置に加えて足を地表から離す距離。足首の回転中心の高さに当たり、リグごとに調整する [m]。0 から 0.5。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m", Summary="Ankle pivot height above the surface; calibrate for each rig. Range 0..0.5.")]
    public float SurfaceOffset;
    /// @brief この距離 [m] に満たない足の高さ補正を抑える。0 から 0.25。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m")]
    public float DeadZone;
    /// @brief 足の高さの補正量の上限 [m]。0 から 1。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m")]
    public float MaxCorrection;
    /// @brief FK の足裏と地面の距離、および左右の FK の足裏高の差が、この値 [m] に達すると接地の重みが 0 になる。0 から 1。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m")]
    public float PlantDistance;
    /// @brief 補正への追従の時定数 (指数) [s]。0 なら即時に追従する。0 から 1。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="s", Summary="Exponential response time constant; zero applies immediately. Range 0..1.")]
    public float SmoothTime;
    /// @brief 足の接地に応じた腰の上下補正を適用する割合。0 から 1。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="0_to_1")]
    public float HipWeight;
    /// @brief 足の接地に合わせて腰を下げられる最大距離 [m]。0 なら下げない。0 から 1。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m", Summary="Maximum downward hip correction, 0..1. Zero prevents lowering.")]
    public float MaxHipLowering;
    /// @brief 足の接地に合わせて腰を上げられる最大距離 [m]。0 なら上げない。0 から 1。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m", Summary="Maximum upward hip correction, 0..1. Zero prevents raising.")]
    public float MaxHipRaising;
    /// @brief 膝の曲げに明示的に確保する余裕 [m]。0 なら FK の膝の曲がりを保つ。0 から 0.25。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m", Summary="Explicit extra knee-bend reserve, 0..0.25. Zero preserves FK knee bend.")]
    public float BendReserve;
    /// @brief 同じキャラクターのラグドールの足の形状と足裏の向きを使うか。使えない場合は SurfaceOffset にフォールバックする。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Summary="Uses the same actor's ragdoll shape and sole orientation; otherwise falls back to SurfaceOffset.")]
    public bool UseRagdollFootShape;
    /// @brief 標準設定を作る。AdjustHip・UseAnimatorIKWeight・UseRagdollFootShape は true、腰は 0.10 m まで下げられ、上げ補正と膝の余裕は 0。
    public FootIKSettings()
    {
        AdjustHip = UseAnimatorIKWeight = UseRagdollFootShape = true;
        RayUpRatio = 0.5f; RayDownRatio = 1.2f; SurfaceOffset = 0.05f;
        DeadZone = 0.025f; MaxCorrection = 0.12f; PlantDistance = 0.06f; SmoothTime = 0.10f;
        HipWeight = 1; MaxHipLowering = 0.10f; MaxHipRaising = BendReserve = 0;
    }
}

/// @brief 前回の IK 更新結果。HipOffset は実際に腰へ適用した world Y 変位。
public struct FootIKState
{
    /// @brief 結果が有効か。チェーンが無い・FootPlace ではないときは false。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool Valid;
    /// @brief 左足が接地していると判定したか。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool LeftGrounded;
    /// @brief 右足が接地していると判定したか。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool RightGrounded;
    /// @brief 腰の補正が上限 (MaxHipLowering / MaxHipRaising) で制限されたか。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool HipLimited;
    /// @brief ラグドールの足の形状を使って判定したか。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED)]
    public bool UsesPhysicsShape;
    /// @brief 左足に加えた補正量 [m]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m")]
    public float LeftCorrection;
    /// @brief 右足に加えた補正量 [m]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m")]
    public float RightCorrection;
    /// @brief 腰の補正の目標値 [m]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m")]
    public float HipTarget;
    /// @brief 実際に腰へ適用した上下方向の変位 [m]。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="m")]
    public float HipOffset;
    /// @brief 左足を接地に固定する度合い (0 から 1)。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="0_to_1")]
    public float LeftPlantWeight;
    /// @brief 右足を接地に固定する度合い (0 から 1)。
    [ApiContract(Read="any", Write="any", Purity=ApiPurity.MANAGED, Units="0_to_1")]
    public float RightPlantWeight;
}

public sealed partial class IKSolver
{
    /// @brief 指定した FootPlace チェーンの足の調整値を取得する。
    /// @param targetName チェーンを識別するラベル。
    /// @param settings 調整値。失敗時は既定の値。
    /// @return 取得できれば true。チェーンが無い、または FootPlace ではないときは false。
    [ApiContract(RunModes=new[]{"Edit","Play"}, Call="query", Failure="missing_or_nonfoot_chain_returns_false")]
    public bool TryGetFootSettings(string targetName, out FootIKSettings settings)
    {
        var r = Invoke(IKSolverSelector.GET_FOOT_SETTINGS, text: [targetName]);
        settings = new() { AdjustHip=(r.Integer&2)!=0, UseAnimatorIKWeight=(r.Integer&4)!=0, UseRagdollFootShape=(r.Integer&8)!=0,
            RayUpRatio=r.Value(0), RayDownRatio=r.Value(1), SurfaceOffset=r.Value(2), DeadZone=r.Value(3),
            MaxCorrection=r.Value(4), PlantDistance=r.Value(5), SmoothTime=r.Value(6), HipWeight=r.Value(7),
            MaxHipLowering=r.Value(8), MaxHipRaising=r.Value(9), BendReserve=r.Value(10) };
        return (r.Integer&1)!=0;
    }
    /// @brief 指定した FootPlace チェーンの足の調整値をまとめて書き換える。追従の平滑化の状態はリセットしない。Play 中だけ呼べる。
    /// @param targetName チェーンを識別するラベル。
    /// @param settings 調整値。範囲は各フィールドの説明を参照。範囲外や非有限値は何も変えずに例外になる。
    /// @return 書き換えられれば true。チェーンが無い、または FootPlace ではないときは false。
    [ApiContract(RunModes=new[]{"Play"}, Call="live", Coordinate="world", Units="m;s;ratio",
        Summary="Atomically adjusts a named FootPlace chain without resetting smoothing. Distances 0..1 m except SurfaceOffset 0..0.5, DeadZone/BendReserve 0..0.25; ratios up 0..2/down 0..4; SmoothTime/HipWeight 0..1.",
        Failure="invalid_or_nonfinite_input_throws_without_changes; missing_or_nonfoot_chain_returns_false")]
    public bool SetFootSettings(string targetName, FootIKSettings settings) => Invoke(IKSolverSelector.SET_FOOT_SETTINGS,
        (settings.AdjustHip?1:0)|(settings.UseAnimatorIKWeight?2:0)|(settings.UseRagdollFootShape?4:0),
        [settings.RayUpRatio,settings.RayDownRatio,settings.SurfaceOffset,settings.DeadZone,settings.MaxCorrection,
         settings.PlantDistance,settings.SmoothTime,settings.HipWeight,settings.MaxHipLowering,settings.MaxHipRaising,settings.BendReserve],
        [targetName]).Flag;
    /// @brief 指定した FootPlace チェーンの直前の評価結果を返す。無効にしたソルバーは、次の IK 更新の後に 0 を返す。
    /// @param targetName チェーンを識別するラベル。
    /// @return 評価結果。チェーンが無い、または FootPlace ではないときは Valid が false。
    [ApiContract(RunModes=new[]{"Edit","Play"}, Call="query", Coordinate="world", Units="m",
        Summary="Reads the last evaluated corrections, support and hip limit state; disabled solvers report zero after the next IK update.",
        Failure="missing_or_nonfoot_chain_returns_Valid_false")]
    public FootIKState GetFootState(string targetName)
    {
        var r = Invoke(IKSolverSelector.GET_FOOT_STATE, text:[targetName]);
        return new() { Valid=(r.Integer&1)!=0, LeftGrounded=(r.Integer&2)!=0, RightGrounded=(r.Integer&4)!=0,
            HipLimited=(r.Integer&8)!=0, UsesPhysicsShape=(r.Integer&16)!=0, LeftCorrection=r.Value(0), RightCorrection=r.Value(1),
            HipTarget=r.Value(2), HipOffset=r.Value(3), LeftPlantWeight=r.Value(4), RightPlantWeight=r.Value(5) };
    }
}
