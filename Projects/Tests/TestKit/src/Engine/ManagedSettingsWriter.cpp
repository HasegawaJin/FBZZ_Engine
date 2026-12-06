/// @file    ManagedSettingsWriter.cpp
/// @brief   テスト用の C# 設定書き込みを本番の候補検証・公開経路へ接続する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/Engine/ManagedSettingsWriter.hpp>

#include <Engine/Scene/ManagedBridgeAbi.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>

#include <cstdint>

namespace fbzz::testkit {
namespace {

std::string JsonString(std::string_view text)
{
    std::string quoted = "\"";
    for (const char character : text) {
        if (character == '"' || character == '\\') {
            quoted += '\\';
        }
        quoted += character;
    }
    quoted += '"';
    return quoted;
}

bool DispatchToken(scene::ManagedBridgeOp op, uint64_t generation, uint64_t token)
{
    scene::ManagedBridgeRequest request;
    request.op = op;
    request.generation = generation;
    request.integer = static_cast<int64_t>(token);
    scene::ManagedBridgeReply reply;
    return scene::ManagedScriptRuntime::Instance().Dispatch(request, reply);
}

} // namespace

bool WriteManagedSettings(scene::ManagedScriptAdapter& adapter, std::string_view fieldsJson,
    const std::vector<std::string>& rebindReferences)
{
    uint64_t session = 0;
    std::string revision;
    if (!adapter.OpenSettingsEdit(session, revision)) {
        return false;
    }
    adapter.CloseSettingsEdit(session);
    std::string transaction = "{\"targets\":[{\"instanceId\":" + JsonString(std::to_string(adapter.InstanceId()))
        + ",\"expectedRevision\":" + JsonString(revision) + ",\"fields\":";
    transaction.append(fieldsJson);
    transaction += ",\"initial\":false,\"rebind\":[";
    for (size_t index = 0; index < rebindReferences.size(); ++index) {
        if (index != 0) {
            transaction += ',';
        }
        transaction += JsonString(rebindReferences[index]);
    }
    transaction += "],\"moves\":[]}]}";
    scene::ManagedBridgeRequest request;
    request.op = scene::ManagedBridgeOp::PREPARE_SETTINGS;
    request.generation = adapter.Generation();
    request.input = transaction.data();
    request.inputBytes = static_cast<uint32_t>(transaction.size());
    scene::ManagedBridgeReply reply;
    const std::vector<scene::ManagedScriptAdapter*> adapters{&adapter};
    if (!scene::ManagedScriptRuntime::Instance().DispatchPreparedSettings(adapters, request, reply)) {
        return false;
    }
    const auto token = static_cast<uint64_t>(reply.integer);
    const bool published = DispatchToken(scene::ManagedBridgeOp::COMMIT_SETTINGS, adapter.Generation(), token);
    (void)DispatchToken(scene::ManagedBridgeOp::DISCARD_SETTINGS, adapter.Generation(), token);
    return published;
}

} // namespace fbzz::testkit
