/// @file    ShaderLibrary.hpp
/// @brief   シェーダーの窓口: パスからの読み込み、再読み込み、能力の照会、エラー材質。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ResourceManager が 1 つだけ持ち、`resources.Shaders()` で引く。実体は登録簿 (ResourceRegistry) のプールが単独所有する。
/// @note パス → ハンドルの表と能力表は、シェーダーの返却と同時に掃除するため登録簿が持つ。ここはそれを書く唯一の窓口。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Shaders/ShaderCapabilities.hpp>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace fbzz::renderer {

class Material;
class ResourceManager;
class ResourceRegistry;

/// @brief シェーダーの読み込み・再読み込み・能力を扱う窓口。
class ShaderLibrary {
public:
    /// @param[in] manager この窓口を持つ ResourceManager。構築中でもよい。
    FBZZ_GRAPHICS_API explicit ShaderLibrary(ResourceManager& manager);
    /// @note エラー材質 (unique_ptr<Material>) の破棄に Material の定義が要るため、実装側で定義する。
    FBZZ_GRAPHICS_API ~ShaderLibrary();
    ShaderLibrary(const ShaderLibrary&) = delete;
    ShaderLibrary& operator=(const ShaderLibrary&) = delete;

    /// @brief パス (または guid: 参照) からシェーダーを読み込む。同じパスはキャッシュしたハンドルを返す。
    /// @return 失敗は無効ハンドル。
    FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> Load(std::string_view path);
    /// @brief シーンの材質・描画効果に貸し出す。通常の Load でも使うものは管理器の寿命まで維持する。
    /// @param[in] path パスまたは GUID。失敗時は無効ハンドル。
    FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> LoadForScene(std::string_view path);
    /// @brief 使わない機能の計算を省いた版のシェーダーを読み込む。
    /// @param[in] reduced 省いた版のパス。機能を切るマクロを定義して、元のシェーダーを include するファイル。
    /// @param[in] original 元のシェーダーのパス。
    /// @return 省いた版。読めないか、プロジェクトが元のシェーダーだけを置き換えているときは、元のシェーダー。
    /// @note SDK の省いた版が include するのは SDK の元のシェーダーなので、そのまま使うとプロジェクトの置き換えが効かなくなる。
    FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> LoadReduced(std::string_view reduced, std::string_view original);
    /// @brief 読み込み済みのシェーダーを、読み込んだときと同じ書き方のパス (または guid: 参照) から引く。
    /// @return まだ読み込んでいなければ無効ハンドル。読み込みも、ファイルの確認もしない。
    [[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> Find(std::string_view path) const;
    /// @brief 一時シーンのために新設したシェーダーの記録を始める。
    FBZZ_GRAPHICS_API void BeginTransientScene();
    /// @brief 描画とシーン破棄が済んだ後、一時シーンだけが使ったシェーダーを返す。
    FBZZ_GRAPHICS_API void EndTransientScene();
    /// @return Manager が所有するマゼンタ材質。バックエンドが診断シェーダーを生成できなければ nullptr。
    /// @note 外部アセットを読まない。Reset 後も次回取得で再生成する。呼び手は内容を変更しない。
    FBZZ_GRAPHICS_API Material* GetErrorMaterial(bool skinned);
    /// @note 成功した Load / Reload と同じ版の能力を返す。失敗した Reload は旧能力を保持する。
    [[nodiscard]] FBZZ_GRAPHICS_API ShaderCapabilities GetCapabilities(ResourceHandle<ShaderTag> handle) const;

    /// @note レンダースレッドのフレーム外で呼ぶ。失敗時は旧実体とハンドルを保持する。
    FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> Reload(std::string_view path);
    /// @note 全候補を生成してから一括で差し替える。失敗時は旧状態を保持して false。
    /// @note レンダースレッドのフレーム外で呼ぶ。
    FBZZ_GRAPHICS_API bool ReloadAll();
    /// @brief 再読み込みの成功で進む版。シェーダーに依存する描画状態を更新する判断に使う。
    [[nodiscard]] uint64_t Version() const { return m_shaderVersion; }

private:
    /// @brief キャッシュを共有し、通常の取得を受けたハンドルは回収候補から外す。
    ResourceHandle<ShaderTag> LoadCached(std::string_view path, bool sceneOnly);
    std::vector<ResourceHandle<ShaderTag>> m_transientShaders; ///< 一時シーンで初めて作り、通常の取得を受けていないシェーダー。
    bool m_transientScene = false; ///< シーン用シェーダーの回収候補を記録中か。
    ResourceRegistry& m_registry; ///< シェーダーのプール・パスキャッシュ・能力表と renderer を持つ登録簿。
    std::unique_ptr<Material> m_surfaceErrorMaterial; ///< 通常メッシュ用のエラー材質。必要になったとき作る。
    std::unique_ptr<Material> m_skinnedErrorMaterial; ///< スキニングメッシュ用のエラー材質。必要になったとき作る。
    uint64_t m_shaderVersion = 1; ///< 再読み込みの成功を利用側へ伝える版。
};

} // namespace fbzz::renderer
