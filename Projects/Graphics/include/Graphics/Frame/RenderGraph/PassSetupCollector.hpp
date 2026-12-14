/// @file    PassSetupCollector.hpp
/// @brief   登録されたパスから今フレームに載るものを選び、申告 (Setup) を集める。前フレームと同じ入力なら呼び出しを省く。
/// @author  Hasegawa Jin
/// @date    2026-12-14
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphAccess.hpp>
#include <Graphics/Frame/View/Settings/RenderGraphSettings.hpp>
#include <Graphics/RHI/Commands/GraphBarrier.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <typeinfo>
#include <vector>

namespace fbzz::renderer {

class GraphFingerprint;
struct RenderViewInputs;

/// @brief 登録されたパスの有効判定と申告 (Setup) を集める。パス単位の上書き (エディターの設定) もここで反映する。
/// @note RenderPipeline が 1 つ持ち、フレームをまたいで使い続ける。パスの並びの位置ごとに前フレームの «入力と結果» を覚え、
/// @note 計画の省略 (HasPlanSnapshot が true のパス) に使う。
/// @note 省略してよい根拠: パスのオブジェクトは毎フレーム作り直され状態を持たない。IsEnabled と Setup は Plan の部品だけから決まる。
/// @note よって «同じ型・同じ名前・Plan のバイト列が同じ・上書きが同じ» なら、前フレームの結果と必ず同じになる。
/// @note 部品の中のポインターは値 (アドレス) だけを比べる。指す先の中身が変わる部品は、Plan に入れず Inputs に置く契約。
class PassSetupCollector {
public:
    /// @brief パス 1 つの、このフレームの確定した申告。Setup の結果に上書きを反映したもの。
    struct PassSetup {
        std::vector<RenderResourceAccess> accesses; ///< Setup の宣言とビュー上書きを反映した読み書き一覧。
        std::string                       autoTarget; ///< 実行前に自動束縛する論理ターゲット名。空なら自動束縛しない。
        bool                              allowCulling = true; ///< このフレームの上書きまで反映したカリング可否。
        GraphQueue                        queue = GraphQueue::GRAPHICS; ///< Setup が望んだキュー (PassBuilder::UseQueue)。
    };

    /// @brief パス単位の上書きを設定する。次の Collect から効く。フレームをまたいで保持する (登録ではなく設定)。
    /// @note allowCulling は «false でだけ効く»。パス自身が false を返しているものを true にはできない。
    /// @note SkinningCompute のように «刈られては困る» と自分で言っているパスを、UI の既定値が黙って刈れるようにしてしまうため。
    FBZZ_GRAPHICS_API void SetOverrides(std::vector<RenderPassOverride> overrides);

    /// @return パス名に一致する上書き。無ければ nullptr。
    [[nodiscard]] FBZZ_GRAPHICS_API const RenderPassOverride* FindOverride(std::string_view passName) const;

    /// @brief 上書きを «このフレームの確定した申告» へ畳み込む。
    /// @param[in] over 適用する上書き。
    /// @param[in,out] accesses パスの申告。extraReads のうち既に申告済みの名前は足さない (重複した辺は無意味)。
    /// @param[in,out] allowCulling false 方向にしか変わらない。
    /// @note 入力を要らないので単体で試せる。判定の本体はここに閉じる。
    FBZZ_GRAPHICS_API static void ApplyOverride(const RenderPassOverride& over, std::vector<RenderResourceAccess>& accesses,
                                                bool& allowCulling);

    /// @brief このフレームに載るパスを選び、必要なパスにだけ Setup を呼ばせる。
    /// @param[in] passes 登録順のパス。添字は戻り値と Setup の添字に使う。
    /// @param[in,out] ctx パスの入力。IsEnabled・Setup・Plan のバイト列の読み取りに使う。
    /// @return 載るパスの添字 (登録順)。
    [[nodiscard]] FBZZ_GRAPHICS_API std::vector<size_t> Collect(std::span<const std::unique_ptr<IRenderPass>> passes,
                                                               RenderViewInputs& ctx);

    /// @return 添字 index のパスの、直近の Collect で確定した申告。
    [[nodiscard]] const PassSetup& Setup(size_t index) const { return m_setups[index]; }

    /// @brief 載るパスの申告を、並びの順に計画の鍵へ混ぜる。
    /// @note 計画を省略できたパスは、Setup のたびに求めておいた値を混ぜるだけにする (名前と accesses の文字列を毎フレーム混ぜ直さない)。
    FBZZ_GRAPHICS_API void MixInto(GraphFingerprint& fingerprint, std::span<const std::unique_ptr<IRenderPass>> passes,
                                   const std::vector<size_t>& enabled) const;

private:
    /// @brief 計画の省略のために、位置ごとに前フレームの «入力と結果» を覚えておく記録。
    struct PlanCache {
        bool                              valid = false; ///< 下の入力が有効な記録か。HasPlanSnapshot が false のパスの位置では常に false。
        const std::type_info*             passType = nullptr; ///< 記録したときのパスの動的な型。並びが変わって別の型が来たら使わない。
        std::string                       passName; ///< 記録したときのパス名 (同じ型で名前が動的な LambdaPass 等との取り違えを防ぐ)。
        std::vector<std::byte>            snapshot; ///< 記録したときの Plan のバイト列 (WritePlanSnapshot の出力)。
        std::optional<RenderPassOverride> over; ///< 記録したときに適用された上書きの写し。無ければ上書き無し。
        bool                              enabled = false; ///< 前回の結果: パスがこのビューのグラフに載ったか (IsEnabled と上書きの結果)。
        uint64_t                          passHash = 0; ///< enabled のとき、確定した申告の GraphFingerprint::HashPass の値。
        bool                              setupPending = false; ///< 今回の Collect で Setup を呼ぶ必要があるか (省略できたパスは false)。
    };

    /// @brief 位置 index のパスが今フレームに載るかを決める。省略できれば前回の結果を返し、できなければ IsEnabled と上書きから求める。
    /// @return 載るなら true。載る場合、Setup が必要かは m_caches[index].setupPending に書く。
    bool ResolvePassEnabled(const IRenderPass* pass, RenderViewInputs& ctx, size_t index);

    /// @brief Plan のバイト列を m_snapshotScratch へ書き、必要な大きさを返す。足りなければ広げて書き直す。
    size_t WritePlanBytes(const RenderViewInputs& ctx, const IRenderPass& pass);

    /// @brief 今の入力が記録と完全に同じか。同じなら前回の結果を使ってよい。
    [[nodiscard]] bool IsPlanCacheHit(const PlanCache& cache, const IRenderPass& pass, const RenderPassOverride* over,
                                      size_t snapshotSize) const;

    /// @brief 位置 index の Setup を呼び、上書きを反映して確定値にする。省略できるパスは申告の指紋も記録する。
    void RunPassSetup(IRenderPass& pass, RenderViewInputs& ctx, size_t index);

    /// @brief 位置 index の申告を空に戻す (容量は残す)。
    void ResetSetup(size_t index);

    std::vector<PassSetup>          m_setups; ///< 登録の添字ごとの、そのフレームの確定済み申告。グラフ実行中も参照されるので Collect の間だけ書き換える。
    std::vector<PlanCache>          m_caches; ///< 登録の添字ごとの、計画の省略に使う前フレームの記録。
    std::vector<RenderPassOverride> m_overrides; ///< フレームをまたいで適用するパス単位の上書き設定。
    std::vector<std::byte>          m_snapshotScratch; ///< Plan のバイト列の書き込み先。パスごとに使い回し、容量を残して確保を避ける。
};

} // namespace fbzz::renderer
