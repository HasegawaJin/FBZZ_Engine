/// @file    BonePoseSharing.hpp
/// @brief   時刻を丸めた不変のベイク姿勢を、フレームごとに上限付きで再利用する。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#pragma once
#include <Engine/Asset/Animation/Clips/BakedBoneAnimation.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <memory>
#include <tuple>

namespace fbzz::scene {
/// @note 時刻の丸めは派生姿勢にだけ適用し、状態の時刻、速度、イベント、ブレンドウェイトは連続値を使う。
/// @note アセットが不変であること。フレームまたは世代が変わると破棄し、キーには解決済みの両フレームを含める。
class BonePoseSharing {
public:
    static asset::BoneBakeStatus Quantize(const asset::BakedBoneAnimation& bake, uint32_t rate, asset::BakedBoneFrame& frame)
    {
        if (rate == 0) {
            return asset::BoneBakeStatus::OK;
        }
        if (rate > 1000 || bake.frameCount < 2 || !std::isfinite(bake.durationSeconds) || bake.durationSeconds <= 0.0
            || frame.first >= bake.frameCount || frame.second != (std::min)(frame.first + 1u,bake.frameCount - 1u)
            || !std::isfinite(frame.alpha) || frame.alpha < 0.0f || frame.alpha > 1.0f) {
            return asset::BoneBakeStatus::INVALID_DATA;
        }
        const double intervals = std::ceil(bake.durationSeconds * rate);
        if (!std::isfinite(intervals) || intervals < 1.0 || intervals > 10000000.0) {
            return asset::BoneBakeStatus::CAPACITY_EXCEEDED;
        }
        const double normalized = (frame.first + static_cast<double>(frame.alpha)) / (bake.frameCount - 1u);
        const double position = std::clamp(std::round(normalized * intervals) / intervals * (bake.frameCount - 1u),
                                           0.0, static_cast<double>(bake.frameCount - 1u));
        const uint32_t first = static_cast<uint32_t>(std::floor(position));
        frame = {first, (std::min)(first + 1u,bake.frameCount - 1u),static_cast<float>(position - first),0};
        return asset::BoneBakeStatus::OK;
    }
    /// @note 共有キャッシュを無効にする条件。フレーム通番・世代・丸め率のどれかが変わるとキャッシュを破棄する。
    struct Share {
        uint64_t frameSerial;  ///< 現在のフレーム通番。
        int generation;        ///< ベイク資産の世代。
        uint32_t rate;         ///< 時刻を丸める 1 秒あたりの間隔数。0 なら丸めず共有もしない。
    };

    /// @note 評価するクリップ 1 本分。bake が空のクリップは「無い」として扱う。
    struct Clip {
        const std::shared_ptr<const asset::BakedBoneAnimation>& bake;  ///< ベイク済みアニメーション。
        asset::BakedBoneFrame& frame;                                  ///< 解決済みの 2 フレーム。丸め率があれば丸めた値へ書き換える。
    };

    /// @note 評価結果の書き込み先。
    struct Output {
        std::vector<math::Matrix4>& palette;   ///< スキニング行列。
        std::vector<math::Matrix4>& globals;   ///< ノードのグローバル行列。
        asset::BakedBoneWorkspace& workspace;  ///< 評価の作業領域。
    };

    asset::BoneBakeStatus Evaluate(const Share& share, const Clip& sourceClip, const Clip& targetClip,
        float weight, const Output& out, bool& hit)
    {
        const auto& source = sourceClip.bake;
        auto& frame = sourceClip.frame;
        const auto& target = targetClip.bake;
        auto& targetFrame = targetClip.frame;
        auto& palette = out.palette;
        auto& globals = out.globals;
        auto& workspace = out.workspace;
        const uint32_t rate = share.rate;
        hit = false;
        if (!source) {
            return asset::BoneBakeStatus::INVALID_DATA;
        }
        if (m_frame != share.frameSerial || m_generation != share.generation || m_rate != rate) {
            m_entries.clear();
            m_payloadBytes = 0;
            m_frame = share.frameSerial;
            m_generation = share.generation;
            m_rate = rate;
        }
        if (rate == 0) {
            return asset::EvaluateBakedBoneAnimation(*source,frame,palette,globals,
                                                     {target.get(),target ? &targetFrame : nullptr,weight,&workspace});
        }
        if (const auto status = Quantize(*source,rate,frame); status != asset::BoneBakeStatus::OK) {
            return status;
        }
        if (target) {
            if (const auto status = Quantize(*target,rate,targetFrame); status != asset::BoneBakeStatus::OK) {
                return status;
            }
        }
        if (!std::isfinite(weight) || weight < 0.0f || weight > 1.0f) {
            return asset::BoneBakeStatus::INVALID_DATA;
        }
        const Key key{source.get(),target.get(),frame.first,frame.second,std::bit_cast<uint32_t>(frame.alpha),
            target ? targetFrame.first : 0,target ? targetFrame.second : 0,
            target ? std::bit_cast<uint32_t>(targetFrame.alpha) : 0,std::bit_cast<uint32_t>(weight)};
        if (const auto existing = m_entries.find(key); existing != m_entries.end()) {
            palette = existing->second.palette;
            globals = existing->second.globals;
            hit = true;
            return asset::BoneBakeStatus::OK;
        }
        const auto status = asset::EvaluateBakedBoneAnimation(*source,frame,palette,globals,
                                                             {target.get(),target ? &targetFrame : nullptr,weight,&workspace});
        if (status != asset::BoneBakeStatus::OK) {
            return status;
        }
        const uint64_t bytes = static_cast<uint64_t>(palette.size() + globals.size()) * sizeof(math::Matrix4);
        // 件数上限はマップ要素・配列・アセット参照の費用も抑え、超過時はキャッシュせず評価する。
        if (m_entries.size() < 4096 && bytes <= PAYLOAD_BUDGET - m_payloadBytes) {
            m_entries.emplace(key, Value{palette, globals});
            m_payloadBytes += bytes;
        }
        return status;
    }
private:
    using Key = std::tuple<const asset::BakedBoneAnimation*,const asset::BakedBoneAnimation*,uint32_t,uint32_t,uint32_t,
                           uint32_t,uint32_t,uint32_t,uint32_t>;
    struct Value {
        std::vector<math::Matrix4> palette,globals;
    };
    static constexpr uint64_t PAYLOAD_BUDGET = 2ull * 1024 * 1024;
    std::map<Key,Value> m_entries;
    uint64_t m_frame = UINT64_MAX, m_payloadBytes = 0;
    int m_generation = -1;
    uint32_t m_rate = 0;
};
}
