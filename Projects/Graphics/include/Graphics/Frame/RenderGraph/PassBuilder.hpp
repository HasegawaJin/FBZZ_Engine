/// @file    PassBuilder.hpp
/// @brief   パスが «何を読み、何を書くか» を申告する PassBuilder (IRenderPass::Setup の引数)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 申告は名前で行い、グラフの宣言 (RenderGraphDeclaration) へ載る。実体は PassResources から引く。
#pragma once

#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphAccess.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbzz::renderer {

/// @note パスが «何を読み、何を書くか» を申告する唯一の場所 (IRenderPass::Setup)。
class PassBuilder {
public:
    using Usage  = RenderResourceUsage;
    using Access = RenderResourceAccess;
    using Purpose = RenderResourceAccessPurpose;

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
    PassBuilder& Declare(const Access& access)
    {
        m_accesses.push_back(access);
        return *this;
    }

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

} // namespace fbzz::renderer
