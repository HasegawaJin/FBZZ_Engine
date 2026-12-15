/// @file    DX12ShaderInternal.hpp
/// @brief   DX12Shader の読み込み・コンパイル・リフレクションが共有する、src 内部だけの関数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <dxcapi.h>

#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::renderer::shader_detail {

/// @brief アセット相対のシェーダーのパスを、ディスク上の実際のファイルの位置へ変換する。
/// @param[in] path アセット相対のパス。
/// @return 解決済みのパス。
std::wstring ResolveShaderPath(const std::string& path);

/// @brief 配布物を更新せずに再コンパイルしたシェーダーを参照する。
/// @param[in] csoPath 同梱されている CSO の論理パス。
/// @return ユーザー専用キャッシュの絶対パス。従来版や Editor では空文字列。
[[nodiscard]] std::string UserShaderCachePath(const std::string& csoPath);

/// @brief DXC のユーティリティーと、必要ならコンパイラー本体を作る。
/// @param[out] utils DXC のユーティリティー (ファイル読み込み・リフレクション)。
/// @param[out] compiler コンパイラー本体を受け取る場所。不要なら nullptr。
/// @return 作れたら true。DXC の DLL を読み込めないときは false。
bool CreateDxcServices(Microsoft::WRL::ComPtr<IDxcUtils>& utils,
                       Microsoft::WRL::ComPtr<IDxcCompiler3>* compiler = nullptr);

/// @brief 保存済みの CSO が、今のコンパイラーと設定で作られたものかを調べる。
/// @param[in] csoPath CSO のパス。隣の .compiler ファイルの署名を読む。
/// @param[in] entry エントリーポイント名。
/// @param[in] profile ターゲットプロファイル (例: ps_6_8)。
/// @return 署名が期待値と同じなら true。
bool HasCompilerSignature(const std::string& csoPath, const char* entry, const char* profile);

/// @brief HLSL を DXC で SM 6.8 の DXIL へコンパイルし、成功したら CSO ファイルへ保存する。
/// @param[in] path HLSL のパス。
/// @param[in] entryPoint エントリーポイント名。
/// @param[in] target ターゲットプロファイル (例: ps_6_8)。
/// @param[in] csoSavePath 保存先の CSO のパス。空なら保存しない。
/// @return DXIL のバイト列。失敗したら空の配列。
std::vector<uint8_t> CompileShader(const std::string& path, const char* entryPoint, const char* target,
                                   const std::string& csoSavePath);

} // namespace fbzz::renderer::shader_detail
