/// @file    WaterMediumResources.cpp
/// @brief   ビューごとの水中媒質のテーブルとアトラスを、上限つきで準備する (PrepareWaterMediumResources)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterMediumPlan.hpp"
#include <Graphics/Features/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterMediumResources.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderWaterInput.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Core/Logger/Logger.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {
namespace {

void AppendDisabled(std::vector<uint64_t>& disabled, std::unordered_set<uint64_t>& seen, uint64_t key)
{
    // 無効にする水域の鍵 (所有者の識別子) を、重複なく一覧へ足す。
    if (seen.insert(key).second) {
        disabled.push_back(key);
    }
}

void DisableBodies(const std::vector<water_medium::BodyCandidate>& bodies,
                   std::vector<uint64_t>& disabled,
                   std::unordered_set<uint64_t>& seen)
{
    // 候補の水域をすべて無効にする。準備の途中で、全体として使えないと分かったときに使う。
    for (const water_medium::BodyCandidate& body : bodies) {
        AppendDisabled(disabled, seen, body.ownerKey);
    }
}

void ClearPreparedState(RenderWaterState& water, RenderViewResources& viewTargets)
{
    // 前のフレームの水中の媒質の準備結果を、すべて消して初期状態に戻す。
    water.waterMediumPlanned = false;
    water.waterInterfacePlanned = false;
    water.waterOpticalDryTiles = {};
    water.waterMediumQualityLimited = false;
    viewTargets.waterMedium.ClearAll();
}

void ReportDisabledOwners(const RenderViewResources& viewTargets,
                          const ResourceManager& resources,
                          uint64_t sceneGeneration,
                          std::vector<uint64_t> ownerKeys)
{
    // 無効にした水域があることを、警告としてログへ出す。毎フレーム同じ警告で埋まらないよう、前回の内容 (資源管理器・シーンの世代・鍵の一覧) と違うときだけ出す。
    std::sort(ownerKeys.begin(), ownerKeys.end());
    ownerKeys.erase(std::unique(ownerKeys.begin(), ownerKeys.end()), ownerKeys.end());

    // 前回に診断した内容を覚えておく構造体。ビューごとに 1 つ持つ。
    struct DiagnosticState {
        const ResourceManager* resources = nullptr;  ///< 診断の対象の資源管理器 (非所有)。
        uint64_t sceneGeneration = 0;  ///< 診断したシーンの世代。
        std::vector<uint64_t> ownerKeys;  ///< 診断対象の所有者キー。
    };
    // 複数のビューが別々のスレッドから呼ぶことがあるので、mutex で守る。覚える数が 32 を超えたら、今のビュー以外を捨てる。
    static std::mutex diagnosticMutex;
    static std::unordered_map<const RenderViewResources*, DiagnosticState> diagnosticStates;

    bool changed = false;
    {
        const std::lock_guard<std::mutex> lock(diagnosticMutex);
        DiagnosticState& state = diagnosticStates[&viewTargets];
        changed = state.resources != &resources || state.sceneGeneration != sceneGeneration
            || state.ownerKeys != ownerKeys;
        state.resources = &resources;
        state.sceneGeneration = sceneGeneration;
        state.ownerKeys = ownerKeys;
        if (diagnosticStates.size() > 32u) {
            for (auto it = diagnosticStates.begin(); it != diagnosticStates.end();) {
                if (it->first != &viewTargets) {
                    it = diagnosticStates.erase(it);
                }
                else {
                    ++it;
                }
            }
        }
    }
    if (!changed || ownerKeys.empty()) {
        return;
    }

    std::string visibleKeys;
    // ログに出す鍵は最大 16 個まで。それ以上は省略したことを示す。
    constexpr size_t MAXIMUM_LOGGED_KEYS = 16u;
    const size_t visibleCount = (std::min)(ownerKeys.size(), MAXIMUM_LOGGED_KEYS);
    for (size_t index = 0; index < visibleCount; ++index) {
        if (index > 0u) {
            visibleKeys += ",";
        }
        visibleKeys += std::to_string(ownerKeys[index]);
    }
    const size_t omittedCount = ownerKeys.size() - visibleCount;
    FBZZ_LOG_WARN("Water medium disabled %zu owner(s) in scene generation %llu; owner keys: %s%s",
                  ownerKeys.size(), static_cast<unsigned long long>(sceneGeneration),
                  visibleKeys.c_str(), omittedCount > 0u ? " (additional keys omitted)" : "");
}

using namespace water_medium;

/// @brief 準備の途中経過。無効にした水域の鍵の集合を持ち、どこで終わっても報告してから結果を返す。
struct MediumPrep {
    const ViewCore& core;                        ///< このビューの共通部分 (資源・カメラ・描画を許すレイヤー・解像度・シーン入力)。
    const RenderCullingState& culling;           ///< 視錐台で絞るかどうかと、判定ビューの錐台。
    RenderWaterState& water;                     ///< 準備結果 (媒質・界面を使う見込み・乾いたタイル・品質を抑えたか) の書き込み先。
    RenderViewResources& viewTargets;            ///< このビューのアトラス・境界・表のプール。
    std::unordered_set<uint64_t> disabledKeys;   ///< すでに無効にした水域の鍵 (重複を避けるため)。

    /// 水域 1 つを無効にする。
    void Disable(uint64_t key)
    {
        AppendDisabled(viewTargets.waterMedium.disabledOwnerKeys, disabledKeys, key);
    }

    /// 候補の水域をすべて無効にする。
    void DisableAll(const std::vector<BodyCandidate>& bodies)
    {
        DisableBodies(bodies, viewTargets.waterMedium.disabledOwnerKeys, disabledKeys);
    }

    /// 無効にした水域を報告してから、結果を返す。
    bool Finish(bool prepared) const
    {
        const auto& renderInputs = core.PassInputs().renderInputs;
        ReportDisabledOwners(viewTargets, core.Resources(), renderInputs ? renderInputs->sceneGeneration : 0u,
            viewTargets.waterMedium.disabledOwnerKeys);
        return prepared;
    }

    /// 表の準備に失敗したとき、水域の情報を捨てて全部を無効にし、false を返す。
    bool FailTable(const std::vector<BodyCandidate>& bodies)
    {
        viewTargets.waterMedium.bodies.clear();
        DisableAll(bodies);
        return Finish(false);
    }
};

/// @brief 水面ごとに、媒質の候補にするか判断して集める。
/// 現在のビューに属さない水面、光学・コースティクス・排除領域のどれも使わない水面は、飛ばす。
/// 同じ所有者の鍵が複数の水面にあると、どれがどれか決められないので、鍵が重複した水域は、すべて無効にする。
std::vector<BodyCandidate> CollectBodyCandidates(MediumPrep& prep)
{
    const auto& water = prep.core.PassInputs().renderInputs->View().water;
    std::vector<BodyCandidate> bodies;
    bodies.reserve((std::min)(water.size(), static_cast<size_t>(MAXIMUM_BODIES)));
    std::unordered_set<uint64_t> duplicateKeys;
    std::unordered_set<uint64_t> seenKeys;
    for (size_t inputIndex = 0; inputIndex < water.size(); ++inputIndex) {
        const RenderWaterInput& input = water[inputIndex];
        const WaterMediumInput& medium = input.medium;
        // 隠れている別名 (同じ鍵の水面) が、見えている水域を無効にしてしまわないよう、ビューに入らない水面は、鍵の重複の判定より先に飛ばす。
        if (input.layer >= 32u || (prep.core.CullingMask() & (1u << input.layer)) == 0u) {
            continue;
        }
        if (!medium.opticalEnabled && !medium.causticsEnabled && medium.exclusions.empty()) {
            continue;
        }
        if (!seenKeys.insert(medium.stableOwnerKey).second) {
            duplicateKeys.insert(medium.stableOwnerKey);
        }
        if (inputIndex > std::numeric_limits<uint32_t>::max() || !HasValidSource(input)) {
            prep.Disable(medium.stableOwnerKey);
            continue;
        }
        bodies.push_back({ static_cast<uint32_t>(inputIndex), medium.stableOwnerKey, medium.priority, &medium, {} });
        bodies.back().variableDepth = input.constants.terrainInfoParams.x > 0.5f && !medium.depthIsUniform;
        // 符号付きの 16 ビット正規化の値で水深を保存すると、水深の範囲の 2 倍に広がる。その半ステップは、範囲を 65535 で割った値になる。
        bodies.back().depthQuantization = (std::max)(input.constants.terrainInfoParams.y, 0.0f) / 65535.0f;
    }
    std::erase_if(bodies, [&](const BodyCandidate& body) {
        if (!duplicateKeys.contains(body.ownerKey)) {
            return false;
        }
        prep.Disable(body.ownerKey);
        return true;
    });
    return bodies;
}

/// @brief 遠方の海の水域について、描く範囲 (水平線の矩形) をワールド空間の箱 (XZ) に変換して body.bounds へ入れる。変換できなければ false。
bool ResolveHorizonBounds(const Camera& camera, const RenderWaterInput& input, float horizontalMargin, BodyCandidate& body)
{
    math::Vector2 localMinimum, localMaximum;
    if (!ResolveWaterHorizonRectangle(input, camera, localMinimum, localMaximum)) {
        return false;
    }
    body.bounds = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
        std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
    for (float x : {localMinimum.x, localMaximum.x}) {
        for (float z : {localMinimum.y, localMaximum.y}) {
            const auto world = input.constants.worldMatrix * math::Vector4{x, 0.0f, z, 1.0f};
            body.bounds.x = (std::min)(body.bounds.x, world.x - horizontalMargin);
            body.bounds.y = (std::min)(body.bounds.y, world.z - horizontalMargin);
            body.bounds.z = (std::max)(body.bounds.z, world.x + horizontalMargin);
            body.bounds.w = (std::max)(body.bounds.w, world.z + horizontalMargin);
        }
    }
    return true;
}

/// @brief 水域ごとに、見える範囲へ絞り込む。見えない水域は飛ばし、準備に失敗した水域は無効にする。
/// 遠方の海は、描く範囲をワールド空間の箱へ変換し、通常の水域は、カメラと光の届く範囲で絞る。
std::vector<BodyCandidate> FilterVisibleBodies(MediumPrep& prep, std::vector<BodyCandidate>& bodies,
    const math::Frustum& frustum, const math::Vector4& viewBounds)
{
    std::vector<BodyCandidate> visible;
    visible.reserve(bodies.size());
    for (BodyCandidate& body : bodies) {
        const RenderWaterInput& input = prep.core.PassInputs().renderInputs->View().water[body.inputIndex];
        body.horizon = input.farOceanEnabled && input.medium.analyticRectangle;
        if (!body.horizon && prep.culling.frustumCullingEnabled && !IsVisibleInFrustum(input, frustum)) {
            continue;
        }
        const float horizontalMargin = IsFinite(input.margin.horizontal)
            ? (std::max)(input.margin.horizontal, 0.0f) : 0.0f;
        if (body.horizon) {
            if (!ResolveHorizonBounds(prep.core.GetCamera(), input, horizontalMargin, body)) {
                prep.Disable(body.ownerKey);
                continue;
            }
        } else if (!ClipToViewAndLightRange(*body.medium, viewBounds, horizontalMargin, body.bounds)) {
            continue;
        }
        if (!body.BuildQueryBounds(input) || !body.GatherRelevantFeatures()) {
            prep.Disable(body.ownerKey);
            continue;
        }
        visible.push_back(body);
    }
    return visible;
}

/// @brief 水域を、優先度の高い順 (同じなら鍵の順) に並べる。数が上限を超えたら、優先度の低い水域を無効にして、上限に切り詰める。
void SortAndLimitBodies(MediumPrep& prep, std::vector<BodyCandidate>& bodies)
{
    std::sort(bodies.begin(), bodies.end(), [](const BodyCandidate& left, const BodyCandidate& right) {
        if (left.priority != right.priority) {
            return left.priority > right.priority;
        }
        return left.ownerKey < right.ownerKey;
    });
    if (bodies.size() <= MAXIMUM_BODIES) {
        return;
    }
    for (size_t i = MAXIMUM_BODIES; i < bodies.size(); ++i) {
        prep.Disable(bodies[i].ownerKey);
    }
    bodies.resize(MAXIMUM_BODIES);
}

/// @brief GPU の表の大きさを測る。上限の行数を超えるときは、末尾の水域から無効にして、収まるまで減らす。収まらなければ 0 を返す。
uint64_t FitTableRows(MediumPrep& prep, std::vector<BodyCandidate>& bodies, TableLayout& layout)
{
    uint64_t rowCount = layout.Measure(bodies);
    while (!bodies.empty() && rowCount > MAXIMUM_TABLE_ROWS) {
        prep.Disable(bodies.back().ownerKey);
        bodies.pop_back();
        rowCount = bodies.empty() ? 0u : layout.Measure(bodies);
    }
    if (bodies.empty() || rowCount > MAXIMUM_TABLE_ROWS) {
        return 0u;
    }
    return rowCount;
}

/// @brief 画面のタイルごとに、水中の媒質が影響するかを求める。影響しない (乾いた) タイルは、ビットの否定で表し、後のシェーダーが計算を省くために使う。
void BuildDryTiles(const ViewCore& core, RenderWaterState& water, const std::vector<BodyCandidate>& bodies)
{
    ScreenTileRows screenTiles{};
    if (!BuildScreenTileRows(core.GetCamera(), core.Layout(), bodies, screenTiles)) {
        return;
    }
    for (size_t word = 0; word < water.waterOpticalDryTiles.size(); ++word) {
        const uint32_t wet = static_cast<uint32_t>(screenTiles[word * 2])
            | (static_cast<uint32_t>(screenTiles[word * 2 + 1]) << 16u);
        water.waterOpticalDryTiles[word] = ~wet;
    }
}

/// @brief 表を詰めてバッファへ書き、結果を水の状態とビューの資源へ公開する。失敗したら水域を無効にして false を返す (報告まで済ませる)。
/// @param[in,out] prep 準備の途中経過。
/// @param[in] bodies 水域の候補 (上限に収まったもの)。
/// @param[in] layout 表の配置 (Measure 済み)。
bool UploadTableAndPublish(MediumPrep& prep, const std::vector<BodyCandidate>& bodies, TableLayout& layout)
{
    ResourceManager& resources = prep.core.Resources();
    WaterMediumViewData& medium = prep.viewTargets.waterMedium;
    // アトラスのタイルの解像度を決めて、表に詰める。表のバッファをプールから借りて、内容を書き込む。
    const uint32_t tileResolution = TableLayout::ChooseTileResolution(static_cast<uint32_t>(bodies.size()));
    std::vector<math::Vector4> rows;
    if (!layout.Pack(bodies, tileResolution, rows, medium.bodies)) {
        return prep.FailTable(bodies);
    }
    const ResourceHandle<StructuredBufferTag> table = prep.viewTargets.waterMediumTablePool.Acquire(
        resources, rows.size(), static_cast<uint32_t>(sizeof(math::Vector4)));
    if (!table.IsValid()) {
        return prep.FailTable(bodies);
    }
    resources.Update(table, rows.data(), rows.size() * sizeof(math::Vector4));
    if (!resources.Get(table)) {
        return prep.FailTable(bodies);
    }
    medium.table = table;
    BuildDryTiles(prep.core, prep.water, bodies);
    medium.bodyCount = static_cast<uint32_t>(bodies.size());
    medium.tileResolution = tileResolution;
    // タイルの解像度が最大より低くなったとき (水域が多い) は、品質が下がったことを記録し、その水域の鍵も控える。
    prep.water.waterMediumQualityLimited = tileResolution < MAXIMUM_TILE_RESOLUTION;
    if (prep.water.waterMediumQualityLimited) {
        medium.qualityLimitedOwnerKeys.reserve(bodies.size());
        for (const BodyCandidate& body : bodies) {
            medium.qualityLimitedOwnerKeys.push_back(body.ownerKey);
        }
    }
    return true;
}

/// @brief シェーダーと PSO がそろっているか確かめ、アトラスと境界のテクスチャを用意する。形式は RGBA32F (各チャンネルが 32 ビット浮動小数)。
bool EnsureMediumTargets(const ViewCore& core, RenderViewResources& viewTargets)
{
    ResourceManager& resources = core.Resources();
    if (!WaterMediumPipelineResourcesReady(resources)) {
        return false;
    }
    const RenderTargetDesc targetDesc{ 1u, Format::RGBA32F, true, true };
    const RenderViewLayout& layout = core.Layout();
    viewTargets.waterMediumAtlasRT.Ensure(resources, ATLAS_RESOLUTION, ATLAS_RESOLUTION, targetDesc);
    viewTargets.waterInterfaceRT.Ensure(resources, layout.width, layout.height, targetDesc);
    return viewTargets.waterMediumAtlasRT.IsValid() && viewTargets.waterInterfaceRT.IsValid();
}

} // namespace

bool PrepareWaterMediumResources(const ViewCore& core, const RenderCullingState& culling, RenderWaterState& water,
    RenderViewResources& viewTargets)
{
    // フレームの描画準備で、水中の媒質 (水の濁り・吸収・コースティクス) の描画に必要な資源を作る。成功したら真を返す。
    // 水域の候補を集め、見えるものだけに絞り、表 (GPU バッファ) とアトラス・境界のテクスチャを用意する。どこかで失敗したら、該当する水域を無効にして、媒質の描画を使わない。
    ClearPreparedState(water, viewTargets);
    MediumPrep prep{core, culling, water, viewTargets, {}};
    const Camera& camera = core.GetCamera();
    if (!core.PassInputs().renderInputs || core.Layout().width == 0u || core.Layout().height == 0u) {
        return prep.Finish(false);
    }
    std::vector<BodyCandidate> bodies = CollectBodyCandidates(prep);
    if (bodies.empty()) {
        return prep.Finish(false);
    }
    // 判定ビューの視錐台とカメラの水平の範囲を用意する。作れなければ、水域をすべて無効にして終わる。
    // 判定ビューを組み立てていない入力 (テストなど) では、描くカメラから錐台を作る。
    math::Frustum generatedFrustum;
    const math::Frustum* frustum = culling.cullingView.frustum ? &*culling.cullingView.frustum : nullptr;
    if (!frustum) {
        generatedFrustum = math::Frustum::FromViewProjection(camera.GetGpuViewProjection());
        frustum = &generatedFrustum;
    }
    math::Vector4 viewBounds;
    if (!ComputeCameraXZBounds(camera, viewBounds)) {
        prep.DisableAll(bodies);
        return prep.Finish(false);
    }
    bodies = FilterVisibleBodies(prep, bodies, *frustum, viewBounds);
    if (bodies.empty()) {
        return prep.Finish(false);
    }
    SortAndLimitBodies(prep, bodies);
    if (!EnsureMediumTargets(core, viewTargets)) {
        prep.DisableAll(bodies);
        return prep.Finish(false);
    }
    TableLayout layout;
    if (FitTableRows(prep, bodies, layout) == 0u) {
        return prep.Finish(false);
    }
    if (!UploadTableAndPublish(prep, bodies, layout)) {
        return false;
    }
    // 準備が完了したので、媒質と境界の描画を行う計画を有効にする。
    water.waterMediumPlanned = true;
    water.waterInterfacePlanned = true;
    return prep.Finish(true);
}

} // namespace fbzz::renderer
