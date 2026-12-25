/// @file    InspectorAnimation.cpp
/// @brief   Animation / IK 系 Component の Inspector 描画。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Animation/IKTargetReferences.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include "InspectorCommon.hpp"
#include "InspectorBoneBake.hpp"
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <algorithm>

namespace fbzz::editor {

namespace {

/// @note Scene 上の Animator と、開いている Controller 編集モデルが同じ Controller を指す場合は、
/// @note Inspector のレイヤー編集も Graph の編集モデルへ反映する。
/// @note Controller を開いた Graph は scene component のコピーを編集しているため、Inspector 側だけを
/// @note 書き換えると Add/Rename/Mask の結果が Graph に現れず、次の Apply で失われる。
void SyncOpenControllerLayers(EditorContext& ctx,
                              const scene::AnimatorComponent& source)
{
    // Play 中の一時的な変更で、開いている Controller アセットを書き換えない。
    if (IsPlayInspector(ctx) || !ctx.animationControllerEditor ||
        ctx.animationControllerEditor.get() == &source ||
        source.controllerPath.empty() ||
        ctx.animationControllerEditorPath.empty() ||
        asset::AssetManager::ResolveAssetPath(source.controllerPath) !=
            ctx.animationControllerEditorPath) {
        return;
    }

    auto& target = *ctx.animationControllerEditor;
    target.layers = source.layers;
    target.baseLayerMask = source.baseLayerMask;
    ctx.animationControllerDirty = true;
}

void QueueLayerRename(EditorContext& ctx,
                      const std::string& oldName,
                      const std::string& newName)
{
    if (oldName.empty() || newName.empty() || oldName == newName) {
        return;
    }
    ctx.requests.Post(request::AnimationGraphLayerRenamed{ oldName, newName });
    ctx.animationGraphLayerFocus = newName;
    RenameAnimationGraphSelectionLayer(ctx, oldName, newName);
}

template<typename Enum, size_t N>
void DrawRootMotionEnum(const char* label, Enum& value, const char* const (&labels)[N])
{
    int selected = static_cast<int>(value);
    const char* translated[N] = {};
    for (std::size_t i = 0; i < N; ++i) {
        translated[i] = LOCT(labels[i]);
    }
    if (ImGui::Combo(LOC(label), &selected, translated, static_cast<int>(N))) {
        value = static_cast<Enum>(selected);
    }
}

/// @name Root Motion
/// @note 従来は "Apply Root Motion" チェックボックス 1 個だけで、「抽出だけしてスクリプトへ渡す」
/// @note 「RigidBody 速度として食わせる」「トラックをノード名で指定する」を選べなかった。
/// @note Mode / Source / 軸マスクを分けて提示し、実行中の値も併せて見せる。
void DrawRootMotionSettings(scene::AnimatorComponent& anim)
{
    using scene::RootMotionMode;
    using scene::RootMotionSource;

    if (!ImGui::CollapsingHeader(LOC("Root Motion"))) {
        return;
    }
    ImGui::PushID("RootMotion");

    static const char* kModeNames[] = {
        "None (do not extract)",
        "Apply To Transform (the engine moves it)",
        "Extract Only (the Script moves it)",
        "Apply To RigidBody (passed as velocity)",
    };
    DrawRootMotionEnum("Mode", anim.rootMotion.mode, kModeNames);

    switch (anim.rootMotion.mode) {
    case RootMotionMode::ExtractOnly:
        widgets::NoteText(LOCT("Receive the movement with Script::OnAnimatorMove() and apply it."));
        break;
    case RootMotionMode::ApplyToRigidBody:
        widgets::NoteText(LOCT("Passes the horizontal component to the RigidBody velocity. Physics resolves falling and collisions."));
        break;
    case RootMotionMode::ApplyToTransform:
        widgets::NoteText(LOCT("Moves the Transform directly. Colliders are treated as teleporting."));
        break;
    default:
        break;
    }

    if (anim.rootMotion.mode == RootMotionMode::None) {
        static const char* kPoseNames[] = {
            "Strip (play in place)",
            "Keep (advance as in the clip)",
        };
        DrawRootMotionEnum("Pose", anim.rootMotion.poseMode, kPoseNames);
    }

    static const char* kSourceNames[] = {
        "Clip Defined (as specified in the .anim)",
        "Auto Detect (inferred from candidate names)",
        "Node Name (specify by name)",
    };
    DrawRootMotionEnum("Source", anim.rootMotion.source, kSourceNames);

    if (anim.rootMotion.source == RootMotionSource::NodeName) {
        char nodeName[128] = {};
        std::snprintf(nodeName, sizeof(nodeName), "%s",
                      anim.rootMotion.nodeName.c_str());
        if (property::InputText("Node", nodeName, sizeof(nodeName))) {
            anim.rootMotion.nodeName = nodeName;
            anim.rootMotionSamples.clear();
        }
        widgets::NoteText(LOCT("e.g. mixamorig:Hips / Armature|Root"));
    }

    char targetPath[128] = {};
    std::snprintf(targetPath, sizeof(targetPath), "%s",
                  anim.rootMotion.targetPath.c_str());
    if (property::InputText("Target", targetPath, sizeof(targetPath))) {
        anim.rootMotion.targetPath = targetPath;
    }
    widgets::NoteText(LOCT("Empty = this GameObject. \"..\" for the parent (when the RigidBody is on the parent)."));

    static const char* kAxisNames[] = { "Use Clip", "Disabled", "Enabled" };
    DrawRootMotionEnum("Horizontal (XZ)", anim.rootMotion.applyXZ, kAxisNames);
    DrawRootMotionEnum("Vertical (Y)", anim.rootMotion.applyY, kAxisNames);
    DrawRootMotionEnum("Rotation", anim.rootMotion.applyRotation, kAxisNames);

    property::DragFloat("Position Scale", &anim.rootMotion.positionScale,
                     0.01f, 0.0f, 10.0f);
    property::DragFloat("Rotation Scale", &anim.rootMotion.rotationScale,
                     0.01f, 0.0f, 1.0f);

    // 実行中の値。歩幅とゲーム速度が合っているかはここを見ながら詰める。
    if (anim.rootMotion.mode != RootMotionMode::None) {
        ImGui::SeparatorText(LOC("Runtime"));
        const auto& delta = anim.rootMotionDeltaPosition;
        const auto& velocity = anim.rootMotionWorldVelocity;
        ImGui::Text(LOCT("Delta  %.4f, %.4f, %.4f"), delta.x, delta.y, delta.z);
        ImGui::Text(LOCT("Speed  %.3f m/s (world %.3f, %.3f, %.3f)"),
                    velocity.Length(), velocity.x, velocity.y, velocity.z);
        ImGui::TextDisabled(anim.rootMotionAppliedByEngine
                                ? LOCT("Applied by the engine")
                                : LOCT("Not applied by the engine (the Script's responsibility)"));
    }

    ImGui::PopID();
}

/// @name Animator のレイヤー (Animator Layers)
/// @note 上半身だけ / 下半身だけの制御はレイヤーが入口だが、従来 Inspector にはレイヤーを作る導線が
/// @note 無く、ランタイムが対応していても使えなかった。「レイヤーを足す → .mask を割り当てる →
/// @note 加算にするか決める」までをここで完結させる。
void DrawAnimatorLayers(scene::AnimatorComponent& anim, EditorContext& ctx)
{
    const bool playing = IsPlayInspector(ctx);
    ImGui::SeparatorText(LOC("Layers"));
    widgets::NoteText(LOCT("The Base Layer builds the whole-body pose, and each layer overrides / adds only the Mask bones."));

    const auto markDirty = [&ctx]() { if (ctx.markSceneDirty){ ctx.markSceneDirty();
} };
    const auto markLayerDirty = [&]() {
        SyncOpenControllerLayers(ctx, anim);
        markDirty();
    };

    // Base Layer 自身のマスク。外したボーンはバインドポーズのまま残り、上のレイヤーだけが動かす。
    if (property::AssetPathField("Base Layer Mask", anim.baseLayerMask.path,
                                ".mask", ctx.projectRoot)) {
        anim.baseLayerMask.Invalidate();
        markLayerDirty();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            LOCT("Bones removed from the Base Layer are fixed to the bind pose,\n"
                 "and only the layers above move them. If empty, it affects the whole body."));
    }

    int removeIndex = -1;
    for (int i = 0; i < static_cast<int>(anim.layers.size()); ++i) {
        auto& layer = anim.layers[static_cast<size_t>(i)];
        ImGui::PushID(i);

        // ヘッダーには実行中の状態 (weight / Slot) を出す。上半身レイヤーが効いていない原因は
        // 大抵 weight か mask なので、折りたたんだままでも一目で分かるようにする。
        char header[192];
        std::snprintf(header, sizeof(header), "%s  [%s %.0f%%]%s",
                      layer.name.empty() ? "(unnamed)" : layer.name.c_str(),
                      layer.mode == scene::AnimationLayerMode::Additive ? "Additive" : "Override",
                      layer.weight * 100.0f,
                      layer.slot.active ? "  (slot)" : "");

        if (ImGui::Checkbox("##layer_enabled", &layer.enabled)) {
            markLayerDirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Whether to evaluate this layer"));
        }
        ImGui::SameLine();

        const bool open = ImGui::TreeNodeEx(header, ImGuiTreeNodeFlags_DefaultOpen);
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 60.0f);
        ImGui::BeginDisabled(playing);
        if (ImGui::SmallButton(LOC("Remove"))) {
            removeIndex = i;
        }
        ImGui::EndDisabled();

        if (open) {
            // 名前は Animation Graph と C# が参照する。構成の変更は停止してから行う。
            ImGui::BeginDisabled(playing);
            char nameBuffer[128];
            std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", layer.name.c_str());
            if (property::InputText("Name", nameBuffer, sizeof(nameBuffer))) {
                const std::string oldName = layer.name;
                const std::string newName = nameBuffer;
                const bool duplicate = std::any_of(
                    anim.layers.begin(), anim.layers.end(),
                    [&](const scene::AnimationLayer& candidate) {
                        return &candidate != &layer && candidate.name == newName;
                    });
                if (!newName.empty() && !duplicate) {
                    layer.name = newName;
                    QueueLayerRename(ctx, oldName, newName);
                    markLayerDirty();
                }
            }
            ImGui::EndDisabled();

            // Additive だけ 1.0 より上を許す。差分の倍率なので、クリップの振れ幅が
            // 足りないときの誇張がここで完結する。
            const float weightMax = layer.mode == scene::AnimationLayerMode::Additive
                ? scene::MAX_LAYER_WEIGHT : 1.0f;
            if (widgets::RangeField("Weight", layer.weight, 0.0f, weightMax)) {
                markLayerDirty();
            }

            static constexpr const char* kModeNames[] = { "Override", "Additive" };
            int modeIndex = static_cast<int>(layer.mode);
            if (property::Combo("Blending", &modeIndex, kModeNames, 2)) {
                layer.mode = static_cast<scene::AnimationLayerMode>(modeIndex);
                if (layer.mode == scene::AnimationLayerMode::Override) {
                    layer.weight = std::min(layer.weight, 1.0f);
                }
                markLayerDirty();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(
                    LOCT("Override: replaces the Base pose (e.g. an upper-body stance)\n"
                         "Additive: adds a difference to the Base pose (e.g. breathing, recoil)"));
            }

            // Mask
            if (property::AssetPathField("Mask", layer.mask.path, ".mask", ctx.projectRoot)) {
                // 次フレームの AnimatorSystem に読み直させる。
                layer.mask.Invalidate();
                markLayerDirty();
            }
            if (layer.mask.path.empty()) {
                widgets::NoteText(LOCT("  Mask not set = affects the whole body"));
            }

            // Additive Reference の設定欄
            if (layer.mode == scene::AnimationLayerMode::Additive) {
                ImGui::SeparatorText(LOC("Additive Reference Pose"));
                widgets::NoteText(LOCT("If empty, the first frame of the additive clip itself is the reference."));
                // 基準ポーズも通常の Source と同じ種類のアセットを受ける。
                // .anim だけ弾いていると、クリップ単体で持っている基準ポーズ
                // (Pose_XXX.anim 等) をドロップで割り当てられない。
                if (property::AssetPathField("Ref Source", layer.additiveReference.sourcePath,
                                            ".anim,.asset,.fzasset,.fbx,.obj,.gltf,.glb", ctx.projectRoot)) {
                    markLayerDirty();
                }
                char clipBuffer[128];
                std::snprintf(clipBuffer, sizeof(clipBuffer), "%s",
                              layer.additiveReference.clipName.c_str());
                if (property::InputText("Ref Clip", clipBuffer, sizeof(clipBuffer))) {
                    layer.additiveReference.clipName = clipBuffer;
                    markLayerDirty();
                }
                if (property::DragFloat("Ref Time", &layer.additiveReference.time,
                                     0.01f, 0.0f, 600.0f, "%.2f s")) {
                    markLayerDirty();
                }
            }

            // State Machine の設定欄
            ImGui::SeparatorText(LOC("State Machine"));
            if (layer.states.empty()) {
                ImGui::TextDisabled(LOCT("  State not set"));
            } else {
                ImGui::Text(LOCT("States: %d   Default: %s"),
                            static_cast<int>(layer.states.size()),
                            layer.defaultStateName.empty() ? LOCT("(first)")
                                                           : layer.defaultStateName.c_str());
                if (!layer.runtime.currentStateName.empty()) {
                    ImGui::TextDisabled(LOCT("  Current: %s"),
                                        layer.runtime.currentStateName.c_str());
                }
            }

            // Slot (ランタイム表示のみ)
            if (layer.slot.active) {
                ImGui::SeparatorText(LOC("Slot"));
                ImGui::Text("%s", layer.slot.clipName.empty()
                            ? layer.slot.sourcePath.c_str() : layer.slot.clipName.c_str());
                ImGui::ProgressBar(layer.slot.weight, { -1.0f, 0.0f },
                                   layer.slot.stopping ? "fading out" : "blending in");
                if (ImGui::SmallButton(LOC("Stop Slot"))) {
                    anim.StopSlot(layer.name);
                }
            }

            ImGui::TreePop();
        }
        ImGui::PopID();
    }

    if (removeIndex >= 0) {
        const std::string removedName = anim.layers[static_cast<size_t>(removeIndex)].name;
        anim.layers.erase(anim.layers.begin() + removeIndex);
        if (ctx.animationGraphSelection.layerName == removedName) {
            ClearAnimationGraphSelection(ctx);
        }
        ctx.requests.Post(request::AnimationGraphLayerRemoved{ removedName });
        markLayerDirty();
    }

    ImGui::BeginDisabled(playing);
    if (ImGui::Button(LOC("Add Layer"), ImVec2(-1.0f, 0.0f))) {
        scene::AnimationLayer layer;
        // 同名レイヤーは名前引き API (SetLayerWeight / PlaySlot) が壊れるため採番する。
        layer.name = "Layer " + std::to_string(anim.layers.size() + 1);
        for (int suffix = 1; anim.FindLayer(layer.name) != nullptr && suffix < 1000; ++suffix) {
            layer.name = "Layer " + std::to_string(anim.layers.size() + 1 + suffix);
        }
        const std::string createdName = layer.name;
        anim.layers.push_back(std::move(layer));
        ctx.animationGraphLayerFocus = createdName;
        markLayerDirty();
    }
    ImGui::EndDisabled();
}

/// @note 揺れものは「根ボーンを 1 つ指す」だけで枝全体が対象になるため、IK のような
/// @note ボーン名リストを持たない。編集項目もチェーンあたり数個で済む。
void DrawSpringBoneInspector(scene::GameObject* go,
                             EditorContext& ctx,
                             std::any& m_componentClipboard,
                             const std::type_info*& m_componentClipboardType)
{
    DrawComponentSection<scene::SpringBoneComponent>(
        go, ctx, m_componentClipboard, m_componentClipboardType, "Spring Bone",
        [](scene::SpringBoneComponent& spring, EditorContext&) {
            property::Checkbox("Simulate In Editor", &spring.simulateInEditor);
            property::DragFloat("Teleport Reset", &spring.teleportResetDistance,
                             0.05f, 0.0f, 100.0f, "%.2f m");
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(LOCT("Discards inertia if it moves more than this distance in one frame"));
            }

            ImGui::SeparatorText(LOC("Chains"));
            int removeChain = -1;
            for (int ci = 0; ci < static_cast<int>(spring.chains.size()); ++ci) {
                auto& chain = spring.chains[static_cast<size_t>(ci)];
                ImGui::PushID(ci);

                char header[64];
                std::snprintf(header, sizeof(header), "##springchain%d", ci);
                const float removeW = ImGui::CalcTextSize(LOCT("Remove")).x +
                                      ImGui::GetStyle().FramePadding.x * 2.0f;
                const float checkboxW = ImGui::GetFrameHeight();

                const bool open = ImGui::TreeNodeEx(
                    header, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap,
                    LOCT("Chain %d  (%s)"), ci,
                    chain.rootBoneName.empty() ? LOCT("no root") : chain.rootBoneName.c_str());

                ImGui::SameLine(ImGui::GetContentRegionMax().x - removeW - checkboxW
                                - ImGui::GetStyle().ItemSpacing.x);
                ImGui::Checkbox("##en", &chain.enabled);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button,        EditorTheme::Color(ThemeColor::Danger));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Color(ThemeColor::Danger));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,  EditorTheme::Color(ThemeColor::AccentActive));
                if (ImGui::SmallButton(LOC("Remove"))) {
                    removeChain = ci;
                }
                ImGui::PopStyleColor(3);

                if (open) {
                    if (!chain.enabled) {
                        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
                    }

                    char rootName[128];
                    std::snprintf(rootName, sizeof(rootName), "%s", chain.rootBoneName.c_str());
                    if (property::InputText("Root Bone", rootName, sizeof(rootName))) {
                        chain.rootBoneName = rootName;
                        chain.nodes.clear();
                        chain.builtSkeleton = nullptr;
                    }
                    if (property::DragInt("Max Depth", &chain.maxDepth, 1.0f, 0, 32)) {
                        chain.nodes.clear();
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip(LOCT("0 = sway down to the leaves"));
                    }

                    property::DragFloat("Stiffness", &chain.stiffness, 0.01f, 0.0f, 1.0f, "%.2f");
                    property::DragFloat("Damping",   &chain.damping,   0.01f, 0.0f, 1.0f, "%.2f");
                    property::DragFloat("Weight",    &chain.weight,    0.01f, 0.0f, 1.0f, "%.2f");
                    property::DragFloat("Gravity",   &chain.gravityPower,
                                     0.05f, 0.0f, 50.0f, "%.2f m/s2");
                    widgets::DragVec3("Gravity Dir", chain.gravityDirection, 0.01f, -1.0f, 1.0f);
                    property::DragFloat("Collision Radius", &chain.radius,
                                     0.001f, 0.0f, 1.0f, "%.3f m");
                    property::DragFloat("Limit Angle", &chain.limitAngle,
                                     1.0f, 0.0f, 180.0f, "%.1f deg");
                    if (property::DragFloat("Leaf Tail Length", &chain.leafTailLength,
                                         0.001f, 0.001f, 1.0f, "%.3f m")) {
                        chain.nodes.clear();
                    }

                    ImGui::TextDisabled(LOCT("Simulated Bones: %d"),
                                        static_cast<int>(chain.nodes.size()));

                    if (!chain.enabled) {
                        ImGui::PopStyleVar();
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
                ImGui::Spacing();
            }
            if (removeChain >= 0) {
                spring.chains.erase(spring.chains.begin() + removeChain);
            }
            if (ImGui::Button(LOC("+ Add Chain"), { -1.0f, 0.0f })) {
                spring.chains.push_back(scene::SpringBoneChain{});
            }

            ImGui::SeparatorText(LOC("Colliders"));
            int removeCollider = -1;
            for (int di = 0; di < static_cast<int>(spring.colliders.size()); ++di) {
                auto& collider = spring.colliders[static_cast<size_t>(di)];
                ImGui::PushID(1000 + di);

                char header[64];
                std::snprintf(header, sizeof(header), "##springcol%d", di);
                const float removeW = ImGui::CalcTextSize(LOCT("Remove")).x +
                                      ImGui::GetStyle().FramePadding.x * 2.0f;
                const float checkboxW = ImGui::GetFrameHeight();

                const bool open = ImGui::TreeNodeEx(
                    header, ImGuiTreeNodeFlags_AllowOverlap, LOCT("Collider %d  (%s)"), di,
                    collider.boneName.empty() ? LOCT("root") : collider.boneName.c_str());

                ImGui::SameLine(ImGui::GetContentRegionMax().x - removeW - checkboxW
                                - ImGui::GetStyle().ItemSpacing.x);
                ImGui::Checkbox("##en", &collider.enabled);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button,        EditorTheme::Color(ThemeColor::Danger));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Color(ThemeColor::Danger));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,  EditorTheme::Color(ThemeColor::AccentActive));
                if (ImGui::SmallButton(LOC("Remove"))) {
                    removeCollider = di;
                }
                ImGui::PopStyleColor(3);

                if (open) {
                    char boneName[128];
                    std::snprintf(boneName, sizeof(boneName), "%s", collider.boneName.c_str());
                    if (property::InputText("Bone", boneName, sizeof(boneName))) {
                        collider.boneName = boneName;
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip(LOCT("Empty uses the owner Transform as the reference"));
                    }

                    const char* shapeNames[] = { "Sphere", "Capsule" };
                    int shape = static_cast<int>(collider.shape);
                    if (property::Combo("Shape", &shape, shapeNames, 2)) {
                        collider.shape = static_cast<scene::SpringBoneColliderShape>(shape);
                    }

                    widgets::DragVec3("Offset", collider.offset, 0.005f, -10.0f, 10.0f);
                    if (collider.shape == scene::SpringBoneColliderShape::Capsule)
                        widgets::DragVec3("Tail Offset", collider.tailOffset,
                                          0.005f, -10.0f, 10.0f);
                    property::DragFloat("Radius", &collider.radius, 0.005f, 0.001f, 5.0f, "%.3f m");
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (removeCollider >= 0) {
                spring.colliders.erase(spring.colliders.begin() + removeCollider);
            }
            if (ImGui::Button(LOC("+ Add Collider"), { -1.0f, 0.0f })) {
                spring.colliders.push_back(scene::SpringBoneCollider{});
            }

            ImGui::SeparatorText(LOC("Runtime Diagnostics"));
            ImGui::Text(LOCT("Updates: %llu"),
                        static_cast<unsigned long long>(spring.runtimeUpdateCount));
            ImGui::Text(LOCT("Simulated Bones: %d"), spring.runtimeSimulatedBoneCount);
            ImGui::Text(LOCT("Active Colliders: %d"), spring.runtimeActiveColliderCount);
        });
}

} // namespace

void DrawAnimationInspectors(scene::GameObject* go, EditorContext& ctx, std::any& m_componentClipboard, const std::type_info*& m_componentClipboardType)
{
    // Unity の Animator コンポーネントと同じ密度に揃える。ステート/遷移/パラメーターの編集は
    // Animation Graph に一本化し、Inspector には Controller 参照と再生設定だけを置く。
    // Controller 未設定はサポート対象外の過渡状態として扱い、割り当てを促す。
    DrawComponentSection<scene::AnimatorComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Animator",
        [go](scene::AnimatorComponent& anim, EditorContext& ctx) {
            if (property::AssetPathField("Controller", anim.controllerPath,
                                        ".animcontroller", ctx.projectRoot)) {
                anim.loadedControllerPath.clear();
                if (ctx.markSceneDirty) {
                    ctx.markSceneDirty();
                }
            }

            const bool hasController = !anim.controllerPath.empty();
            if (!hasController) {
                widgets::NoteText(LOCT("Animator Controller is not set."), { 0.9f, 0.55f, 0.2f, 1.0f });
                ImGui::BeginDisabled(IsPlayInspector(ctx));
                if (ImGui::Button(LOC("Create Controller From Current"), ImVec2(-1.0f, 0.0f))) {
                    // 保存先の決定とファイルの書き込みは Operator が行う。Inspector は書き込まない。
                    OpArgs createArgs;
                    createArgs.Set("node", go->instanceId);
                    RunOperator(ctx, "animator.controller.create", createArgs);
                }
                ImGui::EndDisabled();
                return;
            }

            if (ImGui::Button(LOC("Open Animation Graph"), ImVec2(-1.0f, 0.0f))) {
                // selectedAssetPath 任せにしないのは、ここでの選択は GameObject であって
                // .animcontroller ではないため。開くべき Controller はこの Animator が指す
                // ものなので、パスを明示して渡す。
                if (ctx.openAnimationGraph) {
                    ctx.openAnimationGraph(anim.controllerPath);
                }
                ctx.requests.Post(request::OpenAnimationGraph{});
            }

            property::DragFloat("Speed", &anim.speed, 0.01f, -10.0f, 10.0f);
            property::Checkbox("Playing", &anim.playing);
            property::Checkbox("External Pose", &anim.externalPose);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    LOCT("A setup where a Script writes the bone locals every frame.\n"
                         "Even on frames with no clip, it does not return to the bind pose\n"
                         "but rebuilds the skinning palette from the current bones.\n"
                         "For motion that clips cannot express (e.g. a torso whose shape changes along a path)."));
            }
            DrawRootMotionSettings(anim);
            DrawBoneBakeControls(anim);

            if (!anim.currentStateName.empty()) {
                ImGui::SeparatorText(LOC("Runtime"));
                ImGui::Text(LOCT("Current: %s"), anim.currentStateName.c_str());
                ImGui::ProgressBar(anim.GetNormalizedTime(), { -1.0f, 0.0f });
                if (!anim.blendToState.empty()) {
                    ImGui::TextDisabled(
                        LOCT("-> %s  (blend: %.0f%%)"),
                        anim.blendToState.c_str(), anim.blendWeight * 100.0f);
                }
            }

            DrawAnimatorLayers(anim, ctx);
        });

    // Bone は FBX インポートで自動付与される内部コンポーネント。編集は想定しないが、
    // ボーン名とインデックスの対応をシーン上で確認できないとリターゲットや
    // IK 設定のデバッグが Hierarchy 頼みになるため、read-only で表示する。
    DrawComponentSection<scene::BoneComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "Bone",
        [](scene::BoneComponent& bone, EditorContext&) {
            ImGui::BeginDisabled();
            ImGui::Text(LOCT("Bone Name: %s"), bone.boneName.c_str());
            ImGui::Text(LOCT("Node Index: %d   Bone Index: %d"), bone.nodeIndex, bone.boneIndex);
            ImGui::Text(LOCT("Generated: %s"), bone.generated ? LOCT("Yes") : LOCT("No"));
            ImGui::EndDisabled();
        });

    DrawComponentSection<scene::IKSolverComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "IK Solver",
        [go](scene::IKSolverComponent& ik, EditorContext& ctx) {

            // Hip Height Correction の設定欄
            // IK Chains
            int removeIdx = -1;

            for (int ci = 0; ci < static_cast<int>(ik.chains.size()); ++ci) {
                auto& chain = ik.chains[static_cast<size_t>(ci)];
                ImGui::PushID(ci);

                // ヘッダー行: [▶] [✓] Chain 0  (TipBone)           [Remove]。Unity の Constraint
                // コンポーネントと同様に enabled を折りたたみ矢印の横に置き、開かずに ON/OFF できる。
                const char* solverNames[] = {
                    "Two Bone", "Foot Place", "Aim At", "FABRIK", "Hand Place",
                    "Full Body Biped"
                };
                const int solverIndex = static_cast<int>(chain.type);
                const char* tipLabel = solverIndex >= 0 && solverIndex < 6
                    ? solverNames[solverIndex] : "Unknown";
                char header[64];
                std::snprintf(header, sizeof(header), "##chain%d", ci);

                const float removeW   = ImGui::CalcTextSize(LOCT("Remove")).x + ImGui::GetStyle().FramePadding.x * 2.0f;
                const float checkboxW = ImGui::GetFrameHeight();

                bool open = ImGui::TreeNodeEx(header,
                    ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap,
                    LOCT("Chain %d  (%s)"), ci, tipLabel);

                ImGui::SameLine(ImGui::GetContentRegionMax().x - removeW - checkboxW
                                - ImGui::GetStyle().ItemSpacing.x);
                ImGui::Checkbox("##en", &chain.enabled);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", LOCT("Enable / Disable this chain"));
                }
                ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button,        EditorTheme::Color(ThemeColor::Danger));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Color(ThemeColor::Danger));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,  EditorTheme::Color(ThemeColor::AccentActive));
                if (ImGui::SmallButton(LOC("Remove"))) {
                    removeIdx = ci;
                }
                ImGui::PopStyleColor(3);

                if (open) {
                    // 無効チェーンは薄く表示
                    if (!chain.enabled) {
                        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
                    }

                    int type = static_cast<int>(chain.type);
                    if (property::Combo("Solver Type", &type, solverNames, 6)) {
                        chain.type = static_cast<scene::IKSolverType>(type);
                        chain.lookAtHasState = false;
                        if (chain.type == scene::IKSolverType::FootPlace) {
                            chain.order = 0;
                        }
                        if (chain.type == scene::IKSolverType::TwoBone) {
                            chain.order = 10;
                        }
                        if (chain.type == scene::IKSolverType::FABRIK) {
                            chain.order = 10;
                        }
                        if (chain.type == scene::IKSolverType::AimAt) {
                            chain.order = 20;
                        }
                        if (chain.type == scene::IKSolverType::HandPlace) {
                            chain.order = 30;
                        }
                        if (chain.type == scene::IKSolverType::FullBodyBiped) {
                            chain.order = -100;
                        }
                        if ((chain.type == scene::IKSolverType::TwoBone ||
                             chain.type == scene::IKSolverType::HandPlace) &&
                            chain.boneNames.size() != 3) {
                            chain.boneNames.resize(3);
                        }
                        if (chain.type == scene::IKSolverType::AimAt && chain.boneNames.size() != 1) {
                            chain.boneNames.resize(1);
                        }
                    }
                    property::DragInt("Order", &chain.order, 1.0f);
                    property::DragFloat("Weight", &chain.weight, 0.01f, 0.0f, 1.0f, "%.2f");

                    if (chain.type == scene::IKSolverType::FullBodyBiped) {
                        ImGui::SeparatorText(LOC("Full Body Biped"));
                        property::DragInt("Iterations", &chain.fullBodyIterations,
                                       1.0f, 1, 16);
                        property::DragFloat("Max Joint Correction",
                                         &chain.fullBodyMaxRotationDegrees,
                                         1.0f, 1.0f, 180.0f, "%.1f deg");
                        property::DragFloat("Tolerance", &chain.fullBodyTolerance,
                                         0.0005f, 0.0001f, 0.1f, "%.4f m");
                        widgets::NoteText(LOCT("Runs FootPlace -> FABRIK -> AimAt -> HandPlace repeatedly."));
                        ImGui::Text(LOCT("Iterations Used: %d"), ik.runtimeFullBodyIterations);
                        ImGui::Text(LOCT("Effector Error: %.4f m"), ik.runtimeFullBodyError);
                        ImGui::Text(LOCT("Converged: %s"),
                                    ik.runtimeFullBodyConverged ? LOCT("yes") : LOCT("no"));
                    }

                    if (ci == 0) {
                        ImGui::SeparatorText(LOC("Runtime Diagnostics"));
                        ImGui::Text(LOCT("Updates: %llu"),
                                    static_cast<unsigned long long>(ik.runtimeUpdateCount));
                        ImGui::Text(LOCT("Animator IK Weight: %.3f"), ik.runtimeAnimatorWeight);
                        ImGui::Text(LOCT("Solved Chains: %d / %d"),
                                    ik.runtimeSolvedChainCount,
                                    static_cast<int>(ik.chains.size()));
                        ImGui::Text(LOCT("Grounded L/R: %s / %s"),
                                    ik.runtimeLeftFootGrounded ? LOCT("yes") : LOCT("no"),
                                    ik.runtimeRightFootGrounded ? LOCT("yes") : LOCT("no"));
                        ImGui::Text(LOCT("Hip Offset: %.4f"), ik.runtimeHipOffset);
                        ImGui::Text(LOCT("Skinning Upload: %s"),
                                    ik.runtimeSkinningUploaded ? LOCT("yes") : LOCT("no"));
                    }

                    // Bones
                    // 接続先を GUID の参照として設定する。EntityID と GUID の写しも同時に更新される。
                    const auto connect = [&](bool pole, scene::EntityID target) {
                        if (!ctx.activeScene) {
                            return;
                        }
                        (void)(pole ? scene::SetIKPoleReference(*ctx.activeScene, chain, target)
                                    : scene::SetIKTargetReference(*ctx.activeScene, chain, target));
                    };

                    if (chain.type == scene::IKSolverType::TwoBone ||
                        chain.type == scene::IKSolverType::HandPlace) {
                        if (chain.boneNames.size() != 3) {
                            chain.boneNames.resize(3);
                        }
                        ImGui::SeparatorText(LOC("Bones"));
                        widgets::NoteText(LOCT("Drag from Hierarchy or type name"));
                        {
                        char buf[256];
                        std::snprintf(buf, sizeof(buf), "%s", chain.boneNames[0].c_str());
                        if (property::InputText("Root", buf, sizeof(buf))) {
                            chain.boneNames[0] = buf;
                        }
                        if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                            chain.boneNames[0] = dropped->name;
                        }

                        std::snprintf(buf, sizeof(buf), "%s", chain.boneNames[1].c_str());
                        if (property::InputText("Mid",  buf, sizeof(buf))) {
                            chain.boneNames[1] = buf;
                        }
                        if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                            chain.boneNames[1] = dropped->name;
                        }

                        std::snprintf(buf, sizeof(buf), "%s", chain.boneNames[2].c_str());
                        if (property::InputText("Tip",  buf, sizeof(buf))) {
                            chain.boneNames[2] = buf;
                        }
                        if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                            chain.boneNames[2] = dropped->name;
                        }
                    }

                    // Targets
                    // 接続先は GUID の参照が正本 (リネーム後も壊れない)。名前は SDK がチェーンを識別するラベルで、
                    // 接続先の解決には使わない。Resolve は «名前が一致するオブジェクト» へ接続し直し、
                    // 階層からのドロップは落としたオブジェクトへ接続する。
                    // 解決状態は色付きドットで即座に確認できる。
                    ImGui::SeparatorText(LOC("Targets"));
                    {
                        char buf[256];
                        const float resolveW = ImGui::CalcTextSize(LOCT("Resolve")).x
                                             + ImGui::GetStyle().FramePadding.x * 2.0f;
                        const float dotW     = ImGui::GetFrameHeight();

                        auto DrawObjectField = [&](const char* label,
                                                   const char* idStr,
                                                   std::string& name,
                                                   bool pole)
                        {
                            const bool resolved = (pole ? chain.poleEntity : chain.targetEntity).IsValid();
                            // 解決状態ドット (緑=OK / 赤=未解決)
                            const ImVec4 dotColor = resolved
                                ? ImVec4(0.2f, 0.8f, 0.2f, 1.0f)
                                : ImVec4(0.8f, 0.2f, 0.2f, 1.0f);
                            ImGui::TextColored(dotColor, resolved ? "●" : "○");
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip(resolved ? LOCT("Resolved") : LOCT("Not resolved — click Resolve"));
                            }
                            ImGui::SameLine();
                            ImGui::SetNextItemWidth(
                                ImGui::GetContentRegionAvail().x - resolveW
                                - ImGui::GetStyle().ItemSpacing.x);
                            std::snprintf(buf, sizeof(buf), "%s", name.c_str());
                            if (ImGui::InputText(idStr, buf, sizeof(buf))) {
                                name = buf;
                            }
                            if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                                name = dropped->name;
                                connect(pole, dropped->GetID());
                            }
                            ImGui::SameLine();
                            if (ImGui::SmallButton(label)) {
                                if (ctx.activeScene) {
                                    auto* found = ctx.activeScene->Find(name);
                                    connect(pole, found ? found->GetID() : scene::EntityID::INVALID);
                                }
                            }
                        };

                        DrawObjectField("Resolve##t", "##tgt",  chain.targetName, false);
                        ImGui::SameLine();
                        ImGui::TextUnformatted(LOCT("Target"));

                        // Auto Pole: ON のとき Pole フィールドを非活性化し、IKSystem が自動計算する。
                        property::Checkbox("Auto Pole##ap", &chain.autoPole);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip(
                                "%s", LOCT("Automatically compute pole direction from owner rotation or FK bend angle.\n"
                                "No Pole GameObject needed. Pole field is ignored when enabled."));
                        if (chain.autoPole) {
                            widgets::DragVec3("Auto Pole Local Dir",
                                              chain.autoPoleLocalDirection,
                                              0.01f,
                                              -1.0f,
                                              1.0f);
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip(
                                    "%s", LOCT("Owner-local knee direction. Zero uses FK bend direction.\n"
                                    "Example: Player with 180 yaw offset can use +Z or -Z depending on rig forward."));
                        }
                        if (chain.autoPole) {
                            ImGui::BeginDisabled();
                        }
                        DrawObjectField("Resolve##p", "##pole", chain.poleName,   true);
                        ImGui::SameLine();
                        ImGui::TextUnformatted(LOCT("Pole"));
                        if (chain.autoPole) {
                            ImGui::EndDisabled();
                        }
                    }

                    // Settings
                        ImGui::SeparatorText(LOC("Settings"));
                        property::DragFloat("Max Extension", &chain.maxExtension,
                                         0.005f, 0.5f, 1.0f, "%.3f");
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("%s", LOCT("Limits how far the chain can stretch (ratio of total bone length)"));
                        }
                        property::DragFloat("Softness", &chain.softness,
                                         0.005f, 0.0f, 0.5f, "%.3f");
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("%s", LOCT("Exponential ease-out before max extension (0 = off)"));
                        }
                        ImGui::DragFloatRange2(LOC("Bend Angle"), &chain.minBendAngleDegrees,
                                               &chain.maxBendAngleDegrees,
                                               1.0f, 0.0f, 179.0f,
                                               LOCT("Min %.1f deg"), LOCT("Max %.1f deg"));
                        widgets::DragVec3("Target Offset", chain.targetOffset, 0.001f, 0.0f, 0.0f);
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("%s", LOCT("World-space offset added to the target position"));
                        }
                        if (chain.type == scene::IKSolverType::HandPlace) {
                            ImGui::SeparatorText(LOC("Hand Placement"));
                            widgets::DragQuatEuler3(
                                "Rotation Offset", chain.handRotationOffset, 0.5f);
                            property::DragFloat("Rotation Weight", &chain.handRotationWeight,
                                             0.01f, 0.0f, 1.0f, "%.2f");
                        }
                    }

                    if (chain.type == scene::IKSolverType::AimAt ||
                        chain.type == scene::IKSolverType::FABRIK) {
                        auto DrawTargetField = [&]() {
                            char targetName[256];
                            std::snprintf(targetName, sizeof(targetName), "%s", chain.targetName.c_str());
                            if (property::InputText("Target", targetName, sizeof(targetName))) {
                                chain.targetName = targetName;
                            }
                            if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                                chain.targetName = dropped->name;
                                connect(false, dropped->GetID());
                            }
                            ImGui::SameLine();
                            if (ImGui::SmallButton(LOC("Resolve##solverTarget")) && ctx.activeScene) {
                                const scene::GameObject* found = ctx.activeScene->Find(chain.targetName);
                                connect(false, found ? found->GetID() : scene::EntityID::INVALID);
                                if (found) {
                                    chain.targetName = found->name;
                                }
                            }
                        };

                        ImGui::SeparatorText(
                            chain.type == scene::IKSolverType::AimAt ? "Aim At" : "FABRIK");
                        if (chain.type == scene::IKSolverType::AimAt) {
                            if (chain.boneNames.size() != 1) {
                                chain.boneNames.resize(1);
                            }
                            char boneName[256];
                            std::snprintf(boneName, sizeof(boneName), "%s", chain.boneNames[0].c_str());
                            if (property::InputText("Bone", boneName, sizeof(boneName))) {
                                chain.boneNames[0] = boneName;
                            }
                            if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                                chain.boneNames[0] = dropped->name;
                            }
                        } else {
                            int removeBone = -1;
                            for (int boneIndex = 0;
                                 boneIndex < static_cast<int>(chain.boneNames.size());
                                 ++boneIndex) {
                                ImGui::PushID(boneIndex);
                                char boneName[256];
                                std::snprintf(boneName, sizeof(boneName), "%s",
                                              chain.boneNames[static_cast<size_t>(boneIndex)].c_str());
                                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 28.0f);
                                if (ImGui::InputText("##spineBone", boneName, sizeof(boneName))) {
                                    chain.boneNames[static_cast<size_t>(boneIndex)] = boneName;
                                }
                                if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                                    chain.boneNames[static_cast<size_t>(boneIndex)] = dropped->name;
                                }
                                ImGui::SameLine();
                                if (ImGui::SmallButton("x")) {
                                    removeBone = boneIndex;
                                }
                                ImGui::PopID();
                            }
                            if (removeBone >= 0) {
                                chain.boneNames.erase(chain.boneNames.begin() + removeBone);
                            }
                            if (ImGui::Button(LOC("+ Spine Bone"), { -1.0f, 0.0f })) {
                                chain.boneNames.emplace_back();
                            }
                        }

                        DrawTargetField();
                        widgets::DragVec3("Target Offset", chain.targetOffset, 0.001f, 0.0f, 0.0f);
                        if (chain.type == scene::IKSolverType::FABRIK) {
                            ImGui::SeparatorText(LOC("Auto Slope Weight"));
                            property::Checkbox("Auto Slope Weight", &chain.spineAutoWeight);
                            if (chain.spineAutoWeight) {
                                property::DragFloat("Flat Weight", &chain.spineFlatWeight,
                                                 0.005f, 0.0f, 1.0f, "%.3f");
                                property::DragFloat("Slope Ramp (m)", &chain.spineSlopeRampMeters,
                                                 0.005f, 0.001f, 1.0f, "%.3f m");
                                ImGui::TextDisabled(LOCT("Flat %.3f -> Slope %.3f at %.3f m"),
                                    chain.spineFlatWeight, chain.weight,
                                    chain.spineSlopeRampMeters);
                            }
                        }
                        if (chain.type == scene::IKSolverType::AimAt) {
                            widgets::DragVec3("Look Axis", chain.lookAtAxis, 0.01f, -1.0f, 1.0f);
                            widgets::DragVec3("Up Axis", chain.lookAtUpAxis, 0.01f, -1.0f, 1.0f);
                            property::DragFloat("Clamp Angle", &chain.lookAtClampAngle,
                                             1.0f, 0.0f, 180.0f, "%.1f deg");
                            property::DragFloat("Response Speed", &chain.lookAtSpeed,
                                             0.1f, 0.0f, 100.0f, "%.1f");
                        }
                    }

                    if (chain.type == scene::IKSolverType::FootPlace) {
                        ImGui::SeparatorText(LOC("Foot Placement"));
                        property::Checkbox("Use Animator IK Weight", &chain.useAnimatorIKWeight);
                        property::Checkbox("Use Ragdoll Foot Shape", &chain.useRagdollFootShape);
                        ImGui::Text(LOCT("Physics foot shape: %s"), chain.runtimePhysicsFootShape ? LOCT("active") : LOCT("manual offset"));
                        property::DragFloat("Ray Up Ratio", &chain.rayUpRatio, 0.01f, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Ray Down Ratio", &chain.rayDownRatio, 0.01f, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Surface Offset", &chain.footSurfaceOffset, 0.001f, 0.0f, 0.5f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Dead Zone", &chain.correctionDeadZone, 0.001f, 0.0f, 0.25f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Max Correction", &chain.maxCorrection, 0.001f, 0.0f, 1.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Plant Distance", &chain.footPlantDistance,
                                         0.001f, 0.0f, 1.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Smooth Time", &chain.smoothTime, 0.005f, 0.0f, 1.0f, "%.3f s", ImGuiSliderFlags_AlwaysClamp);
                        widgets::TextWrapped("%s", LOCT("Surface Offset is manual ankle height; Ragdoll Foot Shape uses the physical sole instead."));
                        widgets::TextWrapped("%s", LOCT("Keep Bend Reserve at zero to preserve the animation's knee bend."));
                        property::Checkbox("Adjust Hip", &chain.adjustHip);
                        if (chain.adjustHip) {
                            if (ImGui::Button(LOC("Animation Priority"))) {
                                chain.hipWeight = 0.5f;
                                chain.maxHipLowering = 0.05f;
                                chain.maxHipRaising = 0.0f;
                                chain.hipBendReserve = 0.0f;
                            }
                            property::SliderFloat("Hip Weight", &chain.hipWeight, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                            property::DragFloat("Max Hip Lowering", &chain.maxHipLowering, 0.001f, 0.0f, 1.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                            property::DragFloat("Max Hip Raising", &chain.maxHipRaising, 0.001f, 0.0f, 1.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                            property::DragFloat("Bend Reserve", &chain.hipBendReserve, 0.001f, 0.0f, 0.25f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                            char hipName[128];
                            std::snprintf(hipName, sizeof(hipName), "%s", chain.hipBoneName.c_str());
                            if (property::InputText("Hip Bone", hipName, sizeof(hipName))) {
                                chain.hipBoneName = hipName;
                            }
                        }
                        widgets::DragVec3("Foot Normal Axis", chain.footNormalAxis, 0.01f, -1.0f, 1.0f);
                        ImGui::Text(LOCT("Foot correction L/R: %.3f / %.3f m"), chain.smoothedLeft, chain.smoothedRight);
                        ImGui::Text(LOCT("Hip target / applied: %.3f / %.3f m%s"),
                            chain.runtimeHipTarget, chain.runtimeAppliedHip, chain.runtimeHipLimited ? LOCT(" (limited)") : "");
                        ImGui::Text(LOCT("Grounded L/R: %s / %s"),
                            chain.runtimeLeftGrounded ? LOCT("yes") : LOCT("no"), chain.runtimeRightGrounded ? LOCT("yes") : LOCT("no"));
                    }

                    // Ground Snap
                    if (!chain.enabled) {
                        ImGui::PopStyleVar();
                    }

                    ImGui::TreePop();
                }

                ImGui::PopID();
                ImGui::Spacing();
            }

            // チェーン削除
            if (removeIdx >= 0) {
                ik.chains.erase(ik.chains.begin() + removeIdx);
            }

            // チェーン追加
            if (ImGui::Button(LOC("+ Add Chain"), { -1.0f, 0.0f })) {
                scene::IKChain chain;
                chain.enabled = true;
                ik.chains.push_back(std::move(chain));
            }
        });

    DrawSpringBoneInspector(go, ctx, m_componentClipboard, m_componentClipboardType);
}


} // namespace fbzz::editor
