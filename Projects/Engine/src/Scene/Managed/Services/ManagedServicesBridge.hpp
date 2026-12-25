/// @file    ManagedServicesBridge.hpp
/// @brief   型付き managed facade から既存 native ScriptProxy を呼ぶ検証境界。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace fbzz::scene {
class Scene;
class Script;
class GameObject;
namespace managed_detail {

/// @note object は呼出中だけ有効な非所有参照。Runtime が opaque ID と GUID へ変換する。
struct ManagedServiceResult {
    std::vector<float> values;
    std::vector<std::string> text;
    std::string_view borrowedText; ///< SaveStore の既存 string と、メッシュの頂点・添字のバイト列を、同期 reply encoding まで借用する。fallback/一時文字列は text が所有する。
    bool hasBorrowedText = false;
    std::span<const std::pair<std::string, float>> blendWeights; ///< 同期 read 応答だけが Animator の既存配列を借用する。Runtime が復号を終えるまで callback を配送しない。
    int64_t integer = 0;
    GameObject* object = nullptr;
};

/// @brief サービス呼び出しの対象。すべて呼び出しの間だけ有効な非所有の参照。
struct ManagedServiceInvocation {
    Scene& scene;                    ///< 呼び出しの対象のシーン。
    Script& caller;                  ///< 呼び出した Script。
    GameObject& target;              ///< 対象のオブジェクト。
    GameObject* related;             ///< 関連オブジェクト。無ければ nullptr。
    bool fixedUpdate;                ///< 固定更新の中の呼び出しなら true。
    bool collisionCallback = false;  ///< 物理の接触通知の中の呼び出しなら true。
};

/// @brief Joint の鎖の転送の続きの入力。resolver は鎖の対象の ID から GameObject を解決する。
struct ManagedJointPacketCall {
    Scene& scene;                        ///< 対象のシーン。
    GameObject& target;                  ///< 鎖を持つオブジェクト。
    const ManagedBridgeRequest& request; ///< 受け取った要求。
    ManagedBridgeStatus (*resolver)(void*, uint64_t, GameObject*&); ///< 鎖の対象の ID を解決する関数。
    void* context;                       ///< resolver へ渡す文脈。
    bool fixed;                          ///< 固定更新の中の呼び出しなら true。
};

/// @note native サービスの実装を再利用する。main thread・live Play scope・Scene/target の検証は Runtime が担当する。
class ManagedServicesBridge {
public:
    FBZZ_ENGINE_API ManagedServicesBridge();
    FBZZ_ENGINE_API ~ManagedServicesBridge();
    ManagedServicesBridge(const ManagedServicesBridge&) = delete;
    ManagedServicesBridge& operator=(const ManagedServicesBridge&) = delete;
    /// @note input は relatedID:u64, integer:i64, floatCount:u32, stringCount:u32, float32[], length+UTF8[]。
    /// @note flags bit0 は読み取り。selector の分類と一致しない要求を拒否し、変更要求を再送しない。
    /// @return 検証失敗は result と対象を未変更。Component 不在は NOT_FOUND。
    FBZZ_ENGINE_API ManagedBridgeStatus Run(const ManagedServiceInvocation& invocation, const ManagedBridgeRequest& request,
        ManagedServiceResult& result);
    /// @note AudioManager 生存中の明示的な owner 解放で呼ぶ。caller は実 owner Script の非所有参照。
    FBZZ_ENGINE_API void CancelOwner(uint64_t ownerId, Script* caller = nullptr);
    FBZZ_ENGINE_API void CancelCursorOwner(uint64_t ownerId);
    /// @return Cursor 要求の実所有 Script ID。malformed packet は false。
    FBZZ_ENGINE_API static bool CursorOwner(const ManagedBridgeRequest& request, uint64_t& ownerId);
    /// @pre その世代の live adapter がすべて退役済みで、AudioManager が生存していること。
    FBZZ_ENGINE_API void RetireGeneration(uint64_t generation);
    /// @note 同期 callback 終了時に未 commit の受信値だけを廃棄する。
    FBZZ_ENGINE_API void EndCall(uint64_t call);
    FBZZ_ENGINE_API ManagedBridgeStatus ReadMaterialPacket(Scene& scene, Script& caller, GameObject& target,
        const ManagedBridgeRequest& request, ManagedBridgeReply& reply);
    FBZZ_ENGINE_API ManagedBridgeStatus RunJointPacket(const ManagedJointPacketCall& packet, ManagedServiceResult& result);
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace managed_detail
} // namespace fbzz::scene
