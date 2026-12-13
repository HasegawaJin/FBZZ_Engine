/// @file    PassBuilder.hpp
/// @brief   パスが «何を読み、何を書くか» を申告する PassBuilder (IRenderPass::Setup の引数)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 申告は種別つきの ID (GraphResourceId) で行い、グラフの宣言 (RenderGraphDeclaration) へは名前で載る。実体は PassResources から同じ ID で引く。
#pragma once

#include <Graphics/Frame/RenderGraph/GraphResourceId.hpp>
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphAccess.hpp>
#include <Graphics/RHI/Commands/GraphBarrier.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @note パスが «何を読み、何を書くか» を申告する唯一の場所 (IRenderPass::Setup)。
/// @note 資源は種別つきの ID で受け、目的 (Purpose) は種別に合うものだけを受ける。合わない組み合わせ (加速構造を描画先にする、テクスチャをレイで追跡するなど) はコンパイルが止まる。
class PassBuilder {
public:
    using Usage  = RenderResourceUsage;
    using Access = RenderResourceAccess;
    using Purpose = GraphAccessPurposes;

    PassBuilder() = default;
    /// @note 前回の申告内容を捨て容量だけを借り、Setup 後の MoveOut で呼出し元へ返す。
    PassBuilder(std::vector<Access>&& accesses, std::string&& autoTarget)
        : m_accesses(std::move(accesses)), m_autoTarget(std::move(autoTarget))
    {
        m_accesses.clear();
        m_autoTarget.clear();
    }

    /// @brief 資源を読むと申告する。加速構造は目的を書く形 (TRACE_READ・BUILD_INPUT) でしか読めない。
    /// @param[in] id 読む資源。
    template<class Tag>
        requires GraphAccessFits<Tag, RenderResourceUsage::Read, RenderResourceAccessPurpose::UNSPECIFIED>
    PassBuilder& Read(GraphResourceId<Tag> id) { return Add(id.Name(), Usage::Read); }

    /// @brief 資源を書くと申告する。加速構造は目的を書く形 (AS_WRITE) でしか書けない。
    /// @param[in] id 書く資源。
    template<class Tag>
        requires GraphAccessFits<Tag, RenderResourceUsage::Write, RenderResourceAccessPurpose::UNSPECIFIED>
    PassBuilder& Write(GraphResourceId<Tag> id) { return Add(id.Name(), Usage::Write); }

    /// @brief 資源を読んでから書くと申告する。
    /// @param[in] id 読み書きする資源。
    template<class Tag>
        requires GraphAccessFits<Tag, RenderResourceUsage::ReadWrite, RenderResourceAccessPurpose::UNSPECIFIED>
    PassBuilder& ReadWrite(GraphResourceId<Tag> id) { return Add(id.Name(), Usage::ReadWrite); }

    /// @brief 資源を目的つきで読むと申告する (例: Read(id, Purpose::SHADER_READ))。
    /// @param[in] id 読む資源。
    /// @param[in] purpose 目的。種別に合わない目的はコンパイルが止まる (IsGraphAccessAllowed)。
    template<class Tag, RenderResourceAccessPurpose Value>
        requires GraphAccessFits<Tag, RenderResourceUsage::Read, Value>
    PassBuilder& Read(GraphResourceId<Tag> id, [[maybe_unused]] GraphAccessPurpose<Value> purpose)
    {
        return Add(id.Name(), Usage::Read, Value);
    }

    /// @brief 資源を目的つきで書くと申告する (例: Write(id, Purpose::UAV))。
    /// @param[in] id 書く資源。
    /// @param[in] purpose 目的。種別に合わない目的はコンパイルが止まる (IsGraphAccessAllowed)。
    template<class Tag, RenderResourceAccessPurpose Value>
        requires GraphAccessFits<Tag, RenderResourceUsage::Write, Value>
    PassBuilder& Write(GraphResourceId<Tag> id, [[maybe_unused]] GraphAccessPurpose<Value> purpose)
    {
        return Add(id.Name(), Usage::Write, Value);
    }

    /// @brief 資源を目的つきで読み書きすると申告する (例: ReadWrite(id, Purpose::UAV))。
    /// @param[in] id 読み書きする資源。
    /// @param[in] purpose 目的。種別に合わない目的はコンパイルが止まる (IsGraphAccessAllowed)。
    template<class Tag, RenderResourceAccessPurpose Value>
        requires GraphAccessFits<Tag, RenderResourceUsage::ReadWrite, Value>
    PassBuilder& ReadWrite(GraphResourceId<Tag> id, [[maybe_unused]] GraphAccessPurpose<Value> purpose)
    {
        return Add(id.Name(), Usage::ReadWrite, Value);
    }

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
        return Add(BlackboardResourceName(key.name), Usage::Read, RenderResourceAccessPurpose::OPTIONAL_READ);
    }

    /// @note Execute の直前に、この描画先を自動で束縛する。描画先 (GraphTargetId) だけを受ける。
    /// @note «Write が 1 つなら自動» にしない理由: Setup へ Write を足しただけで自動束縛が黙って
    /// @note 消えることになり、«前のパスが残した束縛に依存する» のと同じ暗黙依存になる。明示的に
    /// @note 宣言させる。
    /// @note 1 パス内で束縛を切り替えるパス (Shadow/Water/キューブ面) は呼ばず、Execute の中で
    /// @note res.Target(...) を自分で束縛する。
    PassBuilder& SetAutoTarget(GraphTargetId target)
    {
        m_autoTarget = std::string(target.Name());
        return *this;
    }

    /// @brief パスを走らせたいキューを申告する。既定は描画キュー (GRAPHICS)。
    /// @param[in] queue 望むキュー。ASYNC_COMPUTE は、描画キューの仕事と並べて走らせてよい計算だけのパスが選ぶ。
    /// @note 申告は «望み» で、使えるかは計画が能力 (コンピュートキューの有無と設定) から 1 回だけ決める。使えなければ描画キューで走り、計画と絵は申告しないときと同じになる。
    /// @note 描画先へ書くパスは、申告しても描画キューで走る (コンピュートキューは描画先を扱えない)。
    /// @see Docs/design/render-graph.md
    PassBuilder& UseQueue(GraphQueue queue)
    {
        m_queue = queue;
        return *this;
    }

    [[nodiscard]] const std::vector<Access>& Accesses() const { return m_accesses; }
    [[nodiscard]] const std::string& AutoTarget() const { return m_autoTarget; }
    /// @brief 申告したキュー。UseQueue を呼ばなければ GRAPHICS。
    [[nodiscard]] GraphQueue Queue() const { return m_queue; }

    /// @note Setup が終わった申告を呼び出し側の保管場所へ移す。呼び出し後のビルダーは空。
    /// @note パイプラインは毎フレーム全パスの Setup を引き直すため、コピーで受けるとパス数×申告数
    /// @note ぶんの文字列を毎フレーム作り直すことになる。
    void MoveOut(std::vector<Access>& accesses, std::string& autoTarget)
    {
        accesses   = std::move(m_accesses);
        autoTarget = std::move(m_autoTarget);
    }

private:
    PassBuilder& Add(std::string_view name, Usage usage, RenderResourceAccessPurpose purpose = RenderResourceAccessPurpose::UNSPECIFIED)
    {
        m_accesses.push_back(Access{ std::string(name), usage, purpose });
        return *this;
    }

    std::vector<Access> m_accesses; ///< パスの構築中に収集するリソースのアクセス宣言。
    std::string         m_autoTarget; ///< パスが要求する自動ターゲットの名前。空なら自動束縛しない。
    GraphQueue          m_queue = GraphQueue::GRAPHICS; ///< パスが望むキュー。
};

} // namespace fbzz::renderer
