/// @file    ManagedServiceSelectors.hpp
/// @brief   サービスごとの selector 列挙と、読み取りか・実行条件の属性表。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <cstdint>
#include <span>

namespace fbzz::scene {
class GameObject;
namespace managed_detail {

/// @brief selector が状態を変えるかどうか。ManagedBridgeRequest::flags の読み取りビットと一致しなければならない。
enum class ManagedSelectorAccess : uint8_t {
    READ,   ///< 状態を変えない問い合わせ。
    WRITE   ///< 状態を変える操作。
};

/// @brief WRITE の selector を実行してよい条件。
enum class ManagedSelectorScope : uint8_t {
    ANY,         ///< 編集中も Play 中も実行できる。
    PLAY,        ///< Play 中だけ実行できる。
    PLAY_FIXED   ///< Play 中の固定更新の中だけ実行できる。
};

/// @brief selector 1 件の属性。
struct ManagedSelectorInfo {
    uint32_t value;                ///< C# と交わす素の番号。
    ManagedSelectorAccess access;  ///< 読み取りか書き込みか。
    ManagedSelectorScope scope;    ///< 書き込みの実行条件。READ では ANY。
};

/// @brief サービス 1 つが宣言する selector の一覧。
struct ManagedServiceSelectorTable {
    ManagedBridgeOp op;                          ///< サービスの operation。
    std::span<const ManagedSelectorInfo> selectors;  ///< 宣言順の selector。
};

/// ManagedServiceSelectors.inl を X-macro で展開し、サービスごとの enum class (`<Name>Selector`) を作る。
#define FBZZ_MANAGED_SERVICE_BEGIN(opName, enumName) enum class enumName##Selector : uint32_t {
#define FBZZ_MANAGED_SELECTOR(name, number, access, scope) name = number,
#define FBZZ_MANAGED_SERVICE_END(opName) };
#include "ManagedServiceSelectors.inl"
#undef FBZZ_MANAGED_SERVICE_BEGIN
#undef FBZZ_MANAGED_SELECTOR
#undef FBZZ_MANAGED_SERVICE_END

/// @brief selector 列挙の値を、bridge の素の番号へ戻す。
/// @param[in] selector selector 列挙の値。
/// @return 契約の番号。
template<typename Selector>
constexpr uint32_t SelectorNumber(Selector selector)
{
    return static_cast<uint32_t>(selector);
}

/// @brief 宣言された全サービスの selector 表を返す。
/// @return 契約 (ManagedServiceSelectors.inl) の宣言順の表。
FBZZ_ENGINE_API std::span<const ManagedServiceSelectorTable> GetManagedServiceSelectorTables();

/// @brief サービスと番号から、selector の属性を引く。
/// @param[in] op サービスの operation。
/// @param[in] selector C# から届いた素の番号。
/// @return 宣言されていれば属性、宣言が無ければ nullptr。
FBZZ_ENGINE_API const ManagedSelectorInfo* FindManagedSelector(ManagedBridgeOp op, uint32_t selector);

/// @brief 実行条件が今の状態で満たされるかを返す。
/// @param[in] scope selector の実行条件。
/// @param[in] fixedUpdate 固定更新の中の呼び出しなら true。
/// @return 実行してよければ true。
FBZZ_ENGINE_API bool IsManagedSelectorScopeAllowed(ManagedSelectorScope scope, bool fixedUpdate);

/// @brief selector が契約の表に宣言され、読み取りの区別と実行条件が合っているかを検査する。
/// @param[in] request 検査する要求。op と index を見る。
/// @param[in] read 要求の flags が読み取りを示すなら true。
/// @param[in] fixedUpdate 固定更新の中の呼び出しなら true。
/// @return 宣言が無い・読み取りの区別が違う場合は INVALID_ARGUMENT、実行条件を満たさない場合は INVALID_SCOPE、通れば OK。
FBZZ_ENGINE_API ManagedBridgeStatus CheckManagedSelector(const ManagedBridgeRequest& request, bool read, bool fixedUpdate);


/// @brief コンポーネント系サービスの入口検査に渡す、対象の Component と呼び出しの状況。
struct ManagedComponentEntry {
    uint32_t kind;       ///< 対象の Component の種類 (ManagedNativeComponentKind の値)。
    bool hasComponent;   ///< 対象に Component が付いているなら true。
    bool badArguments;   ///< 引数の形が契約に合わないなら true。
    bool read;           ///< 要求の flags が読み取りを示すなら true。
    bool fixedUpdate;    ///< 固定更新の中の呼び出しなら true。
};

/// @brief コンポーネント系サービスの入口を検査する。対象の Component の有無と削除予約、引数の形、selector の属性の順に調べる。
/// @param[in] target 対象のオブジェクト。
/// @param[in] request 検査する要求。
/// @param[in] entry 対象の Component の有無・引数の形・読み取りか・固定更新かの状況。
/// @return Component が無いか削除予約中なら NOT_FOUND、引数の形が悪ければ INVALID_ARGUMENT、そのほかは CheckManagedSelector の結果。
FBZZ_ENGINE_API ManagedBridgeStatus EnterManagedComponentService(const GameObject& target, const ManagedBridgeRequest& request,
    const ManagedComponentEntry& entry);

}
}
