/// @file    ProceduralMeshComponent.hpp
/// @brief   スクリプトが組んだメッシュを GameObject へ結び付けるランタイム専用コンポーネント
/// @author  Hasegawa Jin
/// @date    2026-08-26
#pragma once
#include <Engine/Scene/Components/Rendering/TransientGpuState.hpp>

#include <Engine/Scene/Components/Gameplay/PresentationComponents.hpp>
#include <Engine/Scene/Geometry/MeshBuilder.hpp>

#include <string>

namespace fbzz::scene {

/// @note シーンへ保存しない個体専用メッシュ。コピー先は RuntimeMeshSystem が LateUpdate で全体を再作成する。
struct ProceduralMeshComponentGpuState {
    MeshDirty dirty = MeshDirty::None; ///< GPU へ再転送が要る範囲。
    DoubleBufferedMesh runtimeMesh; ///< 描画用の二重バッファのメッシュ。
    /// @note builder の値は残り、GPU だけが空になるので、次の更新で全体を再転送する。
    void OnResetGpuRuntime() { dirty = MeshDirty::All; }
};

/// @brief スクリプトが組み立てた MeshBuilder の形を描画するコンポーネント。
struct ProceduralMeshComponent : TransientGpuState<ProceduralMeshComponentGpuState> {
    bool enabled = true; ///< このコンポーネントを使うか。

    MeshBuilder builder; ///< 形の正本。スクリプトが直接書き換えてよい。

    /// @note 差し込むマテリアル。空文字列なら MaterialComponent に触らない
    /// @note (Inspector で別のマテリアルを付けたい場合はこちらを空にする)。
    std::string materialPath = "Assets/Materials/Fallback/ProceduralMeshFallback.mat";

    /// @note 最後に MaterialComponent へ書いた値。
    /// @note 毎フレーム書き直すと ScriptMaterialProxy や Inspector が指定したマテリアルが
    /// @note 毎フレーム剥がれる。差分を持ち «materialPath を変えたときだけ» 反映する。
    std::string appliedMaterialPath;

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Procedural Mesh"; }
};

}
