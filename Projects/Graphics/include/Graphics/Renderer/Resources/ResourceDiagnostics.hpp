/// @file    ResourceDiagnostics.hpp
/// @brief   ResourceManager の診断: 生存資源の集計とリーク見張り。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 終了時の取り残しと、フレームをまたいで増え続ける資源を発生位置ごとに数えてログへ出す。
/// @note ResourceManager が 1 つだけ持ち、`resources.Diagnostics()` で引く。
#pragma once
#include <Core/Memory/Diagnostics/AllocationInfo.hpp>
#include <Graphics/Api.hpp>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

/// @brief 登録簿のプールが持つ追跡台帳を読み、集計・ログ・リーク見張りを行う部品。
/// @note 読むだけで、資源は変えない。見張りの状態 (前フレームの合計など) だけをここに持つ。
class ResourceDiagnostics {
public:
    /// @param[in] manager 診断する Manager。構築中でもよい (参照を保持するだけ)。
    FBZZ_GRAPHICS_API explicit ResourceDiagnostics(const ResourceManager& manager);
    ResourceDiagnostics(const ResourceDiagnostics&) = delete;
    ResourceDiagnostics& operator=(const ResourceDiagnostics&) = delete;

    /// @note 生存中のリソース追跡情報を全プールぶん out へ追記する。
    /// @note 台帳は疎な固定長配列なので、索引で 1 件ずつ取る API は先頭から数え直すことになる。
    /// @note       全件を舐める用途 (一覧・差分・終了時の集計) しか無いので、それを許すと必ず
    /// @note       本数の 2 乗のループが書かれる。
    FBZZ_GRAPHICS_API void CollectLiveDebugResources(std::vector<core::AllocationInfo>& out) const;
    /// @note 生存中リソースの申告バイト合計 (O(1))。
    [[nodiscard]] FBZZ_GRAPHICS_API std::size_t GetLiveDebugResourceBytes() const;
    /// @note 詳細台帳を列挙せず、生存中の追跡件数を全プールから集計する (O(1))。
    [[nodiscard]] FBZZ_GRAPHICS_API std::size_t GetLiveDebugResourceCount() const;

    /// @note フレームごとの増加を見張り、増え続けたら発生位置つきで警告する。フレームに 1 回呼ぶ。
    /// @note 「毎フレーム少しずつ増える」類はパネルを開いて見比べない限り気付けないため、
    /// @note       自動で見張る (1 分遊べば数百 MB になるものを «気付いた人だけが直す» 形にしない)。
    /// @note 検証構成 (FBZZ_GPU_VALIDATION) でだけ動く。Release では何もしない。
    FBZZ_GRAPHICS_API void TickLeakWatchdog();

private:
    friend class ResourceManager;

    /// @brief 終了時に残っている生存資源を、発生位置ごとの本数にしてログへ出す。ResourceManager の破棄が呼ぶ。
    void LogLiveDebugResources() const;
    /// @brief 診断の対象にする全プールへの参照の組。空の照明の専用プールは含まない (ロックが要るため別に数える)。
    [[nodiscard]] auto DebugResourcePools() const;

    const ResourceManager& m_manager; ///< 診断する Manager。プールの台帳とフレーム番号を読む。

    /// @note リーク見張りの状態。前フレームの合計と «増え続けた連続フレーム数»。
    std::size_t m_watchdogLastBytes = 0; ///< 前回の見張りで数えた生存資源のバイト合計。
    uint64_t    m_watchdogFrame = UINT64_MAX; ///< 最後に数えたフレーム番号。同じフレームでは数え直さない。
    uint32_t    m_watchdogGrowthFrames = 0; ///< 合計が増え続けた連続フレーム数。
    uint32_t    m_watchdogReportCount = 0; ///< これまでに警告を出した回数。上限で黙る。
};

} // namespace fbzz::renderer
