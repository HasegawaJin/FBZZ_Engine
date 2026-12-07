/// @file    PassResources.hpp
/// @brief   パスの «申告» と «実体» を結ぶ 3 つの型 (登録簿 / 申告器 / 引き出し口)。
/// @author  Hasegawa Jin
/// @date    2026-09-10

/// @note このエンジンのレンダーパスは長らく «グラフへ文字列名を申告する» 層と
/// @note «パス本体が実ハンドルを束縛する» 層が独立していて、両者を同期させる仕組みが
/// @note 無かった。実際に食い違いが起き、Output を誰も書かないフレームが出た。

/// @note ここで «名前» を唯一の正本にする。
/// @note - RenderResourceRegistry … 名前 → 実ハンドル。埋めるのはパイプラインを組む側
/// @note - PassBuilder            … パスが読む/書くものを申告する (Setup)
/// @note - PassResources          … 申告した名前からだけ実体を引ける (Execute)
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/RenderGraph/RenderGraph.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>

#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @note 名前 → 実ハンドルの対応表。1 フレームぶんの «今この名前が指している実体»。
/// @note 名前で持つ理由: グラフへ申告するのも名前なので、両者を同じ鍵で引けば «申告したのに
/// @note 別の実体を束縛する» が構造的に起きなくなる。
class RenderResourceRegistry {
public:
    void Clear()
    {
        m_targets.clear();
        m_textures.clear();
        m_buffers.clear();
        m_structuredBuffers.clear();
        m_accelerationStructures.clear();
    }

    void BindTarget(std::string_view name, renderer::ResourceHandle<renderer::RenderTargetTag> handle)
    {
        m_targets[std::string(name)] = handle;
    }

    void BindTexture(std::string_view name, renderer::ResourceHandle<renderer::TextureTag> handle)
    {
        m_textures[std::string(name)] = handle;
    }

    void BindBuffer(std::string_view name, renderer::ResourceHandle<renderer::BufferTag> handle)
    {
        m_buffers[std::string(name)] = handle;
    }

    void BindStructuredBuffer(std::string_view name,
                              renderer::ResourceHandle<renderer::StructuredBufferTag> handle)
    {
        m_structuredBuffers[std::string(name)] = handle;
    }

    void BindAccelerationStructure(std::string_view name,
                                   renderer::ResourceHandle<renderer::AccelerationStructureTag> handle)
    {
        m_accelerationStructures[std::string(name)] = handle;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::RenderTargetTag>
    Target(std::string_view name) const
    {
        const auto it = m_targets.find(std::string(name));
        return it == m_targets.end() ? renderer::ResourceHandle<renderer::RenderTargetTag>{} : it->second;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag>
    Texture(std::string_view name) const
    {
        const auto it = m_textures.find(std::string(name));
        return it == m_textures.end() ? renderer::ResourceHandle<renderer::TextureTag>{} : it->second;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::BufferTag>
    Buffer(std::string_view name) const
    {
        const auto it = m_buffers.find(std::string(name));
        return it == m_buffers.end() ? renderer::ResourceHandle<renderer::BufferTag>{} : it->second;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::StructuredBufferTag>
    StructuredBuffer(std::string_view name) const
    {
        const auto it = m_structuredBuffers.find(std::string(name));
        return it == m_structuredBuffers.end() ? renderer::ResourceHandle<renderer::StructuredBufferTag>{} : it->second;
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::AccelerationStructureTag>
    AccelerationStructure(std::string_view name) const
    {
        const auto it = m_accelerationStructures.find(std::string(name));
        return it == m_accelerationStructures.end() ? renderer::ResourceHandle<renderer::AccelerationStructureTag>{} : it->second;
    }

    /// @note 束縛済みの名前を走査する。
    /// @note 引きだけでなく走査も要る理由: 診断側は «どの名前が差さっているか» を知る術が無く、
    /// @note 見たいリソース名を手で書き写すしかなかった (写した一覧は必ず本体と食い違う)。
    /// @note 走査順は unordered_map の内部順。表示する側が並べ替えること。
    template<typename Fn>
    void ForEachTarget(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_targets) {
            fn(name, handle);
        }
    }

    template<typename Fn>
    void ForEachTexture(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_textures) {
            fn(name, handle);
        }
    }

    template<typename Fn>
    void ForEachBuffer(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_buffers) {
            fn(name, handle);
        }
    }

    template<typename Fn>
    void ForEachStructuredBuffer(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_structuredBuffers) {
            fn(name, handle);
        }
    }

    template<typename Fn>
    void ForEachAccelerationStructure(Fn&& fn) const
    {
        for (const auto& [name, handle] : m_accelerationStructures) {
            fn(name, handle);
        }
    }

private:
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::RenderTargetTag>> m_targets; ///< 論理名から現在の描画ターゲットを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::TextureTag>>      m_textures; ///< 論理名から現在のテクスチャを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::BufferTag>> m_buffers; ///< 論理名から現在のバッファを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::StructuredBufferTag>> m_structuredBuffers; ///< 論理名から現在の構造化バッファを引く登録表。
    std::unordered_map<std::string, renderer::ResourceHandle<renderer::AccelerationStructureTag>> m_accelerationStructures; ///< 論理名から現在のレイ追跡用加速構造を引く登録表。
};

/// @note パスが «何を読み、何を書くか» を申告する唯一の場所 (IRenderPass::Setup)。
class PassBuilder {
public:
    using Usage  = renderer::RenderGraph::ResourceUsage;
    using Access = renderer::RenderGraph::ResourceAccess;
    using Purpose = renderer::RenderGraph::ResourceAccessPurpose;

    PassBuilder() = default;
    /// @note 前回の申告内容を捨て容量だけを借り、Setup 後の MoveOut で呼出し元へ返す。
    PassBuilder(std::vector<Access>&& accesses, std::string&& autoTarget)
        : m_accesses(std::move(accesses)), m_autoTarget(std::move(autoTarget))
    {
        m_accesses.clear();
        m_autoTarget.clear();
    }

    PassBuilder& Read(std::string_view name)      { return Add(name, Usage::Read); }
    PassBuilder& Write(std::string_view name)     { return Add(name, Usage::Write); }
    PassBuilder& ReadWrite(std::string_view name) { return Add(name, Usage::ReadWrite); }

    PassBuilder& Read(std::string_view name, Purpose purpose) { return Add(name, Usage::Read, purpose); }
    PassBuilder& Write(std::string_view name, Purpose purpose) { return Add(name, Usage::Write, purpose); }
    PassBuilder& ReadWrite(std::string_view name, Purpose purpose) { return Add(name, Usage::ReadWrite, purpose); }

    /// @brief ブラックボードの値を書くと申告する。書き手→読み手の順序は資源と同じ仕組みで解析する。
    /// @param[in] key 書く値のキー。
    template<typename T>
    PassBuilder& WriteBlackboard(BlackboardKey<T> key) { return Add(BlackboardResourceName(key.name), Usage::Write); }

    /// @brief ブラックボードの値を読むと申告する。書き手が 1 つも居ないと Plan が失敗する。
    /// @param[in] key 読む値のキー。
    template<typename T>
    PassBuilder& ReadBlackboard(BlackboardKey<T> key) { return Add(BlackboardResourceName(key.name), Usage::Read); }

    /// @brief ブラックボードの値を読み書きすると申告する (読んでから更新するパス)。
    /// @param[in] key 読み書きする値のキー。
    template<typename T>
    PassBuilder& ReadWriteBlackboard(BlackboardKey<T> key) { return Add(BlackboardResourceName(key.name), Usage::ReadWrite); }

    /// @brief ブラックボードの値を読むと申告する。書き手のパスが載っていなければ T{} を読む (Plan は失敗しない)。
    /// @param[in] key 読む値のキー。
    /// @note 書き手のパスが条件付きで載る値 (SSR の結果など) を後段が読む場合に使う。書き手が載るときは順序を守る。
    template<typename T>
    PassBuilder& ReadBlackboardIfWritten(BlackboardKey<T> key)
    {
        return Add(BlackboardResourceName(key.name), Usage::Read, Purpose::OPTIONAL_READ);
    }

    /// @note 組み立て済みの申告をそのまま載せる。
    /// @note 登録時点で accesses を持つアダプタ (LambdaPass) が usage を Read/Write/ReadWrite へ
    /// @note 場合分けし直さずに済むようにする。
    PassBuilder& Declare(const Access& access) { m_accesses.push_back(access); return *this; }

    /// @note Execute の直前に、この名前の RT を自動で束縛する。
    /// @note «Write が 1 つなら自動» にしない理由: Setup へ Write を足しただけで自動束縛が黙って
    /// @note 消えることになり、«前のパスが残した束縛に依存する» のと同じ暗黙依存になる。明示的に
    /// @note 宣言させる。
    /// @note 1 パス内で束縛を切り替えるパス (Shadow/Water/キューブ面) は呼ばず、Execute の中で
    /// @note res.Target(...) を自分で束縛する。
    PassBuilder& SetAutoTarget(std::string_view name)
    {
        m_autoTarget = std::string(name);
        return *this;
    }

    [[nodiscard]] const std::vector<Access>& Accesses() const { return m_accesses; }
    [[nodiscard]] const std::string& AutoTarget() const { return m_autoTarget; }

    /// @note Setup が終わった申告を呼び出し側の保管場所へ移す。呼び出し後のビルダーは空。
    /// @note パイプラインは毎フレーム全パスの Setup を引き直すため、コピーで受けるとパス数×申告数
    /// @note ぶんの文字列を毎フレーム作り直すことになる。
    void MoveOut(std::vector<Access>& accesses, std::string& autoTarget)
    {
        accesses   = std::move(m_accesses);
        autoTarget = std::move(m_autoTarget);
    }

private:
    PassBuilder& Add(std::string_view name, Usage usage, Purpose purpose = Purpose::UNSPECIFIED)
    {
        m_accesses.push_back(Access{ std::string(name), usage, purpose });
        return *this;
    }

    std::vector<Access> m_accesses; ///< パスの構築中に収集するリソースのアクセス宣言。
    std::string         m_autoTarget; ///< パスが要求する自動ターゲットの指定。
};

/// @note Execute から実体を引く口。申告していない名前は引けない。

/// @note 未申告アクセスは «最初は警告» にしてある。いきなり落とすとエディタが起動しなく
/// @note なるため。ログが空になってから assert へ昇格させる (計画 Phase 4.4)。
class PassResources {
public:
    /// @param[in] blackboard パス間の値を保持するブラックボード。null のときは Blackboard() が使い捨ての領域を返す。
    PassResources(const RenderResourceRegistry& registry,
                  const std::vector<renderer::RenderGraph::ResourceAccess>& accesses,
                  std::string_view passName,
                  RenderBlackboard* blackboard = nullptr)
        : m_registry(registry), m_accesses(accesses), m_passName(passName), m_blackboard(blackboard) {}

    [[nodiscard]] renderer::ResourceHandle<renderer::RenderTargetTag>
    Target(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.Target(name);
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::TextureTag>
    Texture(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.Texture(name);
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::BufferTag>
    Buffer(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.Buffer(name);
    }

    [[nodiscard]] renderer::ResourceHandle<renderer::StructuredBufferTag>
    StructuredBuffer(std::string_view name) const
    {
        WarnIfUndeclared(name);
        return m_registry.StructuredBuffer(name);
    }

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
    const std::vector<renderer::RenderGraph::ResourceAccess>&  m_accesses; ///< パスが構築時に宣言した読み書きの一覧。
    std::string_view                                           m_passName; ///< 宣言と異なるリソースを参照したとき診断に載せるパス名。
    RenderBlackboard*                                          m_blackboard = nullptr; ///< パス間の値を保持する借用ブラックボード。null ならグラフの外。
};

} // namespace fbzz::renderer
