/// @file    Mesh.hpp
/// @brief   GPU メッシュと頂点フォーマットの定義。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note 静的メッシュとスキンメッシュの両方を扱う。
/// @note CPU 側頂点配列はデバッグや再生成用に必要な範囲だけ保持する。
#pragma once
#include <Graphics/Api.hpp>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "Graphics/RHI/Geometry/SharedArray.hpp"
#include "Graphics/RHI/Resources/ResourceHandle.hpp"
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>

namespace fbzz::renderer {

struct MeshletClusterData;

struct Vertex {
    math::Vector3 position;  ///< 頂点位置 (ローカル空間 [m])。
    math::Vector3 normal;  ///< 法線。
    math::Vector3 tangent;  ///< 接線。
    math::Vector2 uv;  ///< テクスチャ座標。
    /// @note 頂点カラー (RGBA)。既定の白は「色を持たない」と同じ意味になる。触るときは必ず読むこと。
    /// @note 末尾固定: 入力レイアウトは IShader が VS リフレクションの宣言順にオフセットを詰める。
    /// @note       色を末尾に置く限り COLOR 非宣言シェーダーの POSITION/NORMAL/TANGENT/TEXCOORD は
    /// @note       ずれない。途中へ挿すと全シェーダーのオフセットが一斉にずれる。
    /// @note float4 固定: リフレクションは型しか分からず RGBA8 圧縮には semantic 名の例外が要る。
    /// @note       COLOR は DebugDraw / ParticleVSIn が本物の float4 として使うため、名前で分岐すると
    /// @note       そちらが壊れる。1 頂点 16 バイトはこの一貫性の対価。
    math::Vector4 color{ 1.0f, 1.0f, 1.0f, 1.0f };
};

struct SkinnedVertex {
    math::Vector3 position;  ///< 頂点位置 (ローカル空間 [m])。
    math::Vector3 normal;  ///< 法線。
    math::Vector3 tangent;  ///< 接線。
    math::Vector2 uv;  ///< テクスチャ座標。
    uint32_t boneIndices[4] = {};  ///< 影響するボーンの番号 (4 本)。
    float boneWeights[4] = {};  ///< ボーンの重み (4 本)。
};

/// @note DCC の BlendShape / Shape Key を基準頂点からの差分として保持する。
struct MorphTarget {
    std::string name;  ///< モーフターゲット名。
    std::vector<math::Vector3> positionDeltas;  ///< 頂点位置の差分。
    std::vector<math::Vector3> normalDeltas;  ///< 法線の差分。
    std::vector<math::Vector3> tangentDeltas;  ///< 接線の差分。
};

struct Mesh {
    ResourceHandle<BufferTag> vertexBuffer;  ///< 頂点バッファ。
    ResourceHandle<BufferTag> indexBuffer;  ///< インデックスバッファ。
    uint32_t vertexCount = 0;  ///< 頂点数。
    uint32_t indexCount  = 0;  ///< インデックス数。
    /// @note 確保済みの要素数。vertexCount / indexCount は «今描く数» で、こちらは «入る数»。
    /// @note 毎フレーム CPU で組み直すメッシュ (Sprite / LineRenderer の帯) は、頂点数が増減する
    /// @note       たびにバッファを作り直すと GPU リソースの生成・解放が毎フレーム走る。容量に収まって
    /// @note       いる間は Update で中身だけ差し替える。静的メッシュは既定 0 のままで実害はない。
    uint32_t vertexCapacity = 0;
    uint32_t indexCapacity  = 0;  ///< インデックスバッファの確保済み容量 (要素数)。
    __declspec(property(get=IsSkinned, put=SetSkinned)) bool isSkinned; ///< スキン付き頂点形式のメッシュか。
    bool IsSkinned() const { return m_shadowInput.isSkinned; }
    FBZZ_GRAPHICS_API bool SetSkinned(bool value);
    /// @note 頂点と添字は、GPU バッファの読み返し用のコピーと共有できる (BufferStore::ShareMeshContent)。書き換えは SharedArray::Edit を通す。
    SharedArray<Vertex>        cpuVertices;  ///< CPU 側の頂点 (スキンなし)。
    std::vector<math::Vector2>  cpuLightmapUvs; ///< 静的頂点順の UV2。未作成のメッシュでは空。
    SharedArray<SkinnedVertex> cpuSkinnedVertices;  ///< CPU 側の頂点 (スキンあり)。
    SharedArray<uint32_t>      cpuIndices;  ///< CPU 側のインデックス。
    std::vector<MorphTarget>   morphTargets;  ///< モーフターゲット。

    /// @note フラスタム/オクルージョンカリング用バウンディング球 (ローカル空間)。
    /// @note ComputeBounds() を呼ぶと cpuVertices / cpuSkinnedVertices から算出される。
    /// @note 球テストは AABB より分岐が少なく、ワールド変換も中心点変換+スケール乗算だけで済む。
    __declspec(property(get=GetBoundsCenter, put=SetBoundsCenter)) math::Vector3 boundsCenter; ///< ローカル境界球の中心 [m]。
    __declspec(property(get=GetBoundsRadius, put=SetBoundsRadius)) float boundsRadius; ///< ローカル境界球の半径 [m]。
    const math::Vector3& GetBoundsCenter() const { return m_shadowInput.center; }
    float GetBoundsRadius() const { return m_shadowInput.radius; }
    FBZZ_GRAPHICS_API const math::Vector3& SetBoundsCenter(const math::Vector3& value);
    FBZZ_GRAPHICS_API float SetBoundsRadius(float value);
    /// @note boundsCenter を中心に全頂点を包むローカルの箱の、半分の大きさ。
    math::Vector3 boundsExtents = {};
    /// @note boundsCenter を中心とする実形状内部の球。閉じた三角形面の証明が無い場合は 0。
    float occlusionRadius = 0.0f;

    /// @note CPU 頂点配列からバウンディング球と AABB を計算する。
    /// @note メッシュ生成後・GPU アップロード前に一度だけ呼ぶ想定。
    /// @note 公開済みの CPU 形状 (CpuGeometryRevision・ClusterLod) は触らない。公開済みメッシュの頂点を編集したときは、先に InvalidateCpuGeometry() を呼ぶ。
    FBZZ_GRAPHICS_API void ComputeBounds();

    /// @note boundsExtents と occlusionRadius を CPU 三角形から更新し、外接球は維持する。
    /// @note .mesh / .fzasset は球だけをヘッダーに持つため、そちらから読んだメッシュは AABB を
    /// @note       知らないまま「薄い形」と区別がつかない。フォーマットを変えずに補うため、頂点を
    /// @note       読み終えた直後にこれだけを走らせる。
    /// @note ComputeBounds と同じく、公開済みの CPU 形状は触らない。
    FBZZ_GRAPHICS_API void ComputeBoundsExtents();

    /// @brief 公開済みの CPU 形状を失効させる (CpuGeometryRevision を 0 に戻し、クラスタ LOD を破棄する)。
    /// @note 頂点・添字を編集して境界を再計算する前に呼ぶ。公開前のメッシュでは何も変わらない。
    FBZZ_GRAPHICS_API void InvalidateCpuGeometry();

    /// @note CPU の頂点と添字が確定したアセットだけが公開する。編集時は境界を再計算して公開を失効させる。
    FBZZ_GRAPHICS_API void PublishCpuGeometry();
    [[nodiscard]] uint64_t CpuGeometryRevision() const { return m_cpuGeometryRevision; }
    [[nodiscard]] const std::shared_ptr<const MeshletClusterData>& ClusterLod() const { return m_clusterLod; }

    /// @note 影の境界に使ったメッシュの球または頂点形式が変わると変更番号が進む。
    void ObserveShadowBounds() { m_shadowInput.observed.store(true, std::memory_order_relaxed); }
    [[nodiscard]] static FBZZ_GRAPHICS_API uint64_t ShadowBoundsRevision();

private:
    struct ShadowInput {
        ShadowInput() = default;
        ShadowInput(const ShadowInput& other) : center(other.center), radius(other.radius), isSkinned(other.isSkinned) {}
        FBZZ_GRAPHICS_API ShadowInput& operator=(const ShadowInput& other);

        template<typename T>
        const T& Assign(T& destination, const T& value);

        math::Vector3 center{}; ///< メッシュのローカル境界球の中心 [m]。
        float radius = 0.0f; ///< メッシュのローカル境界球の半径 [m]。
        bool isSkinned = false; ///< スキン付き頂点形式のメッシュか。
        std::atomic<bool> observed{false}; ///< 影の境界にこのメッシュを使ったか。
    };
    ShadowInput m_shadowInput; ///< 影の境界に使うメッシュの値。コピー元の監視状態は引き継がない。
    uint64_t m_cpuGeometryRevision = 0;  ///< CPU 側の形状を書き換えるたびに増える版番号。
    std::shared_ptr<const MeshletClusterData> m_clusterLod;  ///< メッシュレット LOD のデータ。共有する不変値。
};

} // namespace fbzz::renderer
