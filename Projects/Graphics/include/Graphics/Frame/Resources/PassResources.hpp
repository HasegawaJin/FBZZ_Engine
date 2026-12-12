/// @file    PassResources.hpp
/// @brief   パスが申告した名前からだけ実体を引ける PassResources (登録簿 RenderResourceRegistry と申告器 PassBuilder は別ヘッダー)。
/// @author  Hasegawa Jin
/// @date    2026-09-10

/// @note このエンジンのレンダーパスは長らく «グラフへ文字列名を申告する» 層と
/// @note «パス本体が実ハンドルを束縛する» 層が独立していて、両者を同期させる仕組みが
/// @note 無かった。実際に食い違いが起き、Output を誰も書かないフレームが出た。

/// @note ここで «名前» を唯一の正本にする。パスが書くのは種別つきの ID (GraphResourceId) で、名前は ID から取り出す。
/// @note - RenderResourceRegistry … (RenderResourceRegistry.hpp) 名前 → 実ハンドル。埋めるのはパイプラインを組む側
/// @note - PassBuilder            … (Frame/RenderGraph/PassBuilder.hpp) パスが読む/書くものを申告する (Setup)
/// @note - PassResources          … 申告した名前からだけ実体を引ける (Execute)
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/Frame/Resources/RenderResourceRegistry.hpp>
#include <Graphics/Frame/RenderGraph/PassBuilder.hpp>
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphAccess.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>

#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @note Execute から実体を引く口。申告していない資源は引けない。ID の種別に合う口 (Target・Texture など) だけが使える。

/// @note 未申告アクセスは «最初は警告» にしてある。いきなり落とすとエディタが起動しなく
/// @note なるため。ログが空になってから assert へ昇格させる (計画 Phase 4.4)。
class PassResources {
public:
    /// @param[in] blackboard パス間の値を保持するブラックボード。null 不可で、持ち主は呼び出し側 (グラフ内は RenderPipeline、グラフ外は RenderPassResourceAccess::outsideGraphBlackboard)。
    PassResources(const RenderResourceRegistry& registry,
                  const std::vector<RenderResourceAccess>& accesses,
                  std::string_view passName,
                  RenderBlackboard* blackboard)
        : m_registry(registry), m_accesses(accesses), m_passName(passName), m_blackboard(blackboard) {}

    /// @brief 申告済みのレンダーターゲットのハンドルを ID で引く。未申告なら警告する。
    /// @param[in] id 資源の ID。種別の違う ID は渡せない。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::RenderTargetTag>
    Target(GraphTargetId id) const
    {
        WarnIfUndeclared(id.Name());
        return m_registry.Target(id);
    }

    /// @brief 申告済みのテクスチャのハンドルを ID で引く。未申告なら警告する。
    /// @param[in] id 資源の ID。種別の違う ID は渡せない。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag>
    Texture(GraphTextureId id) const
    {
        WarnIfUndeclared(id.Name());
        return m_registry.Texture(id);
    }

    /// @brief 申告済みのバッファのハンドルを ID で引く。未申告なら警告する。
    /// @param[in] id 資源の ID。種別の違う ID は渡せない。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::BufferTag>
    Buffer(GraphBufferId id) const
    {
        WarnIfUndeclared(id.Name());
        return m_registry.Buffer(id);
    }

    /// @brief 申告済みの構造化バッファのハンドルを ID で引く。未申告なら警告する。
    /// @param[in] id 資源の ID。種別の違う ID は渡せない。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::StructuredBufferTag>
    StructuredBuffer(GraphStructuredBufferId id) const
    {
        WarnIfUndeclared(id.Name());
        return m_registry.StructuredBuffer(id);
    }

    /// @brief 申告済みの加速構造のハンドルを ID で引く。未申告なら警告する。
    /// @param[in] id 資源の ID。種別の違う ID は渡せない。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::AccelerationStructureTag>
    AccelerationStructure(GraphAccelId id) const
    {
        WarnIfUndeclared(id.Name());
        return m_registry.AccelerationStructure(id);
    }

    /// @brief ブラックボードの値への参照を返す。申告していないキーは警告する。
    /// @param[in] key 読み書きする値のキー。
    /// @return このフレームの値への参照。書かれていなければ T{} で始まる。
    template<typename T>
    [[nodiscard]] T& Blackboard(BlackboardKey<T> key) const
    {
        WarnIfUndeclaredBlackboard(key.name);
        return m_blackboard->Get(key);
    }

    /// @brief 資源をこのパスが申告しているかを調べる。
    /// @param[in] id 資源の ID。
    /// @return 申告済みなら true。
    template<class Tag>
    [[nodiscard]] bool IsDeclared(GraphResourceId<Tag> id) const { return IsNameDeclared(id.Name()); }

    /// @brief ブラックボードのキーを申告しているかどうか。
    /// @param[in] keyName BlackboardKey::name。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsBlackboardDeclared(std::string_view keyName) const;

private:
    /// @brief 資源名をこのパスが申告しているか。申告は名前で記録されているので、名前で照合する。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsNameDeclared(std::string_view name) const;
    FBZZ_GRAPHICS_API void WarnIfUndeclared(std::string_view name) const;
    FBZZ_GRAPHICS_API void WarnIfUndeclaredBlackboard(std::string_view keyName) const;

    const RenderResourceRegistry&                              m_registry; ///< 論理名から、このフレームで束縛されている実リソースを探す登録表。
    const std::vector<RenderResourceAccess>&  m_accesses; ///< パスが構築時に宣言した読み書きの一覧。
    std::string_view                                           m_passName; ///< 宣言と異なるリソースを参照したとき診断に載せるパス名。
    RenderBlackboard*                                          m_blackboard = nullptr; ///< パス間の値を保持する借用ブラックボード。null にならない。持ち主は呼び出し側。
};

} // namespace fbzz::renderer
