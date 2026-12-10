/// @file    RenderGraphSettings.hpp
/// @brief   RenderGraph の実行順の方針と、パス単位の上書き。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

/// @note RenderGraphScheduleMode の設定側の写し。
/// @note RenderSettings は RenderGraph.hpp を include していない (設定は依存解決器を知らなくて
/// @note       よい) ため列挙を写す。値の対応は RenderPipeline が付ける。
enum class RenderGraphSchedulePolicy : uint8_t {
    RegistrationOrder = 0,  ///< 既定。依存が同じなら登録順が最小のものから出す
    MinimizeLifetimes = 1,  ///< 同時に生きる中間 RT を減らす。申告漏れがあると壊れる
};

/// @note RenderGraph に載せる 1 パスへの上書き。エディターから編集し、プロジェクトへ保存する。
/// @note このグラフの唯一の思想は «順序は申告された依存が決める» で、実行順そのものを
/// @note       直接書けるようにするとそれが壊れる。動かしたいときは extraReads で «何を待つか»
/// @note       を足す。結果として実行順は動くが、理由がグラフに残る。
struct RenderPassOverride {
    std::string name;                     ///< RenderGraph 上のパス名
    bool enabled = true;                  ///< false でこのフレームに載せない
    bool allowCulling = true;             ///< false で «出力へ届かなくても残す»
    std::vector<std::string> extraReads;  ///< 追加で待たせるリソース名

    /// @note 4 つのメンバーがすべて同じなら等しい。遮蔽の準備時と今のパス設定の照合 (IsViewOcclusionCurrent) が使う。
    [[nodiscard]] friend bool operator==(const RenderPassOverride&, const RenderPassOverride&) = default;

    /// @brief 保存済みの旧名も含めて、パスがこの上書きの対象か調べる。
    /// @param[in] passName 現在の RenderGraph 上のパス名。
    /// @return この上書きが対象のパスに適用される場合は true。
    [[nodiscard]] bool MatchesPass(std::string_view passName) const
    {
        return name == passName
            || (passName == passname::DEFERRED_FORWARD_OPAQUE && name == passname::DEFERRED_SKINNED_FORWARD);
    }

    /// @note 既定と同じなら保存もしない。無害な行がプロジェクトに溜まるのを避ける。
    [[nodiscard]] bool IsDefault() const
    {
        return enabled && allowCulling && extraReads.empty();
    }
};

} // namespace fbzz::renderer
