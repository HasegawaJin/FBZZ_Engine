/// @file    RenderSceneMaterialDemandTrace.cpp
/// @brief   ビュー抽出のマテリアル需要を記録し、CSV と集計状態を出力する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneMaterialDemand.hpp"
#include <Core/Util/EnvironmentVariable.hpp>

#include <Engine/Scene/Components/Lighting/LightProbeVolumeComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/Components/Lighting/ReflectionProbeComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>

namespace fbzz::scene::render_extraction_detail {

namespace {

/// @note 出力先が未設定なら行バッファを初期化せず、診断用のシーン走査も行わない。
struct MaterialDemandTraceConfig {
    std::string path;
    uint32_t warmup = 120;
    uint32_t samples = 240;
    uint64_t requestedSamples = 240;
    MaterialDemandTraceConfig()
    {
        if (const char* value = util::ReadEnvironmentVariable("FBZZ_MATERIAL_DEMAND_TRACE_OUTPUT")) {
            path = value;
        }
        if (const char* value = util::ReadEnvironmentVariable("FBZZ_MATERIAL_DEMAND_TRACE_WARMUP")) {
            warmup = static_cast<uint32_t>((std::min)(std::strtoul(value, nullptr, 10), 100000ul));
        }
        if (const char* value = util::ReadEnvironmentVariable("FBZZ_MATERIAL_DEMAND_TRACE_SAMPLES")) {
            const auto requested = std::strtoul(value, nullptr, 10);
            requestedSamples = requested > 0 ? requested : 240;
            samples = static_cast<uint32_t>((std::min)(requestedSamples, uint64_t{512}));
        }
    }
};

const MaterialDemandTraceConfig& MaterialDemandConfig()
{
    // 設定の実体 (全スレッド共有)。const で、構築後は誰も書き換えないので、ロックなしで複数スレッドから読んでよい。
    // 関数内 static は C++11 以降、最初の呼び出しが複数スレッドから同時に来ても 1 回だけ安全に初期化される (magic statics)。
    // 用語: データ競合とは、2 つ以上のスレッドが同じメモリを同期なしに触り、1 つ以上が書き込みであること。読むだけなら起きない。
    // @see https://en.cppreference.com/w/cpp/language/storage_duration 静的ローカル変数の初期化
    static const MaterialDemandTraceConfig config;
    return config;
}

struct MaterialDemandCaptureData;
/// @pre 受付を締め切り、すべての計測スコープが終了している。出力中に行は更新されない。
void WriteMaterialDemandCapture(const MaterialDemandCaptureData& capture);

/// @brief マテリアル需要の計測行をためる共有の置き場。プロセスに 1 つだけ (MaterialDemandCapture() で取る)。
/// @note 書き手は、描画の抽出を実行する複数のスレッド (ビューごとの MaterialDemandTraceScope) と、プロセス終了時の静的デストラクター。
///       rows / ordinals / 各カウンター / sealed / writeStarted はすべて mutex で守る。ただし各スコープは自分の行 (m_row) をロックの外で書き、終了時にまとめてコピーする。
struct MaterialDemandCaptureData {
    static constexpr uint32_t CAPACITY = 512;
    struct Ordinal {
        uint64_t owner = 0, epoch = 0, frame = 0, value = 0;
    };
    /// この mutex が守るもの: rows・ordinals・warmed・reserved・finished・activeScopes・sealed・writeStarted の全部。
    /// 複数のフィールドが「一組で整合する」ので (例: reserved と sealed と activeScopes)、別々の atomic にせず 1 つのロックでまとめている。
    std::mutex mutex;
    std::array<material_demand_detail::Row, CAPACITY> rows{};
    std::array<Ordinal, 64> ordinals{};
    uint32_t warmed = 0, reserved = 0, finished = 0, activeScopes = 0;
    bool sealed = false, writeStarted = false;
    ~MaterialDemandCaptureData()
    {
        // 呼ばれるスレッド: プロセス終了時の静的オブジェクト破棄を行うスレッド (通常はメインスレッド)。
        // 抽出スコープが動いている最中に出力すると、行がまだ書き込み中で壊れた CSV になるので、activeScopes が 0 のときだけ出力する。
        // 未完了の計測を終了時に出力するのは、行を書き込む抽出スコープが存在しない場合に限る。
        bool exportReady = false;
        {
            // writeStarted と sealed を立てる判定を 1 つのロックで行う。
            // 立てたあとに到着した抽出スコープは、コンストラクターで writeStarted を見て追跡を始めないので、これ以降 activeScopes は増えない。
            // そのため、ロックを手放したあとで activeScopes == 0 と判断した結果 (exportReady) は、出力中に覆らない。
            // 既に writeStarted なら、最後のスコープがすでに出力した (または出力を始めた) ので、二重に出力しないよう戻る。
            std::lock_guard lock(mutex);
            if (writeStarted) {
                return;
            }
            sealed = true;
            writeStarted = true;
            exportReady = activeScopes == 0;
        }
        if (!exportReady) {
            std::fprintf(stderr, "MaterialDemandTrace: incomplete capture has active extraction scopes; export withheld.\n");
            return;
        }
        WriteMaterialDemandCapture(*this);
    }
};

MaterialDemandCaptureData& MaterialDemandCapture()
{
    // 全スレッド共有の唯一の実体。関数内 static の初期化はスレッドセーフ。
    // 破棄はプロセス終了時で、デストラクターが未出力の分を書き出す (上の ~MaterialDemandCaptureData 参照)。
    // 設定 (MaterialDemandConfig) は、スコープのコンストラクターが先に呼ぶため、この実体より先に構築され、後に破棄される。つまり出力中にも設定は生きている。
    static MaterialDemandCaptureData capture;
    return capture;
}

void WriteMaterialDemandCapture(const MaterialDemandCaptureData& capture)
{
    // 呼ばれるスレッド: 出力を始めた 1 本だけ (最後のスコープのデストラクター、またはプロセス終了時)。writeStarted を立てた者だけが来るので、複数スレッドが同時に来ることは無い。
    // capture はロックなしで読む。前提 (@pre) として、すでに受付を締め切り (sealed)、動いているスコープが無いので、誰も rows を書き換えない。
    // 行が確定している根拠は、各スコープが rows へ書いたのが mutex の中で、それに続く activeScopes の減算を見て出力を始めたこと (mutex の解放と取得で happens-before が成り立つ)。
    const auto& config = MaterialDemandConfig();
    std::ofstream csv(config.path + ".material-demand.csv", std::ios::binary);
    bool first = true;
#define FBZZ_MATERIAL_DEMAND_HEADER(name) if (!first) csv << ','; first = false; csv << #name;
    FBZZ_MATERIAL_DEMAND_COLUMNS(FBZZ_MATERIAL_DEMAND_HEADER)
#undef FBZZ_MATERIAL_DEMAND_HEADER
    csv << '\n';
    uint32_t incomplete = 0, unknownOrdinals = 0, changedIdentities = 0;
    for (uint32_t index = 0; index < capture.reserved; ++index) {
        const auto& row = capture.rows[index];
        if (row.complete == 0) {
            ++incomplete;
        }
        if (row.ordinalKnown == 0) {
            ++unknownOrdinals;
        }
        if (row.identityChangedDuringInvocation != 0) {
            ++changedIdentities;
        }
        first = true;
#define FBZZ_MATERIAL_DEMAND_VALUE(name) if (!first) csv << ','; first = false; csv << row.name;
        FBZZ_MATERIAL_DEMAND_COLUMNS(FBZZ_MATERIAL_DEMAND_VALUE)
#undef FBZZ_MATERIAL_DEMAND_VALUE
        csv << '\n';
    }
    csv.flush();
    csv.close();
    const bool csvWritten = csv.good();
    const bool capacityLimited = config.requestedSamples > MaterialDemandCaptureData::CAPACITY;
    const bool completed = csvWritten && capture.reserved == config.samples && incomplete == 0
        && unknownOrdinals == 0 && changedIdentities == 0 && !capacityLimited;
    std::ofstream status(config.path + ".material-demand.status.json", std::ios::binary);
    status << "{\n  \"complete\":" << (completed ? "true" : "false")
        << ",\n  \"csvWritten\":" << (csvWritten ? "true" : "false")
        << ",\n  \"rowCapacity\":" << MaterialDemandCaptureData::CAPACITY
        << ",\n  \"requestedInvocations\":" << config.requestedSamples
        << ",\n  \"sampleInvocations\":" << config.samples
        << ",\n  \"warmupInvocations\":" << config.warmup
        << ",\n  \"capturedRows\":" << capture.reserved
        << ",\n  \"finishedRows\":" << capture.finished
        << ",\n  \"incompleteRows\":" << incomplete
        << ",\n  \"droppedRows\":0"
        << ",\n  \"capacityLimited\":" << (capacityLimited ? "true" : "false")
        << ",\n  \"unknownOrdinalRows\":" << unknownOrdinals
        << ",\n  \"identityChangedRows\":" << changedIdentities
        << ",\n  \"activeScopesAtExport\":0,\n  \"sealed\":true\n}\n";
    status.flush();
    status.close();
    if (!csvWritten || !status.good()) {
        std::fprintf(stderr, "MaterialDemandTrace: CSV/status write failed for configured output.\n");
    }
}

/// 現在のスレッドで MaterialDemandTraceScope が何重に入れ子になっているか。thread_local (スレッドごとに別の実体) なので、ロックは要らない。
/// 行の reentryDepth へ写し、「抽出が入れ子で再入したか」を後から分析できるようにする。別スレッドの入れ子とは混ざらない。
thread_local uint64_t s_materialDemandDepth = 0;

}

MaterialDemandTraceScope::MaterialDemandTraceScope(const RenderViewInputs& context)
{
    // 呼ばれるスレッド: ビューの抽出を実行するスレッド。複数のビュー (カメラ・シャドウなど) を別のスレッドで並行して抽出する場合、このコンストラクターは同時に走りうる。
    // 流れ: (1) 設定が無効なら何もしない → (2) ロックの中で行の予約と通し番号の更新 → (3) ロックの外で自分の行 m_row に計測値を書く。
    // 重いシーン走査 (3) をロックの外へ出しているのは、ほかのスレッドを待たせないため。自分の行は予約した本人 (このスコープ) だけが書くので、ロックなしで安全。
    const auto& config = MaterialDemandConfig();
    if (config.path.empty()) {
        return;
    }
    auto& capture = MaterialDemandCapture();
    const auto owner = context.resources.GetInstanceId();
    const auto epoch = context.resources.Lifetime().CurrentEpoch().GetGeneration(); // 診断行へ書く値。照合には使わない。
    const auto frame = context.frameStamp;
    {
        // ここから capture の共有状態 (activeScopes・ordinals・warmed・reserved・sealed) を読み書きするのでロックを取る。
        // 「行の番号 (m_index) を reserved から取って 1 進める」処理が同時に 2 つ走ると同じ番号を取り合って行が上書きされるので、予約は必ずロックの中で行う。
        // 範囲を {} で区切り、ロックを手放してから重い走査へ進む。
        std::lock_guard lock(capture.mutex);
        if (capture.writeStarted) {
            return;
        }
        // 受付を閉じていなければ、このスコープを「動いている」として数える。出力側 (~MaterialDemandCaptureData・デストラクター) は、これが 0 になるまで出力しない。
        // m_tracked は「自分が数えた」印で、デストラクターが 1 回だけ減算するために使う (数えていないスコープが減らさないように)。
        ++capture.activeScopes;
        m_tracked = true;
        ++s_materialDemandDepth;
        uint64_t passOrdinal = 0;
        for (auto& ordinal : capture.ordinals) {
            if (ordinal.owner != 0 && ordinal.owner != owner) {
                continue;
            }
            if (ordinal.owner == 0 || ordinal.epoch != epoch || ordinal.frame != frame) {
                ordinal = {owner, epoch, frame, 0};
            }
            passOrdinal = ++ordinal.value;
            break;
        }
        // ウォームアップ中の呼び出しは行を予約せず捨てる (config.warmup 回までは、起動直後の不安定な呼び出しを測らないために読み飛ばす)。
        // 続く分岐で、まだ締め切っていなければ行を予約する。必要な数 (config.samples) がそろったら sealed を立て、以降の新しいスコープは行を取らない。
        if (capture.warmed < config.warmup) {
            ++capture.warmed;
        }
        else if (!capture.sealed) {
            m_index = capture.reserved++;
            m_row.emplace();
            auto& row = *m_row;
            row.resourceInstanceId = owner;
            row.resourceEpoch = epoch;
            row.resourceFrame = frame;
            row.sceneGeneration = context.scene.GetRenderSceneGeneration();
            row.reentryDepth = s_materialDemandDepth - 1;
            row.passOrdinalWithinResourceFrame = passOrdinal;
            row.ordinalKnown = passOrdinal != 0;
            if (capture.reserved == config.samples) {
                capture.sealed = true;
            }
        }
    }
    // ここからはロックの外。m_row は予約できた本人のスコープだけが持つ行で、ほかのスレッドは触らない (rows への書き戻しはデストラクターがロックの中で行う)。
    // 予約できなかった (ウォームアップ中・締切後の) スコープは、何も計測せず戻る。
    if (!m_row) {
        return;
    }
    auto& row = *m_row;
    row.sceneObjects = context.scene.GameObjectCount();
    row.sceneMeshRenderers = context.scene.GetEntities<MeshRenderer>().size();
    row.sceneSkinnedRenderers = context.scene.GetEntities<SkinnedMeshRenderer>().size();
    row.sceneMaterialComponents = context.scene.GetEntities<MaterialComponent>().size();
    const bool hasProbes = !context.scene.GetEntities<ReflectionProbeComponent>().empty()
        || !context.scene.GetEntities<LightProbeVolumeComponent>().empty();
    if (hasProbes) {
        for (auto& object : context.scene.GameObjects()) {
            ++row.probeCensusObjects;
            if (!object.activeInHierarchy()) {
                continue;
            }
            if (const auto* probe = object.GetComponent<ReflectionProbeComponent>(); probe && probe->enabled
                && probe->CapturesSceneGeometry()) {
                ++row.activeReflectionProbes;
            }
            if (const auto* volume = object.GetComponent<LightProbeVolumeComponent>(); volume && volume->enabled) {
                ++row.activeLightProbeVolumes;
            }
        }
    }
}

MaterialDemandTraceScope::~MaterialDemandTraceScope()
{
    if (!m_tracked) {
        return;
    }
    // 呼ばれるスレッド: コンストラクターと同じスレッド (スコープを抜けるとき)。追跡していなければ何もしない。
    // 流れ: ロックの中で、行の書き戻し・activeScopes の減算・出力の権利取り (writeStarted) を行い、ロックの外でファイルへ書く。
    auto& capture = MaterialDemandCapture();
    bool exportCapture = false;
    {
        // 行の書き戻しと activeScopes の減算を同じロックで行うのは、「行が書き終わった」ことと「動いているスコープが減った」ことを、出力する側が同時に見るため。
        // 減算が先に見えて行の書き戻しが後に見える順序になると、出力側が書き戻し前の古い行を読んでしまう。
        // 出力の権利は、「締め切り済み・動いているスコープが 0・まだ出力していない」を満たした最後のスコープ 1 つだけが得る (writeStarted の判定と代入が同じロックの中なので、2 つのスコープが同時に権利を得ることは無い)。
        std::lock_guard lock(capture.mutex);
        if (m_row) {
            capture.rows[m_index] = *m_row;
            ++capture.finished;
        }
        --capture.activeScopes;
        if (capture.sealed && capture.activeScopes == 0 && !capture.writeStarted) {
            capture.writeStarted = true;
            exportCapture = true;
        }
    }
    // thread_local の深さを戻す。自分のスレッドの値なのでロックは要らない。
    // 出力は重い (ファイル書き込み) ので、ロックの外で行う。ロックを持ったまま書くと、ほかのスレッドが抽出を始められず待たされるため。
    // 出力の権利はすでに自分が取った (exportCapture) ので、手放したあとでも重複して出力されない。
    --s_materialDemandDepth;
    if (exportCapture) {
        WriteMaterialDemandCapture(capture);
    }
}

void MaterialDemandTraceScope::Complete(const RenderViewInputs& context)
{
    if (!m_row) {
        return;
    }
    // 呼ばれるスレッド: コンストラクターと同じスレッド (抽出の終わり)。自分の行 m_row だけを書くのでロックは要らない。
    // 抽出中にリソースの世代・シーンの世代・フレームが変わっていないかを確かめる。変わっていれば、行が途中で別の状態をまたいだ印になる。
    m_row->identityChangedDuringInvocation = m_row->resourceEpoch != context.resources.Lifetime().CurrentEpoch().GetGeneration()
        || m_row->sceneGeneration != context.scene.GetRenderSceneGeneration() || m_row->resourceFrame != context.resources.Lifetime().FrameStamp();
    m_row->complete = 1;
}

void MaterialDemandTraceScope::CountPotential(const material_demand_detail::View& view, const renderer::RenderMeshItem& item,
    const material_demand_detail::Result& result)
{
    // 呼ばれるスレッド: 抽出を実行するスレッド。m_row は自分のスコープの行で、ほかのスレッドは触らない。共有の capture へ書くのはデストラクターだけ。
    if (m_row->syncEligibleItems == 1) {
        m_row->consumerScopeCertified = view.consumerScopeCertified;
    }
    else {
        m_row->consumerScopeCertified = m_row->consumerScopeCertified != 0 && view.consumerScopeCertified;
    }
    if (result.KnownConsumerPotential()) {
        m_row->knownPotentialDeclaredVertices += item.Geometry().vertexCount;
    }
    material_demand_detail::CountPotential(*m_row, result);
}

}
