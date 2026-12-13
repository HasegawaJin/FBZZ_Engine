/// @file    RenderGraphDeclaration.hpp
/// @brief   グラフの宣言: 登録されたパス・論理出力・資源の形を保持する (計画と実行が読む入力)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 宣言は «何が登録されたか» だけを持ち、順序の決定 (RenderGraphPlanner) や実行 (RenderGraphExecutor) は知らない。
#pragma once

#include <Graphics/Api.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphAccess.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphTypes.hpp>

#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

/// @brief パス・論理出力・資源の宣言の保管庫。
class RenderGraphDeclaration {
public:
    /// @brief 登録した内容をすべて捨てる。
    FBZZ_GRAPHICS_API void Clear();

    /// @brief パスを登録する (読みと書きを名前だけで列挙する形)。culling は許可する。
    /// @param[in] name 診断に使う登録名。
    /// @param[in] reads 読む資源名。
    /// @param[in] writes 書く資源名。
    /// @param[in] execute パス本体。
    FBZZ_GRAPHICS_API void AddPass(std::string_view name,
                                   std::initializer_list<std::string_view> reads,
                                   std::initializer_list<std::string_view> writes,
                                   RenderGraphExecuteFn execute);

    /// @brief パスを登録する (読みと書きを名前だけで列挙する形)。
    /// @param[in] name 診断に使う登録名。
    /// @param[in] reads 読む資源名。
    /// @param[in] writes 書く資源名。
    /// @param[in] execute パス本体。
    /// @param[in] allowCulling 最終出力に寄与しないとき除外してよいか。
    FBZZ_GRAPHICS_API void AddPass(std::string_view name,
                                   std::initializer_list<std::string_view> reads,
                                   std::initializer_list<std::string_view> writes,
                                   RenderGraphExecuteFn execute,
                                   bool allowCulling);

    /// @brief パスを登録する (用途つきのアクセスを初期化子リストで渡す形)。
    /// @param[in] name 診断に使う登録名。
    /// @param[in] accesses 資源へのアクセス申告。
    /// @param[in] execute パス本体。
    /// @param[in] allowCulling 最終出力に寄与しないとき除外してよいか。
    FBZZ_GRAPHICS_API void AddPass(std::string_view name,
                                   std::initializer_list<RenderResourceAccess> accesses,
                                   RenderGraphExecuteFn execute,
                                   bool allowCulling = true);

    /// @brief パスを登録する。ほかのオーバーロードはすべてここへ集まる。
    /// @param[in] name 診断に使う登録名。
    /// @param[in] accesses 資源へのアクセス申告。
    /// @param[in] execute パス本体。
    /// @param[in] allowCulling 最終出力に寄与しないとき除外してよいか。
    /// @param[in] queue パスが望むキュー (PassBuilder::UseQueue の申告)。使えるかは計画が決める。
    FBZZ_GRAPHICS_API void AddPass(std::string_view name,
                                   std::vector<RenderResourceAccess> accesses,
                                   RenderGraphExecuteFn execute,
                                   bool allowCulling = true,
                                   GraphQueue queue = GraphQueue::GRAPHICS);

    /// @brief 論理資源の形を宣言する。同じ名前は上書きする。AccelerationStructure は alias 対象から外す。
    /// @param[in] name 論理資源名。
    /// @param[in] desc 資源の形と寿命の属性。
    FBZZ_GRAPHICS_API void DeclareResource(std::string_view name, const RenderGraphResourceDesc& desc);

    /// @brief 生成を保証する論理出力を置き換える。
    /// @param[in] outputs 出力の資源名。
    FBZZ_GRAPHICS_API void SetOutputs(std::initializer_list<std::string_view> outputs);

    /// @brief 論理出力を 1 つ足す。RenderPipeline など動的にパスを構築する側から呼ぶ (SetOutputs のクリア不要版)。
    /// @param[in] name 出力の資源名。
    FBZZ_GRAPHICS_API void AddOutput(std::string_view name);

    /// @brief 登録したパスの列。添字が登録順を表す。
    [[nodiscard]] const std::vector<RenderGraphPass>& Passes() const { return m_passes; }

    /// @brief 生成を保証する論理出力の名前。空なら全パスを生かす。
    [[nodiscard]] const std::vector<std::string>& Outputs() const { return m_outputs; }

    /// @brief 論理資源名ごとの宣言。
    [[nodiscard]] const std::unordered_map<std::string, RenderGraphResourceDesc>& Resources() const { return m_resources; }

    /// @brief 外から供給される (external か、グラフ内の一時資源でない) 資源かどうか。
    /// @param[in] name 論理資源名。
    /// @return 宣言があり、external か非 transient なら true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsImportedResource(const std::string& name) const;

private:
    std::vector<RenderGraphPass> m_passes; ///< グラフへ登録したパスの列。添字が登録順を表す。
    std::vector<std::string> m_outputs; ///< 実行計画で生成を保証する論理出力の名前。
    std::unordered_map<std::string, RenderGraphResourceDesc> m_resources; ///< 論理資源名ごとの形式、寸法、寿命の宣言。
};

} // namespace fbzz::renderer
