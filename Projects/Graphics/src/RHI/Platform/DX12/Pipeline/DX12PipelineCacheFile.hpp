/// @file    DX12PipelineCacheFile.hpp
/// @brief   作った Graphics PSO の鍵とシェーダーの中身をディスクへ残し、次の起動で読み戻す形式。
/// @author  Hasegawa Jin
/// @date    2026-12-10
///
/// @note 残すのは PSO の作り方 (シェーダーのバイトコードと描画状態) だけで、ドライバーがコンパイルした PSO そのものではない。
/// @note 次の起動ではワーカーがこの記録から PSO を作り直す。ドライバーや GPU が変わっても使える。流れは Docs/design/graphics-library.md 6.1.2。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/pipelines-and-shaders-with-directx-12 (PSO の作成) ドライバーのコンパイル結果 (CachedPSO) はドライバー・GPU に縛られるため残さない。
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/State/RenderState.hpp>
#include <cstdint>
#include <d3d12.h>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class DX12Shader;

/// @brief PSO の作成に要るシェーダーの中身の複製。ワーカーで作る間やディスクへ残す間にシェーダーが差し替わっても壊れないよう、値で持つ。
/// @note 入力レイアウトの意味名は文字列だけを持ち、作成の直前に D3D12_INPUT_ELEMENT_DESC へ指し直す (移動で文字列の位置が変わるため)。
struct DX12ShaderSnapshot {
    std::string path; ///< ログに出すシェーダーのパス。
    std::vector<uint8_t> vertex; ///< 頂点シェーダーのバイトコード。メッシュシェーダー経路では空。
    std::vector<uint8_t> pixel; ///< ピクセルシェーダーのバイトコード。深度だけの描画では空のことがある。
    std::vector<uint8_t> mesh; ///< メッシュシェーダーのバイトコード。通常の経路では空。
    std::vector<std::string> semanticNames; ///< 入力レイアウトの要素ごとの意味名。
    std::vector<D3D12_INPUT_ELEMENT_DESC> inputLayout; ///< 入力レイアウト。SemanticName は使う直前に semanticNames から指し直す。

    /// @brief シェーダーから作成に要る中身を複製する。
    [[nodiscard]] FBZZ_GRAPHICS_API static DX12ShaderSnapshot From(const DX12Shader& shader);
};

/// @brief ディスクへ残す PSO 1 件の鍵。シェーダーは中身のハッシュ (DX12Shader::GetContentHash) で指す。
struct DX12PersistedPipeline {
    uint64_t shaderHash = 0; ///< シェーダーの中身のハッシュ。DX12PipelineCacheFile::shaders の鍵。
    PipelineStateDesc state{}; ///< ラスタライザー・ブレンド・深度・深度バイアス・ステンシル。
    PrimitiveTopology topology = PrimitiveTopology::TRIANGLE_LIST; ///< 頂点列の組み立て方式。
    DXGI_FORMAT renderTargetFormat = DXGI_FORMAT_UNKNOWN; ///< カラー出力の形式。
    uint32_t renderTargetCount = 0; ///< 同時に書くカラー出力の数。
    bool reversedZ = false; ///< 束縛先の深度が Reversed-Z か。
    bool withStencil = false; ///< 束縛先の DSV が S8 を持つか。
    bool meshShader = false; ///< メッシュシェーダー経路の PSO か。
    uint32_t unusedSessions = 0; ///< 続けて使われなかった起動の回数。上限を超えたら残さない。
};

/// @brief ディスクの PSO 記録の中身。
struct DX12PipelineCacheFile {
    /// @brief 形式の版。並びやルートシグネチャの約束を変えたら上げる。違う版のファイルは読まずに捨てる。
    static constexpr uint32_t FORMAT_VERSION = 1;
    /// @brief 続けて使われなかった起動がこの回数を超えた PSO は残さない。消えたシェーダーの記録が溜まり続けないようにする。
    static constexpr uint32_t MAX_UNUSED_SESSIONS = 8;

    bool bindlessEnabled = false; ///< 作ったときのルートシグネチャが bindless 用か。今のデバイスと違えば読まない。
    std::unordered_map<uint64_t, DX12ShaderSnapshot> shaders; ///< 中身のハッシュからシェーダーの中身。
    std::vector<DX12PersistedPipeline> pipelines; ///< PSO の鍵。

    /// @brief ファイルへ書く。親フォルダーが無ければ作る。一時ファイルへ書いてから置き換えるので、途中で落ちても古いファイルは残る。
    /// @param[in] path 書き先。
    /// @return 書けたら true。
    [[nodiscard]] FBZZ_GRAPHICS_API bool Write(const std::filesystem::path& path) const;
    /// @brief ファイルを読む。
    /// @param[in] path 読むファイル。
    /// @param[in] bindlessEnabled 今のデバイスのルートシグネチャが bindless 用か。
    /// @return 読めた中身。ファイルが無い・壊れている・版やルートシグネチャが違うときは nullopt。
    [[nodiscard]] FBZZ_GRAPHICS_API static std::optional<DX12PipelineCacheFile> Read(const std::filesystem::path& path,
                                                                                     bool bindlessEnabled);
};

} // namespace fbzz::renderer
