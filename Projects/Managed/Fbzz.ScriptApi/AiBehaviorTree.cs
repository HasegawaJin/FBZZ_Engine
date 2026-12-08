/// @file    AiBehaviorTree.cs
/// @brief   Shareable script behavior definitions with typed, private agent state and bounded evaluation frequency.
/// @author  Hasegawa Jin
/// @date    2026-10-11
using System;
using System.Collections.Generic;
using System.Runtime.ExceptionServices;

namespace Fbzz.AI;

/// @brief ノードの評価結果。IDLE は未評価、RUNNING は実行中で次の Tick へ続く、SUCCESS は成功、FAILURE は失敗。Action のコールバックは IDLE を返してはならない。
public enum BtStatus { IDLE, RUNNING, SUCCESS, FAILURE }
/// @brief Action の終了コールバックへ渡す終了の理由。SUCCEEDED は成功で終わった、FAILED は失敗で終わった、ABORTED は上位の判断で中断された、RESET は Reset で破棄された、DISPOSED は Dispose で破棄された、FAULTED はコールバックの例外で中断された。
public enum BtExitReason { SUCCEEDED, FAILED, ABORTED, RESET, DISPOSED, FAULTED }

/// @brief Blackboard の値 1 つを指す型付きキー。キーは 1 つのスキーマにだけ属し、default のキーは無効。名前は作成時の識別と診断のためだけにある。
/// @tparam T 値の型。
/// @note Keys belong to exactly one schema. A default key is invalid; names are for authoring and diagnostics only.
public readonly struct BlackboardKey<T>
{
    internal readonly object? Owner;
    internal readonly int Index;
    internal BlackboardKey(object owner, int index) { Owner = owner; Index = index; }
}

/// @brief Blackboard が持つキーの並びの定義。Builder.Build の後は変えられない。参照型の既定値は共有されるので、個体ごとに変わるオブジェクトは各 Blackboard へ明示的に入れる。
/// @note The layout is immutable after Builder.Build. Reference defaults are shared references; put mutable agent objects in each Blackboard explicitly.
public sealed class BlackboardSchema
{
    readonly object m_owner;
    readonly IKeyDefinition[] m_keys;
    internal BlackboardSchema(object owner, IKeyDefinition[] keys) { m_owner = owner; m_keys = keys; }

    /// @brief スキーマが持つキーの数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int Count => m_keys.Length;

    /// @brief 既定値で初期化した、独立した Blackboard を作る。
    /// @return 呼び出し側が所有する新しい Blackboard。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Lifetime = "caller_owned_independent_state")]
    public Blackboard CreateBlackboard()
    {
        object[] slots = new object[m_keys.Length];
        for (int i = 0; i < slots.Length; ++i) slots[i] = m_keys[i].CreateSlot();
        return new(m_owner, slots);
    }

    /// @brief BlackboardSchema を組み立てる。Build を呼ぶとスキーマが確定する。
    public sealed class Builder
    {
        readonly object m_owner = new();
        readonly List<IKeyDefinition> m_keys = new();
        readonly HashSet<string> m_names = new(StringComparer.Ordinal);
        BlackboardSchema? m_built;

        /// @brief 空のビルダーを作る。
        [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
        public Builder() { }

        /// @brief 型付きのキーを追加する。
        /// @param name キーの名前。空文字や重複は例外になる。
        /// @param defaultValue Blackboard を作ったときの既定値。
        /// @return 追加したキー。Build の後に呼ぶと例外になる。
        [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "built_schema_or_duplicate_empty_name_throws")]
        public BlackboardKey<T> Add<T>(string name, T defaultValue = default!)
        {
            if (m_built is not null) throw new InvalidOperationException("The blackboard schema is already built.");
            if (string.IsNullOrWhiteSpace(name) || !m_names.Add(name)) throw new ArgumentException("Blackboard key names must be nonempty and unique.", nameof(name));
            int index = m_keys.Count;
            m_keys.Add(new KeyDefinition<T>(defaultValue));
            return new(m_owner, index);
        }

        /// @brief スキーマを確定する。
        /// @return 不変の共有スキーマ。2 回目以降は同じ値を返す。
        [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Returns = "immutable_shared_schema")]
        public BlackboardSchema Build() => m_built ??= new(m_owner, m_keys.ToArray());
    }

    internal interface IKeyDefinition { object CreateSlot(); }
    sealed class KeyDefinition<T>(T defaultValue) : IKeyDefinition
    {
        public object CreateSlot() => new BlackboardSlot<T>(defaultValue);
    }
}

internal sealed class BlackboardSlot<T>(T value) { internal T Value = value; }

/// @brief 個体ごとの型付きの値の置き場。単一スレッドで使う。キーごとの型付きの領域で、文字列の検索や値型のボックス化を避ける。独自の値型は、割り当てなしで変化を検出するために IEquatable&lt;T&gt; を実装する。
/// @note Single-thread use. Typed slots avoid string lookup and scalar storage boxing. Custom value types should implement IEquatable&lt;T&gt; for allocation-free change detection.
public sealed class Blackboard
{
    readonly object m_owner;
    readonly object[] m_slots;
    internal ulong Revision { get; private set; }
    internal Blackboard(object owner, object[] slots) { m_owner = owner; m_slots = slots; }

    /// @brief 値を読む。
    /// @param key 読むキー。default や別のスキーマのキーは例外になる。
    /// @return 現在の値。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "default_or_foreign_schema_key_throws")]
    public T Get<T>(BlackboardKey<T> key) => Slot(key).Value;

    /// @brief 値を書く。判断に使うキーが変わると、次の Tick で評価される。
    /// @param key 書くキー。default や別のスキーマのキーは例外になる。
    /// @param value 新しい値。
    /// @param requestEvaluation false なら、頻繁に更新するデータが判断の間隔を守るよう、評価を要求しない。
    /// @return 値が変わったら true。
    /// @note Changed decision keys wake the next Tick. Use requestEvaluation=false for frequently refreshed data that should respect the decision interval.
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "default_or_foreign_schema_key_throws", Returns = "whether_value_changed")]
    public bool Set<T>(BlackboardKey<T> key, T value, bool requestEvaluation = true)
    {
        BlackboardSlot<T> slot = Slot(key);
        if (EqualityComparer<T>.Default.Equals(slot.Value, value)) return false;
        slot.Value = value;
        if (requestEvaluation) Revision = unchecked(Revision + 1);
        return true;
    }

    BlackboardSlot<T> Slot<T>(BlackboardKey<T> key)
    {
        if (!ReferenceEquals(m_owner, key.Owner) || (uint)key.Index >= (uint)m_slots.Length)
            throw new ArgumentException("The key does not belong to this blackboard.", nameof(key));
        return (BlackboardSlot<T>)m_slots[key.Index];
    }
}

/// @brief ノードのコールバックへ渡す、同期的な値のスナップショット。DeltaSeconds は読み飛ばした評価の分も含み、TimeSeconds は呼び出し側の Tick の時計を使う。
/// @note Context is a synchronous value snapshot. DeltaSeconds includes skipped evaluations; TimeSeconds uses the caller's Tick clock.
public readonly struct BtContext
{
    /// @brief 個体の Blackboard。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Lifetime = "agent_instance")]
    public Blackboard Blackboard { get; }
    /// @brief 前回の評価からの経過時間 [s]。読み飛ばした評価の分も含む。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "seconds")]
    public double DeltaSeconds { get; }
    /// @brief 呼び出し側の Tick が進めた時計の時刻 [s]。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Units = "seconds")]
    public double TimeSeconds { get; }
    /// @brief 評価中のノードの添字。BehaviorTree.GetNodeName で名前に変換できる。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int NodeIndex { get; }
    internal BtContext(Blackboard blackboard, double deltaSeconds, double timeSeconds, int nodeIndex)
    { Blackboard = blackboard; DeltaSeconds = deltaSeconds; TimeSeconds = timeSeconds; NodeIndex = nodeIndex; }
}

internal enum BtNodeKind { SEQUENCE, SELECTOR, REACTIVE_SELECTOR, CONDITION, ACTION, WAIT, GUARD }

/// @brief ビヘイビアツリーのノードの定義。カーソル・タイマー・個体ごとの状態は持たない。共有のコールバックは、個体ごとの状態を BtContext から読む。
/// @note Definition data has no cursor, timer or individual agent state. Shared callbacks must read individual state from BtContext.
public sealed class BtNode
{
    internal readonly BtNodeKind Kind;
    internal readonly BtNode[] Children;
    internal readonly Func<BtContext, bool>? Predicate;
    internal readonly Func<BtContext, BtStatus>? Execute;
    internal readonly Action<BtContext, BtExitReason>? Exit;
    internal readonly double Seconds;
    internal readonly string Name;
    internal BtNode(BtNodeKind kind, string name, BtNode[]? children = null,
        Func<BtContext, bool>? predicate = null, Func<BtContext, BtStatus>? execute = null,
        Action<BtContext, BtExitReason>? exit = null, double seconds = 0)
    { Kind = kind; Name = string.IsNullOrWhiteSpace(name) ? kind.ToString() : name; Children = children ?? Array.Empty<BtNode>(); Predicate = predicate; Execute = execute; Exit = exit; Seconds = seconds; }
}

/// @brief BtNode を組み立てるファクトリー。
public static class Bt
{
    /// @brief 子を順に評価し、すべて成功したら成功、1 つでも失敗したら失敗にする複合ノード。
    /// @param children 子ノード。null を含むと例外になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
    public static BtNode Sequence(params BtNode[] children) => Composite(BtNodeKind.SEQUENCE, children);
    /// @brief 子を順に評価し、最初に成功した子で成功、すべて失敗したら失敗にする複合ノード。
    /// @param children 子ノード。null を含むと例外になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
    public static BtNode Selector(params BtNode[] children) => Composite(BtNodeKind.SELECTOR, children);

    /// @brief Selector と同じだが、定期または要求による評価のたびに優先度の高い子を再評価する。副作用のある優先度の高い処理の前には Guard を置く。新しい Action に入ると、古い Action を先に中断する。
    /// @param children 優先度の高い順の子ノード。null を含むと例外になる。
    /// @note Rechecks higher branches on each scheduled/event evaluation. Put a Guard before effectful higher-priority work; entering a new action aborts the old action first.
    /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/behavior-tree-in-unreal-engine---overview
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any")]
    public static BtNode ReactiveSelector(params BtNode[] children) => Composite(BtNodeKind.REACTIVE_SELECTOR, children);

    /// @brief 条件を評価するノード。
    /// @param predicate 条件。同期コールバックで、true なら成功、false なら失敗になる。null や非同期は例外になる。
    /// @param name 診断用のノード名。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "null_or_async_callback_throws")]
    public static BtNode Condition([SynchronousCallback] Func<BtContext, bool> predicate, string name = "Condition")
    {
        ArgumentNullException.ThrowIfNull(predicate);
        ScriptCallbackSafety.RequireSynchronous(predicate, nameof(predicate));
        return new(BtNodeKind.CONDITION, name, predicate: predicate);
    }

    /// @brief 処理を実行するノード。終了コールバックは、開始した Action につき 1 回だけ、終了の結果や中断を含めて呼ばれる。コールバックの例外は後始末の後に、呼び出し元の Script のコールバックへ伝わる。
    /// @param execute 実行するコールバック。RUNNING・SUCCESS・FAILURE を返す (IDLE は不可)。null や非同期は例外になる。
    /// @param onExit 終了時のコールバック。理由は BtExitReason。
    /// @param name 診断用のノード名。
    /// @note Exit runs once for a started action, including its terminal result or abort. IDLE is not a valid callback result. Exceptions reach the enclosing Script callback after cleanup.
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "null_or_async_callback_throws")]
    public static BtNode Action([SynchronousCallback] Func<BtContext, BtStatus> execute,
        [SynchronousCallback]
        Action<BtContext, BtExitReason>? onExit = null, string name = "Action")
    {
        ArgumentNullException.ThrowIfNull(execute);
        ScriptCallbackSafety.RequireSynchronous(execute, nameof(execute));
        ScriptCallbackSafety.RequireSynchronous(onExit, nameof(onExit));
        return new(BtNodeKind.ACTION, name, execute: execute, exit: onExit);
    }

    /// @brief 指定の時間だけ RUNNING を返し、経過したら成功するノード。
    /// @param seconds 待つ時間 [s]。0 以上の有限値。
    /// @param name 診断用のノード名。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", ParameterUnits = new[] { "seconds=seconds" }, Failure = "nonfinite_or_negative_seconds_throws")]
    public static BtNode Wait(double seconds, string name = "Wait")
    {
        if (!double.IsFinite(seconds) || seconds < 0) throw new ArgumentOutOfRangeException(nameof(seconds));
        return new(BtNodeKind.WAIT, name, seconds: seconds);
    }

    /// @brief 子の実行中も条件を再評価するデコレーター。条件が false になると、子を中断してから失敗を返す。Sequence の Condition は成功後に結果が記憶されるのと対照的。
    /// @param predicate 条件。同期コールバック。null や非同期は例外になる。
    /// @param child 条件が true の間に実行する子。
    /// @param name 診断用のノード名。
    /// @note Guard is reevaluated while its branch runs; false aborts the child before returning FAILURE. Sequence Condition leaves, by contrast, are remembered after success.
    /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/unreal-engine-behavior-tree-node-reference-decorators
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "null_or_async_callback_throws")]
    public static BtNode Guard([SynchronousCallback] Func<BtContext, bool> predicate, BtNode child, string name = "Guard")
    {
        ArgumentNullException.ThrowIfNull(predicate);
        ArgumentNullException.ThrowIfNull(child);
        ScriptCallbackSafety.RequireSynchronous(predicate, nameof(predicate));
        return new(BtNodeKind.GUARD, name, new[] { child }, predicate: predicate);
    }

    static BtNode Composite(BtNodeKind kind, BtNode[] children)
    {
        ArgumentNullException.ThrowIfNull(children);
        BtNode[] copy = (BtNode[])children.Clone();
        foreach (BtNode child in copy) ArgumentNullException.ThrowIfNull(child);
        return new(kind, kind.ToString(), copy);
    }
}

/// @brief コンパイル済みのビヘイビアツリーの定義。定義ごとに 1 回作り、個体ごとに CreateInstance でインスタンスを作る。同じノードを再利用しても、別々の出現として独立したタイマーとカーソルを持つ。
/// @note Build once per behavior definition, then create one instance per agent. Reused nodes compile to distinct occurrences and therefore distinct timer/cursor slots.
public sealed class BehaviorTree
{
    const int MAX_DEPTH = 128;
    const int MAX_NODE_OCCURRENCES = 4096;
    readonly BlackboardSchema m_schema;
    internal readonly CompiledNode[] Nodes;

    /// @brief ツリーを作る。
    /// @param schema 個体の Blackboard のスキーマ。
    /// @param root ルートのノード。null、または深さ 128・ノード数 4096 を超えるツリーは例外になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "null_or_excessively_deep_large_tree_throws")]
    public BehaviorTree(BlackboardSchema schema, BtNode root)
    {
        ArgumentNullException.ThrowIfNull(schema);
        ArgumentNullException.ThrowIfNull(root);
        m_schema = schema;
        List<CompiledNode> nodes = new();
        Compile(root, nodes, 0, -1);
        Nodes = nodes.ToArray();
    }

    /// @brief ツリーのノードの数 (出現ごとに数える)。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public int NodeCount => Nodes.Length;
    /// @brief ノードの名前を返す。
    /// @param nodeIndex ノードの添字。範囲外は例外になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "invalid_node_index_throws")]
    public string GetNodeName(int nodeIndex)
    {
        if ((uint)nodeIndex >= (uint)Nodes.Length) throw new ArgumentOutOfRangeException(nameof(nodeIndex));
        return Nodes[nodeIndex].Definition.Name;
    }
    /// @brief 個体用のインスタンスを作る。
    /// @param evaluationIntervalSeconds 評価の間隔 [s]。0 以上の有限値で、0 なら Tick のたびに評価する。
    /// @return 呼び出し側が所有し、Dispose する個体の状態。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", ParameterUnits = new[] { "evaluationIntervalSeconds=seconds" }, Lifetime = "caller_owned_disposable_agent_state", Failure = "nonfinite_or_negative_interval_throws")]
    public BehaviorTreeInstance CreateInstance(double evaluationIntervalSeconds = 0.1) => new(this, m_schema.CreateBlackboard(), evaluationIntervalSeconds);

    static int Compile(BtNode node, List<CompiledNode> nodes, int depth, int parent)
    {
        if (depth >= MAX_DEPTH || nodes.Count >= MAX_NODE_OCCURRENCES)
            throw new ArgumentException("Behavior trees are limited to 128 levels and 4096 node occurrences.");
        int index = nodes.Count;
        int[] children = new int[node.Children.Length];
        nodes.Add(default);
        for (int i = 0; i < children.Length; ++i) children[i] = Compile(node.Children[i], nodes, depth + 1, index);
        nodes[index] = new(node, children, nodes.Count, parent);
        return index;
    }

    internal readonly struct CompiledNode(BtNode definition, int[] children, int end, int parent)
    {
        internal readonly BtNode Definition = definition;
        internal readonly int[] Children = children;
        internal readonly int End = end;
        internal readonly int Parent = parent;
    }
}

/// @brief 個体ごとのビヘイビアツリーの実行状態。呼び出し側が Tick で進める単一スレッド用で、ネイティブの呼び出しやスケジューラーの登録はしない。所有する Script の寿命の中で Dispose する。Reset は Blackboard の値を保つ。
/// @note Single-thread, caller-driven companion to the native BT. No native call or scheduler registration occurs here. Dispose from the owning Script lifecycle; Reset preserves Blackboard values.
public sealed class BehaviorTreeInstance : IDisposable
{
    BehaviorTree? m_tree;
    readonly int[] m_cursors;
    readonly bool[] m_active;
    readonly double[] m_waitStartedAt;
    double m_interval;
    double m_clock;
    double m_elapsed;
    double m_evaluationDelta;
    ulong m_seenRevision;
    bool m_requested = true;
    bool m_busy;
    bool m_disposed;
    int m_runningLeaf = -1;

    internal BehaviorTreeInstance(BehaviorTree tree, Blackboard blackboard, double interval)
    {
        ValidateInterval(interval);
        m_tree = tree;
        Blackboard = blackboard;
        m_interval = interval;
        m_cursors = new int[tree.NodeCount];
        m_active = new bool[tree.NodeCount];
        m_waitStartedAt = new double[tree.NodeCount];
        Array.Fill(m_cursors, -1);
    }

    /// @brief 個体の Blackboard。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Lifetime = "agent_instance")]
    public Blackboard Blackboard { get; }
    /// @brief 直近の Tick が返した結果。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public BtStatus LastStatus { get; private set; }
    /// @brief コールバックの例外で停止しているか。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public bool IsFaulted { get; private set; }
    /// @brief 実行中の Action または Wait のノードの添字。なければ -1。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Returns = "running_action_or_wait_index; minus_one_if_none")]
    public int ActiveNodeIndex => m_runningLeaf;
    /// @brief ツリーを評価した回数。
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any")]
    public ulong EvaluationCount { get; private set; }

    /// @brief 評価の間隔 [s]。0 なら Tick のたびに評価する。判断に使うキーが変わるか RequestEvaluation を呼ぶと、正の間隔を待たずに評価する。スレッドやタイマーは作らない。0 以上の有限値で、不正な値や破棄後の変更は例外になる。
    /// @note Zero evaluates on every Tick. A changed decision key or RequestEvaluation bypasses a positive interval; no automatic thread or timer is created.
    [ApiContract(Purity = ApiPurity.MANAGED, Read = "any", Write = "any", Units = "seconds", Failure = "disposed_or_nonfinite_negative_interval_throws")]
    public double EvaluationIntervalSeconds
    {
        get => m_interval;
        set { RequireLive(); ValidateInterval(value); m_interval = value; }
    }

    /// @brief 次の Tick で、間隔を待たずに評価するよう要求する。破棄後は例外になる。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "disposed_instance_throws")]
    public void RequestEvaluation() { RequireLive(); m_requested = true; }

    /// @brief エージェントの更新ごとに 1 回呼んでツリーを進める。ルートが終端に達していると、次に評価できるときに最初からやり直す。入れ子の Tick・Reset・Dispose は拒否され、コールバック内のイベントは次の Tick に回る。
    /// @param deltaSeconds 経過したシミュレーション時間 [s]。
    /// @return ルートの結果。不正な引数・破棄後・停止後・入れ子の呼び出しは例外になる。コールバックが例外を投げると、実行中の Action を中断してから再送出する。
    /// @note Call once per agent update with elapsed simulation seconds. A terminal root starts afresh at the next eligible evaluation. Reentrant Tick/Reset/Dispose is rejected; callback events queue for the next Tick.
    /// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/behavior-tree-in-unreal-engine---overview
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", ParameterUnits = new[] { "deltaSeconds=seconds" }, Failure = "invalid_delta_disposed_faulted_reentrant_throws; callback_fault_aborts_then_rethrows")]
    public BtStatus Tick(double deltaSeconds)
    {
        RequireLive();
        RequireIdle();
        if (IsFaulted) throw new InvalidOperationException("Reset the faulted behavior instance before ticking it again.");
        if (!double.IsFinite(deltaSeconds) || deltaSeconds < 0 || !double.IsFinite(m_clock + deltaSeconds))
            throw new ArgumentOutOfRangeException(nameof(deltaSeconds));
        m_clock += deltaSeconds;
        m_elapsed += deltaSeconds;
        // double の丸め誤差が累積しても、間隔の境界に達したフレームで評価する。
        bool beforeInterval = m_elapsed < m_interval && m_interval - m_elapsed > m_interval * 1e-12;
        if (!m_requested && m_seenRevision == Blackboard.Revision && beforeInterval) return LastStatus;
        m_busy = true;
        m_requested = false;
        m_seenRevision = Blackboard.Revision;
        m_evaluationDelta = m_elapsed;
        m_elapsed = 0;
        EvaluationCount = unchecked(EvaluationCount + 1);
        try { return LastStatus = Evaluate(0); }
        catch (Exception exception)
        {
            IsFaulted = true;
            Exception? cleanup = AbortRange(0, BtExitReason.FAULTED);
            ClearRuntime();
            LastStatus = BtStatus.FAILURE;
            if (cleanup is not null)
            {
                // 独自の例外では Data に書き込めない場合がある。その場合もアクションで発生した元の例外を保持する。
                try { exception.Data["Fbzz.AI.CleanupFailure"] = cleanup; }
                catch (Exception) { }
            }
            throw;
        }
        finally { m_busy = false; }
    }

    /// @brief 実行状態を捨て、実行中の Action を RESET で終了する。Blackboard の値は保つ。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "disposed_reentrant_throws; cleanup_fault_rethrows_after_reset")]
    public void Reset()
    {
        RequireLive();
        RequireIdle();
        m_busy = true;
        try
        {
            m_evaluationDelta = m_elapsed;
            Exception? failure = AbortRange(0, BtExitReason.RESET);
            ClearRuntime();
            m_clock = 0;
            m_elapsed = 0;
            m_evaluationDelta = 0;
            m_seenRevision = Blackboard.Revision;
            m_requested = true;
            LastStatus = BtStatus.IDLE;
            IsFaulted = failure is not null;
            if (failure is not null) ExceptionDispatchInfo.Capture(failure).Throw();
        }
        finally { m_busy = false; }
    }

    /// @brief 実行中の Action を DISPOSED で終了し、インスタンスを破棄する。何度呼んでも安全。
    [ApiContract(Purity = ApiPurity.MANAGED, Call = "any", Failure = "reentrant_throws; cleanup_fault_rethrows_after_dispose", Lifetime = "idempotent_disposal")]
    public void Dispose()
    {
        RequireIdle();
        if (m_disposed) return;
        m_busy = true;
        m_disposed = true;
        try
        {
            m_evaluationDelta = m_elapsed;
            Exception? failure = AbortRange(0, BtExitReason.DISPOSED);
            ClearRuntime();
            LastStatus = BtStatus.IDLE;
            if (failure is not null) ExceptionDispatchInfo.Capture(failure).Throw();
        }
        finally { m_tree = null; m_busy = false; }
    }

    BtContext Context(int index) => new(Blackboard, m_evaluationDelta, m_clock, index);

    BtStatus Evaluate(int index)
    {
        BehaviorTree.CompiledNode node = m_tree!.Nodes[index];
        switch (node.Definition.Kind)
        {
            case BtNodeKind.CONDITION: return node.Definition.Predicate!(Context(index)) ? BtStatus.SUCCESS : BtStatus.FAILURE;
            case BtNodeKind.ACTION:
                EnterLeaf(index);
                BtStatus result = node.Definition.Execute!(Context(index));
                if (result is not (BtStatus.RUNNING or BtStatus.SUCCESS or BtStatus.FAILURE))
                    throw new InvalidOperationException("Action callbacks must return RUNNING, SUCCESS or FAILURE.");
                if (result != BtStatus.RUNNING)
                {
                    m_active[index] = false;
                    m_runningLeaf = -1;
                    node.Definition.Exit?.Invoke(Context(index), result == BtStatus.SUCCESS ? BtExitReason.SUCCEEDED : BtExitReason.FAILED);
                }
                return result;
            case BtNodeKind.WAIT:
                if (!m_active[index]) { EnterLeaf(index); m_waitStartedAt[index] = m_clock; }
                if (m_clock - m_waitStartedAt[index] < node.Definition.Seconds) return BtStatus.RUNNING;
                m_active[index] = false;
                m_runningLeaf = -1;
                m_waitStartedAt[index] = 0;
                return BtStatus.SUCCESS;
            case BtNodeKind.GUARD:
                if (node.Definition.Predicate!(Context(index))) return Evaluate(node.Children[0]);
                ThrowCleanup(AbortRange(node.Children[0], BtExitReason.ABORTED));
                return BtStatus.FAILURE;
            default: return EvaluateComposite(index, node);
        }
    }

    BtStatus EvaluateComposite(int index, BehaviorTree.CompiledNode node)
    {
        int previous = m_cursors[index];
        bool sequence = node.Definition.Kind == BtNodeKind.SEQUENCE;
        int start = node.Definition.Kind == BtNodeKind.REACTIVE_SELECTOR ? 0 : Math.Max(0, previous);
        for (int i = start; i < node.Children.Length; ++i)
        {
            BtStatus result = Evaluate(node.Children[i]);
            if (result == BtStatus.RUNNING || (!sequence && result == BtStatus.SUCCESS))
            {
                if (previous >= 0 && previous != i) ThrowCleanup(AbortRange(node.Children[previous], BtExitReason.ABORTED));
                m_cursors[index] = result == BtStatus.RUNNING ? i : -1;
                return result;
            }
            if (sequence && result == BtStatus.FAILURE) { m_cursors[index] = -1; return result; }
        }
        m_cursors[index] = -1;
        return sequence ? BtStatus.SUCCESS : BtStatus.FAILURE;
    }

    void EnterLeaf(int index)
    {
        if (m_runningLeaf >= 0 && m_runningLeaf != index)
        {
            int root = m_runningLeaf;
            int parent = m_tree!.Nodes[root].Parent;
            while (parent >= 0 && (index < parent || index >= m_tree.Nodes[parent].End))
            { root = parent; parent = m_tree.Nodes[parent].Parent; }
            ThrowCleanup(AbortRange(root, BtExitReason.ABORTED));
        }
        m_active[index] = true;
        m_runningLeaf = index;
    }

    Exception? AbortRange(int root, BtExitReason reason)
    {
        Exception? firstFailure = null;
        int end = m_tree!.Nodes[root].End;
        for (int i = root; i < end; ++i)
        {
            bool wasActive = m_active[i];
            m_active[i] = false;
            m_cursors[i] = -1;
            m_waitStartedAt[i] = 0;
            if (m_runningLeaf == i) m_runningLeaf = -1;
            if (!wasActive || m_tree.Nodes[i].Definition.Exit is not Action<BtContext, BtExitReason> exit) continue;
            try { exit(Context(i), reason); }
            catch (Exception exception) { firstFailure ??= exception; }
        }
        return firstFailure;
    }

    void ClearRuntime() { Array.Fill(m_cursors, -1); Array.Clear(m_active); Array.Clear(m_waitStartedAt); m_runningLeaf = -1; }
    static void ThrowCleanup(Exception? exception) { if (exception is not null) ExceptionDispatchInfo.Capture(exception).Throw(); }
    static void ValidateInterval(double interval) { if (!double.IsFinite(interval) || interval < 0) throw new ArgumentOutOfRangeException(nameof(interval)); }
    void RequireLive() { ObjectDisposedException.ThrowIf(m_disposed, this); }
    void RequireIdle() { if (m_busy) throw new InvalidOperationException("Behavior tree callbacks cannot reenter Tick, Reset or Dispose."); }
}
