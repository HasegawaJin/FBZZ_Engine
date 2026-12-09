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

ManagedBridgeStatus StoreOperation(const ManagedBridgeRequest& request, int64_t integer,
    std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& out)
{
    // 契約の READ は ANY としか書けないが、Save と Config は読み取りも含めて Play 中だけ受け付ける。書き込みの実行条件 (PLAY) もこの判定が満たす。
    if (!Script::IsInPlayMode()) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    const auto selector = static_cast<StoreSelector>(request.index);
    // 転送用の selector は ManagedStoreTransfers が扱うので、この入口には届かない。
    const bool transfer = selector == StoreSelector::BEGIN_STRING_TRANSFER || selector == StoreSelector::SEND_TRANSFER_CHUNK
        || selector == StoreSelector::COMMIT_TRANSFER || selector == StoreSelector::CANCEL_TRANSFER
        || selector == StoreSelector::BEGIN_DOCUMENT_TRANSFER;
    if (request.flags > 1 || !info || transfer) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 読み取りか書き込みかを属性表と照合し、引数の個数を検査する。
    const bool read = request.flags == 1;
    if (read != (info->access == ManagedSelectorAccess::READ)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const size_t strings = StoreStringCount(selector);
    const size_t floats = StoreFloatCount(selector);
    if (text.size() != strings || values.size() != floats || (strings && !Text(text[0]))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (selector == StoreSelector::GET_BOOL || selector == StoreSelector::SET_BOOL) {
        if (integer < 0 || integer > 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    } else if (selector == StoreSelector::GET_INT || selector == StoreSelector::SET_INT) {
        if (integer < INT32_MIN || integer > INT32_MAX) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    } else if (integer) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 対象のストア (Save または Config) を選び、selector ごとに操作する。
    auto& app = core::Application::Get();
    auto& store = request.op == ManagedBridgeOp::SERVICE_CONFIG ? app.GetConfigStore() : app.GetSaveStore();
    switch (selector) {
    // パス・変更の有無・キーの有無と削除・全消去・ディスクへの保存と読み込み。
    case StoreSelector::GET_PATH:
        out.text = {store.GetPath()};
        break;
    case StoreSelector::SET_PATH:
        store.SetPath(text[0]);
        break;
    case StoreSelector::GET_IS_DIRTY:
        out.integer = store.IsDirty();
        break;
    case StoreSelector::HAS_KEY:
        out.integer = store.Has(text[0]);
        break;
    case StoreSelector::REMOVE:
        store.Remove(text[0]);
        break;
    case StoreSelector::CLEAR:
        store.Clear();
        break;
    case StoreSelector::SAVE_TO_DISK:
        out.integer = store.Save();
        break;
    case StoreSelector::LOAD_FROM_DISK:
        out.integer = store.Load();
        break;
    // 型ごとの値の読み書き (真偽値・整数・浮動小数・文字列)。
    case StoreSelector::GET_BOOL:
        out.integer = store.GetBool(text[0], integer != 0);
        break;
    case StoreSelector::SET_BOOL:
        store.SetBool(text[0], integer != 0);
        break;
    case StoreSelector::GET_INT:
        out.integer = store.GetInt(text[0], static_cast<int>(integer));
        break;
    case StoreSelector::SET_INT:
        store.SetInt(text[0], static_cast<int>(integer));
        break;
    case StoreSelector::GET_FLOAT:
        out.values = {store.GetFloat(text[0], values[0])};
        break;
    case StoreSelector::SET_FLOAT:
        store.SetFloat(text[0], values[0]);
        break;
    case StoreSelector::GET_STRING:
        out.hasBorrowedText = store.TryGetStringView(text[0], out.borrowedText);
        out.integer = out.hasBorrowedText;
        break;
    case StoreSelector::SET_STRING:
        store.SetString(text[0], text[1]);
        break;
    case StoreSelector::GET_VECTOR2: {
        const auto value = store.GetVector2(text[0], {values[0], values[1]});
        out.values = {value.x, value.y};
        break;
    }
    case StoreSelector::SET_VECTOR2:
        store.SetVector2(text[0], {values[0], values[1]});
        break;
    case StoreSelector::GET_VECTOR3: {
        const auto value = store.GetVector3(text[0], {values[0], values[1], values[2]});
        out.values = {value.x, value.y, value.z};
        break;
    }
    case StoreSelector::SET_VECTOR3:
        store.SetVector3(text[0], {values[0], values[1], values[2]});
        break;
    case StoreSelector::GET_VECTOR4: {
        const auto value = store.GetVector4(text[0], {values[0], values[1], values[2], values[3]});
        out.values = {value.x, value.y, value.z, value.w};
        break;
    }
    case StoreSelector::SET_VECTOR4:
        store.SetVector4(text[0], {values[0], values[1], values[2], values[3]});
        break;
    case StoreSelector::GET_DOCUMENT: {
        std::string_view type, schema;
        out.hasBorrowedText = store.TryGetDocumentView(text[0], type, schema, out.borrowedText);
        out.integer = out.hasBorrowedText;
        if (out.hasBorrowedText) {
            out.text = {std::string(type), std::string(schema)};
        }
        break;
    }
    default:
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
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
