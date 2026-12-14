/// @file    PassSetupCollector.cpp
/// @brief   パスの有効判定・申告 (Setup) の収集と、前フレームと同じ入力のときの省略。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#include <Graphics/Frame/RenderGraph/PassSetupCollector.hpp>
#include <Graphics/Frame/RenderGraph/GraphFingerprint.hpp>
#include <Graphics/Frame/RenderGraph/PassBuilder.hpp>
#include <Core/Profiler/ProfileScope.hpp>

#include <algorithm>
#include <utility>

namespace fbzz::renderer {

void PassSetupCollector::SetOverrides(std::vector<RenderPassOverride> overrides)
{
    // 利用者や設定によるパス単位の上書き (無効化・追加の依存など) を保存する。
    m_overrides = std::move(overrides);
}

const RenderPassOverride* PassSetupCollector::FindOverride(std::string_view passName) const
{
    // パス名に一致する上書き設定を探して返す。無ければ nullptr。
    // 一致の判定は RenderPassOverride::MatchesPass に任せる (別名のパスも同じ上書きで扱うため)。
    const auto it = std::find_if(m_overrides.begin(), m_overrides.end(),
        [passName](const RenderPassOverride& entry) { return entry.MatchesPass(passName); });
    return it == m_overrides.end() ? nullptr : &*it;
}

void PassSetupCollector::ApplyOverride(const RenderPassOverride& over, std::vector<RenderResourceAccess>& accesses,
                                       bool& allowCulling)
{
    // パスの上書き設定を、そのパスのアクセス一覧とカリング許可へ反映する。
    // カリング許可は «false でだけ効く»。パス自身が刈られては困ると言っているものを、上書きで刈れるようにはしない。
    allowCulling = allowCulling && over.allowCulling;

    // 追加の読み取りは «このパスはこれを待つ» という申告。順序を直に書かせない代わりに依存を足させるので、
    // 実行順が動いても理由がグラフに残る。既に申告済みの名前は足さない (同じ辺を 2 本引いても意味が無い)。
    for (const std::string& read : over.extraReads) {
        const bool declared = std::any_of(accesses.begin(), accesses.end(),
            [&read](const RenderResourceAccess& access) { return access.name == read; });
        if (!declared) {
            accesses.push_back({ read, RenderResourceUsage::Read });
        }
    }
}

std::vector<size_t> PassSetupCollector::Collect(std::span<const std::unique_ptr<IRenderPass>> passes, RenderViewInputs& ctx)
{
    // このフレームで実行するパスを選び、必要なパスにだけ資源の申告 (Setup) をさせる。実行するパスの番号の一覧を返す。
    // 計測の名前は分割前 (RenderPipeline の関数) のまま残す。過去の計測記録と比べられるようにするため。
    FBZZ_PROFILE_SCOPE("RenderPipeline::CollectEnabledSetups");

    // 申告 (m_setups) はグラフの実行中も参照されるので、要素ごと作り直さない。
    // assign すると全パスぶんの vector / string を毎フレーム確保し直すことになるため、パスの数に合わせて伸び縮みさせるだけにする。
    m_setups.resize(passes.size());
    m_caches.resize(passes.size());

    // 有効なパスの番号を集める。無効なパス・上書きで無効にされたパスは飛ばす。
    std::vector<size_t> enabled;
    enabled.reserve(passes.size());
    for (size_t index = 0; index < passes.size(); ++index) {
        if (ResolvePassEnabled(passes[index].get(), ctx, index)) {
            enabled.push_back(index);
        }
    }

    // 各パスの Setup を呼び、そのパスが読む資源・書く資源・自動の描画先を申告させる。
    // 計画を省略できたパスは setupPending が false なので呼ばない (前フレームの申告をそのまま使う)。
    for (const size_t index : enabled) {
        if (m_caches[index].setupPending) {
            RunPassSetup(*passes[index], ctx, index);
        }
    }
    return enabled;
}

void PassSetupCollector::MixInto(GraphFingerprint& fingerprint, std::span<const std::unique_ptr<IRenderPass>> passes,
                                 const std::vector<size_t>& enabled) const
{
    // 載るパスの申告を、並びの順に計画の鍵へ混ぜる。
    // 計画を省略できる (Plan だけで申告が決まる) パスは、Setup のたびに求めた値を使い回す。申告が変われば Setup が呼び直され、値も作り直される。
    for (const size_t index : enabled) {
        const PassSetup& setup = m_setups[index];
        const PlanCache& cache = m_caches[index];
        if (cache.valid) {
            fingerprint.MixPassHash(cache.passHash);
            continue;
        }
        fingerprint.MixPass(passes[index]->Name(), setup.allowCulling, setup.accesses, setup.queue);
    }
}

void PassSetupCollector::ResetSetup(size_t index)
{
    // 前フレームの申告を空にする。vector と string の容量は残し、次の Setup で再利用する。
    PassSetup& setup = m_setups[index];
    setup.accesses.clear();
    setup.autoTarget.clear();
    setup.allowCulling = true;
    setup.queue = GraphQueue::GRAPHICS;
}

size_t PassSetupCollector::WritePlanBytes(const RenderViewInputs& ctx, const IRenderPass& pass)
{
    // Plan のバイト列を作業用の置き場へ書く。WritePlanSnapshot は snprintf と同じ約束で、足りないときは必要な大きさを返す。
    // 大きさは Plan の型ごとに決まっているので、広げて書き直すのは最初のフレームだけ。
    size_t needed = pass.WritePlanSnapshot(ctx, m_snapshotScratch);
    if (needed > m_snapshotScratch.size()) {
        m_snapshotScratch.resize(needed);
        needed = pass.WritePlanSnapshot(ctx, m_snapshotScratch);
    }
    return needed;
}

bool PassSetupCollector::IsPlanCacheHit(const PlanCache& cache, const IRenderPass& pass, const RenderPassOverride* over,
                                        size_t snapshotSize) const
{
    // 前フレームの記録と、今の入力が 1 つ残らず同じかを調べる。1 つでも違えば IsEnabled と Setup を呼び直す。
    // 並びの確認: 同じ位置に同じ型・同じ名前のパスが来ているか。型が違えば Plan のバイト列の意味も違う。
    if (!cache.valid || cache.passType == nullptr || *cache.passType != typeid(pass) || cache.passName != pass.Name()) {
        return false;
    }
    // 上書きの有無と中身。Plan の外から結果へ効くので一緒に比べる。GPU 遮蔽の可否は、読むパスの Plan に入っている。
    if (cache.over.has_value() != (over != nullptr)) {
        return false;
    }
    if (over != nullptr && !(*over == *cache.over)) {
        return false;
    }
    // 部品の中身: バイト列が完全に同じか。余白 (パディング) が違うと一致しないが、それは «不要に呼び直す» 側の失敗で安全。
    if (cache.snapshot.size() != snapshotSize) {
        return false;
    }
    // 大きさは同じと確かめ済み。作業用の置き場は大きさ以上あるので、記録の長さぶんだけ比べる。
    return std::equal(cache.snapshot.begin(), cache.snapshot.end(), m_snapshotScratch.begin());
}

bool PassSetupCollector::ResolvePassEnabled(const IRenderPass* pass, RenderViewInputs& ctx, size_t index)
{
    // 位置 index のパスが今フレームに載るかを決める。
    // 省略できる (HasPlanSnapshot) パスは、前フレームと入力が同じなら IsEnabled を呼ばず前回の結果を返す。
    // 省略できないパス、または入力が違ったパスは、IsEnabled を呼び、結果と Setup の要否を記録する。
    PlanCache& cache = m_caches[index];
    cache.setupPending = false;
    if (pass == nullptr) {
        cache.valid = false;
        ResetSetup(index);
        return false;
    }
    const RenderPassOverride* over = FindOverride(pass->Name());

    const bool skippable = pass->HasPlanSnapshot();
    size_t snapshotSize = 0;
    if (skippable) {
        snapshotSize = WritePlanBytes(ctx, *pass);
        if (IsPlanCacheHit(cache, *pass, over, snapshotSize)) {
            // 前フレームの enabled・申告・指紋をそのまま使う。申告は触らない。
            return cache.enabled;
        }
    }

    // 省略できなかった。前フレームの申告を空にして (容量は残す)、IsEnabled から評価し直す。
    ResetSetup(index);
    const bool disabledByOverride = over != nullptr && !over->enabled;
    const bool enabled = pass->IsEnabled(ctx) && !disabledByOverride;
    cache.setupPending = enabled;

    // 省略できるパスだけ、今回の入力と結果を記録する。次のフレームで同じ入力が来たら、ここまでの評価を省ける。
    cache.valid = skippable;
    if (skippable) {
        cache.passType = &typeid(*pass);
        cache.passName = std::string(pass->Name());
        cache.snapshot.assign(m_snapshotScratch.begin(), m_snapshotScratch.begin() + static_cast<std::ptrdiff_t>(snapshotSize));
        cache.over.reset();
        if (over != nullptr) {
            cache.over = *over;
        }
        cache.enabled = enabled;
        cache.passHash = 0;
    }
    return enabled;
}

void PassSetupCollector::RunPassSetup(IRenderPass& pass, RenderViewInputs& ctx, size_t index)
{
    // 位置 index のパスに Setup を呼ばせ、上書きを反映した確定値を m_setups へ置く。
    // PassBuilder へは前フレームの vector / string を渡し、容量を使い回す (中身は ResetSetup で空になっている)。
    PassSetup& setup = m_setups[index];
    PlanCache& cache = m_caches[index];
    PassBuilder builder(std::move(setup.accesses), std::move(setup.autoTarget));
    pass.Setup(builder, ctx);
    setup.queue = builder.Queue();
    builder.MoveOut(setup.accesses, setup.autoTarget);
    setup.allowCulling = pass.AllowCulling();
    cache.setupPending = false;

    if (const RenderPassOverride* over = FindOverride(pass.Name())) {
        ApplyOverride(*over, setup.accesses, setup.allowCulling);
    }
    // 省略できるパスは、確定した申告の指紋を覚える。次フレームで省略できたとき、指紋の文字列混ぜも省ける。
    if (cache.valid) {
        cache.passHash = GraphFingerprint::HashPass(pass.Name(), setup.allowCulling, setup.accesses, setup.queue);
    }
}

} // namespace fbzz::renderer
