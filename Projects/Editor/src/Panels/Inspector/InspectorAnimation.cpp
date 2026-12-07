/// @file    InspectorAnimation.cpp
/// @brief   Animation / IK 系 Component の Inspector 描画。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Animation/BoneComponent.hpp>
#include <Engine/Scene/Components/Animation/IKSolverComponent.hpp>
#include <Engine/Scene/Components/Animation/SpringBoneComponent.hpp>
#include "InspectorCommon.hpp"
#include "InspectorBoneBake.hpp"
#include <Editor/UI/Appearance/EditorTheme.hpp>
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
    if (!ctx.animationControllerEditor ||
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
    if (ctx.animationGraphSelection.layerName == oldName) {
        ctx.animationGraphSelection.layerName = newName;
    }
}

template<typename Enum, size_t N>
void DrawRootMotionEnum(const char* label, Enum& value, const char* const (&labels)[N])
{
    int selected = static_cast<int>(value);
    if (ImGui::Combo(label, &selected, labels, static_cast<int>(N))) {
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

    if (!ImGui::CollapsingHeader("Root Motion")) {
        return;
    }
    ImGui::PushID("RootMotion");

    static const char* kModeNames[] = {
        "None (抽出しない)",
        "Apply To Transform (エンジンが動かす)",
        "Extract Only (Script が動かす)",
        "Apply To RigidBody (速度として渡す)",
    };
    DrawRootMotionEnum("Mode", anim.rootMotion.mode, kModeNames);

    switch (anim.rootMotion.mode) {
    case RootMotionMode::ExtractOnly:
        ImGui::TextDisabled("Script::OnAnimatorMove() で移動量を受け取って適用します。");
        break;
    case RootMotionMode::ApplyToRigidBody:
        ImGui::TextDisabled("水平成分を RigidBody 速度へ渡します。落下と衝突は物理側が解きます。");
        break;
    case RootMotionMode::ApplyToTransform:
        ImGui::TextDisabled("Transform を直接動かします。コライダはテレポート扱いになります。");
        break;
    default:
        break;
    }

    if (anim.rootMotion.mode == RootMotionMode::None) {
        static const char* kPoseNames[] = {
            "Strip (その場再生)",
            "Keep (クリップのまま前進)",
        };
        DrawRootMotionEnum("Pose", anim.rootMotion.poseMode, kPoseNames);
    }

    static const char* kSourceNames[] = {
        "Clip Defined (.anim の指定)",
        "Auto Detect (候補名から推定)",
        "Node Name (名前で指定)",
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
        ImGui::TextDisabled("例: mixamorig:Hips / Armature|Root");
    }

    char targetPath[128] = {};
    std::snprintf(targetPath, sizeof(targetPath), "%s",
                  anim.rootMotion.targetPath.c_str());
    if (property::InputText("Target", targetPath, sizeof(targetPath))) {
        anim.rootMotion.targetPath = targetPath;
    }
    ImGui::TextDisabled("空 = この GameObject。\"..\" で親 (RigidBody が親にある構成)。");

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
        ImGui::SeparatorText("Runtime");
        const auto& delta = anim.rootMotionDeltaPosition;
        const auto& velocity = anim.rootMotionWorldVelocity;
        ImGui::Text("Delta  %.4f, %.4f, %.4f", delta.x, delta.y, delta.z);
        ImGui::Text("Speed  %.3f m/s (world %.3f, %.3f, %.3f)",
                    velocity.Length(), velocity.x, velocity.y, velocity.z);
        ImGui::TextDisabled(anim.rootMotionAppliedByEngine
                                ? "エンジンが適用済み"
                                : "エンジンは適用していない (Script 側の責任)");
    }

    ImGui::PopID();
}

/// @name Animator Layers
/// @note 上半身だけ / 下半身だけの制御はレイヤーが入口だが、従来 Inspector にはレイヤーを作る導線が
/// @note 無く、ランタイムが対応していても使えなかった。「レイヤーを足す → .mask を割り当てる →
/// @note 加算にするか決める」までをここで完結させる。
void DrawAnimatorLayers(scene::AnimatorComponent& anim, EditorContext& ctx)
{
    ImGui::SeparatorText("Layers");
    ImGui::TextDisabled(
        "Base Layer が全身のポーズを作り、各レイヤーが Mask のボーンだけを上書き / 加算します。");

    const auto markDirty = [&ctx]() { if (ctx.markSceneDirty) ctx.markSceneDirty(); };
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
            "Base Layer から外したボーンはバインドポーズで固定され、\n"
            "上のレイヤーだけが動かす形になります。空なら全身に効きます。");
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
            ImGui::SetTooltip("このレイヤーを評価するか");
        }
        ImGui::SameLine();

        const bool open = ImGui::TreeNodeEx(header, ImGuiTreeNodeFlags_DefaultOpen);
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 60.0f);
        if (ImGui::SmallButton("Remove")) {
            removeIndex = i;
        }

        if (open) {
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
                    "Override: Base のポーズを置き換える (上半身の構えなど)\n"
                    "Additive: Base のポーズに差分を足す (呼吸・反動など)");
            }

            // Mask
            if (property::AssetPathField("Mask", layer.mask.path, ".mask", ctx.projectRoot)) {
                // 次フレームの AnimatorSystem に読み直させる。
                layer.mask.Invalidate();
                markLayerDirty();
            }
            if (layer.mask.path.empty()) {
                ImGui::TextDisabled("  Mask 未設定 = 全身に効きます");
            }

            // Additive Reference
            if (layer.mode == scene::AnimationLayerMode::Additive) {
                ImGui::SeparatorText("Additive Reference Pose");
                ImGui::TextDisabled("空なら加算クリップ自身の先頭フレームを基準にします。");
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

            // State Machine
            ImGui::SeparatorText("State Machine");
            if (layer.states.empty()) {
                ImGui::TextDisabled("  ステート未設定");
            } else {
                ImGui::Text("States: %d   Default: %s",
                            static_cast<int>(layer.states.size()),
                            layer.defaultStateName.empty() ? "(first)"
                                                           : layer.defaultStateName.c_str());
                if (!layer.runtime.currentStateName.empty()) {
                    ImGui::TextDisabled("  Current: %s",
                                        layer.runtime.currentStateName.c_str());
                }
            }

            // Slot (ランタイム表示のみ)
            if (layer.slot.active) {
                ImGui::SeparatorText("Slot");
                ImGui::Text("%s", layer.slot.clipName.empty()
                            ? layer.slot.sourcePath.c_str() : layer.slot.clipName.c_str());
                ImGui::ProgressBar(layer.slot.weight, { -1.0f, 0.0f },
                                   layer.slot.stopping ? "fading out" : "blending in");
                if (ImGui::SmallButton("Stop Slot")) {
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
            ctx.animationGraphSelection.Clear();
        }
        ctx.requests.Post(request::AnimationGraphLayerRemoved{ removedName });
        markLayerDirty();
    }

    if (ImGui::Button("Add Layer", ImVec2(-1.0f, 0.0f))) {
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
                ImGui::SetTooltip("この距離を超えて 1 フレームで移動したら慣性を捨てる");
            }

            ImGui::SeparatorText("Chains");
            int removeChain = -1;
            for (int ci = 0; ci < static_cast<int>(spring.chains.size()); ++ci) {
                auto& chain = spring.chains[static_cast<size_t>(ci)];
                ImGui::PushID(ci);

                char header[64];
                std::snprintf(header, sizeof(header), "##springchain%d", ci);
                const float removeW = ImGui::CalcTextSize("Remove").x +
                                      ImGui::GetStyle().FramePadding.x * 2.0f;
                const float checkboxW = ImGui::GetFrameHeight();

                const bool open = ImGui::TreeNodeEx(
                    header, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap,
                    "Chain %d  (%s)", ci,
                    chain.rootBoneName.empty() ? "no root" : chain.rootBoneName.c_str());

                ImGui::SameLine(ImGui::GetContentRegionMax().x - removeW - checkboxW
                                - ImGui::GetStyle().ItemSpacing.x);
                ImGui::Checkbox("##en", &chain.enabled);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button,        EditorTheme::Color(ThemeColor::Danger));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Color(ThemeColor::Danger));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,  EditorTheme::Color(ThemeColor::AccentActive));
                if (ImGui::SmallButton("Remove")) {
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
                        ImGui::SetTooltip("0 = 葉まで揺らす");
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

                    ImGui::TextDisabled("Simulated Bones: %d",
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
            if (ImGui::Button("+ Add Chain", { -1.0f, 0.0f })) {
                spring.chains.push_back(scene::SpringBoneChain{});
            }

            ImGui::SeparatorText("Colliders");
            int removeCollider = -1;
            for (int di = 0; di < static_cast<int>(spring.colliders.size()); ++di) {
                auto& collider = spring.colliders[static_cast<size_t>(di)];
                ImGui::PushID(1000 + di);

                char header[64];
                std::snprintf(header, sizeof(header), "##springcol%d", di);
                const float removeW = ImGui::CalcTextSize("Remove").x +
                                      ImGui::GetStyle().FramePadding.x * 2.0f;
                const float checkboxW = ImGui::GetFrameHeight();

                const bool open = ImGui::TreeNodeEx(
                    header, ImGuiTreeNodeFlags_AllowOverlap, "Collider %d  (%s)", di,
                    collider.boneName.empty() ? "root" : collider.boneName.c_str());

                ImGui::SameLine(ImGui::GetContentRegionMax().x - removeW - checkboxW
                                - ImGui::GetStyle().ItemSpacing.x);
                ImGui::Checkbox("##en", &collider.enabled);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button,        EditorTheme::Color(ThemeColor::Danger));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Color(ThemeColor::Danger));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,  EditorTheme::Color(ThemeColor::AccentActive));
                if (ImGui::SmallButton("Remove")) {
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
                        ImGui::SetTooltip("空欄でオーナー Transform 基準");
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
            if (ImGui::Button("+ Add Collider", { -1.0f, 0.0f })) {
                spring.colliders.push_back(scene::SpringBoneCollider{});
            }

            ImGui::SeparatorText("Runtime Diagnostics");
            ImGui::Text("Updates: %llu",
                        static_cast<unsigned long long>(spring.runtimeUpdateCount));
            ImGui::Text("Simulated Bones: %d", spring.runtimeSimulatedBoneCount);
            ImGui::Text("Active Colliders: %d", spring.runtimeActiveColliderCount);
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
                ImGui::TextColored({ 0.9f, 0.55f, 0.2f, 1.0f },
                                   "Animator Controller が未設定です。");
                if (ImGui::Button("Create Controller From Current", ImVec2(-1.0f, 0.0f))) {
                    const std::string directory = ctx.projectRoot + "/Assets/Animation";
                    util::FileSystem::EnsureDirectory(directory);
                    std::string safeName = go->name.empty() ? "Animator" : go->name;
                    for (char& character : safeName) {
                        const bool valid =
                            std::isalnum(static_cast<unsigned char>(character)) ||
                            character == '_' || character == '-';
                        if (!valid) {
                            character = '_';
                        }
                    }
                    std::string path = directory + "/" + safeName + ".animcontroller";
                    for (int suffix = 1;
                         util::FileSystem::Exists(path) && suffix < 10000;
                         ++suffix) {
                        path = directory + "/" + safeName + " " +
                            std::to_string(suffix) + ".animcontroller";
                    }
                    const auto controller = asset::MakeAnimatorControllerAsset(anim);
                    if (asset::SaveAnimatorControllerAsset(path, controller)) {
                        anim.controllerPath = NormalizeAssetPath(path);
                        anim.loadedControllerPath = anim.controllerPath;
                        SelectAsset(ctx, path);
                        ctx.requests.Post(request::RefreshAssetBrowser{});
                        if (ctx.markSceneDirty) {
                            ctx.markSceneDirty();
                        }
                    }
                }
                return;
            }

            if (ImGui::Button("Open Animation Graph", ImVec2(-1.0f, 0.0f))) {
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
                    "Script が骨のローカルを毎フレーム書く構成。\n"
                    "クリップが無いフレームでもバインドポーズへ戻さず、\n"
                    "今の骨からスキニングパレットを組み直す。\n"
                    "クリップで表せない動き (経路に沿って形が変わる胴など) 用。");
            }
            DrawRootMotionSettings(anim);
            DrawBoneBakeControls(anim);

            if (!anim.currentStateName.empty()) {
                ImGui::SeparatorText("Runtime");
                ImGui::Text("Current: %s", anim.currentStateName.c_str());
                ImGui::ProgressBar(anim.GetNormalizedTime(), { -1.0f, 0.0f });
                if (!anim.blendToState.empty()) {
                    ImGui::TextDisabled(
                        "-> %s  (blend: %.0f%%)",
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
            ImGui::Text("Bone Name: %s", bone.boneName.c_str());
            ImGui::Text("Node Index: %d   Bone Index: %d", bone.nodeIndex, bone.boneIndex);
            ImGui::Text("Generated: %s", bone.generated ? "Yes" : "No");
            ImGui::EndDisabled();
        });

    DrawComponentSection<scene::IKSolverComponent>(go, ctx, m_componentClipboard, m_componentClipboardType, "IK Solver",
        [go](scene::IKSolverComponent& ik, EditorContext& ctx) {

            // Hip Height Correction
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

                const float removeW   = ImGui::CalcTextSize("Remove").x + ImGui::GetStyle().FramePadding.x * 2.0f;
                const float checkboxW = ImGui::GetFrameHeight();

                bool open = ImGui::TreeNodeEx(header,
                    ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap,
                    "Chain %d  (%s)", ci, tipLabel);

                ImGui::SameLine(ImGui::GetContentRegionMax().x - removeW - checkboxW
                                - ImGui::GetStyle().ItemSpacing.x);
                ImGui::Checkbox("##en", &chain.enabled);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Enable / Disable this chain");
                }
                ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button,        EditorTheme::Color(ThemeColor::Danger));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Color(ThemeColor::Danger));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,  EditorTheme::Color(ThemeColor::AccentActive));
                if (ImGui::SmallButton("Remove")) {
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
                        ImGui::SeparatorText("Full Body Biped");
                        property::DragInt("Iterations", &chain.fullBodyIterations,
                                       1.0f, 1, 16);
                        property::DragFloat("Max Joint Correction",
                                         &chain.fullBodyMaxRotationDegrees,
                                         1.0f, 1.0f, 180.0f, "%.1f deg");
                        property::DragFloat("Tolerance", &chain.fullBodyTolerance,
                                         0.0005f, 0.0001f, 0.1f, "%.4f m");
                        ImGui::TextDisabled(
                            "Runs FootPlace -> FABRIK -> AimAt -> HandPlace repeatedly.");
                        ImGui::Text("Iterations Used: %d", ik.runtimeFullBodyIterations);
                        ImGui::Text("Effector Error: %.4f m", ik.runtimeFullBodyError);
                        ImGui::Text("Converged: %s",
                                    ik.runtimeFullBodyConverged ? "yes" : "no");
                    }

                    if (ci == 0) {
                        ImGui::SeparatorText("Runtime Diagnostics");
                        ImGui::Text("Updates: %llu",
                                    static_cast<unsigned long long>(ik.runtimeUpdateCount));
                        ImGui::Text("Animator IK Weight: %.3f", ik.runtimeAnimatorWeight);
                        ImGui::Text("Solved Chains: %d / %d",
                                    ik.runtimeSolvedChainCount,
                                    static_cast<int>(ik.chains.size()));
                        ImGui::Text("Grounded L/R: %s / %s",
                                    ik.runtimeLeftFootGrounded ? "yes" : "no",
                                    ik.runtimeRightFootGrounded ? "yes" : "no");
                        ImGui::Text("Hip Offset: %.4f", ik.runtimeHipOffset);
                        ImGui::Text("Skinning Upload: %s",
                                    ik.runtimeSkinningUploaded ? "yes" : "no");
                    }

                    // Bones
                    if (chain.type == scene::IKSolverType::TwoBone ||
                        chain.type == scene::IKSolverType::HandPlace) {
                        if (chain.boneNames.size() != 3) {
                            chain.boneNames.resize(3);
                        }
                        ImGui::SeparatorText("Bones");
                        ImGui::TextDisabled("Drag from Hierarchy or type name");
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
                    // Target/Pole は名前文字列で保持し、Resolve ボタンで EntityID を解決する。
                    // 解決状態は色付きドットで即座に確認できる。
                    ImGui::SeparatorText("Targets");
                    {
                        char buf[256];
                        const float resolveW = ImGui::CalcTextSize("Resolve").x
                                             + ImGui::GetStyle().FramePadding.x * 2.0f;
                        const float dotW     = ImGui::GetFrameHeight();

                        // guid を追加することでリネーム後も参照が壊れなくなる。手入力時は guid を
                        // クリアして名前フォールバックで解決させ、ドロップ・Resolve 時は
                        // dropped/found の instanceId を記録する。
                        auto DrawObjectField = [&](const char* label,
                                                   const char* idStr,
                                                   std::string& name,
                                                   std::string& guid,
                                                   scene::EntityID& eid)
                        {
                            const bool resolved = eid.IsValid();
                            // 解決状態ドット (緑=OK / 赤=未解決)
                            const ImVec4 dotColor = resolved
                                ? ImVec4(0.2f, 0.8f, 0.2f, 1.0f)
                                : ImVec4(0.8f, 0.2f, 0.2f, 1.0f);
                            ImGui::TextColored(dotColor, resolved ? "●" : "○");
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip(resolved ? "Resolved" : "Not resolved — click Resolve");
                            }
                            ImGui::SameLine();
                            ImGui::SetNextItemWidth(
                                ImGui::GetContentRegionAvail().x - resolveW
                                - ImGui::GetStyle().ItemSpacing.x);
                            std::snprintf(buf, sizeof(buf), "%s", name.c_str());
                            if (ImGui::InputText(idStr, buf, sizeof(buf))) {
                                name = buf;
                                // 手入力時は GUID をクリアして名前で再解決させる
                                guid.clear();
                            }
                            if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                                name = dropped->name;
                                guid = dropped->instanceId;
                                eid  = dropped->GetID();
                            }
                            ImGui::SameLine();
                            if (ImGui::SmallButton(label)) {
                                if (ctx.activeScene) {
                                    auto* found = ctx.activeScene->Find(name);
                                    eid  = found ? found->GetID()    : scene::EntityID::INVALID;
                                    guid = found ? found->instanceId : std::string{};
                                }
                            }
                        };

                        DrawObjectField("Resolve##t", "##tgt",  chain.targetName, chain.targetGuid, chain.targetEntity);
                        ImGui::SameLine();
                        ImGui::TextUnformatted("Target");

                        // Auto Pole: ON のとき Pole フィールドを非活性化し、IKSystem が自動計算する。
                        property::Checkbox("Auto Pole##ap", &chain.autoPole);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip(
                                "Automatically compute pole direction from owner rotation or FK bend angle.\n"
                                "No Pole GameObject needed. Pole field is ignored when enabled.");
                        if (chain.autoPole) {
                            widgets::DragVec3("Auto Pole Local Dir",
                                              chain.autoPoleLocalDirection,
                                              0.01f,
                                              -1.0f,
                                              1.0f);
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip(
                                    "Owner-local knee direction. Zero uses FK bend direction.\n"
                                    "Example: Player with 180 yaw offset can use +Z or -Z depending on rig forward.");
                        }
                        if (chain.autoPole) {
                            ImGui::BeginDisabled();
                        }
                        DrawObjectField("Resolve##p", "##pole", chain.poleName,   chain.poleGuid,   chain.poleEntity);
                        ImGui::SameLine();
                        ImGui::TextUnformatted("Pole");
                        if (chain.autoPole) {
                            ImGui::EndDisabled();
                        }
                    }

                    // Settings
                        ImGui::SeparatorText("Settings");
                        property::DragFloat("Max Extension", &chain.maxExtension,
                                         0.005f, 0.5f, 1.0f, "%.3f");
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Limits how far the chain can stretch (ratio of total bone length)");
                        }
                        property::DragFloat("Softness", &chain.softness,
                                         0.005f, 0.0f, 0.5f, "%.3f");
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("Exponential ease-out before max extension (0 = off)");
                        }
                        ImGui::DragFloatRange2("Bend Angle", &chain.minBendAngleDegrees,
                                               &chain.maxBendAngleDegrees,
                                               1.0f, 0.0f, 179.0f,
                                               "Min %.1f deg", "Max %.1f deg");
                        widgets::DragVec3("Target Offset", chain.targetOffset, 0.001f, 0.0f, 0.0f);
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("World-space offset added to the target position");
                        }
                        if (chain.type == scene::IKSolverType::HandPlace) {
                            ImGui::SeparatorText("Hand Placement");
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
                                chain.targetGuid.clear();
                                chain.targetEntity = scene::EntityID::INVALID;
                            }
                            if (auto* dropped = AcceptHierarchyDrop(ctx.activeScene)) {
                                chain.targetName = dropped->name;
                                chain.targetGuid = dropped->instanceId;
                                chain.targetEntity = dropped->GetID();
                            }
                            ImGui::SameLine();
                            if (ImGui::SmallButton("Resolve##solverTarget") && ctx.activeScene) {
                                scene::GameObject* found = nullptr;
                                if (!chain.targetGuid.empty()) {
                                    found = ctx.activeScene->FindByGuid(chain.targetGuid);
                                }
                                if (!found && !chain.targetName.empty()) {
                                    found = ctx.activeScene->Find(chain.targetName);
                                }
                                chain.targetEntity = found ? found->GetID() : scene::EntityID::INVALID;
                                if (found) {
                                    chain.targetName = found->name;
                                    chain.targetGuid = found->instanceId;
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
                            if (ImGui::Button("+ Spine Bone", { -1.0f, 0.0f })) {
                                chain.boneNames.emplace_back();
                            }
                        }

                        DrawTargetField();
                        widgets::DragVec3("Target Offset", chain.targetOffset, 0.001f, 0.0f, 0.0f);
                        if (chain.type == scene::IKSolverType::FABRIK) {
                            ImGui::SeparatorText("Auto Slope Weight");
                            property::Checkbox("Auto Slope Weight", &chain.spineAutoWeight);
                            if (chain.spineAutoWeight) {
                                property::DragFloat("Flat Weight", &chain.spineFlatWeight,
                                                 0.005f, 0.0f, 1.0f, "%.3f");
                                property::DragFloat("Slope Ramp (m)", &chain.spineSlopeRampMeters,
                                                 0.005f, 0.001f, 1.0f, "%.3f m");
                                ImGui::TextDisabled("Flat %.3f -> Slope %.3f at %.3f m",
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
                        ImGui::SeparatorText("Foot Placement");
                        property::Checkbox("Use Animator IK Weight", &chain.useAnimatorIKWeight);
                        property::Checkbox("Use Ragdoll Foot Shape", &chain.useRagdollFootShape);
                        ImGui::Text("Physics foot shape: %s", chain.runtimePhysicsFootShape ? "active" : "manual offset");
                        property::DragFloat("Ray Up Ratio", &chain.rayUpRatio, 0.01f, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Ray Down Ratio", &chain.rayDownRatio, 0.01f, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Surface Offset", &chain.footSurfaceOffset, 0.001f, 0.0f, 0.5f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Dead Zone", &chain.correctionDeadZone, 0.001f, 0.0f, 0.25f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Max Correction", &chain.maxCorrection, 0.001f, 0.0f, 1.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Plant Distance", &chain.footPlantDistance,
                                         0.001f, 0.0f, 1.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
                        property::DragFloat("Smooth Time", &chain.smoothTime, 0.005f, 0.0f, 1.0f, "%.3f s", ImGuiSliderFlags_AlwaysClamp);
                        ImGui::TextWrapped("Surface Offset is manual ankle height; Ragdoll Foot Shape uses the physical sole instead.");
                        ImGui::TextWrapped("Keep Bend Reserve at zero to preserve the animation's knee bend.");
                        property::Checkbox("Adjust Hip", &chain.adjustHip);
                        if (chain.adjustHip) {
                            if (ImGui::Button("Animation Priority")) {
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
                        ImGui::Text("Foot correction L/R: %.3f / %.3f m", chain.smoothedLeft, chain.smoothedRight);
                        ImGui::Text("Hip target / applied: %.3f / %.3f m%s",
                            chain.runtimeHipTarget, chain.runtimeAppliedHip, chain.runtimeHipLimited ? " (limited)" : "");
                        ImGui::Text("Grounded L/R: %s / %s",
                            chain.runtimeLeftGrounded ? "yes" : "no", chain.runtimeRightGrounded ? "yes" : "no");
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
            if (ImGui::Button("+ Add Chain", { -1.0f, 0.0f })) {
                scene::IKChain chain;
                chain.enabled = true;
                ik.chains.push_back(std::move(chain));
            }
        });

    DrawSpringBoneInspector(go, ctx, m_componentClipboard, m_componentClipboardType);
}


} // namespace fbzz::editor
