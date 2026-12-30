/// @file    DX12PsoCacheBuild.cpp
/// @brief   Graphics PSO とメッシュシェーダー PSO の記述の組み立てと作成 (ブレンド・ラスタライザー・深度ステンシルの翻訳)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12PsoCache.hpp"

#include "../DX12Context.hpp"
#include "../DX12DeviceRemovedReport.hpp"
#include "../DX12ObjectNaming.hpp"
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

namespace {

/// @brief 複製したバイトコードを D3D12 の記述へ渡す形にする。空なら未指定 (nullptr, 0)。
D3D12_SHADER_BYTECODE Bytecode(const std::vector<uint8_t>& blob)
{
    return D3D12_SHADER_BYTECODE{blob.empty() ? nullptr : blob.data(), blob.size()};
}

/// @brief BlendFactor を D3D12_BLEND へ翻訳する。ブレンド係数の一覧はここ以外に持たない。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_blend (D3D12_BLEND)
// ブレンド (描き込む色を、すでにある色と混ぜる処理) の係数を D3D12 の値へ変換する。
constexpr D3D12_BLEND ToD3D12Blend(BlendFactor factor)
{
    switch (factor) {
    case BlendFactor::ONE:
        return D3D12_BLEND_ONE;
    case BlendFactor::SRC_ALPHA:
        return D3D12_BLEND_SRC_ALPHA;
    case BlendFactor::INV_SRC_ALPHA:
        return D3D12_BLEND_INV_SRC_ALPHA;
    }
    return D3D12_BLEND_ONE;
}
template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, typename Value>
struct alignas(void*) MeshPipelineSubobject {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = Type;
    Value value{};
};

/// @brief 深度テストに失敗した閉じた体積の出入りを数え、影内の照明を描いた画素は 0 に戻す。
/// @see https://learn.microsoft.com/windows/win32/api/d3d12/ns-d3d12-d3d12_depth_stencilop_desc D3D12_DEPTH_STENCILOP_DESC
// ステンシルバッファ (画素ごとの小さな整数。影の領域を数えるなどに使う) の設定を決める。
// OFF は使わない、COUNT_DEPTH_FAIL は影の体積の出入りを数える、SHADE_NONZERO は数が 0 でない画素だけを照らしてから 0 に戻す。
void ConfigureStencil(D3D12_DEPTH_STENCIL_DESC& depth, StencilMode mode)
{
    // 既定では何もしない (KEEP) 設定にして、ALWAYS で常に通す。モードごとに必要な部分だけを上書きする。
    depth.StencilEnable = mode != StencilMode::OFF;
    depth.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    depth.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    depth.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                       D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
    depth.BackFace = depth.FrontFace;
    // 深度テストに失敗した (体積の裏に隠れた) とき、表の面では -1、裏の面では +1 する。0 でない画素は影の体積の内側にある。
    if (mode == StencilMode::COUNT_DEPTH_FAIL) {
        depth.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_DECR;
        depth.BackFace.StencilDepthFailOp = D3D12_STENCIL_OP_INCR;
    }
    // ステンシルが 0 でない画素だけを描き、描いたら 0 に戻して次の光源のために片づける。
    if (mode == StencilMode::SHADE_NONZERO) {
        depth.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_NOT_EQUAL;
        depth.FrontFace.StencilPassOp = D3D12_STENCIL_OP_ZERO;
        depth.BackFace = depth.FrontFace;
    }
}

/// @brief ラスタライザー (三角形を画素へ変換する段) の設定。塗りつぶすか、枠線だけか (FillMode)、どちらの面を捨てるか (CullMode) を決める。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_rasterizer_desc FillMode と CullMode は独立した状態。
void ConfigureRasterizer(D3D12_RASTERIZER_DESC& rasterizer, const PipelineStateDesc& state, bool reversedZ)
{
    const bool wireframe = state.rasterizer == RasterizerMode::WIREFRAME || state.rasterizer == RasterizerMode::WIREFRAME_NOCULL;
    const bool noCull = state.rasterizer == RasterizerMode::SOLID_NOCULL || state.rasterizer == RasterizerMode::WIREFRAME_NOCULL;
    rasterizer.FillMode = wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    rasterizer.CullMode = noCull ? D3D12_CULL_MODE_NONE
        : state.rasterizer == RasterizerMode::SOLID_FRONT_CULL ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK;
    // 表の面は時計回りの頂点順とする。
    rasterizer.FrontCounterClockwise = FALSE;
    // 深度クリップ (近くと遠くの面で図形を切り取る) は、影の体積を数える描画 (COUNT_DEPTH_FAIL) では切る。体積の端が面で切れると数え間違うため。
    rasterizer.DepthClipEnable = state.stencil != StencilMode::COUNT_DEPTH_FAIL;
    // PipelineStateDesc のバイアスは «正で手前»。手前ほど深度が大きい Reversed-Z ではそのまま、通常の Z では符号を裏返す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_rasterizer_desc (D3D12_RASTERIZER_DESC)
    rasterizer.DepthBias = reversedZ ? state.depthBias : -state.depthBias;
    rasterizer.SlopeScaledDepthBias = reversedZ ? state.depthBiasSlope : -state.depthBiasSlope;
}

/// @brief ピクセルシェーダーを付けずに、深度だけを書く PSO か。
/// @param[in] depth 深度の扱い。
/// @param[in] renderTargetCount 色の面の数。
/// @note DEPTH_WRITE_NO_PS は深度専用の描画先でだけ効く。色の面がある描画先では、ふつうの描画になる。
bool WritesDepthOnly(DepthMode depth, uint32_t renderTargetCount)
{
    return depth == DepthMode::DEPTH_PREPASS || (depth == DepthMode::DEPTH_WRITE_NO_PS && renderTargetCount == 0);
}

/// @brief 色の面への書き込みを許す成分。
/// @note ピクセルシェーダーの無い描画が色の面へ書く値は決まっていないので、深度だけを書く描画では全成分を止める。
UINT8 ColorWriteMask(const PipelineStateDesc& state)
{
    const bool colorless = state.stencil == StencilMode::COUNT_DEPTH_FAIL || state.depth == DepthMode::DEPTH_PREPASS;
    return colorless ? UINT8{0} : static_cast<UINT8>(D3D12_COLOR_WRITE_ENABLE_ALL);
}

/// @brief 深度テストと深度の書き込み、ステンシルの設定を決める。
/// Reversed-Z の RT では手前ほど深度が大きいので比較を裏返す。DepthMode は «手前が勝つ» の意味で書く。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_comparison_func (D3D12_COMPARISON_FUNC)
void ConfigureDepthStencil(D3D12_DEPTH_STENCIL_DESC& depth, const PipelineStateDesc& state, bool reversedZ)
{
    depth.DepthEnable = state.depth != DepthMode::DEPTH_OFF;
    const bool writes = state.depth == DepthMode::DEPTH_ON || state.depth == DepthMode::DEPTH_WRITE_NO_PS
        || state.depth == DepthMode::DEPTH_PREPASS;
    depth.DepthWriteMask = writes ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    const bool sky = state.depth == DepthMode::DEPTH_SKY;
    if (reversedZ) {
        depth.DepthFunc = sky ? D3D12_COMPARISON_FUNC_GREATER_EQUAL : D3D12_COMPARISON_FUNC_GREATER;
    } else {
        depth.DepthFunc = sky ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_LESS;
    }
    ConfigureStencil(depth, state.stencil);
}

// メッシュシェーダー用の PSO を作るためのストリーム。メッシュシェーダー (頂点シェーダーの代わりにメッシュレット単位で頂点と三角形を生成するシェーダー) の PSO は、固定の構造体ではなく「種類札付きの部品 (サブオブジェクト) の並び」で渡す決まり。
struct alignas(void*) MeshPipelineStream {
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> rootSignature;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> meshShader;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> pixelShader;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> blend;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sampleMask;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> rasterizer;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> depthStencil;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY,
        D3D12_PRIMITIVE_TOPOLOGY_TYPE> primitiveTopology;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> renderTargets;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> depthFormat;
    MeshPipelineSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> sampleDesc;
};
} // namespace

/// 描画用の PSO (パイプラインステートオブジェクト: シェーダー・ブレンド・深度・ラスタライザーなど描画方法の設定一式をまとめて GPU 向けに作ったもの) を作る。
/// 作成は重い処理なので、多くはワーカーが先回りで呼び (Precompile)、できたものはキャッシュされる。任意のスレッドから呼べる。
DX12PsoCache::PipelineHandle DX12PsoCache::BuildGraphicsPipeline(const DX12ShaderSnapshot& shader,
                                                                  const GraphicsPipelineInputs& inputs) const
{
    const PipelineStateDesc& state = inputs.state;
    const PrimitiveTopology topology = inputs.topology;
    const DXGI_FORMAT renderTargetFormat = inputs.renderTargetFormat;
    const uint32_t renderTargetCount = inputs.renderTargetCount;
    const bool reversedZ = inputs.reversedZ;
    const bool withStencil = inputs.withStencil;

    // どのルートシグネチャとシェーダーで描くかを指定する。深度だけを書く描画 (レンダーターゲット無し) ではピクセルシェーダーは要らない。
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = m_rootSignature.Get();
    desc.VS = Bytecode(shader.vertex);
    if (!WritesDepthOnly(state.depth, renderTargetCount)) {
        desc.PS = Bytecode(shader.pixel);
    }
    // 頂点の並び (位置・法線・UV など) をシェーダー側の宣言から得て、入力レイアウトとして渡す。意味名は複製の文字列を指し直す。
    std::vector<D3D12_INPUT_ELEMENT_DESC> input = shader.inputLayout;
    for (size_t index = 0; index < input.size(); ++index) {
        input[index].SemanticName = shader.semanticNames[index].c_str();
    }
    desc.InputLayout = {input.data(), static_cast<UINT>(input.size())};
    // MSAA (ギザギザを減らすための複数サンプル) は使わない (サンプル数 1) ので、マスクは全ビット有効にする。
    desc.SampleMask = UINT_MAX;
    desc.SampleDesc.Count = 1;
    // 描き込み先 (レンダーターゲット) の数と形式。複数枚ある (MRT) ときは、枚数ごとに別々のブレンド設定を許す。
    desc.NumRenderTargets = renderTargetCount;
    desc.BlendState.IndependentBlendEnable = renderTargetCount > 1;
    for (uint32_t index = 0; index < renderTargetCount; ++index) {
        desc.RTVFormats[index] = renderTargetFormat;
    }
    // 深度バッファの形式。ステンシルも使うなら 32 ビット深度 + 8 ビットステンシルの形式にする。
    desc.DSVFormat = withStencil ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DX12SwapChain::DEPTH_FORMAT;
    // プリミティブ (描く図形) の種類は、線か三角形か。
    desc.PrimitiveTopologyType = topology == PrimitiveTopology::LINE_LIST
        ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_index_buffer_strip_cut_value D3D12_INDEX_BUFFER_STRIP_CUT_VALUE.
    // 三角形ストリップ (頂点を使い回して三角形をつなげる形式) では、インデックスが 0xFFFFFFFF のとき「ここで一度切る」と扱う設定。
    if (topology == PrimitiveTopology::TRIANGLE_STRIP) {
        desc.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF;
    }

    // ラスタライザー (三角形を画素へ変換する段) の設定。
    ConfigureRasterizer(desc.RasterizerState, state, reversedZ);

    // GBuffer などの MRT は RT1 以降にも法線・材質値を書き込む。D3D12 の初期値は
    // WriteMask=0 なので、RT0 だけ設定すると Deferred Lighting 入力が消える。
    // ブレンド (描く色とすでにある色の混ぜ方) をレンダーターゲットごとに設定する。
    for (uint32_t index = 0; index < renderTargetCount; ++index) {
        auto& blend = desc.BlendState.RenderTarget[index];
        blend.RenderTargetWriteMask = ColorWriteMask(state);
        if (!IsOpaqueBlend(state.blend)) {
            blend.BlendEnable = TRUE;
            // 方程式は RenderState.hpp の BLEND_MODE_TRAITS が正本。ここはその翻訳でしかない。
            // ADDITIVE の SrcBlend は ONE ではない (ONE にすると出力アルファがブレンド方程式から消え、
            // 非事前乗算で書かれた PS (Particle.hlsl 等) が寿命フェードを失う)。
            const BlendModeTraits& traits = GetBlendModeTraits(state.blend);
            blend.SrcBlend  = ToD3D12Blend(traits.srcColor);
            blend.DestBlend = ToD3D12Blend(traits.dstColor);
            blend.BlendOp = D3D12_BLEND_OP_ADD;
            blend.SrcBlendAlpha = D3D12_BLEND_ONE;
            blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
            blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
    }

    // 深度テスト (手前にある物だけを描く判定) と、深度の書き込みの有無、ステンシルの設定を決める。
    ConfigureDepthStencil(desc.DepthStencilState, state, reversedZ);

    // ここで実際に GPU 向けの PSO を作る。失敗したときは、原因を調べやすいよう、デバイスが外れた理由 (GetDeviceRemovedReason) もログへ出す。
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso;
    const HRESULT createResult = m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso));
    if (FAILED(createResult)) {
        FBZZ_LOG_ERROR("DX12PsoCache: failed to create the PSO: %s (HRESULT=0x%08X, removed=0x%08X)",
                       shader.path.c_str(), static_cast<unsigned>(createResult),
                       static_cast<unsigned>(m_device->GetDeviceRemovedReason()));
        static_cast<void>(dred::ReportIfDeviceRemoved(m_device.Get(), "pipeline state creation"));
        return nullptr;
    }
    SetObjectName(pso.Get(), shader.path);
    FBZZ_LOG_DEBUG("DX12PsoCache: created graphics PSO [%s] rtCount=%u format=%u topology=%u",
                  shader.path.c_str(), renderTargetCount,
                  static_cast<unsigned>(renderTargetFormat), static_cast<unsigned>(topology));
    return pso;
}

// メッシュシェーダー版の PSO を作る。頂点シェーダーと入力レイアウトを持たないので、記述の形が通常版と違うが、ブレンド・深度・ラスタライザーの決め方は同じ。
DX12PsoCache::PipelineHandle DX12PsoCache::BuildMeshPipeline(const DX12ShaderSnapshot& shader,
                                                              const GraphicsPipelineInputs& inputs) const
{
    const PipelineStateDesc& state = inputs.state;
    const PrimitiveTopology topology = inputs.topology;
    const DXGI_FORMAT renderTargetFormat = inputs.renderTargetFormat;
    const uint32_t renderTargetCount = inputs.renderTargetCount;
    const bool reversedZ = inputs.reversedZ;
    const bool withStencil = inputs.withStencil;
    if (shader.mesh.empty() || renderTargetCount > D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT) {
        FBZZ_LOG_ERROR("DX12PsoCache: invalid Mesh Shader stage or render target count (%u)",
                       renderTargetCount);
        return nullptr;
    }

    // メッシュシェーダー用 PSO は VS と入力レイアウトを持たない。出力のトポロジーは HLSL で宣言する。
    /// @see https://github.com/microsoft/DirectX-Specs/blob/master/d3d/MeshShader.md Mesh Shader, CreatePipelineState.
    // ストリームの各部品へ、ルートシグネチャ・メッシュシェーダー・ピクセルシェーダーなどを順に入れる。
    MeshPipelineStream stream{};
    stream.rootSignature.value = m_rootSignature.Get();
    stream.meshShader.value = Bytecode(shader.mesh);
    if (!WritesDepthOnly(state.depth, renderTargetCount)) {
        stream.pixelShader.value = Bytecode(shader.pixel);
    }
    stream.sampleMask.value = UINT_MAX;
    stream.primitiveTopology.value = topology == PrimitiveTopology::LINE_LIST
        ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    stream.depthFormat.value = withStencil ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DX12SwapChain::DEPTH_FORMAT;
    stream.sampleDesc.value.Count = 1;
    stream.renderTargets.value.NumRenderTargets = renderTargetCount;
    for (uint32_t index = 0; index < renderTargetCount; ++index) {
        stream.renderTargets.value.RTFormats[index] = renderTargetFormat;
    }

    // ラスタライザー (通常版と同じ決め方)。
    ConfigureRasterizer(stream.rasterizer.value, state, reversedZ);

    // ブレンド。まず上書き (ONE / ZERO) を既定にし、不透明でなければ BLEND_MODE_TRAITS に従って混ぜる。
    D3D12_BLEND_DESC& blendState = stream.blend.value;
    blendState.IndependentBlendEnable = renderTargetCount > 1;
    for (uint32_t index = 0; index < renderTargetCount; ++index) {
        auto& blend = blendState.RenderTarget[index];
        blend.RenderTargetWriteMask = ColorWriteMask(state);
        blend.SrcBlend = D3D12_BLEND_ONE;
        blend.DestBlend = D3D12_BLEND_ZERO;
        blend.BlendOp = D3D12_BLEND_OP_ADD;
        blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlendAlpha = D3D12_BLEND_ZERO;
        blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        if (IsOpaqueBlend(state.blend)) {
            continue;
        }
        blend.BlendEnable = TRUE;
        const BlendModeTraits& traits = GetBlendModeTraits(state.blend);
        blend.SrcBlend = ToD3D12Blend(traits.srcColor);
        blend.DestBlend = ToD3D12Blend(traits.dstColor);
        blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    }

    // 深度とステンシル (通常版と同じ決め方)。
    ConfigureDepthStencil(stream.depthStencil.value, state, reversedZ);

    // ストリーム形式の PSO 作成 (CreatePipelineState) は ID3D12Device2 以降にある。
    Microsoft::WRL::ComPtr<ID3D12Device2> device;
    if (FAILED(m_device.As(&device))) {
        FBZZ_LOG_ERROR("DX12PsoCache: ID3D12Device2, required for mesh shader PSOs, is unavailable");
        return nullptr;
    }
    D3D12_PIPELINE_STATE_STREAM_DESC desc{};
    desc.SizeInBytes = sizeof(stream);
    desc.pPipelineStateSubobjectStream = &stream;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso;
    // サブオブジェクトのストリームから PSO を作る。
    const HRESULT createResult = device->CreatePipelineState(&desc, IID_PPV_ARGS(&pso));
    if (FAILED(createResult)) {
        FBZZ_LOG_ERROR("DX12PsoCache: failed to create the mesh PSO: %s (HRESULT=0x%08X, removed=0x%08X)",
                       shader.path.c_str(), static_cast<unsigned>(createResult),
                       static_cast<unsigned>(m_device->GetDeviceRemovedReason()));
        static_cast<void>(dred::ReportIfDeviceRemoved(m_device.Get(), "pipeline state creation"));
        return nullptr;
    }
    SetObjectName(pso.Get(), shader.path);
    FBZZ_LOG_DEBUG("DX12PsoCache: created mesh PSO [%s] rtCount=%u format=%u topology=%u",
                   shader.path.c_str(), renderTargetCount,
                   static_cast<unsigned>(renderTargetFormat), static_cast<unsigned>(topology));
    return pso;
}


} // namespace fbzz::renderer
