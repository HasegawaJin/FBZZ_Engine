/// @file    FiberRenderInternal.hpp
/// @brief   繊維パスの共有資源 (定数バッファ・シェーダー・葉のインデックス・変形履歴) と、その取得関数の宣言。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Geometry/Surfaces/FiberRenderPass.hpp>
#include <Graphics/Features/Geometry/Animation/ComputedSkinningOutput.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/RHI/Geometry/FiberGeometry.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/ScreenSpaceOcclusionReads.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <limits>

namespace fbzz::renderer::fiber_detail {

struct FiberMotionCB {
    math::Matrix4 m_previousWorld;  ///< 前フレームのワールド行列。
    math::Matrix4 m_previousNormal;  ///< 前フレームの法線行列。
    math::Vector4 m_previousWindTime;  ///< 前フレームの風の時刻。
    math::Vector4 m_previousShape;  ///< 前フレームの形状パラメーター。
    math::Vector4 m_previousGust;  ///< 前フレームの突風パラメーター。
    math::Vector4 m_motion;  ///< モーションベクター用の補助値。
};
static_assert(sizeof(FiberMotionCB) == 192);
enum class FiberPassMode { COLOR, GBUFFER, VELOCITY, SHADOW, SELECTION };
enum class FiberShape { SHELL, FIN, BLADE };

struct FiberShaderSlot {
    renderer::ResourceHandle<renderer::ShaderTag> m_handle;  ///< シェーダーのハンドル。
    uint64_t m_attempt = (std::numeric_limits<uint64_t>::max)();  ///< 最後にコンパイルを試みた世代。未試行は最大値。
};
template<typename T>
struct FiberUpload {
    T m_value{};  ///< 最後にアップロードした値。
    bool m_valid = false;  ///< m_value が有効か。
};
/// @brief 繊維パスが ResourceManager ごとに 1 つ持つ GPU 資源と描画履歴。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理する。作成・解放は IGpuResourceOwner のフックで行い、
/// @note Execute はここで作られた資源を使うだけである。Reset では全ハンドルと履歴を捨てて作り直す。
struct FiberResources final : IGpuResourceOwner {
    ResourceHandle<ConstantBufferTag> m_material, m_frame, m_motion, m_contacts;  ///< 材質・フレーム・モーション・接触の定数バッファ。
    ResourceHandle<PipelineStateTag> m_pipeline, m_deferredPipeline;  ///< Forward 用とディファード用のパイプライン状態。
    std::array<ResourceHandle<BufferTag>, 6> m_bladeIndices;  ///< 葉のインデックスバッファ。
    std::array<FiberShaderSlot, 30> m_shaders;  ///< シェーダーのスロット。
    FiberUpload<FiberMaterialSettings> m_uploadedMaterial;  ///< アップロード済みの材質設定。
    FiberUpload<FiberFrameCB> m_uploadedFrame;  ///< アップロード済みのフレーム定数。
    FiberUpload<FiberMotionCB> m_uploadedMotion;  ///< アップロード済みのモーション定数。
    FiberUpload<FiberContactCB> m_uploadedContacts;  ///< アップロード済みの接触定数。
    ResourceHandle<ConstantBufferTag> m_appearanceMaterial;  ///< 外観の材質の定数バッファ。
    std::vector<uint8_t> m_appearanceBytes;  ///< 外観の材質のバイト列。
    std::map<std::array<uint64_t,3>, FiberMotionHistory> histories;  ///< ビューと表面の組ごとの変形履歴。

    void CreateResources(ResourceManager& resources) override
    {
        /// 定数バッファ (CPU から毎フレーム書き換えられる、シェーダーへ渡す小さな値の塊) を 4 種類作る。材質・フレーム・接触・モーションで、サイズは各構造体と同じ。
        /// 繊維描画に使う GPU 資源を作る。定数バッファ 4 つ、PSO 2 つ、葉用インデックスバッファ 6 本。
        /// 描画システムの初期化時とデバイス再作成の後に呼ばれる。
        m_material = resources.Buffers().CreateConstant(sizeof(FiberMaterialSettings));
        m_frame = resources.Buffers().CreateConstant(sizeof(FiberFrameCB));
        m_contacts = resources.Buffers().CreateConstant(sizeof(FiberContactCB));
        m_motion = resources.Buffers().CreateConstant(sizeof(FiberMotionCB));
        /// PSO (パイプライン状態。カリング・ブレンド・深度テストの設定一式) を 2 つ作る。どちらも両面描画 (SOLID_NOCULL) で不透明ブレンド。
        /// ディファード用は DEPTH_SKY (GBuffer から転写した深度と等しい位置も通す) で、繊維の固有の照明で上書きする。Forward 用は通常の深度テスト (DEPTH_ON)。
        m_deferredPipeline = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_SKY});
        m_pipeline = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON});
        /// 葉 (草の 1 枚) の分割数 1〜6 それぞれのインデックスバッファを作っておく。描画時は分割数で選ぶだけにして、毎フレーム作り直さない。
        for (uint32_t segments = 1; segments <= m_bladeIndices.size(); ++segments) {
            m_bladeIndices[segments - 1u] = CreateBladeIndexBuffer(resources, segments);
        }
    }

    void ReleaseResources(ResourceManager& resources) override
    {
        /// GPU 側の資源を解放する。以降の行で CPU 側のハンドルを空にし、解放済みの資源を誤って使わないようにする。
        /// CreateResources で作った資源をすべて手放し、ハンドルや前回アップロードの記録も空に戻す。終了時やデバイス再作成の前に呼ばれる。
        for (auto handle : {m_material, m_frame, m_motion, m_contacts, m_appearanceMaterial}) {
            resources.Release(handle);
        }
        resources.Release(m_pipeline);
        resources.Release(m_deferredPipeline);
        for (auto handle : m_bladeIndices) {
            resources.Release(handle);
        }
        /// ハンドルと「前回アップロードした値」の記録を空に戻す。記録が残ると、再作成後に「変更なし」と誤判定して書き込みを飛ばしてしまう。
        m_material = {};
        m_frame = {};
        m_motion = {};
        m_contacts = {};
        m_appearanceMaterial = {};
        m_pipeline = {};
        m_deferredPipeline = {};
        m_bladeIndices = {};
        m_shaders = {};
        m_uploadedMaterial = {};
        m_uploadedFrame = {};
        m_uploadedMotion = {};
        m_uploadedContacts = {};
        m_appearanceBytes.clear();
        /// 前フレームの変形履歴も捨てる。履歴は資源とは無関係だが、再作成後は前フレームの値が信用できないため。
        histories.clear();
    }

private:
    /// @note 高さ段ごとに左右を並べ、ストリップと同じ対角線と表裏を使う。
    static ResourceHandle<BufferTag> CreateBladeIndexBuffer(ResourceManager& resources, uint32_t segments)
    {
        /// 最大 6 段 × 6 インデックス = 36 個ぶんの置き場。分割数の上限が 6 であることに対応する。
        /// 葉 1 枚を高さ方向に segments 段へ分けたときの三角形のインデックス列を作り、GPU のインデックスバッファにして返す。
        /// 頂点は段ごとに左右 2 つずつ並ぶ前提で、1 段は 2 つの三角形 (6 インデックス) になる。
        std::array<uint32_t, 36> indices{};
        for (uint32_t segment = 0; segment < segments; ++segment) {
            /// この段の左下頂点の番号。1 段ごとに頂点が 2 つ増えるので 2 倍になる。
            const uint32_t left = segment * 2u;
            /// 1 段ぶんの四角形を 2 つの三角形に分ける。上の @note のとおり、ストリップ描画と同じ対角線・表裏にそろえている。
            const std::array corners{left, left + 1u, left + 2u, left + 2u, left + 1u, left + 3u};
            std::copy(corners.begin(), corners.end(), indices.begin() + segment * 6u);
        }
        return resources.Buffers().CreateIndex(indices.data(), segments * 6u);
    }
};

template<typename T>
void UploadIfChanged(renderer::ResourceManager& resources, renderer::ResourceHandle<renderer::ConstantBufferTag> handle,
                     FiberUpload<T>& last, const T& value)
{
    /// 前回の記録があり、バイト列が完全に一致するなら書き込み不要。
    /// 定数バッファの中身が前回と同じなら GPU への書き込みを省き、違うときだけ書き込む。
    /// 同じ値の転送を毎フレーム繰り返す無駄を避けるための小さな最適化。
    if (last.m_valid && std::memcmp(&last.m_value, &value, sizeof(T)) == 0) {
        return;
    }
    /// 変化があったので GPU 側の定数バッファを更新し、次回の比較用に今回の値を覚える。
    resources.Update(handle, &value, sizeof(T));
    last.m_value = value;
    last.m_valid = true;
}

FiberResources& GetFiberResources(ResourceManager& resources);

ResourceHandle<BufferTag> GetFiberBladeIndexBuffer(FiberResources& cache, uint32_t segments);

/// @note 失敗したパスは 1 フレーム 1 回だけ再試行する。ファイル修正後の復帰とログの連打防止を両立する。
renderer::ResourceHandle<renderer::ShaderTag> GetFiberShader(FiberResources& cache, renderer::ResourceManager& resources,
                                                             FiberPassMode mode, FiberShape shape, bool skinned,
                                                             const FiberAppearance* appearance = nullptr);

FiberMotionHistory& AdvanceFiberHistory(FiberResources& cache, const RenderFiberInput& input, const RenderViewInputs& ctx,
    const FiberFrameCB& frame, uint64_t surfaceKey);

} // namespace fbzz::renderer::fiber_detail
