/// @file    GraphResourceTable.hpp
/// @brief   1 フレームの描画グラフへ申告する資源 (申告と実体の組) と最終出力の表。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

class GraphFingerprint;
class RenderGraphDeclaration;
class RenderResourceRegistry;

/// @brief 1 フレームの描画グラフへ申告する資源と最終出力の表。RenderPipeline が 1 つ持ち、BeginBuild で空にする。
/// @note 論理資源ごとに «申告 (記述)» と «実体 (ハンドル)» を同じ行に持つ。
/// @note 以前は依存解析用の申告と RenderResourceRegistry への実体の登録が別々に維持され、片方だけ書いても計画は通るため
/// @note «申告したのに実体が無い» が静かに成立した。同じ引数列に並べ、片方だけ書けなくする。
/// @note 同じ表から、計画の鍵 (MixInto)・グラフの宣言 (DeclareInto)・実体の登録簿 (BindTo) の 3 つを導く。別々に持ち回らない。
class GraphResourceTable {
public:
    /// @brief 表を空にする。容量は残す。
    FBZZ_GRAPHICS_API void Clear();

    /// @brief 実体を呼び出し側が持つ描画先を申告する。確保はしない。
    FBZZ_GRAPHICS_API void DeclareTarget(GraphTargetId id, ResourceHandle<RenderTargetTag> handle, RenderGraphResourceDesc desc);
    /// @brief 実体を呼び出し側が持つテクスチャを申告する。
    FBZZ_GRAPHICS_API void DeclareTexture(GraphTextureId id, ResourceHandle<TextureTag> handle, RenderGraphResourceDesc desc);
    /// @brief グラフが所有する一時の描画先を申告する。実体は計画が決めた置き場所へ TransientResources が作る。
    /// @param[in] desc 形 (寸法・形式・色の数・深度)。kind と owned・transient はこの関数が決める。
    FBZZ_GRAPHICS_API void DeclareTransientTarget(GraphTargetId id, RenderGraphResourceDesc desc);
    /// @brief グラフが所有する一時の Compute 用テクスチャ (UAV で書ける 2D、RGBA16F) を申告する。
    FBZZ_GRAPHICS_API void DeclareTransientTexture(GraphTextureId id, RenderGraphResourceDesc desc);
    /// @brief 実体を呼び出し側が持つバッファを申告する。stride は頂点幅 [byte]、raw / index Buffer では 0。
    FBZZ_GRAPHICS_API void DeclareBuffer(GraphBufferId id, ResourceHandle<BufferTag> handle, RenderGraphResourceDesc desc);
    /// @brief 実体を呼び出し側が持つ構造化バッファを申告する。種別は Buffer とし、byteSize / stride で記述する。
    FBZZ_GRAPHICS_API void DeclareStructuredBuffer(GraphStructuredBufferId id, ResourceHandle<StructuredBufferTag> handle,
                                                   RenderGraphResourceDesc desc);
    /// @brief 実体を呼び出し側が持つ加速構造を申告する。領域の使い回し (エイリアス) はしない。状態と構築の同期はバックエンドの契約。
    FBZZ_GRAPHICS_API void DeclareAccelerationStructure(GraphAccelId id, ResourceHandle<AccelerationStructureTag> handle,
                                                        RenderGraphResourceDesc desc);

    /// @brief グラフの最終出力の名前を設定する。出力へ寄与しないパスは刈られる。
    FBZZ_GRAPHICS_API void SetOutputNames(std::initializer_list<std::string_view> outputs);

    /// @brief 申告した資源のうち、呼び出し側が実体を持つものを登録簿へ登録する。登録簿は先に空にする。
    /// @param[out] registry パスが ID から実体を引く登録簿。
    /// @note 一時資源は実体がまだ無いので登録しない (計画のあとで TransientResources::Bind が登録する)。
    FBZZ_GRAPHICS_API void BindTo(RenderResourceRegistry& registry) const;

    /// @brief 資源の記述と最終出力を、計画の鍵へ混ぜる。寸法が変われば鍵も変わる。
    FBZZ_GRAPHICS_API void MixInto(GraphFingerprint& fingerprint) const;

    /// @brief 資源の記述と最終出力を、グラフの宣言へ書く。
    FBZZ_GRAPHICS_API void DeclareInto(RenderGraphDeclaration& declaration) const;

private:
    /// @brief 1 つの論理資源の申告と実体。各ハンドルのうち宣言した型だけが有効になる。
    struct Entry {
        std::string                                    name; ///< パスが資源の読み書きを宣言する際の論理名。
        RenderGraphResourceDesc                        desc; ///< グラフへ渡す資源の形式、寸法、所有・寿命の属性。
        ResourceHandle<RenderTargetTag>                target; ///< RenderTarget 宣言が参照する非所有ハンドル。
        ResourceHandle<TextureTag>                     texture; ///< Texture 宣言が参照する非所有ハンドル。
        ResourceHandle<BufferTag>                      buffer; ///< Buffer 宣言が参照する非所有ハンドル。
        ResourceHandle<StructuredBufferTag>            structuredBuffer; ///< 構造化 Buffer 宣言が参照する非所有ハンドル。
        ResourceHandle<AccelerationStructureTag>       accelerationStructure; ///< レイ用加速構造の宣言が参照する非所有ハンドル。
    };

    std::vector<Entry>       m_entries; ///< 申告の順に並べた論理資源。
    std::vector<std::string> m_outputs; ///< 依存解決時にグラフの最終出力として残す論理資源名。
};

} // namespace fbzz::renderer
