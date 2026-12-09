/// @file    SizedRenderTarget.cpp
/// @brief   寸法に合わせて作り直すレンダーターゲットの保持者の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp>

namespace fbzz::renderer {

// 指定サイズのレンダーターゲット (描画結果を書き込む先の画像) を用意する。色の枚数だけを指定する簡易版。
// ほかの設定は既定値のまま、下の詳細版に処理を任せる。
bool SizedRenderTarget::Ensure(ResourceManager& resources,
                               uint32_t width, uint32_t height, uint32_t colorCount,
                               Where where)
{
    RenderTargetDesc desc{};
    desc.colorCount = colorCount;
    return Ensure(resources, width, height, desc, where);
}

// 指定サイズ・指定設定のレンダーターゲットを用意する。画面サイズが変わったときなどに毎フレーム呼んでよい。
// 既に同じ条件で作ってあれば何もせず false を返し、作り直したときだけ true を返す (呼び出し側が関連データを更新する合図)。
bool SizedRenderTarget::Ensure(ResourceManager& resources,
                               uint32_t width, uint32_t height, const RenderTargetDesc& desc,
                               Where where)
{
    // 世代は見ない。Reset をまたぐ作り直しは、持ち主が ReleaseResources から Release(resources) を呼んで済ませる。
    // 別の Manager で作ったハンドルは、その Manager のものとして使い続けない (作り直す)。
    // 作り直しが必要かを判定する。設定 (色の枚数・形式・深度の有無・深度の向き) が同じか。
    // 世代は見ない。Reset をまたぐ作り直しは、持ち主が ReleaseResources から Release(resources) を呼んで済ませる。
    const bool sameDesc = m_desc.colorCount == desc.colorCount && m_desc.format == desc.format
        && m_desc.withDepth == desc.withDepth && m_desc.reversedZ == desc.reversedZ;
    const bool sameManager = m_handle.owner == resources.GetInstanceId();
    // 持っているハンドルが有効で、管理・サイズ・設定がすべて同じなら、そのまま使えるので作り直さない。
    if (m_handle.IsValid() && sameManager && m_width == width && m_height == height && sameDesc) {
        return false;
    }

    // 条件が変わったので、古いレンダーターゲットを先に解放する (GPU メモリを二重に持たないため)。
    if (m_handle.IsValid()) {
        resources.Release(m_handle);
    }
    // 新しい条件でレンダーターゲットを作り、今のサイズと設定を覚える。次回の比較に使う。
    m_handle = resources.RenderTargets().Create(width, height, desc, where);
    m_width  = width;
    m_height = height;
    m_desc   = desc;
    return true;
}

// 持っているレンダーターゲットを解放して空の状態に戻す。シーン終了や管理の破棄の前に持ち主が呼ぶ。
void SizedRenderTarget::Release(ResourceManager& resources)
{
    if (m_handle.IsValid()) {
        resources.Release(m_handle);
    }
    m_handle = {};
    m_width = m_height = 0;
}

} // namespace fbzz::renderer
