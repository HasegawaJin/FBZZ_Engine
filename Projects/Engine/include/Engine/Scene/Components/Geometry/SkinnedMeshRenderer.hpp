/// @file    SkinnedMeshRenderer.hpp
/// @brief   スキンドモデルを描画し、実行時にボーンのエンティティへの参照を保持する。
/// @author  Hasegawa Jin
/// @date    2026-05-24
#pragma once
#include <Engine/Scene/Components/Rendering/TransientGpuState.hpp>

#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Graphics/RHI/Geometry/PreparedSkinning.hpp>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::scene {

/// @brief SkinnedMeshRenderer が保持する GPU 側の状態。コピーの対象外。
/// @note GPU 所有権と再確保用キャッシュは Component の値コピーへ含めない。
struct SkinnedMeshRendererGpuState {
    std::unordered_map<std::string, float> appliedMorphWeights; ///< 反映済みのモーフターゲットの重み。変化が無ければ頂点バッファを作り直さない。
    std::vector<renderer::OwnedResource<renderer::BufferTag>> morphVertexBuffers; ///< モーフを適用した頂点バッファ。メッシュの添字で引く。

    /// @name コンピュートスキニングの出力
    /// @{
    /// @brief 従来の全 dispatch 経路が再利用する mutable 出力。配列自体は現在姿勢の公開境界ではない。
    /// @note 現在の可用性と変形入力は ResolveSkinnedVertexBuffer / ResolveSlotSkinnedVertexBuffer で解決する。
    /// @note 遅延 ticket は専用世代を持ち、この配列へ別所有の lease を混ぜない。
    std::vector<renderer::OwnedResource<renderer::BufferTag>> skinnedVertexBuffers;
    /// @brief skinnedVertexBuffers を確保したときのモデル。model が差し替わったら作り直す。
    /// @note バッファは submesh の頂点数に合わせて確保するため、古いバッファを使い回すと
    /// @note 頂点数が足りず描画が途中で切れる / 範囲外へ書き込む。
    const asset::Model* skinnedBufferModel = nullptr;
    /// @brief このフレームで GPU スキニングが成立したか。
    /// @note false は未投入 ticket も含む。既知の描画 consumer は RenderInputs の元入力 ticket を必要時に完了する。
    bool gpuSkinnedThisFrame = false;
    /// @brief 最後にポーズを GPU へ展開したエンジンフレーム。
    /// @note Scene View と Game View は同じ Time::frameCount 内で別々に RenderSystem を実行するため、
    /// @note bool だけでは 2 回目のビューでも同じポーズを Dispatch してしまう。
    uint64_t gpuSkinningFrame = (std::numeric_limits<uint64_t>::max)();
    uint64_t gpuSkinningVertexCount = 0; ///< 同フレームの別ビューでも同じパス統計を表示できるよう、実際に処理した仕事量を保持する。
    uint32_t gpuSkinningDispatchCount = 0; ///< 同フレームのスキニングで dispatch した回数。統計の表示用。
    std::vector<uint32_t> gpuSkinningContent; ///< 入力の完全比較で同じポーズの再 Dispatch を省く。保存せず、model / resource 世代が変われば棄却する。
    std::shared_ptr<renderer::PreparedSkinningTicket> preparedSkinning; ///< 未使用の元姿勢は GPU 未投入のまま所有する。mutable 出力とは別世代で古い snapshot も保持できる。
    std::vector<uint32_t> preparedSkinningRows; ///< model->meshes 添字から ticket の行への対応。未担当 submesh は UINT32_MAX。
    uint64_t preparedSkinningFrame = (std::numeric_limits<uint64_t>::max)(); ///< 元入力の一致を確認したエンジンフレーム。ticket の RHI frame や成功投入 frame とは別である。
    /// @}

};

/// @brief ボーンに合わせて変形するメッシュを描画するコンポーネント。
struct SkinnedMeshRenderer : TransientGpuState<SkinnedMeshRendererGpuState> {
    bool enabled = true; ///< このレンダラーを描画に使うか。
    bool lodVisible = true; ///< LODSystem 専用のランタイム可視性。Scene には保存しない。
    float lodDither = 0.0f; ///< LOD クロスフェード中のディザしきい値。MeshRenderer::lodDither と同じ意味。
    bool castShadows = true; ///< シャドウマップへ影を落とすか。MeshRenderer::castShadows と同じ意味。
    std::string modelPath; ///< 読み込むモデルのアセット参照。

    asset::Model* model = nullptr; ///< 読み込んだモデル。アセットマネージャーが所有する非所有参照。

    /// @brief この Renderer が描く submesh の添字列 (model->meshes の添字)。空ならモデル全体を描く。
    /// @note ローカルスロット i (= MaterialComponent のスロット i) が submeshIndices[i] を描く。
    /// @note Assimp は 1 DCC メッシュをマテリアルごとに分割するため、配列にして「1 ノード =
    /// @note 1 GameObject、マテリアルはスロット配列」という対応にしている。
    /// @note 配置時に決まる構造的な値。Inspector には出さず、Serializer と配置コードだけが書き込む。
    std::vector<uint32_t> submeshIndices;

    /// @brief 描画対象の submesh 数。submeshIndices が空ならモデル全体の submesh 数。
    [[nodiscard]] size_t SubmeshCount() const
    {
        if (!submeshIndices.empty()) {
            return submeshIndices.size();
        }
        return model ? model->meshes.size() : 0u;
    }

    /// @brief ローカルスロット番号 → model->meshes の添字。
    /// @return 範囲外は UINT32_MAX。
    /// @note 描画・影・スキニング・ピッキングが同じ対応をここへ集約する。各所で書き直すと
    /// @note 片方だけ直したときに部位ごとに食い違う壊れ方をする。
    [[nodiscard]] uint32_t SubmeshAt(size_t localIndex) const
    {
        if (!submeshIndices.empty()) {
            return localIndex < submeshIndices.size()
                ? submeshIndices[localIndex] : UINT32_MAX;
        }
        const size_t count = model ? model->meshes.size() : 0u;
        return localIndex < count ? static_cast<uint32_t>(localIndex) : UINT32_MAX;
    }

    /// @brief 担当 submesh の renderer::Mesh。
    /// @return 未割当 / 範囲外は nullptr。
    [[nodiscard]] renderer::Mesh* SubmeshMesh(size_t localIndex) const
    {
        if (!model) {
            return nullptr;
        }
        const uint32_t meshIndex = SubmeshAt(localIndex);
        if (meshIndex == UINT32_MAX || meshIndex >= model->meshes.size()) {
            return nullptr;
        }
        return model->meshes[meshIndex].get();
    }

    /// @note SkeletonNode はアセット側の参照テーブルのまま。これらの EntityID はロード/実行時に
    /// @note 再構築され、実体である Bone GameObject を指す (Transform を編集・アニメ・リグの共通基盤にするため)。
    EntityID skeletonRootEntity = EntityID::INVALID;
    std::vector<EntityID> nodeEntities; ///< スケルトンの各ノードに対応する個体。
    std::unordered_map<std::string, float> morphWeights; ///< Morph は共有 Mesh を変更せず、この Renderer インスタンス専用の頂点バッファへ反映する。
    /// @note VelocityPass だけが読み書きする。シーンへは保存しない。ボーンの動きは
    /// @note AnimatorComponent::prevBoneMatrices が持つので、ここはキャラクター自身の
    /// @note 移動・回転ぶんだけ。2 枚持つのは MeshRenderer と同じ理由 (Scene View と Game View が
    /// @note 同じフレームで 2 回描く)。
    math::Matrix4 prevWorldMatrix     = math::Matrix4::Identity();
    math::Matrix4 worldMatrixSnapshot = math::Matrix4::Identity();
    uint64_t      prevWorldFrame      = (std::numeric_limits<uint64_t>::max)(); ///< 前フレームの値を保持するフレーム番号。未更新は最大値。

    /// @brief GPU スキニング済みなら変形済み頂点バッファを、そうでなければ無効ハンドルを返す。
    /// @note ResolveVertexBuffer と混同しないこと。あちらは「VS でスキニングする入力」を返す。
    /// @note こちらを VS スキニング用シェーダーへ渡すと二重に変形がかかって崩れる。
    renderer::ResourceHandle<renderer::BufferTag> ResolveSkinnedVertexBuffer(size_t index) const
    {
        if (gpuSkinnedThisFrame && preparedSkinning && index < preparedSkinningRows.size()) {
            const uint32_t row = preparedSkinningRows[index];
            const auto writes = preparedSkinning->Writes();
            if (row < writes.size() && writes[row].recorded && preparedSkinning->IsWriteCurrent(row)) {
                return writes[row].output;
            }
            return {};
        }
        if (!gpuSkinnedThisFrame || index >= skinnedVertexBuffers.size()) {
            return {};
        }
        return skinnedVertexBuffers[index];
    }

    /// @brief モーフを反映した頂点バッファを返す。
    /// @param[in] index model->meshes の添字。
    /// @param[in] fallback モーフが無いときに使うバッファ。
    renderer::ResourceHandle<renderer::BufferTag> ResolveVertexBuffer(
        size_t index,
        renderer::ResourceHandle<renderer::BufferTag> fallback) const
    {
        return index < morphVertexBuffers.size() && morphVertexBuffers[index].IsValid()
            ? morphVertexBuffers[index].Get() : fallback;
    }

    /// @name ローカルスロット番号で引く版
    /// @{
    /// @note morphVertexBuffers / skinnedVertexBuffers は model->meshes の添字で確保するが、
    /// @note MaterialComponent のスロットとループ変数はこの Renderer 内のローカル番号。
    /// @note submeshIndices が入ると両者が食い違い、誤った添字で引くと別部位の頂点で描かれる。
    /// @note 呼び出し側にはローカル番号だけを使わせ、変換をここへ閉じ込める。
    [[nodiscard]] renderer::ResourceHandle<renderer::BufferTag> ResolveSlotVertexBuffer(
        size_t localIndex,
        renderer::ResourceHandle<renderer::BufferTag> fallback) const
    {
        const uint32_t meshIndex = SubmeshAt(localIndex);
        if (meshIndex == UINT32_MAX) {
            return fallback;
        }
        return ResolveVertexBuffer(static_cast<size_t>(meshIndex), fallback);
    }

    /// @brief ローカルスロット番号で、スキニング済みの頂点バッファを返す。
    /// @param[in] localIndex このレンダラー内のスロット番号。
    [[nodiscard]] renderer::ResourceHandle<renderer::BufferTag> ResolveSlotSkinnedVertexBuffer(
        size_t localIndex) const
    {
        const uint32_t meshIndex = SubmeshAt(localIndex);
        if (meshIndex == UINT32_MAX) {
            return {};
        }
        return ResolveSkinnedVertexBuffer(static_cast<size_t>(meshIndex));
    }
    /// @}

    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Skinned Mesh Renderer"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled",     enabled);
        r.Field("castShadows", castShadows);
        r.Field("modelPath",   modelPath);
    }
};

}
