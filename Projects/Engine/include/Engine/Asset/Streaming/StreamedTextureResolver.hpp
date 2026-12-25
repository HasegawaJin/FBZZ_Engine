/// @file    StreamedTextureResolver.hpp
/// @brief   描画側が毎フレーム引くテクスチャ参照を、AssetStreamer の利用権へ結ぶ解決口。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Streaming/AssetStreaming.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace fbzz::renderer { class ResourceManager; }

namespace fbzz::asset {

struct TextureAsset;

/// @brief テクスチャ参照の文字列と、そのハッシュ。同じ参照を毎フレーム引く側がハッシュを持ち越し、長いパスを計算し直さないために使う。
/// @note 文字列を所有しない。引き終わるまで残る文字列を渡すこと。
struct TextureReferenceKey {
    std::string_view text; ///< 参照 (パス・guid 参照・Sprite 参照)。
    std::size_t hash = 0; ///< text のハッシュ。

    explicit TextureReferenceKey(std::string_view reference)
        : TextureReferenceKey(reference, std::hash<std::string_view>{}(reference)) {}
    /// @param[in] reference 参照の文字列。
    /// @param[in] knownHash 同じ文字列から作った TextureReferenceKey の hash。
    TextureReferenceKey(std::string_view reference, std::size_t knownHash) : text(reference), hash(knownHash) {}

    friend bool operator==(const TextureReferenceKey& key, std::string_view reference) { return key.text == reference; }
};

/// @brief 参照ごとに利用権を 1 つ持ち、使われなくなったら手放す。
/// @note 描画側は毎フレーム Resolve を呼ぶだけ。手放した後の解放は AssetStreamer の猶予と予算が決める。
/// @note メインスレッド専用。
/// @see Docs/design/asset-streaming.md «常駐予算とストリーミング»
class StreamedTextureResolver {
public:
    /// @brief 未完成のテクスチャを引かれたときの振る舞い。
    enum class MissPolicy : std::uint8_t {
        /// @note その場で同期ロードして返す。ロード画面など、待機を許可する場面で明示的に選ぶ。
        Synchronous,
        /// @note 未完成なら共有の白テクスチャを返し、完成したフレームから実体へ切り替える。
        Placeholder,
    };

    [[nodiscard]] FBZZ_ENGINE_API static StreamedTextureResolver& Engine();

    /// @brief 参照 (パス・guid 参照・Sprite 参照) の GPU 実体を返す。
    /// @param[in] screenPixels このテクスチャを貼って描く物体の画面上の直径 [px]。0 以下は «不明» (最高品質を保つ)。
    /// @return 非同期経路が未完成なら代替テクスチャを返す。同期ロードは MissPolicy::Synchronous のみ行う。
    [[nodiscard]] FBZZ_ENGINE_API renderer::ResourceHandle<renderer::TextureTag> ResolveGpu(
        renderer::ResourceManager& resources, std::string_view reference, float screenPixels = 0.0f);
    /// @brief ハッシュが分かっている参照の GPU 実体を返す。扱いは、文字列を渡す ResolveGpu と同じ。
    [[nodiscard]] FBZZ_ENGINE_API renderer::ResourceHandle<renderer::TextureTag> ResolveGpu(
        renderer::ResourceManager& resources, const TextureReferenceKey& reference, float screenPixels = 0.0f);

    /// @brief 画面上の大きさから品質段を決める。テクスチャの長辺が画面の何倍かを 2 の対数で段にし、1 段の余裕を残す。
    /// @return 0 (最高品質) 以上 lowest 以下。screenPixels が 0 以下なら 0。
    [[nodiscard]] FBZZ_ENGINE_API static AssetQuality QualityForScreenSize(uint32_t textureWidth, uint32_t textureHeight,
                                                           float screenPixels, AssetQuality lowest);

    /// @brief 公開済みの TextureAsset。未完成・失敗なら nullptr。元画像寸法 (sourceWidth) を引く用途。
    [[nodiscard]] FBZZ_ENGINE_API const TextureAsset* ResolveAsset(renderer::ResourceManager& resources, std::string_view reference);

    /// @return 公開済みの内容版。利用権を保持できない・未完成なら 0。
    [[nodiscard]] FBZZ_ENGINE_API uint64_t ResolveContentRevision(renderer::ResourceManager& resources, std::string_view reference);

    /// @brief ResolveGpu と同時に元画像の寸法を返す (スプライト矩形の UV 換算用)。
    /// @note 品質段で縮小して常駐していても元の寸法を返す。分からなければ GPU 実体の寸法、それも無ければ 0。
    [[nodiscard]] FBZZ_ENGINE_API renderer::ResourceHandle<renderer::TextureTag> ResolveGpuWithSourceSize(
        renderer::ResourceManager& resources, std::string_view reference,
        uint32_t& outSourceWidth, uint32_t& outSourceHeight);

    /// @brief フレームの終わりに呼ぶ。releaseAfterFrames の間引かれなかった参照の利用権を手放す。
    FBZZ_ENGINE_API void EndFrame();
    /// @brief 今回の描画で参照したうち、最初の GPU 実体の公開を待つ画像の件数を返す。
    /// @note 起動画面の引き渡し判定用。描画記録後、次の EndFrame より前にメインスレッドから呼ぶ。
    [[nodiscard]] FBZZ_ENGINE_API std::size_t PendingTextureCountThisFrame() const;

    /// @brief 編集側の描画利用権と台帳を保護し、一時実行で初めて使う参照の追跡を始める。
    FBZZ_ENGINE_API void BeginTransientSession();
    /// @brief 一時実行側の描画利用権を手放してから、台帳の未使用資産を退役させる。
    /// @note 一時シーンの破棄後、編集シーンの描画再開前にメインスレッドで呼ぶ。
    FBZZ_ENGINE_API void EndTransientSession();

    /// @brief 全利用権を手放す (プロジェクト切り替え)。
    FBZZ_ENGINE_API void Reset();

    void SetMissPolicy(MissPolicy policy) { m_missPolicy = policy; }
    [[nodiscard]] MissPolicy GetMissPolicy() const { return m_missPolicy; }
    void SetReleaseAfterFrames(std::uint32_t frames) { m_releaseAfterFrames = frames; }
    [[nodiscard]] std::size_t HeldCount() const { return m_entries.size(); }

private:
    /// @brief 所有済みのキーと一時的な参照を同じバイト列でハッシュする。
    struct TextureReferenceHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view reference) const noexcept
        {
            return std::hash<std::string_view>{}(reference);
        }
        std::size_t operator()(const TextureReferenceKey& reference) const noexcept { return reference.hash; }
    };

    struct Entry {
        AssetLease<TextureAsset> lease; ///< 対象テクスチャの非同期要求と常駐を保持する利用権。
        std::uint64_t            lastUsedFrame = 0; ///< このテクスチャが最後に描画で要求されたフレーム番号。
        bool                     syncFailed = false; ///< 同期ロードに一度失敗した。非同期の結果を待ち、毎フレーム読み直さない。
        float                    maxScreenPixels = 0.0f; ///< このフレームで引かれた中で最も大きい画面上の直径 [px]。0 は不明。
        bool                     screenSizeKnown = true; ///< 現在の品質要求の根拠となる投影サイズを得られたか。
        AssetQuality             appliedQuality = 0; ///< 台帳の利用権に最後に渡した要求品質段。
        bool transient = false; ///< 一時実行中に初めて取得した描画利用権。
    };

    /// @return 非同期経路で扱えないなら nullptr。
    FBZZ_ENGINE_API Entry* Acquire(const TextureReferenceKey& reference);
    FBZZ_ENGINE_API const TextureAsset* Complete(Entry& entry);

    std::unordered_map<std::string, Entry, TextureReferenceHash, std::equal_to<>> m_entries; ///< テクスチャ参照から常駐要求を引くキャッシュ。
    std::uint64_t m_frame = 0; ///< 利用されていないテクスチャを判定する現在のビュー更新番号。
    bool m_transientSession = false; ///< 編集側の利用権の期限を止め、一時実行側の参照を区別している間は true。
    std::uint32_t m_releaseAfterFrames = 300; ///< 最後の参照後に利用権を維持するフレーム数。
    MissPolicy    m_missPolicy = MissPolicy::Placeholder; ///< 非同期テクスチャを取得できないときの代替表示方式。
};

} // namespace fbzz::asset
