/// @file    ScriptAssetRef.hpp
/// @brief   Script SerializeField向けのGUID付き型安全Asset参照。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma once
#include <Engine/Api.hpp>

#include <string>
#include <string_view>

namespace fbzz::scene {

/// @brief 音声クリップとして選べる拡張子。 `.synth` は手続き効果音の定義で、AudioManager が読み込み時に合成するため再生側は他のクリップと区別しない。
/// @note Editor のアセットピッカー (widgets::kAudioClipAssetFilter) と音声フィールドの SetFileExtensions が同じ集合を指す必要があるため Engine 側に置く。
inline constexpr const char* kAudioClipExtensions = ".wav,.mp3,.ogg,.flac,.synth";

enum class ScriptAssetType {
    Material,
    Texture,
    Sprite,
    AudioClip,
    AnimationClip,
    Scene,
    Shader,
    VFX, ///< @note `.vfx` Graph を SerializeField へ型安全に保持する。
};

/// @brief GUID を正本、path を Editor 表示と未登録 Asset 用 fallback として保持する。
/// @note ファイル移動後も参照を維持しつつ、AssetDatabase 未初期化の standalone 実行にも耐える。
struct ScriptAssetReference {
    std::string guid; ///< アセットを改名・移動後も識別する GUID。
    std::string path; ///< アセットを参照する保存パス。

    /// @brief パスを設定し、AssetDatabase から GUID を引き直す。
    /// @param[in] assetPath アセットのパス。区切りは正規化する。Sprite 参照は元画像の GUID を引く。
    FBZZ_ENGINE_API void SetPath(std::string_view assetPath);
    /// @brief GUID とパスを空にする。
    FBZZ_ENGINE_API void Clear();
    /// @brief 参照が指すパスを返す。GUID が解決できればそのパス、できなければ保存パスを返す。
    [[nodiscard]] FBZZ_ENGINE_API std::string ResolvePath() const;
    /// @brief GUID かパスのどちらかを持つか。
    [[nodiscard]] FBZZ_ENGINE_API bool IsValid() const;
};

template<ScriptAssetType TypeValue>
struct ScriptAssetRef {
    static constexpr ScriptAssetType ASSET_TYPE = TypeValue; ///< この参照型が受け付けるアセットの種類。

    ScriptAssetReference reference; ///< 型に対応するアセットの GUID とパス。

    ScriptAssetRef() = default;
    /// @brief パスから参照を作る。
    /// @param[in] assetPath アセットのパス。
    explicit ScriptAssetRef(std::string_view assetPath) { SetPath(assetPath); }

    /// @brief パスを設定する。
    /// @param[in] assetPath アセットのパス。
    void SetPath(std::string_view assetPath) { reference.SetPath(assetPath); }
    /// @brief 参照を空にする。
    void Clear() { reference.Clear(); }
    /// @brief 参照が指すパスを返す。
    [[nodiscard]] std::string ResolvePath() const { return reference.ResolvePath(); }
    /// @brief 参照が設定されているか。
    [[nodiscard]] bool IsValid() const { return reference.IsValid(); }
    explicit operator bool() const { return IsValid(); }
};

using MaterialRef      = ScriptAssetRef<ScriptAssetType::Material>;
using TextureRef       = ScriptAssetRef<ScriptAssetType::Texture>;
using SpriteRef        = ScriptAssetRef<ScriptAssetType::Sprite>;
using AudioClipRef     = ScriptAssetRef<ScriptAssetType::AudioClip>;
using AnimationClipRef = ScriptAssetRef<ScriptAssetType::AnimationClip>;
using SceneRef         = ScriptAssetRef<ScriptAssetType::Scene>;
using ShaderRef        = ScriptAssetRef<ScriptAssetType::Shader>;
using VFXRef           = ScriptAssetRef<ScriptAssetType::VFX>;

} // namespace fbzz::scene
