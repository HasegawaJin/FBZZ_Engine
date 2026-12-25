/// @file    ModelAssetImporter.hpp
/// @brief   .fzasset バイナリ → ModelAsset ローダー。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Asset/Import/IAssetImporter.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace fbzz::asset {

struct BinaryReader;

/// @brief モデルの LOD 1 段の、サブメッシュごとの三角形数。
struct ModelLodTriangles {
    std::vector<uint32_t> submeshes; ///< サブメッシュの添字順に並べた三角形数。
};

class ModelAssetImporter final : public IAssetImporter<ModelAsset> {
public:
    [[nodiscard]] FBZZ_ENGINE_API std::unique_ptr<ModelAsset> Import(
        const std::string&         absPath,
        renderer::ResourceManager* resources) override;

    /// @brief firstResidentLod より高品質な LOD のメッシュ本体を読まずに取り込む (部分 I/O)。
    /// @param[in] firstResidentLod 最低品質の LOD で頭打ちにする。読まなかった LOD は submesh の枠と名前だけ持つ。
    /// @param[out] outBytesRead 実際にディスクから読んだバイト数 (null 可)。
    /// @note .fzasset は submesh ヘッダーが頂点数・インデックス数・モーフ数を持つので、索引が無くても
    /// @note 本体の大きさが決まり、読まない LOD はシークで飛ばせる。
    [[nodiscard]] FBZZ_ENGINE_API std::unique_ptr<ModelAsset> ImportPartial(
        const std::string&         absPath,
        renderer::ResourceManager* resources,
        uint32_t                   firstResidentLod,
        uint64_t*                  outBytesRead = nullptr);

    /// @brief メッシュ本体を読まずに、LOD とサブメッシュごとの三角形数だけを調べる。
    /// @param[in] absPath .fzasset の絶対パス。
    /// @param[out] outLods LOD ごとの三角形数。0 番が最も細かい。失敗時は空になる。
    /// @return 読めない、または対応していない版なら false。
    [[nodiscard]] FBZZ_ENGINE_API static bool ReadTriangleCounts(
        const std::string&              absPath,
        std::vector<ModelLodTriangles>& outLods);

private:
    [[nodiscard]] FBZZ_ENGINE_API static std::unique_ptr<ModelAsset> ImportFromReader(
        BinaryReader& reader, const std::string& absPath,
        renderer::ResourceManager* resources, uint32_t firstResidentLod);
};

} // namespace fbzz::asset
