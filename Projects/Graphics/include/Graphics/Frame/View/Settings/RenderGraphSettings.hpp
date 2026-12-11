/// @file    RenderGraphSettings.hpp
/// @brief   RenderGraph の実行順の方針・パス単位の上書き・パスビューアーの設定と項目一覧。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Frame/View/Settings/SettingField.hpp>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <tuple>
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

/// @brief RenderGraphSchedulePolicy の保存名。添字が列挙値の整数表現。ファイルに書く綴りなので変えない。
inline constexpr const char* const SCHEDULE_POLICY_NAMES[] = {"RegistrationOrder", "MinimizeLifetimes"};

/// @brief RenderGraph の組み立てに関わる設定。
struct RenderGraphSettings {
    /// @note RenderGraph の実行順の決め方。既定は登録順どおり。
    /// @note MinimizeLifetimes は同時に生きる中間 RT を減らす代わりに実行順が
    /// @note       登録順から離れる。申告漏れのあるパス (読むと言っていないものを束縛する
    /// @note       パス) はそこで即座に壊れるので、«申告が本当に揃っているか» を試す
    /// @note       診断モードとしても使える。既定を変えないのはそのため。
    RenderGraphSchedulePolicy schedulePolicy = RenderGraphSchedulePolicy::RegistrationOrder;
    /// @note RenderGraph のパス単位の上書き。既定は空 (＝素のパイプライン)。
    /// @note StripDebugVisualization では消さない。診断表示ではなく «この構成で描く»
    /// @note       という指定なので、Game View でも同じ絵が出なければ確かめる意味が無い。
    std::vector<RenderPassOverride> passOverrides;
    /// @note 各パスの RT サムネイルと CPU タイミングを ImGui で出す。
    /// @pre RenderSystem を ImGuiNewFrame〜Render の間で呼ぶこと。
    bool passViewerEnabled = false;

    /// @brief パス名のパスが、上書き (passOverrides) で無効にされていないか。判定の唯一の定義。RenderSettings::IsPassEnabled と描画パスの両方がここを呼ぶ。
    /// @param[in] name 調べるパスの名前。
    /// @return 登録順で最初に一致した上書きの enabled。一致が無ければ true (未指定のパスは許可する)。
    [[nodiscard]] bool IsPassEnabled(std::string_view name) const
    {
        for (const auto& override : passOverrides) {
            if (override.MatchesPass(name)) {
                return override.enabled;
            }
        }
        return true;
    }
};

/// @brief RenderGraphSettings の項目一覧。並びがアセット (.fzdata) の `[graph]` 節の項目の並びになる。
/// @note passOverrides は要素の追加・削除・並べ替えを持つリストで、ファイルの形が保存先ごとに違うため、
/// @note       コピーだけをこの一覧で行い、Reflect への宣言は保存先ごとに手で書く (Reflect の一覧処理は読み飛ばす)。
/// @note passViewerEnabled は診断表示で、ProjectSettings.toml だけが保存する。
/// @note `InProject` の綴りは ProjectSettings.toml の `[render]` の旧来のキー。
inline constexpr auto RENDER_GRAPH_SETTINGS_FIELDS = std::tuple{
    AssetField("schedulePolicy", &RenderGraphSettings::schedulePolicy)
        .Named(SCHEDULE_POLICY_NAMES, std::size(SCHEDULE_POLICY_NAMES)).InProject("schedulePolicy"),
    AssetField("passOverrides", &RenderGraphSettings::passOverrides),
    RuntimeField("passViewerEnabled", &RenderGraphSettings::passViewerEnabled).InProject("passViewerEnabled"),
};
static_assert(IsCompleteSettingFieldList<RenderGraphSettings>(RENDER_GRAPH_SETTINGS_FIELDS),
    "RenderGraphSettings にメンバーを足したら RENDER_GRAPH_SETTINGS_FIELDS へも 1 行足すこと。");

/// @brief RenderGraphSettings の項目一覧を、節ごとの処理 (コピー・Reflect) が型から引けるよう登録する。
template<>
inline constexpr auto SETTING_FIELDS_OF<RenderGraphSettings> = RENDER_GRAPH_SETTINGS_FIELDS;

} // namespace fbzz::renderer
