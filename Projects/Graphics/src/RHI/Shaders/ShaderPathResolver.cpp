/// @file    ShaderPathResolver.cpp
/// @brief   プロジェクトを知らないシェーダーパス解決。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
namespace fbzz::renderer {
// シェーダーファイルの場所を差し替えるための関数。未設定 (nullptr) なら渡されたパスをそのまま使う。
namespace { ShaderPathResolver g_resolver = nullptr; }
// パス解決関数を登録する。起動時にエディターやゲーム側が、シェーダーの置き場所に合わせて呼ぶ想定。
// nullptr を渡すと登録を解除して、既定の動作 (パスをそのまま使う) に戻る。
void SetShaderPathResolver(ShaderPathResolver resolver)
{
    g_resolver = resolver;
}
// シェーダーのコンパイル時に、要求されたパスを実際に開くパスへ変換する。
// 解決関数が登録されていればそれに任せ、無ければ要求されたパスをそのまま返す。
std::filesystem::path ResolveShaderFilePath(const std::filesystem::path& requested)
{
    return g_resolver ? g_resolver(requested) : requested;
}
}
