/// @file    OwnedResource.cpp
/// @brief   所有ハンドルを現在の Active ではなく作成元の Manager へ返す。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#include <Graphics/RHI/Resources/OwnedResource.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
namespace fbzz::renderer {
namespace {
// ハンドルから持ち主 (リソース管理) を探し、そのリソースを解放する共通処理。
// ハンドルは「どの管理が作ったか」を覚えているので、呼び出し側は管理を知らなくても解放できる。
// 無効なハンドルや、すでに持ち主がいなくなったハンドルは何もしない。
template<class Tag>
void ReleaseOwner(ResourceHandle<Tag> handle)
{
    if (handle.IsValid()) {
        if (auto* owner = ResourceLifetime::FindOwner(handle.owner)) {
            owner->Release(handle);
        }
    }
}
} // namespace
// 以下の ReleaseOwnedResource は、リソースの種類 (タグ) ごとのオーバーロード。
// 所有権付きハンドル (OwnedResource) のデストラクターから呼ばれ、種類に関係なく同じ手順で解放する。
// テクスチャを解放する。
void ReleaseOwnedResource(ResourceHandle<TextureTag> handle)
{
    ReleaseOwner(handle);
}
void ReleaseOwnedResource(ResourceHandle<BufferTag> handle)
{
    ReleaseOwner(handle);
}
void ReleaseOwnedResource(ResourceHandle<ConstantBufferTag> handle)
{
    ReleaseOwner(handle);
}
void ReleaseOwnedResource(ResourceHandle<StructuredBufferTag> handle)
{
    ReleaseOwner(handle);
}
void ReleaseOwnedResource(ResourceHandle<RenderTargetTag> handle)
{
    ReleaseOwner(handle);
}
void ReleaseOwnedResource(ResourceHandle<PipelineStateTag> handle)
{
    ReleaseOwner(handle);
}
} // namespace fbzz::renderer
