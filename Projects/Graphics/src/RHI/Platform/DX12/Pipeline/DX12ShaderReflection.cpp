/// @file    DX12ShaderReflection.cpp
/// @brief   DXBC / DXIL 両対応のシェーダーリフレクション。マテリアル記述子と頂点入力レイアウトを作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Shader.hpp"
#include "DX12ShaderInternal.hpp"
#include <Graphics/RHI/Shaders/ShaderDescriptor.hpp>

#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <d3dcompiler.h>
#include <d3d12shader.h>
#include <dxcapi.h>
#include <string>
#include <string_view>
#include <vector>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <wrl/client.h>

namespace fbzz::renderer {

namespace {

/// @note DXBC は D3DReflect、DXIL は DXC の container reflection で同じ D3D12 API に正規化する。
// シェーダーの中身 (定数バッファや入力の宣言) を読み取るリフレクションを作る。
Microsoft::WRL::ComPtr<ID3D12ShaderReflection> CreateShaderReflection(
    const std::vector<uint8_t>& blob)
{
    Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection;
    // 古い形式 (DXBC) なら D3DReflect で読める。読めなければ DXIL なので、DXC のリフレクションを試す。
    if (SUCCEEDED(D3DReflect(blob.data(), blob.size(), IID_PPV_ARGS(&reflection)))) {
        return reflection;
    }

    Microsoft::WRL::ComPtr<IDxcUtils> utils;
    if (!shader_detail::CreateDxcServices(utils)) {
        return {};
    }
    DxcBuffer buffer{};
    buffer.Ptr = blob.data();
    buffer.Size = blob.size();
    buffer.Encoding = DXC_CP_ACP;
    if (FAILED(utils->CreateReflection(&buffer, IID_PPV_ARGS(&reflection)))) {
        return {};
    }
    return reflection;
}

/// @note 添字フィールド名 → マテリアルのテクスチャ枠番号。該当しなければ UINT32_MAX。
// マテリアルの定数バッファのフィールド名から、マテリアルのテクスチャ枠 (アルベド・法線など) の番号を求める。枠でないフィールドなら UINT32_MAX。
uint32_t MaterialTextureSlotOf(std::string_view field)
{
    for (uint32_t slot = 0; slot < kMaterialTextureSlotCount; ++slot) {
        if (field == kMaterialTextureSlots[slot].field) {
            return slot;
        }
    }
    return UINT32_MAX;
}


/// @note legacy cbuffer の配列は 16 byte 境界、行列は格納方向のベクトルごとに 16 byte 境界。
/// @see https://github.com/microsoft/DirectXShaderCompiler/wiki/Buffer-Packing Legacy layout
// リフレクションで得た型が、定数バッファの中で占めるバイト数を求める。
// 定数バッファは 16 バイト境界で詰められる決まりで、配列の要素は 16 バイトごと、行列は列 (または行) ごとに 16 バイトに揃う。
uint32_t ReflectedExtent(ID3D12ShaderReflectionType* type, bool array = true)
{
    D3D12_SHADER_TYPE_DESC desc{};
    if (!type || FAILED(type->GetDesc(&desc))) {
        return 0;
    }
    uint32_t size = 0;
    if (desc.Class == D3D_SVC_STRUCT) {
        for (UINT i = 0; i < desc.Members; ++i) {
            auto* member = type->GetMemberTypeByIndex(i);
            D3D12_SHADER_TYPE_DESC child{};
            if (member && SUCCEEDED(member->GetDesc(&child))) {
                size = (std::max)(size, child.Offset + ReflectedExtent(member));
            }
        }
    } else {
        // スカラー 1 つの大きさ。double と 64 ビット整数は 8 バイト、それ以外 (float, int, uint, bool) は 4 バイト。
        const uint32_t scalarSize = desc.Type == D3D_SVT_DOUBLE
            || desc.Type == D3D_SVT_INT64 || desc.Type == D3D_SVT_UINT64 ? 8u : 4u;
        if (desc.Class == D3D_SVC_MATRIX_ROWS || desc.Class == D3D_SVC_MATRIX_COLUMNS) {
            const bool rowMajor = desc.Class == D3D_SVC_MATRIX_ROWS;
            const uint32_t major = rowMajor ? desc.Rows : desc.Columns;
            const uint32_t minor = rowMajor ? desc.Columns : desc.Rows;
            const uint32_t stride = (minor * scalarSize + 15u) & ~15u;
            size = major ? (major - 1u) * stride + minor * scalarSize : 0;
        } else {
            size = desc.Rows * desc.Columns * scalarSize;
        }
    }
    if (array && desc.Elements) {
        size = (desc.Elements - 1u) * ((size + 15u) & ~15u) + size;
    }
    return size;
}

// 定数バッファの変数 1 つを、Inspector で編集できる形 (ShaderVarDesc) にして一覧へ加える。
// 構造体なら中のメンバーへ再帰して、"名前.メンバー名" の形で 1 つずつ展開する。
void AppendReflectedVariables(ID3D12ShaderReflectionType* type, const std::string& name,
                              uint32_t offset, uint32_t size, std::vector<ShaderVarDesc>& variables)
{
    D3D12_SHADER_TYPE_DESC desc{};
    if (!type || FAILED(type->GetDesc(&desc))) {
        return;
    }
    if (desc.Class == D3D_SVC_STRUCT) {
        // 構造体の配列の要素間隔。1 要素の大きさを 16 バイトの倍数へ切り上げる。
        const uint32_t stride = (ReflectedExtent(type, false) + 15u) & ~15u;
        for (uint32_t element = 0; element < (desc.Elements ? desc.Elements : 1u); ++element) {
            const std::string prefix = name + (desc.Elements ? "[" + std::to_string(element) + "]" : "");
            for (UINT i = 0; i < desc.Members; ++i) {
                auto* member = type->GetMemberTypeByIndex(i);
                const char* memberName = type->GetMemberTypeName(i);
                D3D12_SHADER_TYPE_DESC child{};
                if (!memberName || !member || FAILED(member->GetDesc(&child))) {
                    continue;
                }
                AppendReflectedVariables(member, prefix + "." + memberName,
                    offset + element * stride + child.Offset, ReflectedExtent(member), variables);
            }
        }
        return;
    }
    // 葉 (スカラー・ベクトル・行列) の変数の情報を埋める。位置 (offset)、大きさ、行列の向きなど。
    ShaderVarDesc value;
    value.name = name;
    value.offset = offset;
    value.size = size;
    value.rows = static_cast<uint8_t>(desc.Rows);
    value.columns = static_cast<uint8_t>(desc.Columns);
    value.elements = desc.Elements;
    value.arrayStride = desc.Elements ? (ReflectedExtent(type, false) + 15u) & ~15u : 0u;
    value.rowMajor = desc.Class == D3D_SVC_MATRIX_ROWS;
    // 型の種類 (スカラー・ベクトル・行列) を、エンジン側の分類へ変換する。
    switch (desc.Class) {
    case D3D_SVC_SCALAR:
        value.varClass = ShaderVarClass::Scalar;
        break;
    case D3D_SVC_VECTOR:
        value.varClass = ShaderVarClass::Vector;
        break;
    case D3D_SVC_MATRIX_ROWS:
    case D3D_SVC_MATRIX_COLUMNS:
        value.varClass = ShaderVarClass::Matrix;
        break;
    default:
        value.varClass = ShaderVarClass::UNSUPPORTED;
        break;
    }
    // 要素の型 (float・int・uint・bool) を、エンジン側の分類へ変換する。ほかは未対応。
    switch (desc.Type) {
    case D3D_SVT_FLOAT:
        value.varType = ShaderVarType::Float;
        break;
    case D3D_SVT_INT:
        value.varType = ShaderVarType::Int;
        break;
    case D3D_SVT_UINT:
        value.varType = ShaderVarType::UInt;
        break;
    case D3D_SVT_BOOL:
        value.varType = ShaderVarType::Bool;
        break;
    default:
        value.varType = ShaderVarType::UNSUPPORTED;
        break;
    }
    // Inspector から書き込めない型は、理由を残して警告を出す (一覧には入れる)。
    if (!value.IsWritable()) {
        value.unsupportedReason = "Only 32-bit float/int/uint/bool scalar, vector and matrix leaves are writable";
        FBZZ_LOG_WARN("Shader reflection: %s: %s", name.c_str(), value.unsupportedReason.c_str());
    }
    variables.push_back(std::move(value));
}

} // namespace

// ピクセルシェーダーの中身を調べて、マテリアルの Inspector が使う情報 (編集できる変数・テクスチャ枠・定数バッファの大きさ) をまとめる。
ShaderDescriptor DX12Shader::BuildDescriptor(const std::vector<uint8_t>& psBlob)
{
    // DXBC / DXIL の PS reflection を共通化し、DX11 と同じ descriptor を構築する。
    // Inspector / SyncMaterialSlotPrepared / サムネイルへバックエンド差を漏らさないため。
    ShaderDescriptor desc;

    Microsoft::WRL::ComPtr<ID3D12ShaderReflection> refl = CreateShaderReflection(psBlob);
    if (!refl) {
        return desc;
    }

    // MaterialConstants (b2) から編集可能変数を列挙
    // MaterialConstants という定数バッファの変数を 1 つずつ調べる。
    auto* cb = refl->GetConstantBufferByName("MaterialConstants");
    if (cb)
    {
        D3D12_SHADER_BUFFER_DESC cbDesc{};
        if (SUCCEEDED(cb->GetDesc(&cbDesc)))
        {
            desc.cbufferSize = cbDesc.Size;
            for (UINT i = 0; i < cbDesc.Variables; ++i)
            {
                auto* var = cb->GetVariableByIndex(i);
                D3D12_SHADER_VARIABLE_DESC vDesc{};
                D3D12_SHADER_TYPE_DESC     tDesc{};
                if (FAILED(var->GetDesc(&vDesc))) {
                    continue;
                }
                if (FAILED(var->GetType()->GetDesc(&tDesc))) {
                    continue;
                }
                if (!vDesc.Name) {
                    continue;
                }

                // D3D Reflection は最適化済みシェーダーや匿名パディング相当の変数で Name が null になりうる。
                // std::string_view(nullptr) は MSVC STL の strlen 経路でクラッシュするため、
                // null は編集対象外として捨てる。
                std::string_view n = vDesc.Name;
                // パディング変数はスキップ
                if (n.starts_with("_")) {
                    continue;
                }
                // textureMask は Inspector に出さないが offset を記録する
                if (n == "textureMask") {
                    desc.textureMaskOffset = vDesc.StartOffset;
                    continue;
                }
                // テクスチャ添字フィールドは «編集可能変数» ではなくテクスチャ枠。
                // Inspector の数値欄に uint が並ぶのを避け、代わりにテクスチャ枠として出す。
                // テクスチャ枠の添字フィールドは、変数ではなくテクスチャ枠として登録する。
                if (const uint32_t slot = MaterialTextureSlotOf(n); slot != UINT32_MAX) {
                    ShaderTexBindDesc bind;
                    bind.name = vDesc.Name;
                    bind.slot = slot;
                    bind.constantOffset = vDesc.StartOffset;
                    desc.textures.push_back(std::move(bind));
                    continue;
                }

                AppendReflectedVariables(var->GetType(), vDesc.Name, vDesc.StartOffset, vDesc.Size, desc.vars);
            }
        }
    }

    // PostProcConstants (b5) から custom* 変数を列挙
    // 共通 PostProcess Inspector が実際にシェーダーで使用される入力だけを表示するため。
    // PostProcConstants からは、名前が custom で始まる変数だけを列挙する (共通のポストプロセス Inspector が、シェーダーが実際に使う入力だけを出すため)。
    if (auto* postCb = refl->GetConstantBufferByName("PostProcConstants"))
    {
            D3D12_SHADER_BUFFER_DESC cbDesc{};
        if (SUCCEEDED(postCb->GetDesc(&cbDesc)))
        {
            for (UINT i = 0; i < cbDesc.Variables; ++i)
            {
                auto* var = postCb->GetVariableByIndex(i);
                D3D12_SHADER_VARIABLE_DESC vDesc{};
                D3D12_SHADER_TYPE_DESC tDesc{};
                if (FAILED(var->GetDesc(&vDesc)) || FAILED(var->GetType()->GetDesc(&tDesc)) || !vDesc.Name) {
                    continue;
                }
                const std::string_view name = vDesc.Name;
                if (!name.starts_with("custom")) {
                    continue;
                }

                AppendReflectedVariables(var->GetType(), vDesc.Name, vDesc.StartOffset, vDesc.Size, desc.postProcessVars);
            }
        }
    }

        // D3D_SIT_TEXTURE の束縛 (t0〜t4) は列挙しない。bindless では
        // ResourceDescriptorHeap から引くテクスチャが DXIL に束縛情報を残さないため、
        // この経路は «どのシェーダーでもテクスチャ 0 件» になる。枠の正本は
        // MaterialConstants の添字フィールドが持つ (上のループ)。
    // テクスチャ枠を番号順に並べる。
    std::sort(desc.textures.begin(), desc.textures.end(),
        [](const auto& a, const auto& b) { return a.slot < b.slot; });

    return desc;
}

// 頂点シェーダーの入力宣言を読み取り、D3D12 の入力レイアウト (どの位置にどの型のデータがあるか) を作る。
// 頂点バッファは詰めて並んでいる前提で、要素の大きさを足して位置 (byteOffset) を決める。
bool DX12Shader::ReflectVertexInput()
{
    Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection =
        CreateShaderReflection(m_vertexBlob);
    if (!reflection) {
        return false;
    }
    D3D12_SHADER_DESC shaderDesc{};
    if (FAILED(reflection->GetDesc(&shaderDesc))) {
        return false;
    }
    // セマンティクス名 (POSITION, NORMAL など) の文字列は、入力要素が指すので、再確保で移動しないよう先に領域を確保しておく。
    m_semanticNames.reserve(shaderDesc.InputParameters);
    m_inputElements.reserve(shaderDesc.InputParameters);
    UINT byteOffset = 0;
    for (UINT index = 0; index < shaderDesc.InputParameters; ++index) {
        D3D12_SIGNATURE_PARAMETER_DESC parameter{};
        if (FAILED(reflection->GetInputParameterDesc(index, &parameter))
            // SV_VertexID のようなシステム値は頂点バッファの要素ではないので飛ばす。
            || parameter.SystemValueType != D3D_NAME_UNDEFINED) {
            continue;
        }
        m_semanticNames.emplace_back(parameter.SemanticName);
        D3D12_INPUT_ELEMENT_DESC element{};
        element.SemanticName = m_semanticNames.back().c_str();
        element.SemanticIndex = parameter.SemanticIndex;
        element.InputSlot = 0;
        element.AlignedByteOffset = byteOffset;
        element.InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        // Mask は使う成分 (x, y, z, w) のビット。1 成分なら 4 バイト、2 成分なら 8 バイト、…のように、成分数から形式 (R32 / R32G32 / ...) と大きさを決める。
        const bool isUInt = parameter.ComponentType == D3D_REGISTER_COMPONENT_UINT32;
        if (parameter.Mask <= 0x1) {
            element.Format = isUInt ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R32_FLOAT;
            byteOffset += 4;
        } else if (parameter.Mask <= 0x3) {
            element.Format = isUInt ? DXGI_FORMAT_R32G32_UINT : DXGI_FORMAT_R32G32_FLOAT;
            byteOffset += 8;
        } else if (parameter.Mask <= 0x7) {
            element.Format = isUInt ? DXGI_FORMAT_R32G32B32_UINT : DXGI_FORMAT_R32G32B32_FLOAT;
            byteOffset += 12;
        } else {
            element.Format = isUInt ? DXGI_FORMAT_R32G32B32A32_UINT : DXGI_FORMAT_R32G32B32A32_FLOAT;
            byteOffset += 16;
        }
        m_inputElements.push_back(element);
        // 診断: リフレクションが決めた各要素のオフセットを残す。実バッファのレイアウトと
        // ずれていた場合 (パディングや宣言順の差)、ここのログが照合の起点になる。
        FBZZ_LOG_DEBUG("DX12Shader:   input[%zu] %s%u offset=%u mask=0x%X %s",
                      m_inputElements.size() - 1, parameter.SemanticName, parameter.SemanticIndex,
                      element.AlignedByteOffset, parameter.Mask, isUInt ? "uint" : "float");
    }
    m_reflectedStride = byteOffset;
    return true;
}

} // namespace fbzz::renderer
