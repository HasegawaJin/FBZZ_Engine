/// @file    PipelineDiagnostics.cpp
/// @brief   現在のパイプラインでは効かない設定を列挙する
/// @author  Hasegawa Jin
/// @date    2026-08-25
#include <Graphics/Frame/Diagnostics/PipelineDiagnostics.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {

namespace {

constexpr const char* kNeedsClusterRemedy =
    "Set Pipeline to Forward+ or Deferred+.";

} // namespace

std::vector<InertSetting> CollectInertSettings(const RenderSettings& settings)
{
    // プロジェクト設定パネルの表示や、RenderSystem のログ警告から呼ばれ、「設定は有効なのに今の描画方式では効果がない」項目を列挙する。
    // 設定がなぜ効かないのかをユーザーに伝えるための診断で、描画結果そのものには影響しない。

    // 見つかった「効かない設定」をここに溜めて返す。
    std::vector<InertSetting> issues;

    // SSAO / GTAO / SSR / 接触影 は Forward でも GBuffer プリパスを走らせて
    // 効くようになったため、ここには挙げない。差はコストだけになった。

    // クラスタ設定は "+" でしか読まれない。ライトそのものは全パイプラインで同じ配列から
    // 供給される (Forward/Deferred は全数走査) ため、効かないのは「カリングの調整値」だけで
    // 絵は変わらない。
    // クラスタードライティングは、画面を小さな 3D の区画 (クラスタ) に分け、区画ごとに影響するライトだけを調べる方式。
    // Forward+ / Deferred+ (名前に "+" が付く方式) でしか使われないので、それ以外で調整値を有効にしても意味がない。
    if (settings.clustered.enabled && !settings.UsesClusteredLighting()) {
        issues.push_back({
            "Clustered Lights",
            "Forward / Deferred iterate over all lights, so the cluster tuning values are not used "
            "(the image does not change; only the cost differs).",
            kNeedsClusterRemedy });
    }
    // ヒートマップはクラスタごとのライト数を色で表示するデバッグ機能。クラスタが無い方式では表示する対象がない。
    if (settings.clustered.debugHeatmap && !settings.UsesClusteredLighting()) {
        issues.push_back({
            "Clustered Debug Heatmap",
            "There are no clusters, so there is nothing to visualize.",
            kNeedsClusterRemedy });
    }

    return issues;
}

const char* DescribeInertOverride(const RenderSettings& settings, std::string_view typeName)
{
    // ボリューム (場所ごとのポストプロセス上書き) の項目が、今の描画方式で無効になるかを返す。
    // 無効なら理由の文字列を、有効なら nullptr を返す。ポストプロセスのインスペクターが項目に注意書きを出すかの判定に使う。

    // 現状、パイプラインで丸ごと無効になる VolumeOverride は無い。判定の置き場所を
    // 1 か所に決めておくため関数として残しており、対象機能が増えても UI 側は変えずに済む。
    // 引数は今は使わないので、未使用警告を消すために void にキャストしている。
    (void)settings;
    (void)typeName;
    return nullptr;
}

} // namespace fbzz::renderer
