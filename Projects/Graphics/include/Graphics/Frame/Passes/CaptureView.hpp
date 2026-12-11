/// @file    CaptureView.hpp
/// @brief   主ビューの入力から別カメラで撮影する「入れ子のビュー」を作り、その入力を部品としてだけ読ませる窓口。
/// @author  Hasegawa Jin
/// @date    2026-12-12
/// @note 入れ子の描画 (反射プローブ・補助ビューの撮影の中で配置物を描くなど) は、撮影のカメラ・解像度・判定ビューを持つ別の入力が要る。
/// @note その入力を作るには主ビューの入力全体が要るが、パスと補助関数には入力全体を渡さない (Docs/design/graphics-library.md のパスの書き方)。
/// @note そこで ViewCore::Capture が撮影の入力を作ってこの窓口に閉じ込め、読む側は部品 (ViewCore・入力の基底型・設定の節・持ち主) だけを受け取る。
#pragma once
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>

#include <cstdint>

namespace fbzz::renderer {

/// @brief 撮影 (入れ子のビュー) の入力を持ち、部品だけを読ませる窓口。
/// @note 撮影の入力は主ビューの入力を写したもの (MakeCaptureInputs)。照明・シーン入力・設定は主ビューのものを参照で共有する。
/// @note 主ビューの入力より短く生きること。コピーもムーブもしない (ViewCore が中の入力を参照するため)。
/// @note 作るのは ViewCore::Capture だけ。入力全体と設定の全体は外へ出さない (取り出しは ReadPart と同じ ResolvePart を通る)。
/// @see Docs/design/graphics-library.md
class CaptureView {
public:
    CaptureView(const CaptureView&) = delete;
    CaptureView& operator=(const CaptureView&) = delete;
    CaptureView(CaptureView&&) = delete;
    CaptureView& operator=(CaptureView&&) = delete;

    /// @brief 撮影の解像度を決める。MakeCaptureInputs は主ビューの大きさのまま写すので、撮影の解像度が違うときに呼ぶ。
    /// @param[in] width 撮影の幅 [px]。
    /// @param[in] height 撮影の高さ [px]。
    void SetExtent(uint32_t width, uint32_t height)
    {
        m_inputs.width = width;
        m_inputs.height = height;
    }

    /// @return 撮影の共通部分 (記録・資源・撮影のカメラ・配置・シーン入力)。
    [[nodiscard]] ViewCore Core() const { return ViewCore{m_inputs}; }

    /// @brief 撮影の入力の部品 T を読む。
    /// @tparam T 部品の型。Plan / Inputs に書ける型と同じ (入力全体・RenderPassBinding は static_assert で止まる)。
    /// @return 部品への参照。この窓口が生きている間だけ有効。
    template<class T>
    [[nodiscard]] const T& Part() const
    {
        return ReadPart<T>(m_inputs);
    }

private:
    friend class ViewCore;

    /// @param[in] source 主ビューの入力。
    /// @param[in] camera 撮影のカメラ。
    /// @param[in] options 出力先・論理名の対応表・面撮影の b8 を引き継ぐか。
    CaptureView(const RenderViewInputs& source, const Camera& camera, const CaptureInputsOptions& options)
        : m_inputs(MakeCaptureInputs(source, camera, options)) {}

    RenderViewInputs m_inputs; ///< 撮影の入力。主ビューの入力から写した値と、撮影のカメラ・判定ビュー。
};

/// @brief ViewCore から撮影の窓口を作る (ViewCore::Capture の定義)。
inline CaptureView ViewCore::Capture(const Camera& camera, const CaptureInputsOptions& options) const
{
    return CaptureView{m_ctx, camera, options};
}

} // namespace fbzz::renderer
