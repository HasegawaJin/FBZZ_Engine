/// @file    DX12PsoCache.cpp
/// @brief   固定スロット Root Signature と描画状態別 PSO の遅延構築。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12PsoCache.hpp"

#include "../DX12Context.hpp"
#include "DX12Shader.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <array>
#include <d3dcompiler.h>

namespace fbzz::renderer {

namespace {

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

/// @note 静的サンプラーはシェーダーレジスタ (s0〜) 単位で決まる。Assets/Shaders/Common/Binding.hlsli の
/// @note SAMPLER_* 定義と 1:1 で対応させること。
/// @note DX12 は Root Signature へ焼き込む静的サンプラーのため、レジスタごとに 1 つの意味に固定
/// @note するしかない。両バックエンドをこの制約に合わせ、パス単位でサンプラーを差し替える API
/// @note は持たない。SamplerMode の列挙順をそのままレジスタ
/// @note 番号にすると、s1 が比較サンプラーでなく通常 Linear に、s4 が wrap でなく clamp に
/// @note ずれ、前者は影が全面に出て後者は 3D ノイズが端に張り付く。配列の並びを崩さないこと。
// 静的サンプラー (テクスチャの読み方: フィルター方式・範囲外の扱いなどの設定) の一覧を作る。
// 静的サンプラーはルートシグネチャへ焼き込むので、描画ごとにテーブルを組む必要がなく速い。ここで作った表は 9 本ぶんで、シェーダーの s0〜s8 に対応する。
std::array<D3D12_STATIC_SAMPLER_DESC, 9> MakeStaticSamplers()
{
    // サンプラー 1 本ぶんの設定。
    struct Preset {
        UINT shaderRegister;  ///< シェーダーレジスタ番号。
        D3D12_FILTER filter;  ///< フィルター方式。
        D3D12_TEXTURE_ADDRESS_MODE address;  ///< テクスチャアドレスモード。
        UINT maxAnisotropy;  ///< 最大異方性。
        D3D12_COMPARISON_FUNC comparison;  ///< 比較関数。
    };
    // s0〜s8 の設定表。並びは Binding.hlsli の SAMPLER_* と一致させること。
    // フィルターの種類: ANISOTROPIC (斜めから見たときもぼやけにくい異方性フィルター)、LINEAR (隣り合う画素を補間)、POINT (補間しない)。アドレスモード: WRAP (繰り返す)、CLAMP (端の画素を延ばす)、BORDER (範囲外は決めた色)。
    constexpr Preset kPresets[9] = {
        // s0 SAMPLER_DEFAULT      : メッシュテクスチャのタイリングが主用途
        { samplerSlot::DEFAULT, D3D12_FILTER_ANISOTROPIC,                       D3D12_TEXTURE_ADDRESS_MODE_WRAP,   16, D3D12_COMPARISON_FUNC_NEVER },
        // s1 SAMPLER_SHADOW       : SamplerComparisonState (PCF)
        { samplerSlot::SHADOW, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL },
        // s2 SAMPLER_LINEAR_CLAMP : IBL BRDF LUT / 3D LUT / スプラットマップ
        { samplerSlot::LINEAR_CLAMP, D3D12_FILTER_MIN_MAG_MIP_LINEAR,                D3D12_TEXTURE_ADDRESS_MODE_CLAMP,   1, D3D12_COMPARISON_FUNC_NEVER },
        // s3 SAMPLER_POINT_CLAMP  : TAA 再投影ルックアップ
        { samplerSlot::POINT_CLAMP, D3D12_FILTER_MIN_MAG_MIP_POINT,                 D3D12_TEXTURE_ADDRESS_MODE_CLAMP,   1, D3D12_COMPARISON_FUNC_NEVER },
        // s4 SAMPLER_WRAP_LINEAR  : ボリューメトリック雲のタイラブル 3D ノイズ
        { samplerSlot::WRAP_LINEAR, D3D12_FILTER_MIN_MAG_MIP_LINEAR,                D3D12_TEXTURE_ADDRESS_MODE_WRAP,    1, D3D12_COMPARISON_FUNC_NEVER },
        // s5                      : UI スプライト / テキスト
        { samplerSlot::UI, D3D12_FILTER_MIN_MAG_MIP_LINEAR,                D3D12_TEXTURE_ADDRESS_MODE_CLAMP,   1, D3D12_COMPARISON_FUNC_NEVER },
        { samplerSlot::UI_POINT, D3D12_FILTER_MIN_MAG_MIP_POINT,                 D3D12_TEXTURE_ADDRESS_MODE_CLAMP,   1, D3D12_COMPARISON_FUNC_NEVER },
        // s7 SAMPLER_SHADOW_PUNCTUAL : Spot / Point 用の 2 本目の比較サンプラー。
        // 設定は s1 と同一。別スロットにするのは、共有ヘッダー (PunctualShadow.hlsli) が
        // 自前の名前で宣言する必要があり、s1 は各マテリアルシェーダーが既に占有しているため。
        { samplerSlot::SHADOW_PUNCTUAL, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL },
        { samplerSlot::WRAP_ANISO4, D3D12_FILTER_ANISOTROPIC,                       D3D12_TEXTURE_ADDRESS_MODE_WRAP,    4, D3D12_COMPARISON_FUNC_NEVER },
    };

    std::array<D3D12_STATIC_SAMPLER_DESC, 9> samplers{};
    for (UINT slot = 0; slot < samplers.size(); ++slot) {
        auto& sampler = samplers[slot];
        // 表の内容を D3D12 の構造体へ写す。U/V/W (テクスチャ座標の 3 軸) は同じアドレスモードにそろえる。
        sampler.Filter = kPresets[slot].filter;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = kPresets[slot].address;
        sampler.MaxAnisotropy = kPresets[slot].maxAnisotropy;
        sampler.ComparisonFunc = kPresets[slot].comparison;
        // ライト錐台外のシャドウサンプルは「照らされている」に倒す。
        sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
        // 使うミップマップ (縮小画像) の段数に上限を付けない。
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderRegister = kPresets[slot].shaderRegister;
        // どのシェーダー段 (頂点・ピクセルなど) からも使えるようにする。
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    return samplers;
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

}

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
    return true;
}

// 間接描画 (ExecuteIndirect: 描画の引数を GPU のバッファから読んで実行する) 用のコマンドシグネチャを作る。
// コマンドシグネチャは、間接描画のバッファ 1 件ぶんが「ルート定数 1 つ + DrawIndexed の引数」という並びであることを GPU に教える表。
void DX12PsoCache::CreateIndexedInstanceOffsetCommandSignature()
{
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createcommandsignature CONSTANT and DRAW_INDEXED command arguments.
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_indirect_argument_desc Constant.Num32BitValuesToSet.
    // 1 つ目はルート定数 (instance offset の 1 DWORD)、2 つ目は DrawIndexed 本体。
    std::array<D3D12_INDIRECT_ARGUMENT_DESC, 2> arguments{};
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    arguments[0].Constant.RootParameterIndex = kIndirectInstanceOffsetRootParam;
    arguments[0].Constant.DestOffsetIn32BitValues = 0;
    arguments[0].Constant.Num32BitValuesToSet = 1;
    arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;

    // 1 件の大きさは、4 バイトのルート定数と DrawIndexed の引数 (20 バイト) を合わせた 24 バイト。
    D3D12_COMMAND_SIGNATURE_DESC desc{};
    desc.ByteStride = sizeof(uint32_t) + sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
    desc.NumArgumentDescs = static_cast<UINT>(arguments.size());
    desc.pArgumentDescs = arguments.data();
    const HRESULT result = m_device->CreateCommandSignature(
        &desc, m_rootSignature.Get(), IID_PPV_ARGS(&m_indexedInstanceOffsetCommandSignature));
    if (FAILED(result)) {
        FBZZ_LOG_WARN("DX12PsoCache: cannot create the 24 byte DRAW_INDEXED command signature (HRESULT=0x%08X)",
                      static_cast<unsigned>(result));
    }
}

// ルートシグネチャに付ける共通のフラグを返す。bindless が有効なときは、シェーダーがヒープを直接引く許可 (CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED) を付ける。
D3D12_ROOT_SIGNATURE_FLAGS DX12PsoCache::BaseRootSignatureFlags() const
{
    // 既存のディスクリプタテーブルを残したまま立てる理由: このフラグは «ヒープを直接引ける»
    // という許可を足すだけで、テーブル経由の束縛を無効化しない。144 本のシェーダーを
    // 一斉に書き換えずに、bindless へ移したものから順に切り替えられる。
    return m_bindlessEnabled
        ? D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED
        : D3D12_ROOT_SIGNATURE_FLAG_NONE;
}

// 作った PSO・ルートシグネチャ・デバイス参照をすべて手放す。
void DX12PsoCache::Shutdown()
{
    ClearPipelines();
    m_indexedInstanceOffsetCommandSignature.Reset();
    m_computeRootSignature.Reset();
    m_rootSignature.Reset();
    m_device.Reset();
}

// 作成済みの PSO (描画・メッシュ・コンピュート) をすべて捨てる。シェーダーを読み込み直したときなどに呼ぶ。
void DX12PsoCache::ClearPipelines()
{
    m_graphicsBook.Clear();
    m_meshBook.Clear();
    m_computeCache.clear();
}

// コンピュート用のルートシグネチャを作る。定数バッファ (b0〜) と bindless 添字ブロックだけを持つ。
bool DX12PsoCache::CreateComputeRootSignature()
{
    // 並びは描画側と揃える (param 14 = bindless 添字ブロック b14)。
    // SRV / UAV テーブルは撤去済み。CS も ResourceDescriptorHeap から直接引く。
    // ルートパラメーター (シェーダーへ渡す引数の 1 枠) の配列。CBV は「定数バッファのアドレスを直接渡す」種類で、描画ごとにテーブルを組むより軽い。
    std::array<D3D12_ROOT_PARAMETER1, kBindlessIndicesRootParam + 1> parameters{};
    for (UINT slot = 0; slot < bindingCount::CONSTANT_BUFFERS; ++slot) {
        parameters[slot].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[slot].Descriptor.ShaderRegister = slot;
        // VOLATILE は、GPU が実行するまでの間にデータが書き換わりうることを示す設定 (毎フレーム Upload Arena の内容を差し替えるため)。
        parameters[slot].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
        parameters[slot].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    parameters[kBindlessIndicesRootParam].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[kBindlessIndicesRootParam].Descriptor.ShaderRegister = kBindlessIndicesRegister;
    parameters[kBindlessIndicesRootParam].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    parameters[kBindlessIndicesRootParam].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    // 静的サンプラーを一緒に焼き込む。
    const auto samplers = MakeStaticSamplers();
    // バージョン 1.1 のルートシグネチャ記述。1.1 はデータが変わりうるかを細かく指定できる。
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
    desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    desc.Desc_1_1.NumParameters = static_cast<UINT>(parameters.size());
    desc.Desc_1_1.pParameters = parameters.data();
    desc.Desc_1_1.NumStaticSamplers = static_cast<UINT>(samplers.size());
    desc.Desc_1_1.pStaticSamplers = samplers.data();
    desc.Desc_1_1.Flags = BaseRootSignatureFlags();
    // 記述をバイト列 (blob) へ直列化する。失敗したときの原因は errors に入る。
    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &errors))) {
        const char* message = errors ? static_cast<const char*>(errors->GetBufferPointer()) : "unknown";
        FBZZ_LOG_ERROR("DX12PsoCache: failed to create the compute root signature: %s", message);
        return false;
    }
    // 直列化したバイト列から、GPU が使うルートシグネチャを作る。
    return SUCCEEDED(m_device->CreateRootSignature(
        0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_computeRootSignature)));
}

// 描画用のルートシグネチャを作る。構成は、b0〜b13 が定数バッファ、b14 が bindless 添字、b15 が間接描画の instance offset (ルート定数)。
bool DX12PsoCache::CreateRootSignature()
{
    // param 0〜13 : 定数バッファ b0〜b13 (root CBV)
    // param 14    : bindless 添字ブロック b14 (root CBV)
    // param 15    : 間接 instance offset b15 (1 DWORD root constant)。
    // ピクセル SRV テーブルと頂点 SRV テーブルは持たない。
    // 全シェーダーが ResourceDescriptorHeap から直接引くため、
    // ディスクリプタテーブルが無く、ドローごとの CopyDescriptors も要らない。
    // @see Docs/design/bindless.md
    std::array<D3D12_ROOT_PARAMETER1, kIndirectInstanceOffsetRootParam + 1> parameters{};
    for (UINT slot = 0; slot < bindingCount::CONSTANT_BUFFERS; ++slot) {
        parameters[slot].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[slot].Descriptor.ShaderRegister = slot;
        parameters[slot].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
        parameters[slot].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    // bindless 添字ブロック (b14)。VS / PS / GS / MS / AS のどこからでも引くため ALL 可視。
    /// @see https://github.com/microsoft/DirectX-Specs/blob/master/d3d/MeshShader.md Mesh Shader root signature visibility.
    parameters[kBindlessIndicesRootParam].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[kBindlessIndicesRootParam].Descriptor.ShaderRegister = kBindlessIndicesRegister;
    parameters[kBindlessIndicesRootParam].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    parameters[kBindlessIndicesRootParam].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    // 間接描画でインスタンスの開始位置をルート定数 (4 バイトの値を直接渡す方式) で受け取る。コマンドシグネチャの 1 つ目の引数と対になる。
    parameters[kIndirectInstanceOffsetRootParam].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[kIndirectInstanceOffsetRootParam].Constants.ShaderRegister = cb::INSTANCE_DRAW_OFFSET;
    parameters[kIndirectInstanceOffsetRootParam].Constants.RegisterSpace = 0;
    parameters[kIndirectInstanceOffsetRootParam].Constants.Num32BitValues = 1;
    parameters[kIndirectInstanceOffsetRootParam].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    const auto samplers = MakeStaticSamplers();

    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
    desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    desc.Desc_1_1.NumParameters = static_cast<UINT>(parameters.size());
    desc.Desc_1_1.pParameters = parameters.data();
    desc.Desc_1_1.NumStaticSamplers = static_cast<UINT>(samplers.size());
    desc.Desc_1_1.pStaticSamplers = samplers.data();
    desc.Desc_1_1.Flags = BaseRootSignatureFlags()
        // 頂点バッファを入力アセンブラー (頂点データをシェーダーへ渡す固定機能) が読む描画に必要なフラグ。
        | D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    const HRESULT result = D3D12SerializeVersionedRootSignature(&desc, &blob, &errors);
    if (FAILED(result)) {
        const char* message = errors ? static_cast<const char*>(errors->GetBufferPointer()) : "unknown";
        FBZZ_LOG_ERROR("DX12PsoCache: failed to create the root signature: %s", message);
        return false;
    }
    return SUCCEEDED(m_device->CreateRootSignature(
        0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature)));
}

// 描画用の PSO (パイプラインステートオブジェクト: シェーダー・ブレンド・深度・ラスタライザーなど描画方法の設定一式をまとめて GPU 向けに作ったもの) を作る。
// 作成は重い処理なので、描画の準備段階で呼ばれ、できたものはキャッシュされる。
Microsoft::WRL::ComPtr<ID3D12PipelineState> DX12PsoCache::BuildGraphicsPipeline(const GraphicsPipelineInputs& inputs)
{
    const DX12Shader& shader = *inputs.shader;
    const PipelineStateDesc& state = inputs.state;
    const PrimitiveTopology topology = inputs.topology;
    const DXGI_FORMAT renderTargetFormat = inputs.renderTargetFormat;
    const uint32_t renderTargetCount = inputs.renderTargetCount;
    const bool reversedZ = inputs.reversedZ;
    const bool withStencil = inputs.withStencil;

    // どのルートシグネチャとシェーダーで描くかを指定する。深度だけを書く描画 (レンダーターゲット無し) ではピクセルシェーダーは要らない。
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = m_rootSignature.Get();
    desc.VS = shader.GetVertexBytecode();
    if (state.depth != DepthMode::DEPTH_WRITE_NO_PS || renderTargetCount != 0) {
        desc.PS = shader.GetPixelBytecode();
    }
    // 頂点の並び (位置・法線・UV など) をシェーダー側の宣言から得て、入力レイアウトとして渡す。
    const auto& input = shader.GetInputLayout();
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

    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_rasterizer_desc FillMode と CullMode は独立した状態。
    // ラスタライザー (三角形を画素へ変換する段) の設定。塗りつぶすか、枠線だけか (FillMode)、どちらの面を捨てるか (CullMode) を決める。
    desc.RasterizerState.FillMode = (state.rasterizer == RasterizerMode::WIREFRAME
        || state.rasterizer == RasterizerMode::WIREFRAME_NOCULL)
        ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = (state.rasterizer == RasterizerMode::SOLID_NOCULL
        || state.rasterizer == RasterizerMode::WIREFRAME_NOCULL)
        ? D3D12_CULL_MODE_NONE : state.rasterizer == RasterizerMode::SOLID_FRONT_CULL
        ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK;
    // 表の面は時計回りの頂点順とする。
    desc.RasterizerState.FrontCounterClockwise = FALSE;
    // 深度クリップ (近くと遠くの面で図形を切り取る) は、影の体積を数える描画 (COUNT_DEPTH_FAIL) では切る。体積の端が面で切れると数え間違うため。
    desc.RasterizerState.DepthClipEnable = state.stencil != StencilMode::COUNT_DEPTH_FAIL;
    // PipelineStateDesc のバイアスは «正で手前»。手前ほど深度が大きい Reversed-Z ではそのまま、通常の Z では符号を裏返す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_rasterizer_desc (D3D12_RASTERIZER_DESC)
    desc.RasterizerState.DepthBias = reversedZ ? state.depthBias : -state.depthBias;
    desc.RasterizerState.SlopeScaledDepthBias = reversedZ ? state.depthBiasSlope : -state.depthBiasSlope;

    // GBuffer などの MRT は RT1 以降にも法線・材質値を書き込む。D3D12 の初期値は
    // WriteMask=0 なので、RT0 だけ設定すると Deferred Lighting 入力が消える。
    // ブレンド (描く色とすでにある色の混ぜ方) をレンダーターゲットごとに設定する。
    for (uint32_t index = 0; index < renderTargetCount; ++index) {
        auto& blend = desc.BlendState.RenderTarget[index];
        blend.RenderTargetWriteMask = state.stencil == StencilMode::COUNT_DEPTH_FAIL ? 0 : D3D12_COLOR_WRITE_ENABLE_ALL;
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

    // 深度テスト (手前にある物だけを描く判定) と、深度の書き込みの有無を決める。
    desc.DepthStencilState.DepthEnable = state.depth != DepthMode::DEPTH_OFF;
    desc.DepthStencilState.DepthWriteMask = (state.depth == DepthMode::DEPTH_ON
        || state.depth == DepthMode::DEPTH_WRITE_NO_PS)
        ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    // Reversed-Z の RT では手前ほど深度が大きいので比較を裏返す。DepthMode は «手前が勝つ» の意味で書く。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_comparison_func (D3D12_COMPARISON_FUNC)
    if (reversedZ) {
        desc.DepthStencilState.DepthFunc = state.depth == DepthMode::DEPTH_SKY
            ? D3D12_COMPARISON_FUNC_GREATER_EQUAL : D3D12_COMPARISON_FUNC_GREATER;
    } else {
        desc.DepthStencilState.DepthFunc = state.depth == DepthMode::DEPTH_SKY
            ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_LESS;
    }
    // ステンシルの設定を重ねる。
    ConfigureStencil(desc.DepthStencilState, state.stencil);

    // ここで実際に GPU 向けの PSO を作る。失敗したときは、原因を調べやすいよう、デバイスが外れた理由 (GetDeviceRemovedReason) もログへ出す。
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso;
    const HRESULT createResult = m_device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso));
    if (FAILED(createResult)) {
        FBZZ_LOG_ERROR("DX12PsoCache: failed to create the PSO: %s (HRESULT=0x%08X, removed=0x%08X)",
                       shader.GetPath().c_str(), static_cast<unsigned>(createResult),
                       static_cast<unsigned>(m_device->GetDeviceRemovedReason()));
        return nullptr;
    }
    FBZZ_LOG_DEBUG("DX12PsoCache: created graphics PSO [%s] rtCount=%u format=%u topology=%u",
                  shader.GetPath().c_str(), renderTargetCount,
                  static_cast<unsigned>(renderTargetFormat), static_cast<unsigned>(topology));
    return pso;
}

// メッシュシェーダー版の PSO を作る。頂点シェーダーと入力レイアウトを持たないので、記述の形が通常版と違うが、ブレンド・深度・ラスタライザーの決め方は同じ。
Microsoft::WRL::ComPtr<ID3D12PipelineState> DX12PsoCache::BuildMeshPipeline(const GraphicsPipelineInputs& inputs)
{
    const DX12Shader& shader = *inputs.shader;
    const PipelineStateDesc& state = inputs.state;
    const PrimitiveTopology topology = inputs.topology;
    const DXGI_FORMAT renderTargetFormat = inputs.renderTargetFormat;
    const uint32_t renderTargetCount = inputs.renderTargetCount;
    const bool reversedZ = inputs.reversedZ;
    const bool withStencil = inputs.withStencil;
    if (!shader.IsMeshShader() || renderTargetCount > D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT) {
        FBZZ_LOG_ERROR("DX12PsoCache: invalid Mesh Shader stage or render target count (%u)",
                       renderTargetCount);
        return nullptr;
    }

    // メッシュシェーダー用 PSO は VS と入力レイアウトを持たない。出力のトポロジーは HLSL で宣言する。
    /// @see https://github.com/microsoft/DirectX-Specs/blob/master/d3d/MeshShader.md Mesh Shader, CreatePipelineState.
    // ストリームの各部品へ、ルートシグネチャ・メッシュシェーダー・ピクセルシェーダーなどを順に入れる。
    MeshPipelineStream stream{};
    stream.rootSignature.value = m_rootSignature.Get();
    stream.meshShader.value = shader.GetMeshBytecode();
    if (state.depth != DepthMode::DEPTH_WRITE_NO_PS || renderTargetCount != 0) {
        stream.pixelShader.value = shader.GetPixelBytecode();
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
    D3D12_RASTERIZER_DESC& rasterizer = stream.rasterizer.value;
    rasterizer.FillMode = state.rasterizer == RasterizerMode::WIREFRAME
        || state.rasterizer == RasterizerMode::WIREFRAME_NOCULL
        ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    rasterizer.CullMode = (state.rasterizer == RasterizerMode::SOLID_NOCULL
        || state.rasterizer == RasterizerMode::WIREFRAME_NOCULL)
        ? D3D12_CULL_MODE_NONE : state.rasterizer == RasterizerMode::SOLID_FRONT_CULL
        ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK;
    rasterizer.DepthClipEnable = state.stencil != StencilMode::COUNT_DEPTH_FAIL;
    rasterizer.DepthBias = reversedZ ? state.depthBias : -state.depthBias;
    rasterizer.SlopeScaledDepthBias = reversedZ ? state.depthBiasSlope : -state.depthBiasSlope;

    // ブレンド。まず上書き (ONE / ZERO) を既定にし、不透明でなければ BLEND_MODE_TRAITS に従って混ぜる。
    D3D12_BLEND_DESC& blendState = stream.blend.value;
    blendState.IndependentBlendEnable = renderTargetCount > 1;
    for (uint32_t index = 0; index < renderTargetCount; ++index) {
        auto& blend = blendState.RenderTarget[index];
        blend.RenderTargetWriteMask = state.stencil == StencilMode::COUNT_DEPTH_FAIL ? 0 : D3D12_COLOR_WRITE_ENABLE_ALL;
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
    D3D12_DEPTH_STENCIL_DESC& depth = stream.depthStencil.value;
    depth.DepthEnable = state.depth != DepthMode::DEPTH_OFF;
    depth.DepthWriteMask = (state.depth == DepthMode::DEPTH_ON
        || state.depth == DepthMode::DEPTH_WRITE_NO_PS)
        ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    depth.DepthFunc = reversedZ
        ? (state.depth == DepthMode::DEPTH_SKY ? D3D12_COMPARISON_FUNC_GREATER_EQUAL : D3D12_COMPARISON_FUNC_GREATER)
        : (state.depth == DepthMode::DEPTH_SKY ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_LESS);
    ConfigureStencil(depth, state.stencil);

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
                       shader.GetPath().c_str(), static_cast<unsigned>(createResult),
                       static_cast<unsigned>(m_device->GetDeviceRemovedReason()));
        return nullptr;
    }
    FBZZ_LOG_DEBUG("DX12PsoCache: created mesh PSO [%s] rtCount=%u format=%u topology=%u",
                   shader.GetPath().c_str(), renderTargetCount,
                   static_cast<unsigned>(renderTargetFormat), static_cast<unsigned>(topology));
    return pso;
}

// PSO を探すためのキーを作る。シェーダー・描画状態・出力形式など、PSO の中身が変わる要素をすべて含める。
DX12PsoCache::Key DX12PsoCache::MakeKey(const GraphicsPipelineInputs& inputs)
{
    const PipelineStateDesc& state = inputs.state;
    return Key{inputs.shader->GetCacheIdentity(), state.rasterizer, state.blend, state.depth, inputs.topology,
               inputs.renderTargetFormat, inputs.renderTargetCount, inputs.reversedZ,
               state.depthBias, state.depthBiasSlope, inputs.withStencil, state.stencil};
}

// メッシュシェーダー用か通常用かで、PSO を記録する台帳を切り替える。
DX12PsoCache::PipelineBook& DX12PsoCache::BookFor(const GraphicsPipelineInputs& inputs)
{
    return inputs.meshShader ? m_meshBook : m_graphicsBook;
}

const DX12PsoCache::PipelineBook& DX12PsoCache::BookFor(const GraphicsPipelineInputs& inputs) const
{
    return inputs.meshShader ? m_meshBook : m_graphicsBook;
}

// 入力に応じて、メッシュ版か通常版の PSO を作る。
bool DX12PsoCache::BuildPipeline(const GraphicsPipelineInputs& inputs, Microsoft::WRL::ComPtr<ID3D12PipelineState>& out)
{
    out = inputs.meshShader ? BuildMeshPipeline(inputs) : BuildGraphicsPipeline(inputs);
    return out.Get() != nullptr;
}

// これから使う PSO の作成を依頼する。ここでは作らず台帳へ記録だけして、あとで Flush がまとめて作る。
void DX12PsoCache::Request(const GraphicsPipelineInputs& inputs)
{
    if (!inputs.shader || !m_device) {
        return;
    }
    BookFor(inputs).Request(MakeKey(inputs), inputs);
}

// 依頼された PSO をまとめて作る。描画が始まる前の準備段階で呼び、作った件数を返す。
uint32_t DX12PsoCache::Flush()
{
    // 通常 PSO とメッシュ PSO を続けて作る。失敗は BuildPipeline がログへ出し、台帳が再試行を止める。
    const auto build = [this](const Key&, const GraphicsPipelineInputs& inputs,
                              Microsoft::WRL::ComPtr<ID3D12PipelineState>& out) {
        return BuildPipeline(inputs, out);
    };
    const auto graphics = m_graphicsBook.Flush(build);
    const auto mesh = m_meshBook.Flush(build);
    return graphics.built + mesh.built;
}

// 作成済みの PSO を探して返す。なければ nullptr (作成はしない)。
ID3D12PipelineState* DX12PsoCache::Find(const GraphicsPipelineInputs& inputs) const
{
    if (!inputs.shader) {
        return nullptr;
    }
    const auto* found = BookFor(inputs).Find(MakeKey(inputs));
    return found ? found->Get() : nullptr;
}

// 今どのパスを実行中かを覚えておく (描画中に PSO を作ってしまったときの警告にパス名を出すため)。
void DX12PsoCache::SetDiagnosticPassName(std::string_view name)
{
    m_diagnosticPassName.assign(name);
}

// 描画中に (準備段階を過ぎてから) 作った PSO の総数を返す。0 でなければ、準備段階での要求の漏れがある。
uint64_t DX12PsoCache::GetLateBuildCount() const
{
    return m_graphicsBook.LateBuildTotal() + m_meshBook.LateBuildTotal();
}

const std::map<std::string, uint32_t>& DX12PsoCache::GetLateBuildsByPass() const
{
    // 通常とメッシュの内訳は台帳が別々に持つため、見る側へは 1 つにまとめた表を返す。
    m_lateBuildMerged = m_graphicsBook.LateBuildByLabel();
    for (const auto& [label, count] : m_meshBook.LateBuildByLabel()) {
        m_lateBuildMerged[label] += count;
    }
    return m_lateBuildMerged;
}

void DX12PsoCache::ResetLateBuildStats()
{
    m_graphicsBook.ResetLateBuildStats();
    m_meshBook.ResetLateBuildStats();
}

// 探して、なければその場で作る。描画中に作ると処理が一瞬止まるので、作ったパスは数えて警告を出す。
ID3D12PipelineState* DX12PsoCache::GetOrBuildNow(const GraphicsPipelineInputs& inputs)
{
    // 旧経路: 探して無ければその場で作る。作ったパスを数えて、移行の残りを見つけられるようにする。
    const auto build = [this](const Key&, const GraphicsPipelineInputs& request,
                              Microsoft::WRL::ComPtr<ID3D12PipelineState>& out) {
        return BuildPipeline(request, out);
    };
    const auto result = BookFor(inputs).FindOrBuildNow(MakeKey(inputs), inputs, build, m_diagnosticPassName);
    if (result.firstLateBuildForLabel && !m_diagnosticPassName.empty()) {
        FBZZ_LOG_WARN("DX12PsoCache: pass %s created a PSO during rendering. Request it in the preparation stage (Docs/design/graphics-library.md)",
                      m_diagnosticPassName.c_str());
    }
    return result.pipeline ? result.pipeline->Get() : nullptr;
}

// 通常の描画用 PSO を取得 (なければ作成) する。
ID3D12PipelineState* DX12PsoCache::GetOrCreate(
    const DX12Shader& shader, const PipelineStateDesc& state, PrimitiveTopology topology,
    DXGI_FORMAT renderTargetFormat, uint32_t renderTargetCount, bool reversedZ, bool withStencil)
{
    return GetOrBuildNow({&shader, state, topology, renderTargetFormat, renderTargetCount, reversedZ, withStencil, false});
}

// メッシュシェーダー用の PSO を取得 (なければ作成) する。
ID3D12PipelineState* DX12PsoCache::GetOrCreateMesh(
    const DX12Shader& shader, const PipelineStateDesc& state, PrimitiveTopology topology,
    DXGI_FORMAT renderTargetFormat, uint32_t renderTargetCount, bool reversedZ, bool withStencil)
{
    return GetOrBuildNow({&shader, state, topology, renderTargetFormat, renderTargetCount, reversedZ, withStencil, true});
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

}
