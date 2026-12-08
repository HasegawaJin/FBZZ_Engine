/// @file    PassResources.hpp
/// @brief   パスが申告した名前からだけ実体を引ける PassResources (登録簿 RenderResourceRegistry と申告器 PassBuilder は別ヘッダー)。
/// @author  Hasegawa Jin
/// @date    2026-09-10

/// @note このエンジンのレンダーパスは長らく «グラフへ文字列名を申告する» 層と
/// @note «パス本体が実ハンドルを束縛する» 層が独立していて、両者を同期させる仕組みが
/// @note 無かった。実際に食い違いが起き、Output を誰も書かないフレームが出た。

/// @note ここで «名前» を唯一の正本にする。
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

/// @note Execute から実体を引く口。申告していない名前は引けない。

/// @note 未申告アクセスは «最初は警告» にしてある。いきなり落とすとエディタが起動しなく
/// @note なるため。ログが空になってから assert へ昇格させる (計画 Phase 4.4)。
class PassResources {
public:
    /// @param[in] blackboard パス間の値を保持するブラックボード。null のときは Blackboard() が使い捨ての領域を返す。
    PassResources(const RenderResourceRegistry& registry,
                  const std::vector<RenderResourceAccess>& accesses,
                  std::string_view passName,
                  RenderBlackboard* blackboard = nullptr)
        : m_registry(registry), m_accesses(accesses), m_passName(passName), m_blackboard(blackboard) {}

    /// @brief 申告済みのレンダーターゲットのハンドルを名前で引く。未申告なら警告する。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::RenderTargetTag>
    Target(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.Target(name);
    }

    /// @brief 申告済みのテクスチャのハンドルを名前で引く。未申告なら警告する。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag>
    Texture(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.Texture(name);
    }

    /// @brief 申告済みのバッファのハンドルを名前で引く。未申告なら警告する。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::BufferTag>
    Buffer(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.Buffer(name);
    }

    /// @brief 申告済みの構造化バッファのハンドルを名前で引く。未申告なら警告する。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::StructuredBufferTag>
    StructuredBuffer(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.StructuredBuffer(name);
    }

    /// @brief 申告済みの加速構造のハンドルを名前で引く。未申告なら警告する。
    /// @param[in] name リソース名。
    /// @return 束縛済みのハンドル。未束縛なら無効なハンドル。
    [[nodiscard]] renderer::ResourceHandle<renderer::AccelerationStructureTag>
    AccelerationStructure(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.AccelerationStructure(name);
    }

    /// @brief ブラックボードの値への参照を返す。申告していないキーは警告する。
    /// @param[in] key 読み書きする値のキー。
    /// @return このフレームの値への参照。書かれていなければ T{} で始まる。
    template<typename T>
    [[nodiscard]] T& Blackboard(BlackboardKey<T> key) const
    {
        WarnIfUndeclaredBlackboard(key.name);
        return (m_blackboard ? *m_blackboard : OutsideGraphBlackboard()).Get(key);
    }

    /// @brief リソース名をこのパスが申告しているかを調べる。
    /// @param[in] name リソース名。
    /// @return 申告済みなら true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsDeclared(std::string_view name) const;

    /// @brief ブラックボードのキーを申告しているかどうか。
    /// @param[in] keyName BlackboardKey::name。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsBlackboardDeclared(std::string_view keyName) const;

private:
    FBZZ_GRAPHICS_API void WarnIfUndeclared(std::string_view name) const;
    FBZZ_GRAPHICS_API void WarnIfUndeclaredBlackboard(std::string_view keyName) const;

    /// @note パイプラインの外 (ブラックボードを渡されない呼び出し) で使う、スレッドごとの使い捨ての領域。
    FBZZ_GRAPHICS_API static RenderBlackboard& OutsideGraphBlackboard();

    const RenderResourceRegistry&                              m_registry; ///< 論理名から、このフレームで束縛されている実リソースを探す登録表。
    const std::vector<RenderResourceAccess>&  m_accesses; ///< パスが構築時に宣言した読み書きの一覧。
    std::string_view                                           m_passName; ///< 宣言と異なるリソースを参照したとき診断に載せるパス名。
    RenderBlackboard*                                          m_blackboard = nullptr; ///< パス間の値を保持する借用ブラックボード。null ならグラフの外。
};

} // namespace fbzz::renderer
