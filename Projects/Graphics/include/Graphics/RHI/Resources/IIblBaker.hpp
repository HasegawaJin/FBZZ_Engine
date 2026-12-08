/// @file    IIblBaker.hpp
/// @brief   IBL ベイク処理の抽象インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-06-23
/// @note HDRI float ピクセルデータを受け取り、4 枚の DDS ファイルを outputDir に GPU Compute
/// @note       Shader で生成する。Runtime は生成済み DDS を Textures().Load で読むだけ。
/// @note IRenderer::CreateIblBaker(compiledShadersDir) でバックエンド実装を得る。
/// @note       compiledShadersDir は選択したバックエンドのコンパイル済みシェーダーディレクトリ。
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace fbzz::renderer {

/// @brief ベイクの入力パラメーター。
struct IblBakeInput {
    /// @brief RGBA float ピクセル配列 (stb_image stbi_loadf / TinyEXR LoadEXR の出力をそのまま渡す)。
    const float* pixels    = nullptr;
    uint32_t     equirectW = 0;  ///< 正距円筒図の幅 [px]。
    uint32_t     equirectH = 0;  ///< 正距円筒図の高さ [px]。

    /// @name 出力品質設定
    /// @{
    uint32_t envCubemapSize      = 2048; ///< Environment Cubemap の 1 辺 (px)
    uint32_t irradianceSize      = 32;   ///< Irradiance Cubemap の 1 辺 (px) — 32 で十分
    uint32_t prefilteredSize     = 512;  ///< Prefiltered Cubemap mip0 の 1 辺 (px)
    uint32_t prefilteredMipCount = 5;    ///< Prefiltered mip 数 (roughness 0→1 を均等分割)
    uint32_t sampleCount         = 1024; ///< PrefilteredEnvMap.cs の GGX IS サンプル数
    uint32_t brdfLutSize         = 256;  ///< BRDF LUT の 1 辺 (px)
    /// @}

    /// @brief コンパイル済みシェーダー (.cso) ディレクトリの絶対パス。
    /// @note DX12 の例: "C:/proj/Assets/Shaders/compiled_dx12/"
    std::string compiledShadersDir;

    /// @note ベイクの作業スレッドから進捗率 0..100 を通知する。出力開始前に false を返すと中止する。
    std::function<bool(int)> reportProgress;
};

/// @brief ベイク結果。生成された DDS ファイルの絶対パス。
struct IblBakeOutput {
    std::string envCubemapPath;     ///< *_env.dds
    std::string irradiancePath;     ///< *_irr.dds
    std::string prefilteredPath;    ///< *_prefilter.dds
    std::string brdfLutPath;        ///< *_brdf.dds
    uint32_t    prefilteredMipCount = 0;  ///< 出力したプリフィルターマップの mip 数。
};

/// @brief IBL ベイク処理の抽象インターフェース。具象実装は IRenderer::CreateIblBaker() が生成する。
class IIblBaker {
public:
    virtual ~IIblBaker() = default;

    /// @brief HDRI → DDS × 4 のベイク処理。
    /// @param[in] outputDir DDS ファイルを書き出すディレクトリ (存在しない場合は生成する)。
    /// @param[in] baseName ファイル名の共通プレフィックス (例: "sky" → sky_env.dds 等)。
    /// @return 失敗時は false。例外は投げない。
    /// @note 1 インスタンスをワーカースレッドに移して実行できる。並行して同じインスタンスを呼ばない。
    [[nodiscard]] virtual bool Bake(
        const IblBakeInput& input,
        const std::string&  outputDir,
        const std::string&  baseName,
        IblBakeOutput&      output) = 0;
};

} // namespace fbzz::renderer
