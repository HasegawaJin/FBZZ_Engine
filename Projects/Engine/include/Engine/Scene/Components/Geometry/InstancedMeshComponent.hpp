/// @file    InstancedMeshComponent.hpp
/// @brief   共有メッシュの配置と Play 中の編集を一つのシーンコンポーネントで管理する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Reflection/FieldSpec.hpp>
#include <Engine/Reflection/Reflection.hpp>
#include <Graphics/RHI/Geometry/RenderInstanceInput.hpp>
#include <memory>
#include <unordered_map>

namespace fbzz::asset { class InstanceSetAsset; }

namespace fbzz::scene {
/// @brief インスタンスセットのアセットを、1 回の描画で大量に配置するコンポーネント。個別の上書きは実行時にだけ持つ。
class InstancedMeshComponent {
public:
    /// @brief 植生をセルごとに描画する個数の予算。
    struct VegetationBudget {
        bool enabled = false; ///< 予算を使うか。false なら制限しない。
        int drawDetailPerCell = 0; ///< セルごとに詳細な LOD で描く数の上限。
        int nearDetailPerCell = 0; ///< セルごとに近距離の LOD で描く数の上限。
        int shadowDetailPerCell = 0; ///< セルごとに影を描く数の上限。
        /// @brief 全項目が同じなら等しい。
        bool operator==(const VegetationBudget&) const = default;
    };

    bool m_enabled = true; ///< このコンポーネントを描画に使うか。
    bool m_castShadows = true; ///< 影を落とすか。
    float m_maxDistance=0; ///< 描画する最大距離 [m]。0 で制限なし。
    float m_lodBlend = 1.0f; ///< 次の LOD を混ぜ始める画面高。境目の画面高に対する倍率で、1 は混ぜずに切り替える。1 より大きいと、描画距離の端でも徐々に消す。
    int m_shadowLod = 0; ///< 影に使う最も細かい LOD 番号。0 は画面と同じ規則で選ぶ。
    DataAssetRef m_instanceSetRef{"", "InstanceSetAsset"}; ///< 配置するインスタンスセットのアセット参照。
    VegetationBudget m_vegetationBudget; ///< 植生のセルごとの描画予算。
    /// @brief コンポーネントの表示名を返す。
    const char* GetTypeName() const { return "Instanced Mesh"; }
    /// @brief フィールドを Reflector へ登録する。保存と Inspector 表示はこの宣言に従う。
    /// @param[in,out] r 項目を登録する Reflector。
    void Reflect(IReflector& r)
    {
        r.Field("enabled", m_enabled);
        r.Field("castShadows", m_castShadows);
        r.Field("maxDistance", m_maxDistance);
        r.Field("instanceSetRef", m_instanceSetRef);
        SpecField(r, "lodBlend", m_lodBlend, FieldSpec{}.Label("LOD Blend Range").Range(1.0f, 4.0f).Step(0.01f)
            .Tip("1 switches LODs at once. A larger value starts mixing in the next LOD earlier, before the switch, and also fades the set out at Max Distance."));
        SpecField(r, "shadowLod", m_shadowLod, FieldSpec{}.Label("Finest Shadow LOD").Range(0.0f, 3.0f)
            .Tip("Shadows use this LOD or a coarser one. Raise it when shadows change shape as you approach, or when detailed shadows cost too much."));
        r.BeginField("vegetationCellBudget", "Vegetation Cell Budget (128 m)");
        r.Field("vegetationCellBudget", m_vegetationBudget.enabled);
        r.BeginField("vegetationDrawDetailPerCell", "Detailed Draws Per Cell");
        r.SetFieldMin(0);
        r.Field("vegetationDrawDetailPerCell", m_vegetationBudget.drawDetailPerCell);
        r.BeginField("vegetationNearDetailPerCell", "Highest LOD Per Cell");
        r.SetFieldMin(0);
        r.Field("vegetationNearDetailPerCell", m_vegetationBudget.nearDetailPerCell);
        r.BeginField("vegetationShadowDetailPerCell", "Detailed Shadows Per Cell");
        r.SetFieldMin(0);
        r.Field("vegetationShadowDetailPerCell", m_vegetationBudget.shadowDetailPerCell);
    }
    /// @brief 現在のインスタンスデータの不変スナップショットを返す。
    /// @return 上書きを反映したデータ。アセットが無ければ null。
    [[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<const renderer::InstanceSetData> Snapshot() const;
    /// @pre resolvedDefinition は現在の m_instanceSetRef.path に対応し、呼び出し中に参照とレジストリを変更しないこと。
    /// @note 定義は呼び出し中だけ借りる。一致する実行時の上書きを優先し、アセットは引き直さない。
    [[nodiscard]] FBZZ_ENGINE_API std::shared_ptr<const renderer::InstanceSetData> Snapshot(const asset::InstanceSetAsset& resolvedDefinition) const;
    /// @note 編集や削除で既存の ID を振り直さない。編集時はアセットまたは Edit や他ビューと共有するスナップショットを複製する。
    [[nodiscard]] FBZZ_ENGINE_API bool SetTransform(uint32_t id, const math::Vector3& position, const math::Vector3& eulerRadians, const math::Vector3& scale);
    /// @brief インスタンスを 1 つ削除する。
    /// @param[in] id 削除するインスタンスの安定 ID。
    /// @return 削除できたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool Remove(uint32_t id);
    /// @return 新規の安定 ID。不正な値、容量超過、無効なアセットの場合は 0。削除済み ID は再利用しない。
    [[nodiscard]] FBZZ_ENGINE_API uint32_t Add(const math::Vector3& position,const math::Vector3& eulerRadians,const math::Vector3& scale);
    /// @brief 実行時の追加・削除・変換の上書きをすべて捨てて、アセットの内容へ戻す。
    FBZZ_ENGINE_API void ResetOverrides();
private:
    /// @brief 上書きできるよう、アセットの内容を実行時の複製へ切り替える。
    /// @return 書き込める状態になったら true。アセットが無効なら false。
    FBZZ_ENGINE_API bool MakeWritable();
    std::shared_ptr<renderer::InstanceSetData> m_runtime; ///< 上書き用の実行時データ。上書きするまでは null。
    std::unordered_map<uint32_t,size_t> m_idToSlot; ///< インスタンスの安定 ID から、実行時データ内の位置を引く表。
    std::string m_runtimeAssetPath; ///< 実行時データの元になったアセットのパス。変わったら複製を作り直す。
    uint32_t m_nextId=1; ///< 次に発行するインスタンスの安定 ID。削除済み ID は再利用しない。
};
}
