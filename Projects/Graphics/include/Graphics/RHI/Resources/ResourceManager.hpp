/// @file    ResourceManager.hpp
/// @brief   Renderer リソースの窓口: 登録簿 (ResourceRegistry) を継承し、寿命・診断と種類ごとの窓口 (Textures など) の部品を持つ組み立て役。
/// @author  Hasegawa Jin
/// @date    2026-05-22
/// @note IRenderer の非公開生成 API を呼べるのは、このクラスが持つ種類ごとの窓口 (TextureStore など) だけ。
/// @note 実体は ResourcePool が unique_ptr で単独所有し、上位システムは ResourceHandle だけを持つ。
/// @note ハンドルの解決・返却・更新 (Get / Release / Update) は継承した ResourceRegistry、持ち主・世代・フレームは Lifetime()、
/// @note       生存資源の集計は Diagnostics()、生成と読み込みは Textures() / Shaders() / Buffers() / RenderTargets() / Pipelines() にある。
/// @note 窓口のヘッダーはここから include するので、ResourceManager を持つ側はそのまま全部の窓口に届く。
#pragma once
#include <Graphics/Api.hpp>
#include <Core/Memory/Diagnostics/AllocationInfo.hpp>
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include <Graphics/RHI/Resources/BufferStore.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/IAccelerationStructure.hpp>
#include <Graphics/RHI/Resources/PipelineStateStore.hpp>
#include <Graphics/RHI/Resources/RenderTargetStore.hpp>
#include <Graphics/RHI/Resources/ResourceDiagnostics.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include <Graphics/RHI/Resources/ResourcePool.hpp>
#include <Graphics/RHI/Resources/ResourceRegistry.hpp>
#include <Graphics/RHI/Resources/ShaderLibrary.hpp>
#include <Graphics/RHI/Resources/TextureStore.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/Textures/UploadStatus.hpp>
#include <Graphics/RHI/Shaders/ShaderCapabilities.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <typeindex>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::renderer {

class IRenderer;
class RenderResources;

/// @brief Renderer リソースの組み立て役。登録簿を継承し、寿命・診断・種類ごとの窓口を部品として持つ。
/// @note `resources.Get(handle)` / `Release(handle)` / `Update(handle, ...)` は継承した ResourceRegistry の関数。
/// @note 寿命 (持ち主・Reset・CurrentEpoch・FrameStamp) は `Lifetime()`、診断 (一覧・バイト数・リーク見張り) は `Diagnostics()`。
/// @note 生成と読み込みは種類ごとの窓口: `Textures().Load(path)`・`Buffers().CreateVertex(...)`・`RenderTargets().Create(...)` など。
class ResourceManager : public ResourceRegistry {
public:
    FBZZ_GRAPHICS_API explicit ResourceManager(IRenderer& renderer);
    FBZZ_GRAPHICS_API ~ResourceManager();

    /// @name 部品の窓口
    /// @{
    /// @brief 持ち主・Reset・世代・フレーム番号を扱う寿命の部品。
    [[nodiscard]] ResourceLifetime& Lifetime() { return m_lifetime; }
    [[nodiscard]] const ResourceLifetime& Lifetime() const { return m_lifetime; }
    /// @brief 生存資源の集計とリーク見張りを行う診断の部品。
    [[nodiscard]] ResourceDiagnostics& Diagnostics() { return m_diagnostics; }
    [[nodiscard]] const ResourceDiagnostics& Diagnostics() const { return m_diagnostics; }
    /// @brief テクスチャの読み込み・生成・パスキャッシュ・非同期転送。
    [[nodiscard]] TextureStore& Textures() { return m_textureStore; }
    [[nodiscard]] const TextureStore& Textures() const { return m_textureStore; }
    /// @brief シェーダーの読み込み・再読み込み・能力・エラー材質。
    [[nodiscard]] ShaderLibrary& Shaders() { return m_shaderLibrary; }
    [[nodiscard]] const ShaderLibrary& Shaders() const { return m_shaderLibrary; }
    /// @brief 頂点・インデックス・定数・構造化バッファと加速構造の生成、状態・メタデータの読み取り。
    [[nodiscard]] BufferStore& Buffers() { return m_bufferStore; }
    [[nodiscard]] const BufferStore& Buffers() const { return m_bufferStore; }
    /// @brief 描画先・キューブマップ・計算テクスチャ・動的テクスチャの生成と、色・深度のテクスチャの引き当て。
    [[nodiscard]] RenderTargetStore& RenderTargets() { return m_renderTargetStore; }
    [[nodiscard]] const RenderTargetStore& RenderTargets() const { return m_renderTargetStore; }
    /// @brief パイプライン状態 (PSO) の生成。
    [[nodiscard]] PipelineStateStore& Pipelines() { return m_pipelineStateStore; }
    [[nodiscard]] const PipelineStateStore& Pipelines() const { return m_pipelineStateStore; }
    /// @}

    /// @note 描画状態は Manager ごとに独立し、Reset で GPU 実体とともに破棄する。
    /// @note 定義は Features の RenderResources.cpp にある。RHI は前方宣言と IRenderStateOwner だけを持ち、Features を include しない。
    FBZZ_GRAPHICS_API RenderResources& Rendering();
    FBZZ_GRAPHICS_API void ReleaseRenderView(uint32_t key);

    /// @note Application が初期化時に登録する唯一のインスタンス。
    /// @note System から ResourceManager& を受け取れない場面で使うフォールバック。
    FBZZ_GRAPHICS_API static ResourceManager* Active();

private:
    TextureStore m_textureStore{*this}; ///< テクスチャの窓口。パスキャッシュと白テクスチャを持つので、寿命の部品より後に破棄する。
    ShaderLibrary m_shaderLibrary{*this}; ///< シェーダーの窓口。エラー材質を持つ。
    BufferStore m_bufferStore{*this}; ///< バッファ類と加速構造の窓口。
    RenderTargetStore m_renderTargetStore{*this}; ///< 描画先と計算テクスチャの窓口。
    PipelineStateStore m_pipelineStateStore{*this}; ///< PSO の窓口。
    ResourceLifetime m_lifetime{*this}; ///< 持ち主・Reset・世代・フレーム番号。生成物より先に破棄する (宣言順の最後から 2 番目)。
    ResourceDiagnostics m_diagnostics{*this}; ///< 生存資源の集計とリーク見張り。
};

} // namespace fbzz::renderer
