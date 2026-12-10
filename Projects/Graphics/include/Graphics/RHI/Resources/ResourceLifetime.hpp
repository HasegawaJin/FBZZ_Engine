/// @file    ResourceLifetime.hpp
/// @brief   ResourceManager の寿命: 持ち主の登録、Reset、世代の印、フレームの進行、描画先の切り離しと終了時の解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 持ち主 (IGpuResourceOwner) への通知は「逆順で解放 → 全資源の破棄と世代の更新 → 登録順で作成」。
/// @note ResourceManager が 1 つだけ持ち、`resources.Lifetime()` で引く。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceEpoch.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

/// @brief 持ち主の型ごとの通し番号 (スロット) を返す。同じ型には、どの DLL から呼んでも同じ番号を返す。
/// @param[in] type 持ち主の型 (typeid(T))。
/// @return 0 から始まる連番。プロセスの終わりまで変わらない。
/// @note 番号の表は Graphics 側に 1 つだけ持つ。ヘッダーの関数内 static に番号を直接振ると、DLL ごとに別の番号が付き、同じ型の持ち主が 2 つ作られてしまう。
[[nodiscard]] FBZZ_GRAPHICS_API size_t OwnedSystemSlotOf(std::type_index type);

/// @brief 持ち主の型 T のスロット。呼び出し側のモジュールで 1 回だけ OwnedSystemSlotOf を引き、以後は static を読むだけ。
/// @tparam T AcquireOwnedSystem に渡す型。
template<class T>
[[nodiscard]] size_t OwnedSystemSlot()
{
    // 関数内 static の初期化は C++ の規則でスレッドセーフ (最初に来たスレッドだけが引き、他は待つ)。
    static const size_t slot = OwnedSystemSlotOf(std::type_index{typeid(T)});
    return slot;
}

/// @brief ResourceManager の寿命と世代を管理する部品。
/// @note 持ち主の一覧・Reset の世代・フレーム番号・描画先を切り離した印をここで持つ。
/// @note ResourceRegistry のプールを畳む順序 (持ち主へ通知 → 付随表 → テクスチャのパスキャッシュ → プール) もここが決める。
class ResourceLifetime {
public:
    /// @param[in] manager この部品を持つ ResourceManager。構築中でもよい。生存中の台帳へ登録する。
    /// @note 登録簿の構築が済んでいる (GetInstanceId が確定している) ことを前提にする。
    FBZZ_GRAPHICS_API explicit ResourceLifetime(ResourceManager& manager);
    /// @brief 登録簿が持つこの部品への参照を外す。持ち主 (AcquireOwnedSystem で作ったもの) はこの後で破棄される。
    FBZZ_GRAPHICS_API ~ResourceLifetime();
    ResourceLifetime(const ResourceLifetime&) = delete;
    ResourceLifetime& operator=(const ResourceLifetime&) = delete;

    /// @brief インスタンス ID から生存中の ResourceManager を引く。
    /// @param[in] owner ResourceManager::GetInstanceId の値。ハンドルの owner と同じ。
    /// @return 作成元が終了済みなら nullptr。非所有参照。
    /// @pre 資源管理スレッドで呼ぶ。Manager の生成・終了と同じスレッドであること。
    /// @note 関数 static の GPU キャッシュは台帳より遅く破棄され得るので、終了済みの台帳へは触れない。
    [[nodiscard]] FBZZ_GRAPHICS_API static ResourceManager* FindOwner(uint64_t owner);

    /// @brief 今の GPU 資源の世代を表す印を返す。結果やチケットへ添え、後で IsCurrent で照合する。
    /// @note 作り直しには使わない。持ち主は IGpuResourceOwner のフックで寿命を持つ。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceEpoch CurrentEpoch() const;

    /// @note ホストの描画フレーム開始時に一度呼ぶ。Play のリセットでは巻き戻さない。
    void AdvanceFrame() { ++m_frameStamp; }
    /// @brief AdvanceFrame を呼んだ回数。フレームをまたぐキャッシュの鮮度の照合に使う。
    [[nodiscard]] uint64_t FrameStamp() const { return m_frameStamp; }

    /// @brief 描画先 (renderer) を切り離したか。切り離した後の GPU 操作は禁止で、資源の返却は何もしない。
    /// @note 印そのものは ResourceRegistry が持つ (返却の判断に使うため)。ここは立てる側と読む側の窓口。
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsRendererDetached() const;
    /// @note Application より長く生存する Manager から renderer の参照を切る終了境界。以後の GPU 操作は禁止。
    FBZZ_GRAPHICS_API void PrepareRendererShutdown();

    /// @note デバイスロスト復帰用に全 GPU リソースを破棄し、次フレームの遅延再生成を促す。
    /// @note 旧 D3D デバイスに紐づく COM リソースは新デバイスで再利用できないため。
    /// @note 登録済みの持ち主へ ReleaseResources (逆順) → 全資源の破棄と世代の更新 → CreateResources (登録順) の順で通知する。
    /// @note 新しいデバイスで資源を作れる状態で呼ぶ。描画フレームの外から呼ぶ。
    FBZZ_GRAPHICS_API void Reset();

    /// @brief 持ち主を登録し、すぐ CreateResources を呼ぶ。以後の Reset で通知される。
    /// @param[in] owner 登録する持ち主。登録解除まで、または Manager の破棄まで生存させる。非所有。
    /// @note 資源管理スレッド (描画フレームの外) から呼ぶ。同じ持ち主の二重登録は無視する。
    FBZZ_GRAPHICS_API void RegisterResourceOwner(IGpuResourceOwner& owner);
    /// @brief 持ち主の ReleaseResources を呼んで登録を外す。未登録なら何もしない。
    /// @param[in] owner 登録を外す持ち主。
    FBZZ_GRAPHICS_API void UnregisterResourceOwner(IGpuResourceOwner& owner);
    /// @brief 登録済みの持ち主すべてへ、登録の逆順で ReleaseResources を通知する。登録は外さない。
    FBZZ_GRAPHICS_API void ReleaseAllResourceOwners();

    /// @brief この Manager に 1 つだけ持つ T を返す。無ければ作って登録し、CreateResources を呼ぶ。
    /// @tparam T IGpuResourceOwner を実装し、引数なしで構築できる型。
    /// @return Manager が所有する T。Manager の破棄まで有効で、Reset をまたいで同じ実体を返す。
    /// @note パスは毎フレーム作り直されるため、フレームをまたぐ GPU 資源は T (持ち主) に持たせ、
    /// @note パスはここで引いた T を使うだけにする。関数内 static のキャッシュの置き換え先。
    template<class T>
    [[nodiscard]] T& AcquireOwnedSystem()
    {
        static_assert(std::is_base_of_v<IGpuResourceOwner, T>, "T must implement IGpuResourceOwner");
        // スロットの配列を番号で引く (ハッシュを計算しない)。毎フレーム・パスごとに呼ばれても軽い。
        const size_t slot = OwnedSystemSlot<T>();
        if (auto* found = FindOwnedSystemBySlot(slot)) {
            return static_cast<T&>(*found);
        }
        auto created = std::make_unique<T>();
        T& system = *created;
        AdoptOwnedSystem(std::type_index{typeid(T)}, slot, std::move(created));
        return system;
    }
    /// @brief AcquireOwnedSystem で作った T が既にあれば返す。無ければ作らず null を返す。
    /// @tparam T AcquireOwnedSystem に渡した型。
    /// @return Manager が所有する T、または null。解放だけを頼む呼び出し側 (終了処理) が、無駄に作らないために使う。
    template<class T>
    [[nodiscard]] T* TryGetOwnedSystem() const
    {
        static_assert(std::is_base_of_v<IGpuResourceOwner, T>, "T must implement IGpuResourceOwner");
        return static_cast<T*>(FindOwnedSystemBySlot(OwnedSystemSlot<T>()));
    }

    /// @brief レンダーターゲットの返却を、登録済みの全持ち主へ登録順に知らせる (IGpuResourceOwner::OnRenderTargetReleased)。
    /// @param[in] target 返却されるレンダーターゲット。登録簿が実体を消す直前に呼ぶ。
    /// @note 描画スレッドで、ResourceManager::Release(target) から呼ばれる。通知の間に持ち主を登録・解除しないこと。
    FBZZ_GRAPHICS_API void NotifyRenderTargetReleased(ResourceHandle<RenderTargetTag> target);

    /// @brief 付随表・テクスチャキャッシュ・全プールを描画スレッドで畳む。持ち主への通知は含まない。
    /// @note Reset と終了で、持ち主へ ReleaseResources を通知した後に呼ぶ。登録簿の世代 (handle の gen) も進む。
    FBZZ_GRAPHICS_API void ReleaseOwnedResourcesForShutdown();

private:
    friend class ResourceManager;

    /// @brief スロット番号から AcquireOwnedSystem で作った持ち主を引く。無ければ null。
    /// @param[in] slot OwnedSystemSlot<T>() の番号。
    [[nodiscard]] IGpuResourceOwner* FindOwnedSystemBySlot(size_t slot) const
    {
        return slot < m_ownedBySlot.size() ? m_ownedBySlot[slot] : nullptr;
    }
    FBZZ_GRAPHICS_API void AdoptOwnedSystem(std::type_index key, size_t slot, std::unique_ptr<IGpuResourceOwner> system);
    /// @brief ResourceManager の破棄の前半。スキニングの結び付きを切り、CPU フレームを待ち、生存台帳から外れる。
    void BeginDestruction();
    /// @brief ResourceManager の破棄の後半。切り離していなければ持ち主と全資源を返す。
    void FinishDestruction();

    ResourceManager& m_manager; ///< この部品を持つ Manager。持ち主への通知と、登録簿・テクスチャキャッシュの解放に使う。
    uint64_t m_resetVersion = 1; ///< 同じ Manager の GPU 資源を作り直した世代。Reset 前のキャッシュを使い回さないために照合する。
    uint64_t m_frameStamp = 0; ///< AdvanceFrame を呼んだ回数。
    std::vector<IGpuResourceOwner*> m_resourceOwners; ///< 登録順の持ち主。Reset と終了で通知する。非所有。
    std::unordered_map<std::type_index, std::unique_ptr<IGpuResourceOwner>> m_ownedSystems; ///< AcquireOwnedSystem が所有する持ち主。
    std::vector<IGpuResourceOwner*> m_ownedBySlot; ///< m_ownedSystems の持ち主を OwnedSystemSlot の番号で引く索引。未作成の番号は null。非所有 (所有は m_ownedSystems)。
};

} // namespace fbzz::renderer
