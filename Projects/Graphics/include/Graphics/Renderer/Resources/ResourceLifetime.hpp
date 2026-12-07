/// @file    ResourceLifetime.hpp
/// @brief   ResourceManager の寿命: 持ち主の登録、Reset、世代の印、フレームの進行、描画先の切り離しと終了時の解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 持ち主 (IGpuResourceOwner) への通知は「逆順で解放 → 全資源の破棄と世代の更新 → 登録順で作成」。
/// @note ResourceManager が 1 つだけ持ち、`resources.Lifetime()` で引く。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceEpoch.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

/// @brief ResourceManager の寿命と世代を管理する部品。
/// @note 持ち主の一覧・Reset の世代・フレーム番号・描画先を切り離した印をここで持つ。
/// @note ResourceRegistry のプールを畳む順序 (持ち主へ通知 → 付随表 → テクスチャキャッシュ → プール) もここが決める。
class ResourceLifetime {
public:
    /// @param[in] manager この部品を持つ ResourceManager。構築中でもよい。生存中の台帳へ登録する。
    /// @note 登録簿の構築が済んでいる (GetInstanceId が確定している) ことを前提にする。
    FBZZ_GRAPHICS_API explicit ResourceLifetime(ResourceManager& manager);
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
    [[nodiscard]] bool IsRendererDetached() const { return m_rendererDetached; }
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
        const std::type_index key{typeid(T)};
        if (auto* found = FindOwnedSystem(key)) {
            return static_cast<T&>(*found);
        }
        auto created = std::make_unique<T>();
        T& system = *created;
        AdoptOwnedSystem(key, std::move(created));
        return system;
    }
    /// @brief AcquireOwnedSystem で作った T が既にあれば返す。無ければ作らず null を返す。
    /// @tparam T AcquireOwnedSystem に渡した型。
    /// @return Manager が所有する T、または null。解放だけを頼む呼び出し側 (終了処理) が、無駄に作らないために使う。
    template<class T>
    [[nodiscard]] T* TryGetOwnedSystem() const
    {
        static_assert(std::is_base_of_v<IGpuResourceOwner, T>, "T must implement IGpuResourceOwner");
        return static_cast<T*>(FindOwnedSystem(std::type_index{typeid(T)}));
    }

    /// @brief 資源の返却を描画スレッドで実行する。返却先が終了済み・別の Manager のハンドルなら何もしない。
    /// @param[in] handle 返す資源のハンドル。owner がこの Manager でなければ何もしない。
    /// @param[in] releaseResource 描画スレッド上で呼ぶ返却処理。呼び出しの間だけ参照する。
    /// @note 終了後の所有者のデストラクタから、切り離し済みの renderer を参照しない。
    /// @note ResourceRegistry の Release が使う。テンプレートはヘッダーにあるので、他の DLL からも使える。
    template<class Tag, class ReleaseResource>
    void ReleaseOnRenderThread(ResourceHandle<Tag> handle, const ReleaseResource& releaseResource)
    {
        if (!CanReleaseHandleOwnedBy(handle.owner)) {
            return;
        }
        if (IsOnRenderThread()) {
            releaseResource();
            return;
        }
        RunOnRenderThread([&] { ReleaseOnRenderThread(handle, releaseResource); });
    }

    /// @brief 付随表・テクスチャキャッシュ・全プールを描画スレッドで畳む。持ち主への通知は含まない。
    /// @note Reset と終了で、持ち主へ ReleaseResources を通知した後に呼ぶ。登録簿の世代 (handle の gen) も進む。
    FBZZ_GRAPHICS_API void ReleaseOwnedResourcesForShutdown();

private:
    friend class ResourceManager;

    [[nodiscard]] FBZZ_GRAPHICS_API IGpuResourceOwner* FindOwnedSystem(std::type_index key) const;
    FBZZ_GRAPHICS_API void AdoptOwnedSystem(std::type_index key, std::unique_ptr<IGpuResourceOwner> system);
    /// @brief owner を持つハンドルをこの Manager が返してよいか。別の Manager のハンドルと、切り離し後は false。
    [[nodiscard]] FBZZ_GRAPHICS_API bool CanReleaseHandleOwnedBy(uint64_t owner) const;
    [[nodiscard]] FBZZ_GRAPHICS_API bool IsOnRenderThread() const;
    FBZZ_GRAPHICS_API void RunOnRenderThread(const std::function<void()>& operation);
    /// @brief ResourceManager の破棄の前半。スキニングの結び付きを切り、CPU フレームを待ち、生存台帳から外れる。
    void BeginDestruction();
    /// @brief ResourceManager の破棄の後半。切り離していなければ持ち主と全資源を返す。
    void FinishDestruction();

    ResourceManager& m_manager; ///< この部品を持つ Manager。持ち主への通知と、登録簿・テクスチャキャッシュの解放に使う。
    uint64_t m_resetVersion = 1; ///< 同じ Manager の GPU 資源を作り直した世代。Reset 前のキャッシュを使い回さないために照合する。
    uint64_t m_frameStamp = 0; ///< AdvanceFrame を呼んだ回数。
    bool m_rendererDetached = false; ///< 描画先を切り離した状態。破棄順の都合で Manager だけが残っても GPU を呼び出さない。
    std::vector<IGpuResourceOwner*> m_resourceOwners; ///< 登録順の持ち主。Reset と終了で通知する。非所有。
    std::unordered_map<std::type_index, std::unique_ptr<IGpuResourceOwner>> m_ownedSystems; ///< AcquireOwnedSystem が所有する持ち主。
};

} // namespace fbzz::renderer
