/// @file    RenderInputs.hpp
/// @brief   Engine から Graphics に公開する、ビューごとの不変の描画入力。
/// @author  Hasegawa Jin
/// @date    2026-12-04
#pragma once

#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include <Graphics/Frame/RenderData/LightingRenderInputs.hpp>
#include <Graphics/Frame/RenderData/MeshRenderInputs.hpp>
#include <Graphics/Frame/RenderData/RenderInputsFwd.hpp>
#include <cstdint>
#include <memory>

namespace fbzz::renderer {

/// @brief メッシュの材質や変形出力の補完をまたいで共有できるビュー入力。
struct RenderViewData : MeshViewInputs, LightingRenderInputs, EffectRenderInputs {};

/// @brief 一つのビューの描画に必要なメッシュ、照明、エフェクトの入力。
/// @note Engine が組み立て、Graphics は公開された const の値を読む。
/// @note GPU ハンドルは通常借用。変形済み頂点やベイク照度を保持する入力は資源の所有者を別に保持する。
struct RenderInputs : MeshRenderInputs {
    RenderInputs() = default;
    /// @brief コピーを作る。
    /// @param[in] other コピー元。
    RenderInputs(const RenderInputs& other)
        : MeshRenderInputs(other), snapshotSerial(other.snapshotSerial), sceneGeneration(other.sceneGeneration),
          frameStamp(other.frameStamp), m_view(other.m_view ? std::make_shared<RenderViewData>(*other.m_view) : nullptr)
    {
    }
    RenderInputs(RenderInputs&&) noexcept = default;
    /// @brief コピー代入する。
    /// @param[in] other コピー元。
    RenderInputs& operator=(const RenderInputs& other)
    {
        if (this != &other) {
            *this = RenderInputs(other);
        }
        return *this;
    }
    RenderInputs& operator=(RenderInputs&&) noexcept = default;

    /// @return この版の照明・エフェクト・選択などの入力。描画入力の所有者が寿命を保持する。
    [[nodiscard]] const RenderViewData& View() const
    {
        static const RenderViewData empty{};
        return m_view ? *m_view : empty;
    }

    /// @return 抽出時に書き込むビュー入力。別の公開版との共有中は書き込み前に複製する。
    /// @note 返した参照は描画入力の公開後や置換後に使わない。
    RenderViewData& EditView()
    {
        if (!m_view) {
            m_view = std::make_shared<RenderViewData>();
        } else if (m_view.use_count() > 1) {
            m_view = std::make_shared<RenderViewData>(*m_view);
        }
        return *m_view;
    }

    /// @param[in] published 同じメッシュ項目の順序を持つ、公開済みの描画入力。
    /// @note 材質またはスキニングの補完だけを行う版に、変更のないビュー入力を引き継ぐ。
    void SharePublishedView(const RenderInputs& published) { m_view = published.m_view; }

    /// @brief ビューの選択状態を読み、選択配列がなければ個体の選択フラグを使う。
    /// @param[in] index Objects() 内の有効な添字。
    [[nodiscard]] bool IsObjectSelected(size_t index) const
    {
        const auto flags = View().selection.Flags();
        return flags.empty() ? Objects()[index].selected : flags[index] != 0;
    }

    /// @return 公開済みの選択添字。手動入力や編集用コピーでは nullopt を返す。
    [[nodiscard]] std::optional<std::span<const uint32_t>> PublishedMeshSelection() const
    {
        return View().selection.Published();
    }

    uint64_t snapshotSerial = 0; ///< 同じフレームの別ビューや補完後の公開結果も区別する番号。
    uint64_t sceneGeneration = 0; ///< Entity ID を再利用した別の Scene を区別する寿命世代。
    uint64_t frameStamp = 0; ///< 描画入力を作ったフレーム番号。

private:
    std::shared_ptr<RenderViewData> m_view; ///< 公開後は読み取り専用で共有するビュー入力の所有先。
};

}
