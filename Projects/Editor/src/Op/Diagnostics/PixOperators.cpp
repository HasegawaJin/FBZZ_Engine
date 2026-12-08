/// @file    PixOperators.cpp
/// @brief   共有レジストリにある、PIX UI を開く操作と、キャプチャ可否の正直な問い合わせ。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#include "Diagnostics/PixLauncher.hpp"

#include <Editor/Op/OperatorGroups.hpp>
#include <Engine/Core/Diagnostics/PixCapture.hpp>
#include <Core/Util/StringUtils.hpp>

#include <filesystem>
#include <string>
#include <utility>

namespace fbzz::editor {
namespace {

struct PixOperatorState {
    core::PixCaptureStatus capture; ///< PIX による採取の状態。
    std::filesystem::path directory; ///< PIX のインストール先ディレクトリ。
    std::filesystem::path executable; ///< PIX の実行ファイルのパス。
    std::string installationReason; ///< PIX を使えないときの理由。
    bool installed = false; ///< PIX が見つかったか。
};

PixOperatorState ReadPixOperatorState()
{
    PixOperatorState state;
    state.capture = core::GetPixCaptureStatus();
    state.directory = state.capture.installedDirectory.empty()
        ? DefaultPixInstalledDirectory() : state.capture.installedDirectory;
    state.installed = ResolvePixUiExecutable(state.directory, state.executable, state.installationReason);
    return state;
}

OpResult MakePixStatusResult(const PixOperatorState& state)
{
    auto data = OpData::MakeObject();
    data.Set("requested", OpData(state.capture.requested));
    data.Set("captureReady", OpData(state.capture.ready));
    data.Set("installed", OpData(state.installed));
    data.Set("requiresRestart", OpData(!state.capture.ready));
    data.Set("captureDirectory", OpData(util::StringUtils::PathToUtf8(state.capture.installedDirectory)));
    data.Set("installedDirectory", OpData(util::StringUtils::PathToUtf8(state.directory)));
    data.Set("pixExecutable", OpData(util::StringUtils::PathToUtf8(state.executable)));
    data.Set("installationReason", OpData(state.installationReason));
    data.Set("launchArgument", OpData("--pix-capture"));
    std::string reason = state.capture.reason;
    if (reason.empty() && !state.capture.ready) {
        reason = "GPU capture is not enabled for this session. Start the next DX12 session with --pix-capture.";
    }
    data.Set("reason", OpData(reason));
    auto result = OpResult::Data(std::move(data));
    result.message = state.capture.ready ? "GPU capture ready." : reason;
    if (!state.installed) {
        result.message += " " + state.installationReason;
    }
    return result;
}

} // namespace

void RegisterPixOperators(OperatorRegistry& registry)
{
    EditorOperator status;
    status.id = "tools.pix_status";
    status.label = "PIX Status";
    status.category = "Tools";
    status.desc = "Read PIX startup capture readiness without loading or launching anything.";
    status.kind = OpKind::Query;
    status.exec = [](OpContext&, const OpArgs&) {
        return MakePixStatusResult(ReadPixOperatorState());
    };
    registry.Register(std::move(status));

    EditorOperator open;
    open.id = "tools.pix_open";
    open.label = "Open PIX...";
    open.category = "Tools";
    open.desc = "Open installed PIX UI. GPU capture requires --pix-capture at application startup.";
    open.caution = "Does not capture, restart the Editor, save edits or attach to a process.";
    open.kind = OpKind::Action;
    open.poll = [](const OpContext&, const OpArgs&) {
        return ReadPixOperatorState().installed;
    };
    open.exec = [](OpContext&, const OpArgs&) {
        const auto state = ReadPixOperatorState();
        if (!state.installed) {
            return OpResult::Err("PIX_NOT_FOUND", state.installationReason);
        }
        std::string error;
        if (!LaunchPixUi(state.executable, error)) {
            auto result = OpResult::Err("PIX_LAUNCH_FAILED", error);
            result.data = MakePixStatusResult(state).data;
            return result;
        }
        auto result = MakePixStatusResult(state);
        result.data.Set("opened", OpData(true));
        result.message = "PIX opened. " + result.message;
        return result;
    };
    registry.Register(std::move(open));
}

} // namespace fbzz::editor
