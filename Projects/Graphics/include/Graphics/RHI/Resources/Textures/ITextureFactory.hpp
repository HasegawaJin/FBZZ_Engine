/// @file    ITextureFactory.hpp
/// @brief   テクスチャの生成と、非同期転送の完了判定を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を資源の種類ごとに分けた 1 つ。生成の入口 (CreateNative*) は TextureStore と RenderTargetStore だけが呼べるよう非公開にしてある。
#pragma once
#include "Graphics/RHI/Resources/Format.hpp"
#include "Graphics/RHI/Resources/ResourceHeap.hpp"
#include "Graphics/RHI/Resources/Textures/IRenderTarget.hpp"
#include "Graphics/RHI/Resources/Textures/ITexture.hpp"
#include "Graphics/RHI/Resources/Textures/UploadStatus.hpp"
#include <cstdint>
#include <memory>
#include <string>

namespace fbzz::renderer {

/// @note RenderTarget 内部 SRV のどちらを TextureTag 化するかを表す。
/// @note bool 引数では Color / Depth の意味が呼び出し側から読めず、誤指定に気づきにくいため。
enum class RenderTargetTextureKind : uint8_t {
    Color,
    Depth,
};

/// @brief GPU メモリの確保と画素のコピーだけを終えた、まだ描画に使えないテクスチャ。中身は、作った描画器だけが知る。
/// @note GPU へ何も投入していないので、テクスチャにしないまま、どのスレッドで捨ててもよい。
class IStagedTexture {
public:
    virtual ~IStagedTexture() = default;
};

class ITextureFactory {
public:
    virtual ~ITextureFactory() = default;

private:
    /// @note 生成の入口は、実体を作って登録簿へ載せる種類ごとの窓口 (TextureStore・RenderTargetStore) だけが呼べる。
    friend class TextureStore;
    friend class RenderTargetStore;
    friend class ThreadedRendererResources;
    friend struct RendererInterfaceProbe; ///< 表の各行がこのインターフェースの宣言であることを確かめるテスト用。

    virtual std::unique_ptr<ITexture> CreateNativeTexture(const std::string& path) = 0;
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromData(const uint8_t* rgba, uint32_t width, uint32_t height) = 0;
    /// @note CPU で焼いたミップ連鎖からテクスチャを作る。未対応バックエンドは nullptr を返してよい。
    /// @note 引数は 0 段目から順に並んだミップ列 (各段は隙間なく詰めた画素、形式は TextureMipData::format)。ドライバの自動生成に
    /// @note       任せないのは、勾配を格納したテクスチャのように «どう縮小すれば正しいか» を呼び出し側
    /// @note       しか知らない場合があるため。
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromDataMips(
        const TextureMipData*, uint32_t) { return nullptr; }
    /// @note CreateNativeTextureFromDataMips の待たない版。転送を投入して戻る。
    /// @param[out] outUploadToken 転送完了の判定に IsUploadComplete へ渡す値。0 は完了済み。
    /// @note mips は戻った時点で手放してよい (転送元は内部の upload メモリへ複製済み)。
    /// @note 既定は同期版へ倒す。非同期転送を持たないバックエンドもそのまま動く。
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromDataMipsAsync(
        const TextureMipData* mips, uint32_t mipCount, uint64_t& outUploadToken)
    {
        outUploadToken = 0;
        return CreateNativeTextureFromDataMips(mips, mipCount);
    }
    /// @brief CreateNativeTextureFromDataMipsAsync を、StageNativeTexture と CreateNativeTextureFromStaged の 2 段に分けられるか。
    /// @note 描画器を作った後は変わらない。
    [[nodiscard]] virtual bool CanStageTextures() const { return false; }
    /// @brief 非同期転送のうち、GPU メモリの確保と画素のコピーだけを先に済ませる。
    /// @param[in] mips 0 段目から順。戻った時点で手放してよい。
    /// @return 下準備を終えた実体。失敗したら nullptr で、CreateNativeTextureFromDataMipsAsync を使う。
    /// @note どのスレッドから呼んでもよい。大きな画像の確保は OS のメモリ管理を 10 ms 以上待つことがあるので、描画スレッドの外で呼ぶ。
    virtual std::unique_ptr<IStagedTexture> StageNativeTexture(const TextureMipData* /*mips*/, uint32_t /*mipCount*/) { return nullptr; }
    /// @brief 下準備を終えたテクスチャの転送を投入し、テクスチャにする。
    /// @param[in,out] staged 同じ描画器の StageNativeTexture が返した実体。中身を引き取る。
    /// @param[out] outUploadToken CreateNativeTextureFromDataMipsAsync と同じ、転送完了の判定に使う値。
    /// @return 作ったテクスチャ。投入できなければ nullptr。
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromStaged(IStagedTexture& /*staged*/, uint64_t& outUploadToken)
    {
        outUploadToken = 0;
        return nullptr;
    }
    /// @note 非同期転送が GPU 上で完了したか。CPU は待たない。
    virtual bool IsUploadComplete(uint64_t) const { return true; }
    /// @brief 同期バックエンドは即時完了。非同期バックエンドはデバイス削除などの失敗も返す。
    virtual UploadStatus GetUploadStatus(uint64_t token) const
    {
        return IsUploadComplete(token) ? UploadStatus::COMPLETE : UploadStatus::PENDING;
    }
    virtual std::unique_ptr<ITexture> CreateNativeTexture3DFromData(
        const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t depth) = 0;
    virtual std::unique_ptr<ITexture> CreateNativeTextureFromRenderTarget(
        IRenderTarget& rt,
        uint32_t index,
        RenderTargetTextureKind kind) = 0;
    /// @note キューブマップ RT の TextureCube SRV を ITexture 化する (TextureTag として束縛可能にする)。
    virtual std::unique_ptr<ITexture> CreateNativeCubeTextureFromRenderTarget(IRenderTarget&) { return nullptr; }
    virtual std::unique_ptr<ITexture> CreateNativeComputeTexture(uint32_t width, uint32_t height) = 0;
    /// @note ヒープの offset へ GPU が書くテクスチャを置く。作った直後は «未活性» で、最初に使う前に領域の切り替え (IRenderGraphCommands::SubmitGraphBarriers の ALIASING) が要る。既定は通常の確保に倒れる。
    virtual std::unique_ptr<ITexture> CreateNativePlacedComputeTexture(uint32_t width, uint32_t height,
                                                                        IResourceHeap&, uint64_t)
    {
        return CreateNativeComputeTexture(width, height);
    }
    /// @note GPU が書くテクスチャをヒープへ置くのに要る大きさと位置の単位を答える。sizeBytes が 0 なら答えられない。
    [[nodiscard]] virtual PlacedAllocationInfo QueryNativeComputeTextureAllocation(uint32_t, uint32_t) const
    {
        return {};
    }
    /// @note CS が RWTexture3D として書き、後段が Texture3D として読むボリューム (フロクセル霧)。
    /// @note 未対応バックエンドは nullptr を返してよい。呼び出し側は機能そのものを落とすこと。
    virtual std::unique_ptr<ITexture> CreateNativeComputeTexture3D(
        uint32_t, uint32_t, uint32_t) { return nullptr; }
    /// @note CPU から矩形単位で書き換えられるテクスチャ。ITexture::UpdateRegion と対で使う。
    /// @note 描画スレッドの外で作る間は命令を記録できないので、中身は不定のままでよい。作った窓口が、登録した後に ITexture::ClearDynamicContents で 0 にする。
    /// @note フォントの動的アトラス (使われたグリフだけを実行時にラスタライズして貼る) が要求する。
    /// @note       Immutable な CreateNativeTextureFromData だと 1 グリフ増えるたびに全体を作り直し
    /// @note       ハンドルも毎回変わる。未対応バックエンドは nullptr でよい (呼び出し側は静的アトラスへ縮退)。
    virtual std::unique_ptr<ITexture> CreateNativeDynamicTexture(
        uint32_t, uint32_t, DynamicTextureFormat) { return nullptr; }
};

} // namespace fbzz::renderer
