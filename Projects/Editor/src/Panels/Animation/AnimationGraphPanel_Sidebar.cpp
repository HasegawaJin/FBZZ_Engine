/// @file    AnimationGraphPanel_Sidebar.cpp
/// @brief   ツールバー・検索・問題一覧・ズーム・パラメーターサイドバーの描画。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "AnimationGraphPanelInternal.hpp"

#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Editor/Panels/Animation/AnimationGraphPanel.hpp>
#include <Editor/Panels/Animation/AnimationGraphInspector.hpp>
#include <Editor/Panels/Animation/AnimationPreview.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>
#include <Engine/Scene/Components/Animation/AnimatorControllerBinding.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/GraphEditor/AnimatorGraphOps.hpp>
#include <Editor/GraphEditor/GraphLayoutAlgo.hpp>
#include <Editor/GraphEditor/GraphLayout.hpp>
#include <Editor/Animation/AnimatorMaskAudit.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/UI/Localization.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

using namespace animgraph;

namespace {

/// @note ホイールズーム / パンの定数 (WHEEL_PAN_STEP / CANVAS_HOVER_FLAGS) は
/// @note       旧 ImNodes 経路と一緒に削除した。ズームとパンは GraphCanvas が持つ。
const char* ParamTypeName(scene::ParamType type)
{
    static constexpr const char* NAMES[] = { "Float", "Int", "Bool", "Trigger" };
    return NAMES[std::clamp(static_cast<int>(type), 0, 3)];
}

float ClampZoom(float zoom)
{
    return std::clamp(zoom, MIN_CANVAS_ZOOM, MAX_CANVAS_ZOOM);
}

/// @note パラメーター名を参照している場所すべてに fn(std::string&) を適用する。

/// @note 全レイヤーを一度に舐める: パラメーターは Animator 全体で 1 つだが、参照側は Base Layer と
/// @note       各 AnimationLayer に散っている。片方だけ直すと、見えていないレイヤーの条件が古い名前のまま残る。
/// @note LayerGraphScope が有効な間は animator.states と layer->states の中身が入れ替わっているが、
/// @note       「animator 直下 + 全レイヤー」の和集合は入れ替えの有無によらず常に全体と一致するため、
/// @note       スコープの内外どちらから呼んでもよい。
template <typename Fn>
void ForEachParameterReference(scene::AnimatorComponent& animator, Fn&& fn)
{
    const auto visitStates = [&fn](std::vector<scene::AnimationState>& states) {
        for (auto& state : states) {
            fn(state.blendTree1D.paramName);
            fn(state.blendTree2D.paramX);
            fn(state.blendTree2D.paramY);
            for (auto& transition : state.transitions)
                for (auto& condition : transition.conditions) {
                    fn(condition.paramName);
                }
        }
    };
    const auto visitAnyState = [&fn](std::vector<scene::AnimationTransition>& transitions) {
        for (auto& transition : transitions)
            for (auto& condition : transition.conditions) {
                fn(condition.paramName);
            }
    };

    visitStates(animator.states);
    visitAnyState(animator.anyStateTransitions);
    for (auto& layer : animator.layers) {
        visitStates(layer.states);
        visitAnyState(layer.anyStateTransitions);
    }
}

int CountParameterReferences(scene::AnimatorComponent& animator, const std::string& name)
{
    int count = 0;
    ForEachParameterReference(animator, [&](std::string& reference) {
        if (reference == name) {
            ++count;
        }
    });
    return count;
}

void RenameParameterEverywhere(scene::AnimatorComponent& animator,
                               const std::string& oldName,
                               const std::string& newName)
{
    if (oldName.empty() || oldName == newName) {
        return;
    }
    ForEachParameterReference(animator, [&](std::string& reference) {
        if (reference == oldName) {
            reference = newName;
        }
    });
}

/// @note 実行するまで分からない壊れ方を 1 件ずつ表す。stateName が空でない項目はクリックで飛べる。

/// @note 3 段階にする: 「遷移が絶対に通らない」と「script からしか入らない」を同じ赤にすると、
/// @note       GreenWare の Player.animcontroller だけで後者が 6 件出て赤が常時点いてしまう。常時点灯は
/// @note       読まれなくなるため、バッジは Error/Warning だけに絞り、静的解析で判断できない事実は Info に置く。
enum class IssueLevel { Error, Warning, Info };

struct GraphIssue {
    IssueLevel  level = IssueLevel::Error;
    std::string stateName;
    std::string text;
};

/// @note 今表示しているグラフ (Base Layer / 選択中レイヤー) を検査する。

/// @note 表示中のグラフだけを検査する: 直せるのは今開いている面だけで、他レイヤーの件数を混ぜると
/// @note       「どこを直せばこれが消えるのか」が分からないリストになる。レイヤーを切り替えればそのレイヤーの結果が出る。
std::vector<GraphIssue> CollectGraphIssues(const scene::AnimatorComponent& animator)
{
    std::vector<GraphIssue> issues;

    const auto stateExists = [&animator](const std::string& name) {
        return FindStateIndexByName(animator, name) >= 0;
    };

    // どこかから入って来られるか。既定ステートと Any State の宛先は「入れる」とみなす。
    std::unordered_set<std::string> reachable;
    if (!animator.defaultStateName.empty()) {
        reachable.insert(animator.defaultStateName);
    } else if (!animator.states.empty()) {
        reachable.insert(animator.states.front().name);
    }
    for (const auto& transition : animator.anyStateTransitions) {
        reachable.insert(transition.toStateName);
    }
    for (const auto& state : animator.states)
        for (const auto& transition : state.transitions) {
            reachable.insert(transition.toStateName);
        }

    const auto checkConditions = [&](const scene::AnimationTransition& transition,
                                     const std::string& owner,
                                     const std::string& label) {
        for (const auto& condition : transition.conditions) {
            if (condition.paramName.empty()) {
                issues.push_back({ IssueLevel::Error, owner,
                    label + ": condition has no parameter" });
            } else if (!HasParameter(animator, condition.paramName)) {
                issues.push_back({ IssueLevel::Error, owner,
                    label + ": condition uses missing parameter '" + condition.paramName + "'" });
            }
        }
        if (!transition.toStateName.empty() && !stateExists(transition.toStateName)) {
            issues.push_back({ IssueLevel::Error, owner,
                label + ": target state '" + transition.toStateName + "' does not exist" });
        }
        // AnimatorSystem::EvaluateTransition は「条件が空かつ Exit Time 無し」を
        // 無効定義として扱い、常に false を返す。線は引かれているのに絶対に通らない。
        if (transition.conditions.empty() && !transition.hasExitTime) {
            issues.push_back({ IssueLevel::Error, owner,
                label + ": no conditions and no exit time - this transition never fires" });
        }
    };

    // このステートがどこかでクリップを参照しているか: LoadClips は state.sourcePath だけでなく
    // blendTree1D/2D の motions からも集める (mode に関係なく)。この性質で «再生せずクリップだけ
    // 常駐させる» Preload ステート (例: PreloadKatanaSlash) が作られており、sourcePath だけでは空に見える。
    const auto referencesAnyClip = [](const scene::AnimationState& state) {
        if (!state.sourcePath.empty() || !state.clipName.empty()) {
            return true;
        }
        for (const auto& motion : state.blendTree1D.motions)
            if (!motion.sourcePath.empty()) {
                return true;
            }
        for (const auto& motion : state.blendTree2D.motions)
            if (!motion.sourcePath.empty()) {
                return true;
            }
        return false;
    };

    for (const auto& state : animator.states) {
        switch (state.mode) {
        case scene::AnimationStateMode::Clip:
            // クリップを持たない既定ステートは «何も出さない休止状態» という定石で、
            // Slot 専用レイヤーの土台になっている (Add_Hit の HitSlot, Hatch の Sealed)。
            // 既定ステート «以外» で、どこからもクリップを参照していないものだけが
            // 置き忘れとして意味を持つ。
            if (!referencesAnyClip(state) && state.name != animator.defaultStateName)
                issues.push_back({ IssueLevel::Warning, state.name,
                    "no clip assigned - this state outputs nothing" });
            break;
        case scene::AnimationStateMode::BlendTree1D:
            if (!HasFloatParameter(animator, state.blendTree1D.paramName))
                issues.push_back({ IssueLevel::Error, state.name,
                    "blend tree uses missing Float parameter '"
                        + state.blendTree1D.paramName + "'" });
            break;
        case scene::AnimationStateMode::BlendTree2D:
            if (!HasFloatParameter(animator, state.blendTree2D.paramX) ||
                !HasFloatParameter(animator, state.blendTree2D.paramY))
                issues.push_back({ IssueLevel::Error, state.name,
                    "blend tree uses missing Float parameters" });
            break;
        }

        for (std::size_t ti = 0; ti < state.transitions.size(); ++ti) {
            checkConditions(state.transitions[ti], state.name,
                            "-> " + state.transitions[ti].toStateName);
        }

        // 遷移で入って来られないステートは «壊れている» とは限らない。Script が
        // Play / PlayLayerState で直接叩く入り方があり、GreenWare の必殺技・勝利・敗北は
        // 全部それ。静的には区別できないので、事実だけを Info として置く。
        if (!reachable.contains(state.name))
            issues.push_back({ IssueLevel::Info, state.name,
                "no transition leads here - entered only by script, if at all" });
    }

    for (std::size_t ti = 0; ti < animator.anyStateTransitions.size(); ++ti) {
        checkConditions(animator.anyStateTransitions[ti], {},
                        "Any State -> " + animator.anyStateTransitions[ti].toStateName);
    }

    // 重い順に。同じ段の中では登録順を保ち、«動かない» 側から潰せるようにする。
    std::stable_sort(issues.begin(), issues.end(),
        [](const GraphIssue& a, const GraphIssue& b) { return a.level < b.level; });
    return issues;
}

} // namespace

namespace animgraph {

int FindStateIndexByName(const scene::AnimatorComponent& animator, const std::string& name)
{
    for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
        if (animator.states[static_cast<size_t>(i)].name == name) {
            return i;
        }
    }
    return -1;
}

bool HasFloatParameter(const scene::AnimatorComponent& animator, const std::string& name)
{
    return std::any_of(
        animator.parameters.begin(),
        animator.parameters.end(),
        [&name](const scene::AnimatorParameter& parameter) {
            return parameter.type == scene::ParamType::Float && parameter.name == name;
        });
}

bool HasParameter(const scene::AnimatorComponent& animator, const std::string& name)
{
    return std::any_of(
        animator.parameters.begin(),
        animator.parameters.end(),
        [&name](const scene::AnimatorParameter& parameter) { return parameter.name == name; });
}

} // namespace animgraph

void AnimationGraphPanel::DrawToolbar(EditorContext& ctx, scene::AnimatorComponent& animator)
{
    scene::GameObject* go = ctx.GetSelectedGO();
    ImGui::TextUnformatted(go ? go->name.c_str() : LOCT("Animation Graph"));
    ImGui::SameLine();

    if (m_openBlendTreeState < 0 && ImGui::Button(LOC("+ Node"))) {
        AddState(ctx, animator, "NewNode");
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("+ Param"))) {
        scene::AnimatorParameter param;
        param.name = "NewParam";
        param.type = scene::ParamType::Float;
        animator.parameters.push_back(std::move(param));
        MarkDirty(ctx);
    }
    ImGui::SameLine();
    if (ImGui::Button(animator.playing ? LOC("Pause") : LOC("Play"))) {
        animator.playing = !animator.playing;
        MarkDirty(ctx);
    }

    if (!animator.currentStateName.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled(LOCT("Current: %s"), animator.currentStateName.c_str());
    }
    if (!animator.blendToState.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("-> %s %.0f%%", animator.blendToState.c_str(), animator.blendWeight * 100.0f);
    }

    DrawZoomControls();

    // 検索と Issues はグラフを書き換えないため、Play Mode 中の BeginDisabled から
    // この 2 つだけ有効へ戻す (最後に同じ条件で囲み直して釣り合わせる)。Play Mode 中はグラフが
    // «実行中の監視画面» になり、どのステートが今動いているかを探す必要が最も高い。
    ImGui::EndDisabled();
    DrawSearchBox(ctx, animator);
    DrawGraphIssues(ctx, animator);
    ImGui::BeginDisabled(!CanEditAnimationGraph(ctx));
}

void AnimationGraphPanel::DrawSearchBox(EditorContext& ctx, const scene::AnimatorComponent& animator)
{
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
        !ImGui::GetIO().WantTextInput &&
        ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F)) {
        m_searchFocusPending = true;
    }

    ImGui::SameLine();
    if (m_searchFocusPending) {
        ImGui::SetKeyboardFocusHere();
        m_searchFocusPending = false;
    }
    ImGui::SetNextItemWidth(160.0f);
    const bool submitted = ImGui::InputTextWithHint(
        "##graph_search", LOCT("Find state (Ctrl+F)"), m_searchBuffer, sizeof(m_searchBuffer),
        ImGuiInputTextFlags_EnterReturnsTrue);

    // ヒットは毎フレーム作り直す。ノードのタイトル帯を染めるのに使うため、
    // キャンバスを組み立てる前 (= ツールバーの時点) で確定している必要がある。
    m_searchHits.clear();
    const std::string needle = util::StringUtils::ToLower(m_searchBuffer);
    if (!needle.empty()) {
        for (const auto& state : animator.states)
            if (util::StringUtils::ToLower(state.name).find(needle) != std::string::npos) {
                m_searchHits.push_back(state.name);
            }
    }

    // 打つたびにビューが飛ぶと、候補を絞り込んでいる最中に画面が落ち着かない。
    // 染めるのは打つたび、寄せるのは Enter のときだけ。
    if (submitted && !m_searchHits.empty()) {
        std::vector<int> nodeIds;
        nodeIds.reserve(m_searchHits.size());
        for (const auto& name : m_searchHits) {
            const int index = IndexOfState(animator, name);
            if (index >= 0) {
                nodeIds.push_back(NodeId(index));
            }
        }
        m_graphCanvas.RequestSelection(std::move(nodeIds));
        m_graphCanvas.RequestFrameSelection();
    }

    if (!needle.empty()) {
        ImGui::SameLine();
        if (m_searchHits.empty()) {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "%s", LOCT("0 hits"));
        } else
            ImGui::TextDisabled(LOCT("%d hit%s"), static_cast<int>(m_searchHits.size()),
                                m_searchHits.size() == 1 ? "" : "s");
    }
    (void)ctx;
}

void AnimationGraphPanel::DrawGraphIssues(EditorContext& ctx, scene::AnimatorComponent& animator)
{
    const std::vector<GraphIssue> issues = CollectGraphIssues(animator);
    int errorCount = 0;
    int warningCount = 0;
    for (const auto& issue : issues) {
        if (issue.level == IssueLevel::Error) {
            ++errorCount;
        } else if (issue.level == IssueLevel::Warning) {
            ++warningCount;
        }
    }

    ImGui::SameLine();
    // バッジは Error / Warning にだけ反応させる。Info まで光らせると、script から
    // 叩くだけのステートを持つグラフでは常時点灯して意味を失う。
    char label[64];
    std::snprintf(label, sizeof(label), "%s Issues%s", m_showIssues ? "v" : ">",
                  errorCount > 0 ? " !" : (warningCount > 0 ? " ?" : ""));
    if (ImGui::SmallButton(label)) {
        m_showIssues = !m_showIssues;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        if (issues.empty()) {
            ImGui::SetTooltip(LOCT("No problems were found in this graph"));
        } else
            ImGui::SetTooltip(LOCT("Error %d / Warning %d / Info %d\n"
                                   "Collects the kinds of breakage that cannot be found without running"),
                              errorCount, warningCount,
                              static_cast<int>(issues.size()) - errorCount - warningCount);
    }

    if (!m_showIssues || issues.empty()) {
        return;
    }

    ImGui::BeginChild("##AnimationGraphIssues", ImVec2(0.0f, 132.0f), true);
    for (int i = 0; i < static_cast<int>(issues.size()); ++i) {
        const GraphIssue& issue = issues[static_cast<std::size_t>(i)];
        ImGui::PushID(i);
        switch (issue.level) {
        case IssueLevel::Error:
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "%s", LOCT("ERROR"));
            break;
        case IssueLevel::Warning:
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("WARN "));
            break;
        case IssueLevel::Info:
            ImGui::TextDisabled("%s", LOCT("INFO "));
            break;
        }
        ImGui::SameLine();
        const std::string line = issue.stateName.empty()
            ? issue.text : (issue.stateName + "  " + issue.text);
        // クリックでそのステートへ飛ぶ。読むだけのリストにすると、名前を目で探し直すことになる。
        if (ImGui::Selectable(line.c_str(), false) && !issue.stateName.empty()) {
            SelectStateByName(animator, issue.stateName);
            const int index = IndexOfState(animator, issue.stateName);
            if (index >= 0) {
                m_graphCanvas.RequestSelection({ NodeId(index) });
                m_graphCanvas.RequestFrameSelection();
            }
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    (void)ctx;
}

void AnimationGraphPanel::DrawZoomControls()
{
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    if (ImGui::SmallButton("-##ZoomOut")) {
        m_canvasZoom = ClampZoom(m_canvasZoom - ZOOM_STEP);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("1:1##ZoomReset")) {
        m_canvasZoom = 1.0f;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("+##ZoomIn")) {
        m_canvasZoom = ClampZoom(m_canvasZoom + ZOOM_STEP);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%d%%", static_cast<int>(std::round(m_canvasZoom * 100.0f)));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "%s", LOCT("Wheel: Zoom | Shift + Wheel: Horizontal pan | Alt + Wheel: Vertical pan"));
}

void AnimationGraphPanel::DrawParameterSidebar(EditorContext& ctx, scene::AnimatorComponent& animator)
{
    ImGui::BeginChild("##AnimationGraphParameters", ImVec2(SIDEBAR_WIDTH, 0.0f), true);
    ImGui::TextUnformatted(LOCT("Parameters"));
    ImGui::Separator();

    static constexpr const char* PARAM_TYPES[] = { "Float", "Int", "Bool", "Trigger" };
    int removeIndex = -1;
    for (int i = 0; i < static_cast<int>(animator.parameters.size()); ++i) {
        auto& param = animator.parameters[static_cast<size_t>(i)];
        ImGui::PushID(i);
        ImGui::BeginGroup();

        int typeIndex = static_cast<int>(param.type);
        ImGui::SetNextItemWidth(86.0f);
        if (widgets::ItemCombo("##Type", &typeIndex, PARAM_TYPES, 4)) {
            param.type = static_cast<scene::ParamType>(typeIndex);
            MarkDirty(ctx);
        }
        ImGui::SameLine();

        // 入力の 1 文字ごとに反映しない: 以前はキーを叩くたびに param.name を書き換えていたため、
        // "Speed" を "Speeed" へ直そうとした時点で全条件が «存在しない名前» を指す孤児になり、
        // 参照側の追従も無かった。確定 (Enter / フォーカスを外す) の瞬間に参照ごと一括で改名する。
        char nameBuffer[96]{};
        std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", param.name.c_str());
        ImGui::SetNextItemWidth(112.0f);
        const bool nameCommittedByEnter = ImGui::InputText(
            "##Name", nameBuffer, sizeof(nameBuffer), ImGuiInputTextFlags_EnterReturnsTrue);
        if (nameCommittedByEnter || ImGui::IsItemDeactivatedAfterEdit()) {
            const std::string requested = nameBuffer;
            const std::string previous  = param.name;
            if (requested.empty()) {
                Toast::Warning(LOCT("Parameter name cannot be empty."));
            } else if (requested != previous && HasParameter(animator, requested)) {
                Toast::Warning(LOCT("A parameter named '") + requested + "' already exists.");
            } else if (requested != previous) {
                param.name = requested;
                RenameParameterEverywhere(animator, previous, requested);
                MarkDirty(ctx);
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) {
            removeIndex = i;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(LOCT("Delete this parameter. Asks for confirmation if any condition references it"));
        }

        switch (param.type) {
        case scene::ParamType::Float:
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::DragFloat("##Value", &param.floatValue, 0.01f)) {
                MarkDirty(ctx);
            }
            break;
        case scene::ParamType::Int:
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::DragInt("##Value", &param.intValue)) {
                MarkDirty(ctx);
            }
            break;
        case scene::ParamType::Bool:
            if (ImGui::Checkbox(LOC("Value"), &param.boolValue)) {
                MarkDirty(ctx);
            }
            break;
        case scene::ParamType::Trigger:
            // Trigger は実行時入力からのみ発火させる。ここで true にすると Controller へ
            // 保存され、起動直後から遷移する非決定的な状態になる。
            ImGui::TextDisabled("%s", LOCT("Runtime Trigger"));
            break;
        }

        ImGui::TextDisabled("%s", ParamTypeName(param.type));
        ImGui::EndGroup();
        ImGui::Separator();
        ImGui::PopID();
    }

    // 参照が 1 つも無ければそのまま消す。あるなら «何本の条件が壊れるか» を見せてから聞く:
    // 削除は参照側を無言で孤児にする唯一の操作で、取り消すには同じ名前・同じ型で作り直す
    // しかないため、件数を出さずに消させない。
    if (removeIndex >= 0) {
        const std::string name = animator.parameters[static_cast<size_t>(removeIndex)].name;
        const int references = CountParameterReferences(animator, name);
        if (references == 0) {
            animator.parameters.erase(animator.parameters.begin() + removeIndex);
            MarkDirty(ctx);
        } else {
            m_paramPendingDelete = name;
            m_paramPendingDeleteRefs = references;
            ImGui::OpenPopup("##AnimationParamDeleteConfirm");
        }
    }

    if (ImGui::BeginPopupModal("##AnimationParamDeleteConfirm", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                           LOCT("'%s' is used by %d condition%s."),
                           m_paramPendingDelete.c_str(),
                           m_paramPendingDeleteRefs,
                           m_paramPendingDeleteRefs == 1 ? "" : "s");
        ImGui::TextDisabled(LOCT("After deletion, those conditions are no longer evaluated and the transitions never fire."));
        ImGui::Separator();
        if (ImGui::Button(LOC("Delete anyway"))) {
            const std::string target = m_paramPendingDelete;
            animator.parameters.erase(
                std::remove_if(animator.parameters.begin(), animator.parameters.end(),
                    [&target](const scene::AnimatorParameter& p) { return p.name == target; }),
                animator.parameters.end());
            m_paramPendingDelete.clear();
            m_paramPendingDeleteRefs = 0;
            MarkDirty(ctx);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(LOC("Cancel"))) {
            m_paramPendingDelete.clear();
            m_paramPendingDeleteRefs = 0;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (ImGui::Button(LOC("+ Add Parameter"), ImVec2(-1.0f, 0.0f))) {
        scene::AnimatorParameter param;
        param.name = "NewParam";
        animator.parameters.push_back(std::move(param));
        MarkDirty(ctx);
    }
    ImGui::EndChild();
}

} // namespace fbzz::editor
