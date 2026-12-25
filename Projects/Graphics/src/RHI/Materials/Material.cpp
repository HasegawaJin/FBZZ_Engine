/// @file    Material.cpp
/// @brief   Material の GPU パラメーター初期化と転送。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Core/Util/Fnv1a.hpp>
#include "Graphics/RHI/Materials/Material.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include "Graphics/RHI/Resources/Buffers/IConstantBuffer.hpp"
#include "Graphics/RHI/Shaders/IShader.hpp"
#include "MaterialTransferPayload.hpp"
#include <algorithm>
#include <cstring>
#include <utility>

namespace fbzz::renderer {

namespace {

/// @brief テクスチャの有無のビット列と bindless の番号を、定数の配列へ書き込む。
/// @param[in] resources テクスチャの実体を引く管理器。
/// @param[in] desc 書き込む位置を決めるシェーダーの記述子。
/// @param[in] textures スロット番号で並んだテクスチャ。
/// @param[in,out] params 定数の配列。
void WriteTextureFields(ResourceManager& resources, const ShaderDescriptor& desc,
    std::span<const ResourceHandle<TextureTag>> textures, std::span<uint8_t> params)
{
    // textureMask を textures の有効性から計算して書き込む。
    // エディターでテクスチャを差し替えても自動反映されるよう毎フレーム再計算する。
    if (desc.textureMaskOffset != UINT32_MAX
        && desc.textureMaskOffset + 4 <= static_cast<uint32_t>(params.size()))
    {
        uint32_t mask = 0;
        for (size_t i = 0; i < textures.size() && i < 8; ++i) {
            if (textures[i].IsValid()) {
                mask |= (1u << i);
            }
        }
        std::memcpy(params.data() + desc.textureMaskOffset, &mask, sizeof(uint32_t));
    }

    // bindless の添字を MaterialConstants へ毎フレーム書き込む。添字はテクスチャの生存に
    // 紐づき、差し替え・再読み込み・ホットリロードで変わるため、焼き込むと前のテクスチャが
    // 貼られたままになる。未割り当てを INVALID で埋めるのは、0 がヒープ先頭の有効な
    // ディスクリプタで「差していない」と区別できないため。シェーダーは添字の有効判定で分岐する。
    for (const auto& bind : desc.textures) {
        if (bind.constantOffset == UINT32_MAX
            || bind.constantOffset + sizeof(uint32_t) > params.size()) {
            continue;
        }
        uint32_t index = INVALID_BINDLESS_INDEX;
        if (bind.slot < textures.size()) {
            if (const ITexture* texture = resources.Get(textures[bind.slot])) {
                index = texture->GetBindlessIndex();
            }
        }
        std::memcpy(params.data() + bind.constantOffset, &index, sizeof(uint32_t));
    }
}

/// @note 作成元が終了済みなら返却せず、別の Manager を経由しない。
// マテリアルが持つ定数バッファー (シェーダーへ渡すパラメーターの置き場) を解放して、ハンドルを空にする。
// 作成元のリソース管理が既に終了していれば、解放せずハンドルだけ捨てる。
void ReleaseParamsBuffer(ResourceHandle<ConstantBufferTag>& buffer)
{
    if (!buffer.IsValid()) {
        return;
    }
    if (ResourceManager* resources = ResourceLifetime::FindOwner(buffer.owner)) {
        resources->Release(buffer);
    }
    buffer = {};
}

} // namespace

namespace material_transfer_detail {
namespace {
// 今このスレッドで有効な「材質データ転送の範囲」。入れ子の範囲を辿るために、現在のものを覚える。
thread_local MaterialTransferPayloadScope* s_currentMaterialTransfer = nullptr;

// バイト列の FNV-1a ハッシュ (内容を 64 ビットの数 1 つにまとめる単純な方法) を求める。
// 同じ内容のデータをすばやく見つけるための目印で、一致したら続けて実際のバイト比較をする。
uint64_t PayloadHash(std::span<const uint8_t> bytes)
{
    uint64_t hash = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
    for (const uint8_t value : bytes) {
        hash = (hash ^ value) * ::fbzz::util::FNV1A_64_PRIME;
    }
    return hash;
}

/// @note ハッシュ計算・比較・確保・登録までを 1 つの区間として扱い、その間は再入を許さない。
// 範囲の間だけ「処理中」の旗を立て、再入を検出できるようにする。
class MaterialTransferBusyScope final {
public:
    explicit MaterialTransferBusyScope(bool& busy) : m_busy(busy) { m_busy = true; }
    ~MaterialTransferBusyScope() { m_busy = false; }

private:
    bool& m_busy;
};
} // namespace

// 材質データ転送の範囲を開始する。同じ範囲内で同じ内容の定数データが何度も出てきたら、コピーを共有して無駄を省く。
// 入れ子の深さを数え、上限を超えるか、記録側のスレッドでなければ共有の対象にしない (m_eligible を false にする)。
MaterialTransferPayloadScope::MaterialTransferPayloadScope(ResourceManager& resources) noexcept
    : m_previous(s_currentMaterialTransfer), m_resources(&resources), m_facade(&resources.Buffers().MaterialTransferRenderer())
    , m_resourceInstance(resources.GetInstanceId())
{
    if (m_previous) {
        m_depth = m_previous->m_depth < MAX_DEPTH
            ? static_cast<uint8_t>(m_previous->m_depth + 1) : static_cast<uint8_t>(MAX_DEPTH + 1);
    }
    m_eligible = m_depth <= MAX_DEPTH && IsRegisteredOwnedTransferProducer(*m_facade);
    s_currentMaterialTransfer = this;
}

// 範囲を終え、ひとつ外側の範囲を現在のものに戻す。
MaterialTransferPayloadScope::~MaterialTransferPayloadScope()
{
    s_currentMaterialTransfer = m_previous;
}

// 定数バッファーへ書くバイト列を、共有可能なコピーにして返す。同じ内容が既にあれば、それを使い回す。
// 共有の条件を満たさない (範囲外・空・大きすぎる・上限に達した) 場合は空を返し、呼び出し側が通常の経路で書き込む。
std::shared_ptr<const OwnedConstantBufferData> MaterialTransferPayloadScope::CopyOrReuse(
    ResourceManager& resources, std::span<const uint8_t> bytes)
{
    // 現在の範囲が無い、対象外、処理中 (再入)、別のリソース管理、サイズ範囲外のどれかなら、共有せず空を返す。
    auto* scope = s_currentMaterialTransfer;
    if (!scope || !scope->m_eligible || scope->m_busy || scope->m_resources != &resources
        || scope->m_resourceInstance != resources.GetInstanceId()
        || !resources.Buffers().IsMaterialTransferProducer(scope->m_facade)
        || bytes.empty() || bytes.size() > MAX_PAYLOAD_BYTES) {
        return {};
    }
    // ここから先は再入しないよう印を立て、同じ内容が既にあるか順に探す。ハッシュが一致し、さらにバイト列も一致すれば同じ内容。
    const MaterialTransferBusyScope busy(scope->m_busy);
    const uint64_t hash = PayloadHash(bytes);
    for (size_t i = 0; i < scope->m_count; ++i) {
        const auto& entry = scope->m_entries[i];
        const auto stored = entry.payload->Bytes();
        if (entry.hash == hash && stored.size() == bytes.size()
            && std::memcmp(stored.data(), bytes.data(), bytes.size()) == 0) {
            return entry.payload;
        }
    }
    // 記録できる件数や合計サイズの上限を超えるなら、新しいコピーは作らない。
    if (scope->m_count == MAX_ENTRIES || bytes.size() > MAX_SCOPE_BYTES - scope->m_ownedBytes) {
        return {};
    }
    // 新しい内容として所有コピーを作り、記録に加える。
    auto payload = std::make_shared<const OwnedConstantBufferData>(bytes);
    // 持ち主が確保したコピー自身からハッシュを求める。元の入力や登録済みエントリーへの参照を、外へ漏らさないため。
    scope->m_entries[scope->m_count] = {PayloadHash(payload->Bytes()), payload};
    ++scope->m_count;
    scope->m_ownedBytes += payload->Bytes().size();
    return payload;
}

} // namespace material_transfer_detail

// マテリアルを壊すとき、持っている定数バッファーも解放する。
Material::~Material()
{
    ReleaseParamsBuffer(paramsBuffer);
}

// ムーブ構築。中身を移し、移し元が同じバッファーを二重に解放しないよう、移し元のハンドルを空にする。
Material::Material(Material&& other) noexcept
    : shader(other.shader)
    , textures(std::move(other.textures))
    , paramsBuffer(other.paramsBuffer)
    , paramData(std::move(other.paramData))
    , shaderPath(std::move(other.shaderPath))
    , dielectric(other.dielectric)
    , m_sentBuffer(other.m_sentBuffer)
{
    other.paramsBuffer = {};
    other.m_sentBuffer = {};
}

// ムーブ代入。自分の古い定数バッファーを先に解放してから中身を移し、移し元のハンドルを空にする。
Material& Material::operator=(Material&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    ReleaseParamsBuffer(paramsBuffer);
    shader       = other.shader;
    textures     = std::move(other.textures);
    paramsBuffer = other.paramsBuffer;
    paramData    = std::move(other.paramData);
    shaderPath   = std::move(other.shaderPath);
    dielectric   = other.dielectric;
    m_sentBuffer = other.m_sentBuffer;
    other.paramsBuffer = {};
    other.m_sentBuffer = {};
    return *this;
}

// GPU 上のリソース (定数バッファー) を除いて、マテリアルの設定だけを複製する。複製側は使うときに自分のバッファーを作る。
Material Material::CloneWithoutGpuResources() const
{
    Material clone;
    clone.shader     = shader;
    clone.textures   = textures;
    clone.paramData  = paramData;
    clone.shaderPath = shaderPath;
    clone.dielectric = dielectric;
    return clone;
}

// シェーダーの定数バッファーのサイズに合わせて、CPU 側の配列と GPU 側の定数バッファーを用意する。
// 既に十分な大きさの GPU バッファーがあれば作り直さず再利用する。
void Material::Init(ResourceManager& resources, uint32_t cbufferSize, Where where)
{
    // 呼び出し側が CPU 配列を先に組み直すため、容量は GPU 実体で判定する。
    // DX12 は 256 byte 単位で確保するので、必要量以上なら再利用できる。
    // CPU 側の配列を必要なサイズへそろえ、0 で埋める。
    if (paramData.size() != cbufferSize) {
        paramData.assign(cbufferSize, 0u);
        m_sentBuffer = {};
    }
    const auto* buffer = resources.Get(paramsBuffer);
    if (buffer && cbufferSize > 0 && buffer->GetSize() >= cbufferSize) {
        return;
    }
    // 足りない (または大きさが合わない) ので、古いバッファーを解放してから作り直す。
    if (paramsBuffer.IsValid()) {
        // ハンドルの上書きだけでは旧 ConstantBuffer が ResourceManager に残るため、
        // シェーダー変更でレイアウトが変わる前に明示的に解放する。
        resources.Release(paramsBuffer);
        paramsBuffer = {};
    }
    if (cbufferSize > 0) {
        paramsBuffer = resources.Buffers().CreateConstant(cbufferSize, where);
    }
}

// マテリアルのパラメーターを GPU の定数バッファーへ送る。毎フレーム、描画の直前に呼ばれる。
// テクスチャの有無を表すビット列と、bindless の番号を CPU 側の配列へ書き込み、まとめて GPU へコピーする。
void Material::Upload(ResourceManager& resources, const ShaderDescriptor& desc, Where where)
{
    Init(resources, desc.cbufferSize, where);
    if (!paramsBuffer.IsValid()) {
        return;
    }
    if (paramData.size() != desc.cbufferSize) {
        return;
    }
    WriteTextureFields(resources, desc, textures, paramData);
    Transfer(resources);
}

/// @brief 中身が前回と変わったときだけ、マテリアルのパラメーターを GPU へ送る。
/// @note 定数バッファーは CPU 側に控えを持ち、送り直さなくても次のフレームで同じ中身が使われる。
void Material::UploadIfChanged(ResourceManager& resources, const ShaderDescriptor& desc, std::span<uint8_t> params, Where where)
{
    Init(resources, desc.cbufferSize, where);
    const bool transferable = paramsBuffer.IsValid() && params.size() == desc.cbufferSize;
    if (transferable) {
        WriteTextureFields(resources, desc, textures, params);
        if (m_sentBuffer == paramsBuffer && std::equal(params.begin(), params.end(), paramData.begin(), paramData.end())) {
            return;
        }
    }

    // 送る条件がそろわないときも、CPU 側の値だけは新しくしておく。
    paramData.assign(params.begin(), params.end());
    m_sentBuffer = {};
    if (transferable) {
        Transfer(resources);
    }
}

/// @brief paramData を GPU の定数バッファーへ送り、送った先を覚える。
void Material::Transfer(ResourceManager& resources)
{
    m_sentBuffer = paramsBuffer;
    // 転送の範囲内で同じ内容を共有できるならそのコピーを渡し、そうでなければ通常の更新で書き込む。
    if (auto payload = material_transfer_detail::MaterialTransferPayloadScope::CopyOrReuse(resources, paramData)) {
        resources.Buffers().UpdateOwnedMaterialBytes(paramsBuffer, std::move(payload));
    }
    else {
        resources.Update(paramsBuffer, paramData.data(),
                         static_cast<uint32_t>(paramData.size()));
    }
}

} // namespace fbzz::renderer
