/// @file    AssetInspectorState.hpp
/// @brief   アセット Inspector がフレームをまたいで持つ編集中の状態 (ドラフト・Undo 追跡・読み込みキャッシュ)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

#include <Editor/Import/Fbx/FbxImportTool.hpp>
#include <Editor/Panels/Animation/AnimationMaskPreview.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Audio/SynthAsset.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Physics/PhysicsMaterialAsset.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/VFX/Curves/ParticleCurveAsset.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>

#include <imgui.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::editor {

/// @brief .mat Inspector の Undo 追跡。掴んでから離すまでを 1 操作として記録する。
struct MaterialUndoTracker {
    ImGuiID activeId = 0; ///< 操作中のウィジェット ID。
    asset::AssetHandle<asset::MaterialAsset> target; ///< 追跡中のマテリアル。
    asset::MaterialAsset::AuthoringSnapshotPtr expected; ///< 直近に見た公開スナップショット。外部更新の検出に使う。
    asset::MaterialAssetAuthoring before; ///< 操作開始前の内容。
    bool active = false; ///< 操作中か。
    bool changed = false; ///< 操作中に値が変わったか。
};

/// @brief .mask Inspector の Undo 追跡。
struct MaskUndoTracker {
    std::string            path; ///< 追跡中のファイルパス。
    asset::AvatarMaskAsset before; ///< 操作開始前の内容。
    ImGuiID                activeId = 0; ///< 操作中のウィジェット ID。
    bool                   active = false; ///< 操作中か。
    bool                   changed = false; ///< 操作中に値が変わったか。
};

/// @brief .physmat Inspector の Undo 追跡。
struct PhysMatUndoTracker {
    std::string                  path; ///< 追跡中のファイルパス。
    asset::PhysicsMaterialAsset  before; ///< 操作開始前の内容。
    ImGuiID                      activeId = 0; ///< 操作中のウィジェット ID。
    bool                         active   = false; ///< 操作中か。
};

/// @brief .curve / .gradient のプレビュー用に読み込んだ内容。
struct CurvePreviewCache {
    std::string path; ///< 読み込んだファイルパス。
    std::filesystem::file_time_type lastWriteTime{}; ///< 読み込み時点の更新時刻。
    asset::ParticleCurveAsset asset; ///< 読み込んだ内容。
    bool valid = false; ///< 読み込みに成功したか。
};

/// @brief モデル (.fbx/.obj/.gltf/.glb) の取り込み設定の編集状態。
struct ModelImportInspectorState {
    std::shared_ptr<FbxImportOptions> draft; ///< 編集中の取り込み設定。
    std::uint64_t discardEpoch = 0; ///< 破棄操作の世代。
    std::string metaPath; ///< draft の読み込み元 .meta のパス。
    std::filesystem::file_time_type metaWriteTime{}; ///< draft 読み込み時の .meta 更新時刻。
    bool optionsLoaded = false; ///< draft を読み込み済みか。
    std::string scannedFbxPath; ///< スキャン結果を持つ FBX のパス。
    FbxScanResult scan; ///< FBX の軽量スキャン結果。
};

/// @brief テクスチャの取り込み設定の編集状態。
struct TextureImportInspectorState {
    std::shared_ptr<asset::TextureAsset> draft; ///< 編集中のテクスチャ設定。
    std::uint64_t discardEpoch = 0; ///< 破棄操作の世代。
    std::string path; ///< draft の読み込み元パス。
    std::filesystem::file_time_type writeTime{}; ///< draft 読み込み時の更新時刻。
    int sliceColumns = 1; ///< スプライト分割の列数入力。
    int sliceRows = 1; ///< スプライト分割の行数入力。
    std::string cachedSpriteMetaPath; ///< スプライト判定をキャッシュした .meta のパス。
    std::filesystem::file_time_type cachedSpriteMetaTime{}; ///< スプライト判定時の .meta 更新時刻。
    bool cachedIsSprite = false; ///< キャッシュしたスプライト判定。
};

/// @brief Avatar Mask (.mask) の編集状態。
struct AvatarMaskInspectorState {
    std::shared_ptr<asset::AvatarMaskAsset> draft; ///< 編集中のマスク。
    std::uint64_t discardEpoch = 0; ///< 破棄操作の世代。
    std::string path; ///< draft の読み込み元パス。
    int anchorNode = -1; ///< 範囲選択の起点ボーン。
    std::string selectedPath; ///< 選択中のボーンパス。
    std::string anchorSourcePath; ///< 起点ボーンを決めた FBX のパス。
    std::string presetPath; ///< プリセット適用元のパス。
    std::string presetMessage; ///< プリセット適用の結果表示。
    std::filesystem::file_time_type writeTime{}; ///< draft 読み込み時の更新時刻。
    MaskUndoTracker undo; ///< Undo 追跡。
    char search[128] = {}; ///< ボーン検索欄。
    bool changedOnly = false; ///< 変更したボーンだけを表示するか。
    AnimationMaskPreview preview; ///< Inspector 下部のプレビュー。
};

/// @brief .terrain の編集状態。
struct TerrainInspectorState {
    std::shared_ptr<scene::TerrainComponent> draft; ///< 編集中の地形。
    std::uint64_t discardEpoch = 0; ///< 破棄操作の世代。
    std::string path; ///< draft の読み込み元パス。
    bool loaded = false; ///< draft を読み込み済みか。
};

/// @brief 音声ファイルの試聴状態。
struct AudioInspectorState {
    std::string path; ///< 試聴対象のパス。
    std::vector<float> wave; ///< 波形表示用の振幅列。
    std::uint32_t voice = 0; ///< 再生中のボイス ID。
    bool loop = false; ///< ループ再生するか。
    bool decoded = false; ///< 波形を読み込み済みか。
    float seconds = 0.0f; ///< 音声の長さ (秒)。
    std::string format; ///< 形式の表示文字列。
};

/// @brief .synth の読み取り専用表示用に読み込んだ内容。
struct SynthInspectorState {
    std::string path; ///< 読み込んだファイルパス。
    asset::SynthAsset synth; ///< 読み込んだ内容。
    bool valid = false; ///< 読み込みに成功したか。
};

/// @brief ベクトル場の再ベイク入力。
struct VectorFieldRebakeInspectorState {
    int recipe = 0; ///< レシピ番号。
    int resolution = 32; ///< 格子解像度。
    float extents[3] = { 5.0f, 5.0f, 5.0f }; ///< ベイク範囲の大きさ。
    int seed = 1; ///< 乱数シード。
    float strength = 1.0f; ///< 強さ。
};

/// @brief InspectorPanel のアセット Inspector 全体が持つ状態。
/// @note 以前は DrawAssetInspector の関数内 static だった。持ち主を InspectorPanel のインスタンスにして、
///       パネルを破棄すれば状態も消えるようにする。
struct AssetInspectorState {
    MaterialUndoTracker materialUndo; ///< .mat の Undo 追跡。
    ModelImportInspectorState model; ///< モデル取り込み設定。
    TextureImportInspectorState texture; ///< テクスチャ取り込み設定。
    AvatarMaskInspectorState mask; ///< Avatar Mask。
    TerrainInspectorState terrain; ///< 地形。
    AudioInspectorState audio; ///< 音声の試聴。
    SynthInspectorState synth; ///< .synth の表示。
    CurvePreviewCache curvePreview; ///< .curve / .gradient のプレビュー。
    PhysMatUndoTracker physMatUndo; ///< .physmat の Undo 追跡。
    VectorFieldRebakeInspectorState vectorField; ///< ベクトル場の再ベイク入力。
};

} // namespace fbzz::editor
