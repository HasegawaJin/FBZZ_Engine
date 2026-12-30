/// @file    DX12PsoCacheRootSignature.cpp
/// @brief   描画用・コンピュート用のルートシグネチャ (静的サンプラーを含む) と、間接描画のコマンドシグネチャの作成。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12PsoCache.hpp"

#include "../DX12Context.hpp"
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

/// @brief ルートパラメーターの先頭へ、定数バッファ b0〜b13 と bindless 添字ブロック b14 の root CBV を書く。描画用とコンピュート用で共通。
/// @param[out] parameters 書き込み先。kBindlessIndicesRootParam + 1 個以上の枠を持つ配列。
/// @note CBV は「定数バッファのアドレスを直接渡す」種類のルートパラメーターで、描画ごとにテーブルを組むより軽い。
void FillConstantBufferParameters(D3D12_ROOT_PARAMETER1* parameters)
{
    for (UINT slot = 0; slot < bindingCount::CONSTANT_BUFFERS; ++slot) {
        parameters[slot].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        parameters[slot].Descriptor.ShaderRegister = slot;
        // VOLATILE は、GPU が実行するまでの間にデータが書き換わりうることを示す設定 (毎フレーム Upload Arena の内容を差し替えるため)。
        parameters[slot].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
        parameters[slot].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }
    // bindless 添字ブロック (b14)。VS / PS / GS / MS / AS / CS のどこからでも引くため ALL 可視。
    /// @see https://github.com/microsoft/DirectX-Specs/blob/master/d3d/MeshShader.md Mesh Shader root signature visibility.
    parameters[kBindlessIndicesRootParam].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[kBindlessIndicesRootParam].Descriptor.ShaderRegister = kBindlessIndicesRegister;
    parameters[kBindlessIndicesRootParam].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    parameters[kBindlessIndicesRootParam].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
}

/// @brief ルートパラメーターと静的サンプラーからルートシグネチャを直列化して作る。
/// @param[in] device 作成に使うデバイス。
/// @param[in] parameters ルートパラメーターの配列。
/// @param[in] parameterCount ルートパラメーターの数。
/// @param[in] flags ルートシグネチャのフラグ。
/// @param[in] label 失敗ログと調査道具に出す名前 (例: "root signature")。
/// @param[out] result 作成したルートシグネチャの受け取り先。
/// @return 作れたら true。直列化に失敗したときはログを出して false。
/// @note 静的サンプラーを一緒に焼き込んだバージョン 1.1 のルートシグネチャを作る。1.1 はデータが変わりうるかを細かく指定できる。
bool CreateRootSignatureFromParameters(ID3D12Device* device, const D3D12_ROOT_PARAMETER1* parameters, UINT parameterCount,
    D3D12_ROOT_SIGNATURE_FLAGS flags, const char* label, Microsoft::WRL::ComPtr<ID3D12RootSignature>& result)
{
    const auto samplers = MakeStaticSamplers();
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
    desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    desc.Desc_1_1.NumParameters = parameterCount;
    desc.Desc_1_1.pParameters = parameters;
    desc.Desc_1_1.NumStaticSamplers = static_cast<UINT>(samplers.size());
    desc.Desc_1_1.pStaticSamplers = samplers.data();
    desc.Desc_1_1.Flags = flags;
    // 記述をバイト列 (blob) へ直列化する。失敗したときの原因は errors に入る。
    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &errors))) {
        const char* message = errors ? static_cast<const char*>(errors->GetBufferPointer()) : "unknown";
        FBZZ_LOG_ERROR("DX12PsoCache: failed to create the %s: %s", label, message);
        return false;
    }
    // 直列化したバイト列から、GPU が使うルートシグネチャを作る。
    if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&result)))) {
        return false;
    }
    SetObjectName(result.Get(), label);
    return true;
}
} // namespace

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
        return;
    }
    SetObjectName(m_indexedInstanceOffsetCommandSignature.Get(), "DrawIndexed Signature (Instance Offset)");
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

// コンピュート用のルートシグネチャを作る。定数バッファ (b0〜) と bindless 添字ブロックだけを持つ。
bool DX12PsoCache::CreateComputeRootSignature()
{
    // 並びは描画側と揃える (param 14 = bindless 添字ブロック b14)。
    // SRV / UAV テーブルは撤去済み。CS も ResourceDescriptorHeap から直接引く。
    std::array<D3D12_ROOT_PARAMETER1, kBindlessIndicesRootParam + 1> parameters{};
    FillConstantBufferParameters(parameters.data());
    return CreateRootSignatureFromParameters(m_device.Get(), parameters.data(), static_cast<UINT>(parameters.size()),
        BaseRootSignatureFlags(), "compute root signature", m_computeRootSignature);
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
    FillConstantBufferParameters(parameters.data());
    // 間接描画でインスタンスの開始位置をルート定数 (4 バイトの値を直接渡す方式) で受け取る。コマンドシグネチャの 1 つ目の引数と対になる。
    parameters[kIndirectInstanceOffsetRootParam].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[kIndirectInstanceOffsetRootParam].Constants.ShaderRegister = cb::INSTANCE_DRAW_OFFSET;
    parameters[kIndirectInstanceOffsetRootParam].Constants.RegisterSpace = 0;
    parameters[kIndirectInstanceOffsetRootParam].Constants.Num32BitValues = 1;
    parameters[kIndirectInstanceOffsetRootParam].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    // 頂点バッファを入力アセンブラー (頂点データをシェーダーへ渡す固定機能) が読む描画に必要なフラグを足す。
    return CreateRootSignatureFromParameters(m_device.Get(), parameters.data(), static_cast<UINT>(parameters.size()),
        BaseRootSignatureFlags() | D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT, "root signature", m_rootSignature);
}


} // namespace fbzz::renderer
