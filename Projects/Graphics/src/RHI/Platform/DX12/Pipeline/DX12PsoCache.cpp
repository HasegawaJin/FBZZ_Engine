/// @file    DX12PsoCache.cpp
/// @brief   描画状態別 PSO の鍵・表の引き当てと先回り (ワーカーでの作成と描画スレッドでの引き当て)。作成・ルートシグネチャ・記録は別のファイル。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12PsoCache.hpp"

#include "../DX12Context.hpp"
#include "DX12Shader.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <array>
#include <chrono>
#include <cstdio>
#include <d3dcompiler.h>
#include <initializer_list>
#include <optional>
#include <utility>

namespace fbzz::renderer {

// PSO キャッシュのキーのハッシュ値。シフト量を項目ごとに変えて、各項目が同じビットに重ならないようにしている。
size_t DX12PsoCache::KeyHash::operator()(const Key& key) const
{
    size_t hash = std::hash<uint64_t>{}(key.shaderIdentity);
    hash ^= static_cast<size_t>(key.rasterizer) << 3;
    hash ^= static_cast<size_t>(key.blend) << 7;
    hash ^= static_cast<size_t>(key.depth) << 11;
    hash ^= static_cast<size_t>(key.topology) << 15;
    hash ^= static_cast<size_t>(key.renderTargetFormat) << 19;
    hash ^= static_cast<size_t>(key.renderTargetCount) << 25;
    hash ^= static_cast<size_t>(key.reversedZ) << 30;
    hash ^= std::hash<int32_t>{}(key.depthBias) * 31u;
    hash ^= std::hash<float>{}(key.depthBiasSlope) * 131u;
    hash ^= static_cast<size_t>(key.stencil) * 193u;
    hash ^= static_cast<size_t>(key.withStencil) * 389u;
    return hash;
}

// キャッシュを使える状態にする。ルートシグネチャ (シェーダーに渡す引数の並びを GPU に教える表) を描画用とコンピュート用の 2 種類作る。
// bindlessEnabled は、シェーダーがディスクリプターヒープを番号で直接引けるようにするかどうか。
bool DX12PsoCache::Initialize(ID3D12Device* device, bool bindlessEnabled)
{
    if (!device) {
        return false;
    }
    m_device = device;
    m_bindlessEnabled = bindlessEnabled;
    if (!CreateRootSignature() || !CreateComputeRootSignature()) {
        return false;
    }
    CreateIndexedInstanceOffsetCommandSignature();
    m_cancelPrewarm = false;
    // 先回りの作成を受け持つワーカーを起こす。ルートシグネチャが揃ってからでないと、ジョブが空のシグネチャで作ってしまう。
    m_workers.Start(PipelineCompileWorkers::DefaultThreadCount());
    return true;
}

// 作った PSO・ルートシグネチャ・デバイス参照をすべて手放す。
void DX12PsoCache::Shutdown()
{
    // ファイルから読んだまま始まっていない作成は飛ばし、積まれた作成を済ませてからワーカーを止める。ジョブはデバイスとルートシグネチャを使うので、それらより先に止める。
    m_cancelPrewarm = true;
    m_workers.Stop();
    // ワーカーが作り終えた分まで記録に入ってから書く。
    SavePersistentFile();
    ClearPipelines();
    m_indexedInstanceOffsetCommandSignature.Reset();
    m_computeRootSignature.Reset();
    m_rootSignature.Reset();
    m_device.Reset();
}

// 作成済みの PSO (描画・メッシュ・コンピュート) をすべて捨てる。シェーダーを読み込み直したときなどに呼ぶ。
void DX12PsoCache::ClearPipelines()
{
    // 表の Clear は作成中が無くなるまで待つ。ワーカーが作り終える前に捨てると、待っている描画が古い PSO を受け取る。
    m_graphicsTable.Clear();
    m_meshTable.Clear();
    m_readyGraphics.clear();
    m_readyMesh.clear();
    m_computeCache.clear();
}

/// @brief PSO を探すためのキーを作る。シェーダー・描画状態・出力形式など、PSO の中身が変わる要素をすべて含める。
/// @note シェーダーは中身のハッシュで指す。起動をまたいでも同じ値になるので、ファイルから作った PSO と描画の鍵が一致する。
DX12PsoCache::Key DX12PsoCache::MakeKey(uint64_t shaderHash, const GraphicsPipelineInputs& inputs)
{
    const PipelineStateDesc& state = inputs.state;
    return Key{shaderHash, state.rasterizer, state.blend, state.depth, inputs.topology,
               inputs.renderTargetFormat, inputs.renderTargetCount, inputs.reversedZ,
               state.depthBias, state.depthBiasSlope, inputs.withStencil, state.stencil};
}

/// メッシュシェーダー用か通常用かで、PSO を記録する表を切り替える。
DX12PsoCache::Table& DX12PsoCache::TableFor(bool meshShader)
{
    return meshShader ? m_meshTable : m_graphicsTable;
}

/// 入力に応じて、メッシュ版か通常版の PSO を作る。
bool DX12PsoCache::BuildPipeline(const DX12ShaderSnapshot& shader, const GraphicsPipelineInputs& inputs, PipelineHandle& out) const
{
    out = inputs.meshShader ? BuildMeshPipeline(shader, inputs) : BuildGraphicsPipeline(shader, inputs);
    return out.Get() != nullptr;
}

/// これから描く PSO の作成をワーカーで始める。描画スレッドが引くころには作り終えていることを狙う。
void DX12PsoCache::Precompile(const GraphicsPipelineInputs& inputs)
{
    if (!inputs.shader || !m_device) {
        return;
    }

    // 鍵を予約できたときだけ作る。作成中・作成済み・失敗済みの鍵は、使った印だけ付ける (ファイルから先に作った PSO もここで印が付く)。
    const Key key = MakeKey(inputs.shader->GetContentHash(), inputs);
    Table& table = TableFor(inputs.meshShader);
    if (!table.Reserve(key)) {
        MarkUsed(key, inputs.meshShader);
        return;
    }

    // ワーカーへはシェーダーの中身の複製を渡す。呼び出し元が戻った後にシェーダーが差し替わっても、作成は壊れない。
    GraphicsPipelineInputs job = inputs;
    job.shader = nullptr;
    auto shader = std::make_shared<const DX12ShaderSnapshot>(DX12ShaderSnapshot::From(*inputs.shader));
    m_workers.Enqueue([this, &table, key, job, shader = std::move(shader)] {
        PipelineHandle created;
        const bool succeeded = BuildPipeline(*shader, job, created);
        if (succeeded) {
            Remember(key, job, shader);
        }
        table.Complete(key, succeeded, std::move(created));
    });
}

/// 今どのパスを実行中かを覚えておく (描画スレッドでその場で作ったときの警告にパス名を出すため)。
void DX12PsoCache::SetDiagnosticPassName(std::string_view name)
{
    m_diagnosticPassName.assign(name);
}

/// 先回りが間に合わず、描画スレッドでその場で作った PSO の総数を返す。
uint64_t DX12PsoCache::GetLateBuildCount() const
{
    return m_lateBuildTotal;
}

const std::map<std::string, uint32_t>& DX12PsoCache::GetLateBuildsByPass() const
{
    return m_lateBuildsByPass;
}

void DX12PsoCache::ResetLateBuildStats()
{
    m_lateBuildTotal = 0;
    m_lateBuildsByPass.clear();
}

/// 描画スレッドで PSO を引く。完成済みは描画スレッドの写しから錠なしで引き、無ければ表を引く (作成中なら待ち、誰も作っていなければその場で作る)。
/// @note 使った印は、その場で作ったときと待ったときだけ付ける。毎描画で記録の錠を取らないため。
/// @note 先回りの経路を通る描画は Precompile で印が付くので、ここで漏れるのは経路の外の描画が先に作られた PSO を引いた場合だけ。
ID3D12PipelineState* DX12PsoCache::GetOrCreate(const GraphicsPipelineInputs& inputs)
{
    if (!inputs.shader || !m_device) {
        return nullptr;
    }
    const Key key = MakeKey(inputs.shader->GetContentHash(), inputs);
    auto& ready = inputs.meshShader ? m_readyMesh : m_readyGraphics;
    if (const auto found = ready.find(key); found != ready.end()) {
        return found->second;
    }

    double buildMilliseconds = 0.0;
    SharedShader builtShader;
    const auto result = TableFor(inputs.meshShader).Acquire(key, [this, &inputs, &builtShader, &buildMilliseconds](PipelineHandle& out) {
        const auto started = std::chrono::steady_clock::now();
        builtShader = std::make_shared<const DX12ShaderSnapshot>(DX12ShaderSnapshot::From(*inputs.shader));
        const bool succeeded = BuildPipeline(*builtShader, inputs, out);
        buildMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        return succeeded;
    });
    if (result.builtHere) {
        ReportLateBuild(inputs, buildMilliseconds);
        if (result.ready) {
            Remember(key, inputs, builtShader);
        }
    } else if (result.waited && result.ready) {
        MarkUsed(key, inputs.meshShader);
    }
    if (!result.ready) {
        return nullptr;
    }
    // 表が参照を持ち続けるので、写しに置く生のポインターは ClearPipelines まで有効。
    ready.emplace(key, result.pipeline.Get());
    return result.pipeline.Get();
}

void DX12PsoCache::ReportLateBuild(const GraphicsPipelineInputs& inputs, double milliseconds)
{
    // 先回りの作成が届かなかった描画を数える。パスの外 (撮影・プレビューなど) で作った分は数えない。
    if (m_diagnosticPassName.empty()) {
        return;
    }
    ++m_lateBuildTotal;
    ++m_lateBuildsByPass[m_diagnosticPassName];

    // 鍵の中身をパスと鍵の組ごとに 1 回だけ出す。先回りの経路 (ThreadedRenderer::Submit) を通らない描画を探す手がかりにする。
    const std::string shaderPath = inputs.shader->GetPath();
    std::array<char, 192> state{};
    std::snprintf(state.data(), state.size(),
                  "raster=%d blend=%d depth=%d bias=%d/%g stencil=%d topology=%d rtFormat=%u rtCount=%u reversedZ=%d withStencil=%d mesh=%d",
                  static_cast<int>(inputs.state.rasterizer), static_cast<int>(inputs.state.blend),
                  static_cast<int>(inputs.state.depth), inputs.state.depthBias, inputs.state.depthBiasSlope,
                  static_cast<int>(inputs.state.stencil), static_cast<int>(inputs.topology),
                  static_cast<unsigned>(inputs.renderTargetFormat), inputs.renderTargetCount,
                  inputs.reversedZ ? 1 : 0, inputs.withStencil ? 1 : 0, inputs.meshShader ? 1 : 0);
    if (m_lateBuildWarnings.First(m_diagnosticPassName + "|" + shaderPath + "|" + state.data())) {
        FBZZ_LOG_WARN("DX12PsoCache: pass %s compiled a PSO on the render thread in %.1f ms (shader=%s %s). It was not precompiled (Docs/design/graphics-library.md)",
                      m_diagnosticPassName.c_str(), milliseconds, shaderPath.c_str(), state.data());
    }
}

// コンピュートシェーダー用の PSO を取得 (なければ作成) する。コンピュートは描画状態を持たないので、キーはシェーダーだけ。
ID3D12PipelineState* DX12PsoCache::GetOrCreateCompute(const DX12Shader& shader)
{
    const uint64_t identity = shader.GetCacheIdentity();
    if (const auto found = m_computeCache.find(identity); found != m_computeCache.end()) {
        return found->second.Get();
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = m_computeRootSignature.Get();
    desc.CS = shader.GetComputeBytecode();
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso;
    if (FAILED(m_device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso)))) {
        FBZZ_LOG_ERROR("DX12PsoCache: failed to create the compute PSO: %s", shader.GetPath().c_str());
        return nullptr;
    }
    ID3D12PipelineState* result = pso.Get();
    m_computeCache.emplace(identity, std::move(pso));
    FBZZ_LOG_DEBUG("DX12PsoCache: created compute PSO [%s]", shader.GetPath().c_str());
    return result;
}


} // namespace fbzz::renderer
