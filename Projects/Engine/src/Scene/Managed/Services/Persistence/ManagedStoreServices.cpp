/// @file    ManagedStoreServices.cpp
/// @brief   実 Save/Config ストアの selector 実行。引数個数の検証と Play 中だけの受け付けを行う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ManagedStoreServices.hpp"
#include "ManagedServiceText.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include <Engine/Application.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Util/Files/SaveStore.hpp>
#include <limits>

namespace fbzz::scene::managed_detail {
namespace {
/// @brief Save と Config は同じ selector 表を持つので、Store の処理は Save の列挙で共通に扱う (両表の一致は ManagedServiceSelectorsTests が確かめる)。
using StoreSelector = SaveSelector;
/// @brief Save / Config の selector が受け取る文字列引数の数 (キー 1 個、SET_STRING だけ キー + 値 の 2 個)。
size_t StoreStringCount(StoreSelector selector)
{
    switch (selector) {
    case StoreSelector::GET_PATH:
    case StoreSelector::GET_IS_DIRTY:
    case StoreSelector::CLEAR:
    case StoreSelector::SAVE_TO_DISK:
    case StoreSelector::LOAD_FROM_DISK:
        return 0U;
    case StoreSelector::SET_STRING:
        return 2U;
    default:
        return 1U;
    }
}

/// @brief Save / Config の selector が受け取る float 引数の数 (Get 系は既定値を同じ個数で受け取る)。
size_t StoreFloatCount(StoreSelector selector)
{
    switch (selector) {
    case StoreSelector::GET_FLOAT:
    case StoreSelector::SET_FLOAT:
        return 1U;
    case StoreSelector::GET_VECTOR2:
    case StoreSelector::SET_VECTOR2:
        return 2U;
    case StoreSelector::GET_VECTOR3:
    case StoreSelector::SET_VECTOR3:
        return 3U;
    case StoreSelector::GET_VECTOR4:
    case StoreSelector::SET_VECTOR4:
        return 4U;
    default:
        return 0U;
    }
}

/// 1 回の Store 操作が使う引数と出力。selector ごとの処理がここから読み書きする。
struct StoreCall {
    util::SaveStore& store;
    std::span<const float> values;
    std::span<const std::string> text;
    int64_t integer;
    ManagedServiceResult& out;
};

/// 整数引数の形を確かめる。bool は 0 か 1、int は 32 ビットに収まる値、それ以外は 0 のときだけ有効。
bool IsStoreIntegerValid(StoreSelector selector, int64_t integer)
{
    if (selector == StoreSelector::GET_BOOL || selector == StoreSelector::SET_BOOL) {
        return integer >= 0 && integer <= 1;
    }
    if (selector == StoreSelector::GET_INT || selector == StoreSelector::SET_INT) {
        return integer >= INT32_MIN && integer <= INT32_MAX;
    }
    return integer == 0;
}

/// 転送用の selector かを返す。転送は ManagedStoreTransfers が扱うので、この入口には届かない。
bool IsStoreTransferSelector(StoreSelector selector)
{
    return selector == StoreSelector::BEGIN_STRING_TRANSFER || selector == StoreSelector::SEND_TRANSFER_CHUNK
        || selector == StoreSelector::COMMIT_TRANSFER || selector == StoreSelector::CANCEL_TRANSFER
        || selector == StoreSelector::BEGIN_DOCUMENT_TRANSFER;
}

/// 読み取りか書き込みかを属性表と照合し、引数の個数と形を検査する。問題なければ OK を返す。
ManagedBridgeStatus ValidateStoreArguments(const ManagedBridgeRequest& request, int64_t integer,
    std::span<const float> values, std::span<const std::string> text)
{
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    const auto selector = static_cast<StoreSelector>(request.index);
    if (request.flags > 1 || !info || IsStoreTransferSelector(selector)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;
    if (read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const size_t strings = StoreStringCount(selector);
    const size_t floats = StoreFloatCount(selector);
    if (text.size() != strings || values.size() != floats || (strings && !Text(text[0]))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsStoreIntegerValid(selector, integer)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}

/// パス・変更の有無・キーの有無と削除・全消去・ディスクへの保存と読み込み。対象外の selector は false。
bool RunStoreBasics(StoreSelector selector, StoreCall& c)
{
    switch (selector) {
    case StoreSelector::GET_PATH:
        c.out.text = {c.store.GetPath()};
        return true;
    case StoreSelector::SET_PATH:
        c.store.SetPath(c.text[0]);
        return true;
    case StoreSelector::GET_IS_DIRTY:
        c.out.integer = c.store.IsDirty();
        return true;
    case StoreSelector::HAS_KEY:
        c.out.integer = c.store.Has(c.text[0]);
        return true;
    case StoreSelector::REMOVE:
        c.store.Remove(c.text[0]);
        return true;
    case StoreSelector::CLEAR:
        c.store.Clear();
        return true;
    case StoreSelector::SAVE_TO_DISK:
        c.out.integer = c.store.Save();
        return true;
    case StoreSelector::LOAD_FROM_DISK:
        c.out.integer = c.store.Load();
        return true;
    default:
        return false;
    }
}

/// 型ごとの値の読み書き (真偽値・整数・浮動小数・文字列)。対象外の selector は false。
bool RunStoreScalars(StoreSelector selector, StoreCall& c)
{
    switch (selector) {
    case StoreSelector::GET_BOOL:
        c.out.integer = c.store.GetBool(c.text[0], c.integer != 0);
        return true;
    case StoreSelector::SET_BOOL:
        c.store.SetBool(c.text[0], c.integer != 0);
        return true;
    case StoreSelector::GET_INT:
        c.out.integer = c.store.GetInt(c.text[0], static_cast<int>(c.integer));
        return true;
    case StoreSelector::SET_INT:
        c.store.SetInt(c.text[0], static_cast<int>(c.integer));
        return true;
    case StoreSelector::GET_FLOAT:
        c.out.values = {c.store.GetFloat(c.text[0], c.values[0])};
        return true;
    case StoreSelector::SET_FLOAT:
        c.store.SetFloat(c.text[0], c.values[0]);
        return true;
    case StoreSelector::GET_STRING:
        c.out.hasBorrowedText = c.store.TryGetStringView(c.text[0], c.out.borrowedText);
        c.out.integer = c.out.hasBorrowedText;
        return true;
    case StoreSelector::SET_STRING:
        c.store.SetString(c.text[0], c.text[1]);
        return true;
    default:
        return false;
    }
}

/// ドキュメントの読み取り。型名とスキーマ名を text へ、本文を借用文字列へ返す。
void RunStoreGetDocument(StoreCall& c)
{
    std::string_view type;
    std::string_view schema;
    c.out.hasBorrowedText = c.store.TryGetDocumentView(c.text[0], type, schema, c.out.borrowedText);
    c.out.integer = c.out.hasBorrowedText;
    if (c.out.hasBorrowedText) {
        c.out.text = {std::string(type), std::string(schema)};
    }
}

/// ベクトルの読み書きとドキュメントの読み取り。対象外の selector は false。
bool RunStoreVectors(StoreSelector selector, StoreCall& c)
{
    const auto& v = c.values;
    switch (selector) {
    case StoreSelector::GET_VECTOR2: {
        const auto value = c.store.GetVector2(c.text[0], {v[0], v[1]});
        c.out.values = {value.x, value.y};
        return true;
    }
    case StoreSelector::SET_VECTOR2:
        c.store.SetVector2(c.text[0], {v[0], v[1]});
        return true;
    case StoreSelector::GET_VECTOR3: {
        const auto value = c.store.GetVector3(c.text[0], {v[0], v[1], v[2]});
        c.out.values = {value.x, value.y, value.z};
        return true;
    }
    case StoreSelector::SET_VECTOR3:
        c.store.SetVector3(c.text[0], {v[0], v[1], v[2]});
        return true;
    case StoreSelector::GET_VECTOR4: {
        const auto value = c.store.GetVector4(c.text[0], {v[0], v[1], v[2], v[3]});
        c.out.values = {value.x, value.y, value.z, value.w};
        return true;
    }
    case StoreSelector::SET_VECTOR4:
        c.store.SetVector4(c.text[0], {v[0], v[1], v[2], v[3]});
        return true;
    case StoreSelector::GET_DOCUMENT:
        RunStoreGetDocument(c);
        return true;
    default:
        return false;
    }
}

ManagedBridgeStatus StoreOperation(const ManagedBridgeRequest& request, int64_t integer,
    std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& out)
{
    // 契約の READ は ANY としか書けないが、Save と Config は読み取りも含めて Play 中だけ受け付ける。書き込みの実行条件 (PLAY) もこの判定が満たす。
    if (!Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const ManagedBridgeStatus argumentStatus = ValidateStoreArguments(request, integer, values, text);
    if (argumentStatus != ManagedBridgeStatus::OK) {
        return argumentStatus;
    }
    // 対象のストア (Save または Config) を選び、selector ごとに操作する。
    auto& app = core::Application::Get();
    auto& store = request.op == ManagedBridgeOp::SERVICE_CONFIG ? app.GetConfigStore() : app.GetSaveStore();
    StoreCall call{store, values, text, integer, out};
    const auto selector = static_cast<StoreSelector>(request.index);
    if (RunStoreBasics(selector, call) || RunStoreScalars(selector, call) || RunStoreVectors(selector, call)) {
        return ManagedBridgeStatus::OK;
    }
    return ManagedBridgeStatus::INVALID_ARGUMENT;
}
} // namespace
ManagedBridgeStatus RunManagedStoreService(const ManagedBridgeRequest& request, int64_t integer,
    std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result)
{
    ManagedServiceResult output;
    const auto status = StoreOperation(request, integer, values, text, output);
    if (status == ManagedBridgeStatus::OK) {
        result = std::move(output);
    }
    return status;
}
} // namespace fbzz::scene::managed_detail
