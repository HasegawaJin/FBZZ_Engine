/// @file    AssetPathService.cpp
/// @brief   アセットパス解決の差し込み口と、未登録時の素通し実装。
/// @author  Hasegawa Jin
/// @date    2026-09-03
#include <Graphics/RHI/Resources/AssetPathService.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>

namespace fbzz::renderer {

namespace {

/// @note 登録側 (AssetManager.cpp) は静的初期化で呼ぶ。名前空間スコープの変数にすると
/// @note 翻訳単位間の初期化順が未規定で、登録済みの値を空で上書きしうる。
// 描画側が「アセットの場所や設定を調べる関数」を取り出すための窓口。
// 関数内 static にしてあるので、初めて呼ばれた時点で 1 度だけ作られ、以後は同じものを返す。
AssetPathService& Service()
{
    static AssetPathService service{};
    return service;
}

} // namespace

// アセット管理側が用意した調べ方の関数群を登録する。起動の早い段階で 1 度呼ばれる想定。
// 描画側はアセット管理を直接知らなくても、この窓口越しにパスなどを解決できる。
void SetAssetPathService(const AssetPathService& service)
{
    Service() = service;
}

// テクスチャの元ファイルに対する、ミップ (縮小画像の連なり) の生成設定を調べる。
// 関数が未登録なら、既定値の設定を返す。
TextureMipSettings ResolveTextureMipSettings(std::string_view sourcePath)
{
    const auto& service = Service();
    return service.resolveTextureMipSettings ? service.resolveTextureMipSettings(sourcePath) : TextureMipSettings{};
}

// シェーダーの参照名から、そのシェーダーが必要とする機能の一覧を調べる。
// 関数が未登録なら、何も要求しない既定値を返す。
ShaderCapabilities ResolveShaderCapabilities(std::string_view reference)
{
    const auto& service = Service();
    return service.resolveShaderCapabilities ? service.resolveShaderCapabilities(reference) : ShaderCapabilities{};
}

// アセットのパス (プロジェクト内の相対表記など) を、実際に開けるパスへ変換する。
// 関数が未登録なら、渡されたパスをそのまま返す。
std::string ResolveAssetPath(const std::string& path)
{
    const auto& service = Service();
    return service.resolveAssetPath ? service.resolveAssetPath(path) : path;
}

// テクスチャのパスから、読み込むべき元画像のパスを調べて outSourcePath に入れる。見つからなければ false。
// 関数が未登録なら、渡されたパスをそのまま元画像として扱い、成功 (true) を返す。
bool ResolveTextureSource(std::string_view texturePath, std::string& outSourcePath)
{
    const auto& service = Service();
    if (service.resolveTextureSource) {
        return service.resolveTextureSource(texturePath, outSourcePath);
    }
    outSourcePath.assign(texturePath);
    return true;
}

// テクスチャの参照名を、キャッシュで使う正規化済みの名前に変換する。
// 同じ画像を別の書き方で指しても同じキーになり、二重に読み込まないために使う。
// 関数が未登録なら、参照名をそのまま返す。
std::string NormalizeTextureKey(std::string_view reference)
{
    const auto& service = Service();
    std::string key;
    if (service.normalizeTextureKey) {
        service.normalizeTextureKey(reference, key);
        return key;
    }
    key.assign(reference);
    return key;
}

} // namespace fbzz::renderer
