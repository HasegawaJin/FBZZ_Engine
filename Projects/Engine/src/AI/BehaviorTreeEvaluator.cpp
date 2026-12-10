/// @file    BehaviorTreeEvaluator.cpp
/// @brief   木の評価。Scene に触るノードは IBTActionHandler へ委ねる。
/// @author  Hasegawa Jin
/// @date    2026-08-12
///
/// @note 評価モデル (Docs/design/game-ai-layer.md の D7): Running 中もルートから再入するが、
/// Composite は cursor[] に子スロットを持つので兄弟の再評価は起きず、根から Running リーフ
/// までの O(depth) で済む。Decorator の TimeLimit/Cooldown はリーフへの経路上にあるため、
/// リーフへ直接ジャンプすると評価がスキップされ時間切れが効かなくなる。
#include <Engine/AI/BehaviorTreeEvaluator.hpp>

#include <algorithm>
#include <cmath>

namespace fbzz::ai {

/// @name 行動ツリーの実行状態（BTInstanceState）

void BTInstanceState::Resize(std::size_t nodeCount)
{
    flags.assign(nodeCount, 0);
    cursor.assign(nodeCount, 0);
    timers.assign(nodeCount, 0.0f);
    cooldowns.assign(nodeCount, 0.0f);
    runningLeaf = kInvalidNode;
}

void BTInstanceState::Clear()
{
    std::fill(flags.begin(), flags.end(), static_cast<std::uint8_t>(0));
    std::fill(cursor.begin(), cursor.end(), static_cast<std::uint16_t>(0));
    std::fill(timers.begin(), timers.end(), 0.0f);
    std::fill(cooldowns.begin(), cooldowns.end(), 0.0f);
    runningLeaf = kInvalidNode;
}

void BTInstanceState::ClearRange(std::uint16_t lo, std::uint16_t hi)
{
    const std::size_t end = std::min<std::size_t>(hi, flags.size());
    for (std::size_t i = lo; i < end; ++i) {
        flags[i]  = 0;
        cursor[i] = 0;
        timers[i] = 0.0f;
        // cooldowns は意図的に触らない (中断で消すと連打できてしまう)。
    }
}

namespace {

/// @brief 決定的な xorshift32。
/// @note エージェントごとに状態を持つ必要があり mt19937 は 2.5KB と重い。用途は「重み付き選択」
///       だけなので 4 バイトで足りる。
std::uint32_t NextRandom(std::uint32_t& state)
{
    std::uint32_t x = state ? state : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

float RandomUnit(std::uint32_t& state)
{
    return static_cast<float>(NextRandom(state) >> 8) / static_cast<float>(1u << 24);
}

void RecordStatus(BTTickContext& ctx, std::uint16_t node, BTStatus status)
{
    if (!ctx.outNodeStatus) {
        return;
    }
    if (node >= ctx.outNodeStatus->size()) {
        return;
    }

    switch (status) {
    case BTStatus::Success:
        (*ctx.outNodeStatus)[node] = 1;
        break;
    case BTStatus::Failure:
        (*ctx.outNodeStatus)[node] = 2;
        break;
    case BTStatus::Running:
        (*ctx.outNodeStatus)[node] = 3;
        break;
    }
}

/// @brief 比較演算を元の数値型で適用する。
template<class T>
bool CompareValues(BTCompareOp op, T lhs, T rhs)
{
    switch (op) {
    case BTCompareOp::Equal:
        return lhs == rhs;
    case BTCompareOp::NotEqual:
        return lhs != rhs;
    case BTCompareOp::Less:
        return lhs < rhs;
    case BTCompareOp::LessEqual:
        return lhs <= rhs;
    case BTCompareOp::Greater:
        return lhs > rhs;
    case BTCompareOp::GreaterEqual:
        return lhs >= rhs;
    default:
        return false;
    }
}

/// @brief Blackboard の値と params の期待値を比較する。副作用なし。
bool EvaluateBlackboardCompare(const BTNodeParams& params, const Blackboard& blackboard)
{
    if (params.key == kInvalidBlackboardKey) {
        return false;
    }

    // 「N 秒以内に書かれた値か」の時間条件。「最後にプレイヤーを見てから 5 秒経ったら
    //       警戒を解く」という記憶の減衰を、各ノードが自前タイマーを持たずに書けるようにする。
    if (params.withinSeconds > 0.0f) {
        if (!blackboard.IsSet(params.key)) {
            return false;
        }
        const float elapsed = blackboard.GetTime() - blackboard.GetLastWriteTime(params.key);
        if (elapsed > params.withinSeconds) {
            return false;
        }
    }

    switch (params.valueType) {
    case BlackboardType::Bool: {
        bool value = false;
        if (!blackboard.GetBool(params.key, value)) {
            return false;
        }
        const bool equal = value == params.valueBool;
        return params.compareOp == BTCompareOp::NotEqual ? !equal : equal;
    }
    case BlackboardType::Int: {
        int value = 0;
        if (!blackboard.GetInt(params.key, value)) {
            return false;
        }
        return CompareValues(params.compareOp, value, params.valueInt);
    }
    case BlackboardType::Float: {
        float value = 0.0f;
        if (!blackboard.GetFloat(params.key, value)) {
            return false;
        }
        return CompareValues(params.compareOp, value, params.valueFloat);
    }
    case BlackboardType::Vector3: {
        // 距離での比較にする。座標の完全一致は浮動小数では実用にならない。
        math::Vector3 value = math::Vector3::ZERO;
        if (!blackboard.GetVector3(params.key, value)) {
            return false;
        }
        const math::Vector3 diff = value - params.valueVector3;
        return CompareValues(params.compareOp, diff.Length(), params.valueFloat);
    }
    case BlackboardType::Entity: {
        scene::EntityID value = scene::EntityID::INVALID;
        if (!blackboard.GetEntity(params.key, value)) {
            return false;
        }
        // Entity は有効/無効の判定にのみ使う (== で比較したい相手が無い)。
        const bool valid = value.IsValid();
        return params.compareOp == BTCompareOp::NotEqual ? !valid : valid;
    }
    case BlackboardType::String: {
        std::string value;
        if (!blackboard.GetString(params.key, value)) {
            return false;
        }
        const bool equal = value == params.valueString;
        return params.compareOp == BTCompareOp::NotEqual ? !equal : equal;
    }
    default:
        return false;
    }
}

/// @brief Wait / Cooldown / TimeLimit の実効時間。durationRandom でばらつかせる。
float ResolveDuration(const BTNodeParams& params, std::uint32_t& rngState)
{
    if (params.durationRandom <= 0.0f) {
        return std::max(params.duration, 0.0f);
    }
    const float offset = (RandomUnit(rngState) * 2.0f - 1.0f) * params.durationRandom;
    return std::max(params.duration + offset, 0.0f);
}

/// @brief node の Running フラグを立てる。
void SetRunningFlag(BTInstanceState& state, std::uint16_t node)
{
    state.flags[node] |= BTNodeFlag::Running;
}

/// @brief node の Running フラグを下ろす。
void ClearRunningFlag(BTInstanceState& state, std::uint16_t node)
{
    state.flags[node] &= static_cast<std::uint8_t>(~BTNodeFlag::Running);
}

} // namespace

/// @name 条件評価 (副作用なし)

bool EvaluateBTCondition(const BehaviorTreeRuntime& tree, std::uint16_t node,
                         const Blackboard& blackboard, const BTTickContext& ctx)
{
    if (node >= tree.nodes.size()) {
        return false;
    }

    const BTNode& btNode = tree.nodes[node];
    if (btNode.paramIndex >= tree.params.size()) {
        return false;
    }
    const BTNodeParams& params = tree.params[btNode.paramIndex];

    switch (btNode.type) {
    case BTNodeType::AlwaysSucceed:
        return true;
    case BTNodeType::AlwaysFail:
        return false;

    case BTNodeType::BlackboardCondition:
    case BTNodeType::BlackboardCompare:
        return EvaluateBlackboardCompare(params, blackboard);

    // 知覚に依存する条件は ActionHandler へ委ねる (段階 3 以降で実装)。
    case BTNodeType::HasTarget:
    case BTNodeType::IsTargetInRange:
    case BTNodeType::IsHealthBelow:
    case BTNodeType::HasLineOfSight:
        return ctx.actions ? ctx.actions->EvaluateCondition(tree, node, blackboard, ctx) : false;

    default:
        return false;
    }
}

namespace {

/// @brief Composite / Decorator が再帰する評価の前方宣言。
BTStatus TickNode(const BehaviorTreeRuntime& tree, std::uint16_t node,
                  BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx);

/// @brief DFS preorder で直近の子スロットを解決する。
/// @note 子の直後は孫の場合があるため、兄弟へは subtreeEnd で進む。
std::uint16_t ChildAt(const BehaviorTreeRuntime& tree, std::uint16_t node,
                      std::uint16_t slot)
{
    const BTNode& parent = tree.nodes[node];
    if (slot >= parent.childCount) {
        return kInvalidNode;
    }
    std::uint16_t child = parent.firstChild;
    for (std::uint16_t i = 0; i < slot; ++i) {
        if (child >= tree.nodes.size() || tree.subtreeEnd[child] <= child) {
            return kInvalidNode;
        }
        child = tree.subtreeEnd[child];
    }
    return child < tree.subtreeEnd[node] ? child : kInvalidNode;
}

bool IsHandledAction(BTNodeType type)
{
    switch (type) {
    case BTNodeType::MoveTo:
    case BTNodeType::Patrol:
    case BTNodeType::LookAt:
    case BTNodeType::PlayAnimation:
    case BTNodeType::PlayAudio:
    case BTNodeType::RunScript:
        return true;
    default:
        return false;
    }
}

void AbortRange(const BehaviorTreeRuntime& tree, BTInstanceState& state,
                std::uint16_t lo, std::uint16_t hi, BTTickContext& ctx)
{
    const std::size_t end = std::min<std::size_t>(hi,
        std::min(tree.nodes.size(), state.flags.size()));
    for (std::size_t i = lo; i < end; ++i) {
        if (!(state.flags[i] & BTNodeFlag::Running)) {
            continue;
        }
        // コールバック前に解除し、同じ Action の重複中断を防ぐ。
        state.flags[i] &= static_cast<std::uint8_t>(~BTNodeFlag::Running);
        if (ctx.actions && IsHandledAction(tree.nodes[i].type)) {
            ctx.actions->Abort(tree, static_cast<std::uint16_t>(i), state, ctx);
        }
    }
    state.ClearRange(lo, hi);
    if (state.runningLeaf >= lo && state.runningLeaf < hi) {
        state.runningLeaf = kInvalidNode;
    }
}

bool HasRunningRange(const BTInstanceState& state, std::uint16_t lo, std::uint16_t hi)
{
    const std::size_t end = std::min<std::size_t>(hi, state.flags.size());
    for (std::size_t i = lo; i < end; ++i)
        if (state.flags[i] & BTNodeFlag::Running) {
            return true;
        }
    return false;
}

void RewindAncestors(const BehaviorTreeRuntime& tree, BTInstanceState& state,
                     std::uint16_t child)
{
    while (tree.parent[child] != kInvalidNode) {
        const auto parent = tree.parent[child];
        if (tree.nodes[parent].type == BTNodeType::Sequence
            || tree.nodes[parent].type == BTNodeType::Selector) {
            std::uint16_t sibling = tree.nodes[parent].firstChild;
            for (std::uint16_t slot = 0; slot < tree.nodes[parent].childCount; ++slot) {
                if (sibling == child) {
                    state.cursor[parent] = slot;
                    break;
                }
                sibling = tree.subtreeEnd[sibling];
            }
        }
        child = parent;
    }
}

/// @brief 候補の前提条件も成立しているときだけ低優先度枝を中断する。
/// @note Sequence の別ガードが偽なら、毎 tick の無益な Abort と再入を起こさない。
bool ObserverBranchEligible(const BehaviorTreeRuntime& tree, const BTInstanceState& state,
                            std::uint16_t node,
                            const Blackboard& blackboard, const BTTickContext& ctx)
{
    std::uint16_t child = node;
    while (tree.parent[child] != kInvalidNode) {
        const auto parent = tree.parent[child];
        const auto type = tree.nodes[parent].type;
        if (type == BTNodeType::BlackboardCondition
            && !EvaluateBTCondition(tree, parent, blackboard, ctx)) {
            return false;
        }
        if (type == BTNodeType::Cooldown && state.cooldowns[parent] > 0.0f) {
            return false;
        }
        if (type == BTNodeType::Sequence) {
            std::uint16_t sibling = tree.nodes[parent].firstChild;
            while (sibling < child) {
                if (BTNodeIsPureCondition(tree.nodes[sibling].type)
                    && !EvaluateBTCondition(tree, sibling, blackboard, ctx)) {
                    return false;
                }
                sibling = tree.subtreeEnd[sibling];
            }
            // 連続した leaf guard は全て成立する必要がある。
            while (sibling < tree.subtreeEnd[parent]
                   && BTNodeIsPureCondition(tree.nodes[sibling].type)
                   && tree.nodes[sibling].childCount == 0) {
                if (sibling != node && !EvaluateBTCondition(tree, sibling, blackboard, ctx)) {
                    return false;
                }
                sibling = tree.subtreeEnd[sibling];
            }
        }
        if (type == BTNodeType::Parallel || type == BTNodeType::RandomSelector) {
            break;
        }
        child = parent;
    }
    return true;
}

/// @brief 実行中の枝に関係する純粋条件だけを意思決定 tick で観測する。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/unreal-engine-behavior-tree-node-reference-decorators
void ApplyObserverAborts(const BehaviorTreeRuntime& tree, BTInstanceState& state,
                         const Blackboard& blackboard, BTTickContext& ctx)
{
    for (const BTAbortCandidate& candidate : tree.abortCandidates) {
        if (candidate.node >= tree.nodes.size()
            || !BTNodeIsPureCondition(tree.nodes[candidate.node].type)) {
            continue;
        }
        const bool watchSelf = candidate.mode == AbortMode::Self || candidate.mode == AbortMode::Both;
        const bool watchLower = candidate.mode == AbortMode::LowerPriority || candidate.mode == AbortMode::Both;
        // 経路上の条件 Decorator は通常評価が中断を処理するため再評価を重ねない。
        const bool runningSelf = watchSelf && !BTNodeIsDecorator(tree.nodes[candidate.node].type)
            && HasRunningRange(state, candidate.selfLo, candidate.selfHi);
        const bool runningLower = watchLower && HasRunningRange(state, candidate.lowLo, candidate.lowHi);
        if (!runningSelf && !runningLower) {
            continue;
        }

        const bool passes = EvaluateBTCondition(tree, candidate.node, blackboard, ctx);
        if (runningSelf && !passes) {
            AbortRange(tree, state, candidate.selfLo, candidate.selfHi, ctx);
            RewindAncestors(tree, state, candidate.selfLo);
        } else if (runningLower && passes
                   && ObserverBranchEligible(tree, state, candidate.node, blackboard, ctx)) {
            AbortRange(tree, state, candidate.lowLo, candidate.lowHi, ctx);
            AbortRange(tree, state, candidate.selfLo, candidate.selfHi, ctx);
            RewindAncestors(tree, state, candidate.selfLo);
        }
    }
}

/// @brief Sequence / Selector の共通部。cursor の子から順に評価し、stopStatus を返した子で打ち切る。
/// @param[in] stopStatus 子がこの結果を返したらそれを自分の結果にして終える (Sequence は Failure、Selector は Success)。
/// @note 最後まで stopStatus が出なければ反対の結果 (Sequence は Success、Selector は Failure) を返す。Running なら cursor を残して Running。
BTStatus TickOrderedChildren(const BehaviorTreeRuntime& tree, std::uint16_t node,
                             BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx,
                             BTStatus stopStatus)
{
    const std::uint16_t count = tree.nodes[node].childCount;
    const BTStatus exhaustedStatus = stopStatus == BTStatus::Failure ? BTStatus::Success : BTStatus::Failure;
    std::uint16_t child = ChildAt(tree, node, state.cursor[node]);
    for (std::uint16_t i = state.cursor[node]; i < count; ++i, child = tree.subtreeEnd[child]) {
        if (child >= tree.nodes.size()) {
            return BTStatus::Failure;
        }
        const BTStatus status = TickNode(tree, child, state, blackboard, ctx);
        if (status == BTStatus::Running) {
            state.cursor[node] = i;
            SetRunningFlag(state, node);
            return BTStatus::Running;
        }
        if (status == stopStatus) {
            state.cursor[node] = 0;
            ClearRunningFlag(state, node);
            return stopStatus;
        }
    }
    state.cursor[node] = 0;
    ClearRunningFlag(state, node);
    return exhaustedStatus;
}

/// @brief Parallel。全ての子を毎 tick 進め、成功方針に従って決着したら子の状態を畳む。
BTStatus TickParallel(const BehaviorTreeRuntime& tree, std::uint16_t node,
                      BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    const BTNodeParams& params = tree.params[btNode.paramIndex];
    const std::uint16_t first = btNode.firstChild;
    const std::uint16_t count = btNode.childCount;
    int succeeded = 0;
    int failed    = 0;

    std::uint16_t child = first;
    for (std::uint16_t i = 0; i < count; ++i, child = tree.subtreeEnd[child]) {
        if (child >= tree.nodes.size()) {
            return BTStatus::Failure;
        }

        // 既に決着した子は再実行しない (結果は子の flags に保存してある)。
        if (state.flags[child] & BTNodeFlag::Done) {
            if (state.flags[child] & BTNodeFlag::DoneSuccess) {
                ++succeeded;
            }
            else {
                ++failed;
            }
            continue;
        }

        const BTStatus status = TickNode(tree, child, state, blackboard, ctx);
        if (status == BTStatus::Running) {
            continue;
        }

        state.flags[child] |= BTNodeFlag::Done;
        if (status == BTStatus::Success) {
            state.flags[child] |= BTNodeFlag::DoneSuccess;
            ++succeeded;
        } else {
            ++failed;
        }
    }

    const bool requireAll = params.successPolicy == BTParallelPolicy::RequireAll;
    const bool finished = requireAll
        ? (failed > 0 || succeeded == count)
        : (succeeded > 0 || failed == count);

    if (!finished) {
        SetRunningFlag(state, node);
        return BTStatus::Running;
    }

    const bool success = requireAll ? (failed == 0) : (succeeded > 0);

    // 決着したので子の状態を全部畳む (次回は最初から)。
    AbortRange(tree, state, first, tree.subtreeEnd[node], ctx);
    ClearRunningFlag(state, node);
    state.cursor[node] = 0;
    return success ? BTStatus::Success : BTStatus::Failure;
}

/// @brief RandomSelector が子を重み付き抽選で選ぶ。weights が空なら均等で、合計 0 なら選べない (count を返す)。
/// @param[in,out] rngState 抽選に使う乱数状態。
/// @return 選んだ子の位置。重みの合計が 0 以下なら count。
std::uint16_t ChooseRandomChild(const BTNodeParams& params, std::uint16_t count, std::uint32_t& rngState)
{
    const auto weightAt = [&](std::uint16_t i) {
        return i < params.childWeights.size() ? std::max(params.childWeights[i], 0.0f) : 1.0f;
    };
    float total = 0.0f;
    for (std::uint16_t i = 0; i < count; ++i) {
        total += weightAt(i);
    }
    if (total <= 0.0f) {
        return count;
    }

    float roll = RandomUnit(rngState) * total;
    std::uint16_t chosen = 0;
    for (std::uint16_t i = 0; i < count; ++i) {
        const float w = weightAt(i);
        // 重み 0 の子は roll がどうであれ選ばれない。
        if (w <= 0.0f) {
            continue;
        }
        roll -= w;
        if (roll <= 0.0f) {
            chosen = i;
            break;
        }
        chosen = i;
    }
    return chosen;
}

/// @brief RandomSelector。実行中でなければ子を抽選し、選んだ子を決着まで継続する。
BTStatus TickRandomSelector(const BehaviorTreeRuntime& tree, std::uint16_t node,
                            BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    const BTNodeParams& params = tree.params[btNode.paramIndex];
    const std::uint16_t count = btNode.childCount;

    // 実行中なら前回選んだ子を継続する。
    std::uint16_t chosen = state.cursor[node];
    if (!(state.flags[node] & BTNodeFlag::Running)) {
        // 重み付き抽選。weights が空 / 合計 0 なら均等。
        chosen = ChooseRandomChild(params, count, state.rngState);
        if (chosen >= count) {
            return BTStatus::Failure;
        }
        state.cursor[node] = chosen;
    }

    const BTStatus status = TickNode(tree, ChildAt(tree, node, chosen),
                                     state, blackboard, ctx);
    if (status == BTStatus::Running) {
        SetRunningFlag(state, node);
        return BTStatus::Running;
    }
    ClearRunningFlag(state, node);
    state.cursor[node] = 0;
    return status;
}

BTStatus TickComposite(const BehaviorTreeRuntime& tree, std::uint16_t node,
                       BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];

    // 子が無い Composite は「やることが無い」= 失敗。Success にすると空の Selector を
    // 通過して先へ進み、未完成の枝が黙って成功扱いになりバグが隠れる。
    if (btNode.childCount == 0) {
        return BTStatus::Failure;
    }

    switch (btNode.type) {
    case BTNodeType::Sequence:
        // 子が Failure になった時点で失敗し、最後まで Failure が無ければ成功する。
        return TickOrderedChildren(tree, node, state, blackboard, ctx, BTStatus::Failure);

    case BTNodeType::Selector:
        // 子が Success になった時点で成功し、最後まで Success が無ければ失敗する。
        return TickOrderedChildren(tree, node, state, blackboard, ctx, BTStatus::Success);

    case BTNodeType::Parallel:
        return TickParallel(tree, node, state, blackboard, ctx);

    case BTNodeType::RandomSelector:
        return TickRandomSelector(tree, node, state, blackboard, ctx);

    default:
        return BTStatus::Failure;
    }
}

/// @brief Inverter。子の Success と Failure を入れ替える。
BTStatus TickInverter(const BehaviorTreeRuntime& tree, std::uint16_t node,
                      BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    if (btNode.childCount == 0) {
        return BTStatus::Failure;
    }
    const BTStatus status = TickNode(tree, btNode.firstChild, state, blackboard, ctx);
    if (status == BTStatus::Running) {
        return BTStatus::Running;
    }
    return status == BTStatus::Success ? BTStatus::Failure : BTStatus::Success;
}

/// @brief Succeeder。子の結果が Running 以外なら常に Success にする。
BTStatus TickSucceeder(const BehaviorTreeRuntime& tree, std::uint16_t node,
                       BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    if (btNode.childCount == 0) {
        return BTStatus::Success;
    }
    const BTStatus status = TickNode(tree, btNode.firstChild, state, blackboard, ctx);
    return status == BTStatus::Running ? BTStatus::Running : BTStatus::Success;
}

/// @brief Repeat。子が決着するたびに子の状態を畳んで繰り返し、回数か失敗で成功する。
BTStatus TickRepeat(const BehaviorTreeRuntime& tree, std::uint16_t node,
                    BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    const BTNodeParams& params = tree.params[btNode.paramIndex];
    if (btNode.childCount == 0) {
        return BTStatus::Failure;
    }
    const auto child = static_cast<std::uint16_t>(btNode.firstChild);
    const BTStatus status = TickNode(tree, child, state, blackboard, ctx);
    if (status == BTStatus::Running) {
        SetRunningFlag(state, node);
        return BTStatus::Running;
    }
    if (params.repeatUntilFailure && status == BTStatus::Failure) {
        state.cursor[node] = 0;
        ClearRunningFlag(state, node);
        return BTStatus::Success;
    }

    state.ClearRange(child, tree.subtreeEnd[node]);
    ++state.cursor[node];
    // repeatCount = 0 は無限ループ。永久に Running を返し続ける。
    if (params.repeatCount > 0 && state.cursor[node] >= params.repeatCount) {
        state.cursor[node] = 0;
        ClearRunningFlag(state, node);
        return BTStatus::Success;
    }
    SetRunningFlag(state, node);
    return BTStatus::Running;
}

/// @brief Cooldown。クールダウン中は子へ入らず Failure、子が決着した時点で次のクールダウンを始める。
BTStatus TickCooldown(const BehaviorTreeRuntime& tree, std::uint16_t node,
                      BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    const BTNodeParams& params = tree.params[btNode.paramIndex];
    if (btNode.childCount == 0) {
        return BTStatus::Failure;
    }
    if (state.cooldowns[node] > 0.0f) {
        state.cooldowns[node] -= ctx.dt;
        return BTStatus::Failure;
    }
    const BTStatus status = TickNode(tree, btNode.firstChild, state, blackboard, ctx);
    if (status == BTStatus::Running) {
        SetRunningFlag(state, node);
        return BTStatus::Running;
    }
    // 子が決着した時点でクールダウンを開始する。
    state.cooldowns[node] = ResolveDuration(params, state.rngState);
    ClearRunningFlag(state, node);
    return status;
}

/// @brief BlackboardCondition。条件が真のときだけ子へ入る。
BTStatus TickBlackboardCondition(const BehaviorTreeRuntime& tree, std::uint16_t node,
                                 BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    const BTNodeParams& params = tree.params[btNode.paramIndex];
    if (!EvaluateBlackboardCompare(params, blackboard)) {
        // 条件が偽なら子には入らない。実行中だった場合は畳む。
        AbortRange(tree, state, node, tree.subtreeEnd[node], ctx);
        return BTStatus::Failure;
    }
    if (btNode.childCount == 0) {
        return BTStatus::Success;
    }

    const BTStatus status = TickNode(tree, btNode.firstChild, state, blackboard, ctx);
    if (status == BTStatus::Running) {
        SetRunningFlag(state, node);
    }
    else {
        ClearRunningFlag(state, node);
    }
    return status;
}

/// @brief TimeLimit。子の実行時間が上限を超えたら子の状態を畳んで Failure にする。
BTStatus TickTimeLimit(const BehaviorTreeRuntime& tree, std::uint16_t node,
                       BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    const BTNodeParams& params = tree.params[btNode.paramIndex];
    if (btNode.childCount == 0) {
        return BTStatus::Failure;
    }

    state.timers[node] += ctx.dt;
    const float limit = std::max(params.duration, 0.0f);
    if (limit > 0.0f && state.timers[node] > limit) {
        // 時間切れ。子のサブツリーを畳んで Failure。
        AbortRange(tree, state, node, tree.subtreeEnd[node], ctx);
        return BTStatus::Failure;
    }

    const BTStatus status = TickNode(tree, btNode.firstChild, state, blackboard, ctx);
    if (status == BTStatus::Running) {
        SetRunningFlag(state, node);
        return BTStatus::Running;
    }
    state.timers[node] = 0.0f;
    ClearRunningFlag(state, node);
    return status;
}

BTStatus TickDecorator(const BehaviorTreeRuntime& tree, std::uint16_t node,
                       BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    switch (tree.nodes[node].type) {
    case BTNodeType::Inverter:
        return TickInverter(tree, node, state, blackboard, ctx);
    case BTNodeType::Succeeder:
        return TickSucceeder(tree, node, state, blackboard, ctx);
    case BTNodeType::Repeat:
        return TickRepeat(tree, node, state, blackboard, ctx);
    case BTNodeType::Cooldown:
        return TickCooldown(tree, node, state, blackboard, ctx);
    case BTNodeType::BlackboardCondition:
        return TickBlackboardCondition(tree, node, state, blackboard, ctx);
    case BTNodeType::TimeLimit:
        return TickTimeLimit(tree, node, state, blackboard, ctx);
    default:
        return BTStatus::Failure;
    }
}

/// @brief Wait。初回入場時に実効時間を決め、残り時間が尽きたら Success にする。
BTStatus TickWait(const BTNodeParams& params, std::uint16_t node, BTInstanceState& state, const BTTickContext& ctx)
{
    // 初回入場時に実効時間を決めて timers へ「残り時間」として積む。
    if (!(state.flags[node] & BTNodeFlag::Entered)) {
        state.flags[node] |= BTNodeFlag::Entered;
        state.timers[node] = ResolveDuration(params, state.rngState);
    }
    state.timers[node] -= ctx.dt;
    if (state.timers[node] > 0.0f) {
        state.runningLeaf = node;
        return BTStatus::Running;
    }
    state.flags[node] &= static_cast<std::uint8_t>(~BTNodeFlag::Entered);
    state.timers[node] = 0.0f;
    return BTStatus::Success;
}

/// @brief SetBlackboard。定数を型に応じたセッターで書き込む。Entity は定数で表現できないので Failure。
BTStatus TickSetBlackboard(const BTNodeParams& params, Blackboard& blackboard)
{
    if (params.key == kInvalidBlackboardKey) {
        return BTStatus::Failure;
    }
    bool ok = false;
    switch (params.valueType) {
    case BlackboardType::Bool:
        ok = blackboard.SetBool(params.key, params.valueBool);
        break;
    case BlackboardType::Int:
        ok = blackboard.SetInt(params.key, params.valueInt);
        break;
    case BlackboardType::Float:
        ok = blackboard.SetFloat(params.key, params.valueFloat);
        break;
    case BlackboardType::Vector3:
        ok = blackboard.SetVector3(params.key, params.valueVector3);
        break;
    case BlackboardType::String:
        ok = blackboard.SetString(params.key, params.valueString);
        break;
    // 定数の Entity は表現できない
    case BlackboardType::Entity:
        ok = false;
        break;
    default:
        ok = false;
        break;
    }
    return ok ? BTStatus::Success : BTStatus::Failure;
}

/// @brief 知覚に依存する条件ノードか。
bool IsPerceptionCondition(BTNodeType type)
{
    switch (type) {
    case BTNodeType::HasTarget:
    case BTNodeType::IsTargetInRange:
    case BTNodeType::IsHealthBelow:
    case BTNodeType::HasLineOfSight:
        return true;
    default:
        return false;
    }
}

/// @brief Scene に触るアクション。段階 1 では actions が null なので Failure。段階 3 で実装が差される。
BTStatus TickAction(const BehaviorTreeRuntime& tree, std::uint16_t node,
                    BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    if (!ctx.actions) {
        return BTStatus::Failure;
    }
    const BTStatus status = ctx.actions->Execute(tree, node, state, blackboard, ctx);
    if (status == BTStatus::Running) {
        state.runningLeaf = node;
    }
    return status;
}

BTStatus TickLeaf(const BehaviorTreeRuntime& tree, std::uint16_t node,
                  BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    const BTNode& btNode = tree.nodes[node];
    const BTNodeParams& params = tree.params[btNode.paramIndex];

    switch (btNode.type) {
    case BTNodeType::AlwaysSucceed:
        return BTStatus::Success;
    case BTNodeType::AlwaysFail:
        return BTStatus::Failure;
    case BTNodeType::AlwaysRunning:
        state.runningLeaf = node;
        return BTStatus::Running;
    case BTNodeType::Wait:
        return TickWait(params, node, state, ctx);
    case BTNodeType::SetBlackboard:
        return TickSetBlackboard(params, blackboard);
    case BTNodeType::BlackboardCompare:
        return EvaluateBlackboardCompare(params, blackboard)
            ? BTStatus::Success : BTStatus::Failure;
    default:
        break;
    }

    if (IsPerceptionCondition(btNode.type)) {
        return EvaluateBTCondition(tree, node, blackboard, ctx)
            ? BTStatus::Success : BTStatus::Failure;
    }
    if (IsHandledAction(btNode.type)) {
        return TickAction(tree, node, state, blackboard, ctx);
    }
    return BTStatus::Failure;
}

BTStatus TickNode(const BehaviorTreeRuntime& tree, std::uint16_t node,
                  BTInstanceState& state, Blackboard& blackboard, BTTickContext& ctx)
{
    if (node >= tree.nodes.size() || tree.nodes[node].paramIndex >= tree.params.size()) {
        return BTStatus::Failure;
    }

    const BTNodeType type = tree.nodes[node].type;
    BTStatus status;

    if (BTNodeIsComposite(type)) {
        status = TickComposite(tree, node, state, blackboard, ctx);
    } else if (BTNodeIsDecorator(type)) {
        status = TickDecorator(tree, node, state, blackboard, ctx);
    } else {
        status = TickLeaf(tree, node, state, blackboard, ctx);
    }

    if (status == BTStatus::Running) {
        SetRunningFlag(state, node);
    }
    else {
        ClearRunningFlag(state, node);
    }
    RecordStatus(ctx, node, status);
    return status;
}

} // namespace

BTStatus TickBehaviorTree(const BehaviorTreeRuntime& tree, BTInstanceState& state,
                          Blackboard& blackboard, BTTickContext& ctx)
{
    if (tree.nodes.empty() || tree.parent.size() != tree.nodes.size()
        || tree.subtreeEnd.size() != tree.nodes.size()) {
        return BTStatus::Failure;
    }

    // 木の差し替え後などでサイズが合っていなければ張り直す。
    if (state.flags.size() != tree.nodes.size() || state.cursor.size() != tree.nodes.size()
        || state.timers.size() != tree.nodes.size() || state.cooldowns.size() != tree.nodes.size()) {
        state.Resize(tree.nodes.size());
    }

    if (ctx.outNodeStatus) {
        if (ctx.outNodeStatus->size() != tree.nodes.size()) {
            ctx.outNodeStatus->assign(tree.nodes.size(), 0);
        }
        else {
            std::fill(ctx.outNodeStatus->begin(), ctx.outNodeStatus->end(),
                      static_cast<std::uint8_t>(0));
        }
    }

    // Running リーフは毎 tick で再確定させる。
    //       (このリセットが無いと、中断で消えたリーフが残り続ける)
    state.runningLeaf = kInvalidNode;

    ApplyObserverAborts(tree, state, blackboard, ctx);

    const BTStatus status = TickNode(tree, 0, state, blackboard, ctx);

    // ルートが決着したら全状態を畳んで、次回は最初から始める。
    if (status != BTStatus::Running) {
        AbortBehaviorTree(tree, state, ctx);
    }

    return status;
}

void AbortBehaviorTree(const BehaviorTreeRuntime& tree, BTInstanceState& state,
                       BTTickContext& ctx)
{
    AbortRange(tree, state, 0, static_cast<std::uint16_t>(tree.nodes.size()), ctx);
    state.runningLeaf = kInvalidNode;
}

} // namespace fbzz::ai
