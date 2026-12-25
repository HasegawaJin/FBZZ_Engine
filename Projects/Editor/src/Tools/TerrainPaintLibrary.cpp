/// @file    TerrainPaintLibrary.cpp
/// @brief   専用 Paint 素材を検索・選択し、同じ材質プレビューで作成・編集する。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include "TerrainPaintLibrary.hpp"
#include "TerrainPaintEditing.hpp"
#include "TerrainInstancePaint.hpp"
#include "TerrainTool.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Instances/MeshInstancesAsset.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Scene/Geometry/MeshResolver.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <filesystem>
#include <unordered_map>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {
namespace {

struct PaintForm {
    asset::TerrainPaintAsset value; ///< 編集中のペイントアセット。
    std::vector<asset::InstanceMeshPart> parts{{"", "", 0}}; ///< メッシュのパーツ。
    std::vector<float> heights{0.0f}; ///< 高さ値の配列。
    std::string path, expected, status, importSource; ///< アセットのパス、元のパス、状態メッセージ、取り込み元。
    bool create = true; ///< 新規作成か。false なら既存の更新。
    asset::AssetHandle<asset::TerrainPaintAsset> handle; ///< 編集対象のアセットのハンドル。
};

asset::TerrainPaintAsset* Resolve(const std::string& path)
{
    return asset::AssetManager::Get(asset::AssetManager::Load<asset::TerrainPaintAsset>(path));
}

void LoadForm(PaintForm& form, std::string path, const asset::TerrainPaintAsset& source)
{
    form = {};
    form.value = source;
    form.path = path;
    form.create = false;
    form.parts.assign(source.definition.Parts().begin(), source.definition.Parts().end());
    form.heights.assign(source.definition.LodHeights().begin(), source.definition.LodHeights().end());
    form.expected = TerrainPaintAssetFingerprint(source);
    form.handle = asset::AssetManager::Load<asset::TerrainPaintAsset>(path);
}

void DrawStatus(const std::string& status)
{
    if (!status.empty()) {
        widgets::TextWrapped("%s", loc::RuntimeText(status.c_str()));
    }
}

bool DrawForm(EditorContext& ctx, PaintForm& form, bool modal)
{
    if (!form.create) {
        const auto* live = asset::AssetManager::Get(form.handle);
        auto draft = form.value;
        if (live && TerrainPaintAssetFingerprint(*live) != form.expected
            && draft.definition.Replace(form.parts, form.heights, {}) && TerrainPaintAssetFingerprint(draft) == form.expected) {
            LoadForm(form, form.path, *live);
        }
    }
    widgets::InputString("Name", form.value.name);
    constexpr const char* categories[]{"Grass", "Tree", "Rock", "Other"};
    int category = static_cast<int>(form.value.category);
    if (property::Combo("Category", &category, categories, IM_ARRAYSIZE(categories))) {
        form.value.category = static_cast<asset::TerrainPaintCategory>(category);
    }
    if (form.create) {
        widgets::InputString("Save Path", form.path);
    }
    if (ImGui::CollapsingHeader(LOC("Import Existing Definition"))) {
        property::AssetPathField("Source", form.importSource, ".fzdata,.terrainpaint,.meshinstances", ctx.projectRoot);
        if (ImGui::Button(LOC("Copy Model / Materials / LOD"))) {
            if (const auto* source = asset::ResolveMeshInstanceDefinition(form.importSource)) {
                form.parts.assign(source->Parts().begin(), source->Parts().end());
                form.heights.assign(source->LodHeights().begin(), source->LodHeights().end());
            } else {
                form.status = LOCT("The selected definition could not be loaded.");
            }
        }
    }
    ImGui::SeparatorText(LOC("Model / Materials"));
    for (size_t i = 0; i < form.parts.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::Text(LOCT("Part %zu"), i + 1);
        property::AssetPathField("Mesh", form.parts[i].meshPath, ".fbx,.gltf,.glb,.obj,.mesh,.fzasset", ctx.projectRoot);
        property::AssetPathField("Material", form.parts[i].materialPath, ".mat", ctx.projectRoot);
        int lod = static_cast<int>(form.parts[i].lod);
        if (property::SliderInt("LOD", &lod, 0, static_cast<int>(form.heights.size()) - 1)) {
            form.parts[i].lod = static_cast<uint32_t>(lod);
        }
        property::DragFloat3("Color Multiplier", &form.parts[i].tint.x, 0.01f, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", LOCT("Multiplies the base color of the material for this part only. Use it to match the brightness of a simplified LOD to the detailed one."));
        if (form.parts.size() > 1 && ImGui::SmallButton(LOC("Remove Part"))) {
            form.parts.erase(form.parts.begin() + i);
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
    }
    if (form.parts.size() < 64 && ImGui::Button(LOC("Add Mesh Part"))) {
        form.parts.push_back({"", "", 0});
    }
    if (ImGui::CollapsingHeader(LOC("LOD Thresholds"))) {
        for (size_t i = 0; i < form.heights.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            property::DragFloat("Screen Height", &form.heights[i], 0.01f, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::PopID();
        }
        if (form.heights.size() < 4 && ImGui::SmallButton(LOC("Add LOD"))) {
            if (form.heights.back() == 0.0f) {
                form.heights.back() = form.heights.size() == 1 ? 0.2f : form.heights[form.heights.size() - 2] * 0.5f;
            }
            form.heights.push_back(0.0f);
        }
        if (form.heights.size() > 1) {
            ImGui::SameLine();
            if (ImGui::SmallButton(LOC("Remove Last LOD"))) {
                form.heights.pop_back();
                form.heights.back() = 0.0f;
                for (auto& part : form.parts) {
                    part.lod = std::min(part.lod, static_cast<uint32_t>(form.heights.size() - 1));
                }
            }
        }
    }
    ImGui::SeparatorText(LOC("Placement Defaults"));
    auto& p = form.value.placement;
    property::DragFloat("Spacing [m]", &p.spacing, 0.1f, 0.25f, 10000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    property::SliderFloat("Density", &p.density, 0.0f, 1.0f);
    ImGui::DragFloatRange2(LOC("Scale Range"), &p.minScale, &p.maxScale, 0.01f, 0.01f, 100.0f);
    ImGui::DragFloatRange2(LOC("Yaw [deg]"), &p.minYaw, &p.maxYaw, 1.0f, -360.0f, 360.0f);
    ImGui::DragFloatRange2(LOC("Slope [deg]"), &p.minSlope, &p.maxSlope, 0.5f, 0.0f, 90.0f);
    property::Checkbox("Align to Surface", &p.alignToNormal);
    property::Checkbox("Face Downslope", &p.alignDownslope);
    if (p.alignDownslope) {
        property::SliderFloat("Downslope Jitter [deg]", &p.downslopeJitter, 0.0f, 180.0f);
    }
    property::DragFloat("Embed Depth [m]", &p.embedDepth, 0.01f, 0.0f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    property::DragFloat("Water Clearance [m]", &p.waterClearance, 0.1f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    property::DragFloat("Path Clearance [m]", &p.pathClearance, 0.1f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    asset::TerrainPaintAsset candidate = form.value;
    const bool valid = candidate.definition.Replace(form.parts, form.heights, {}) && asset::ValidateTerrainPaintAsset(candidate);
    if (!valid) {
        widgets::TextWrapped("%s", LOCT("Assign every mesh and material. Each LOD needs a part and descending screen-height thresholds."));
    }
    bool saved = false;
    ImGui::BeginDisabled(!valid);
    if (ImGui::Button(form.create ? LOC("Create Paint Asset") : LOC("Save Paint Asset"))) {
        if (form.create && (form.path.empty() || form.path == "Assets/Terrain/Paint/New Paint.terrainpaint")) {
            form.path = "Assets/Terrain/Paint/" + SanitizeMaterialFileName(candidate.name, 0) + ".terrainpaint";
        }
        auto args = TerrainPaintAssetArguments(form.path, candidate);
        args.Set("expected", form.expected);
        const auto result = InvokeOperator(ctx, form.create ? "terrain.paint_asset.create" : "terrain.paint_asset.save", args);
        form.status = OperatorStatusText(result);
        if (result.ok) {
            form.value = candidate;
            form.expected = TerrainPaintAssetFingerprint(candidate);
            saved = true;
        }
    }
    ImGui::EndDisabled();
    if (!form.create) {
        ImGui::SameLine();
        if (ImGui::Button(LOC("Reload Paint Asset"))) {
            asset::TerrainPaintAsset source;
            if (asset::LoadTerrainPaintAsset(asset::AssetManager::ResolveAssetPath(form.path), source)) {
                LoadForm(form, form.path, source);
            }
        }
    }
    if (modal) {
        ImGui::SameLine();
        if (ImGui::Button(LOC("Close"))) {
            ImGui::CloseCurrentPopup();
        }
    }
    DrawStatus(form.status);
    return saved;
}
} // namespace

namespace {

/// @brief Paint アセット 1 件分のサムネイル。
struct PaintThumbnail {
    renderer::ResourceHandle<renderer::RenderTargetTag> target; ///< サムネイルの描画先。
    std::string signature; ///< 描画した内容の指紋。
    int assetGeneration = -1; ///< 描画時のアセット世代。
    bool rendered = false; ///< 描画に成功したか。
    bool attempted = false; ///< 現在の内容で描画を試みたか。
    int usedFrame = -1; ///< 最後に使ったフレーム。
};

/// @brief Paint ライブラリのサムネイル用レンダーターゲットを ResourceManager ごとに 1 つ持つ持ち主。
/// @note Reset ではハンドルが無効になるため ReleaseResources が全件を返して捨て、次の問い合わせで描き直す。
struct PaintThumbnailOwner final : renderer::IGpuResourceOwner {
    std::unordered_map<std::string, PaintThumbnail> thumbnails; ///< キー → サムネイル。

    void CreateResources(renderer::ResourceManager& /*resources*/) override {}

    void ReleaseResources(renderer::ResourceManager& resources) override
    {
        for (auto& [key, thumbnail] : thumbnails) {
            if (thumbnail.target.IsValid()) {
                resources.Release(thumbnail.target);
            }
        }
        thumbnails.clear();
    }
};

} // namespace

struct TerrainPaintLibrary::Impl {
    std::unordered_map<std::string, asset::AssetHandle<asset::TerrainPaintAsset>> sources; ///< ペイントアセットのパスごとのハンドル。
    renderer::ResourceManager* resources = nullptr; ///< プレビューの GPU リソース管理。所有しない。
    uint64_t resourceId = 0; ///< GPU リソースの所有者 ID。
    std::string project; ///< プロジェクトルート。
    std::string search, active, inspectorPath; ///< 検索文字列、選択中のパス、インスペクターが開いているパス。
    int category = 0; ///< 選択中のカテゴリ。
    int renderedThisFrame = 0; ///< このフレームに描画したプレビューの数。
    int frame = -1; ///< 最後に描画したフレーム番号。
    PaintForm form, inspector; ///< 新規作成フォームと、インスペクター用の編集フォーム。
    bool openForm = false; ///< フォームを開くか。
    matpreview::Orbit orbit; ///< プレビューのカメラ回転。

    const asset::TerrainPaintAsset* Source(const std::string& path)
    {
        auto& handle = sources[path];
        if (const auto* value = asset::AssetManager::Get(handle)) {
            return value;
        }
        handle = asset::AssetManager::Load<asset::TerrainPaintAsset>(path);
        return asset::AssetManager::Get(handle);
    }

    /// @brief resources の持ち主 (サムネイル) を返す。Begin で resources を設定した後だけ呼ぶ。
    std::unordered_map<std::string, PaintThumbnail>& Thumbnails()
    {
        return resources->Lifetime().AcquireOwnedSystem<PaintThumbnailOwner>().thumbnails;
    }

    void Release()
    {
        if (resources && resources->GetInstanceId() == resourceId) {
            if (auto* owner = resources->Lifetime().TryGetOwnedSystem<PaintThumbnailOwner>()) {
                owner->ReleaseResources(*resources);
            }
        }
        sources.clear();
    }

    void Begin(EditorContext& ctx)
    {
        const auto id = ctx.resources ? ctx.resources->GetInstanceId() : 0;
        if (project != ctx.projectRoot || resources != ctx.resources || id != resourceId) {
            Release();
            project = ctx.projectRoot;
            resources = ctx.resources;
            resourceId = id;
            active.clear();
            inspectorPath.clear();
        }
        if (frame != ImGui::GetFrameCount()) {
            frame = ImGui::GetFrameCount();
            renderedThisFrame = 0;
        }
    }

    void* Preview(EditorContext& ctx, const std::string& key, const asset::TerrainPaintAsset& asset, bool detail)
    {
        if (!ctx.renderer || !ctx.resources || !ctx.imguiRenderer) {
            return nullptr;
        }
        auto& thumbnails = Thumbnails();
        if (thumbnails.size() >= 48 && !thumbnails.contains(key)) {
            auto oldest = std::min_element(thumbnails.begin(), thumbnails.end(), [](const auto& a, const auto& b) { return a.second.usedFrame < b.second.usedFrame; });
            if (oldest == thumbnails.end() || oldest->second.usedFrame >= frame - 1) {
                return nullptr;
            }
            if (oldest->second.target.IsValid()) {
                resources->Release(oldest->second.target);
            }
            thumbnails.erase(oldest);
        }
        auto& thumbnail = thumbnails[key];
        thumbnail.usedFrame = frame;
        const auto signature = TerrainPaintAssetFingerprint(asset) + (detail ? std::to_string(orbit.yaw) + "/" + std::to_string(orbit.pitch) : "");
        const int generation = asset::AssetManager::GetAssetGeneration();
        if (thumbnail.signature != signature || thumbnail.assetGeneration != generation) {
            thumbnail.rendered = false;
            thumbnail.attempted = false;
        }
        if (!thumbnail.target.IsValid()) {
            thumbnail.target = resources->RenderTargets().Create(detail ? 256 : 128, detail ? 256 : 128, renderer::CameraDepthTargetDesc(1));
        }
        if (!thumbnail.rendered && !thumbnail.attempted && renderedThisFrame < 2 && thumbnail.target.IsValid()) {
            ++renderedThisFrame;
            thumbnail.attempted = true;
            uint32_t lod = 4;
            for (const auto& part : asset.definition.Parts()) {
                lod = std::min(lod, part.lod);
            }
            struct Part {
                renderer::Mesh* mesh; ///< 描画するメッシュ。所有しない。
                const asset::InstanceMeshPart* source; ///< 元のパーツ。所有しない。
            };
            std::vector<Part> parts;
            math::Vector3 center{};
            for (const auto& part : asset.definition.Parts()) {
                if (part.lod != lod) {
                    continue;
                }
                auto* mesh = scene::ResolveMeshPath(part.meshPath, *resources);
                if (!mesh || mesh->isSkinned) {
                    continue;
                }
                parts.push_back({mesh, &part});
                center += mesh->boundsCenter;
            }
            if (!parts.empty()) {
                center = center / static_cast<float>(parts.size());
                float radius = 0.01f;
                for (const auto& part : parts) {
                    radius = std::max(radius, (part.mesh->boundsCenter - center).Length() + part.mesh->boundsRadius);
                }
                bool clear = true, valid = true;
                for (const auto& part : parts) {
                    const auto live = asset::ReadMaterialAuthoring(asset::AssetManager::Load<asset::MaterialAsset>(part.source->materialPath));
                    if (!live) {
                        valid = false;
                        break;
                    }
                    matpreview::GpuData gpu;
                    const auto material = std::make_shared<const asset::MaterialAssetAuthoring>(live->Data());
                    if (matpreview::DetectFlavor(*material) != matpreview::Flavor::Surface || !matpreview::BuildGpuData(gpu, *material, *resources, ctx.projectRoot)) {
                        matpreview::ResetGpuData(gpu, resources);
                        valid = false;
                        break;
                    }
                    matpreview::RenderDesc desc;
                    desc.target = thumbnail.target;
                    desc.mesh = part.mesh;
                    desc.material = material;
                    desc.gpu = &gpu;
                    desc.clear = clear;
                    desc.overrideCenter = center;
                    desc.overrideRadius = radius;
                    if (detail) {
                        desc.orbit = orbit;
                    }
                    valid = matpreview::Render(*ctx.renderer, *resources, desc) && valid;
                    matpreview::ResetGpuData(gpu, resources);
                    clear = false;
                }
                thumbnail.rendered = valid;
            }
            thumbnail.signature = signature;
            thumbnail.assetGeneration = generation;
        }
        return thumbnail.rendered ? ctx.imguiRenderer->GetImTextureID(thumbnail.target, *resources, 0) : nullptr;
    }
};

TerrainPaintLibrary::TerrainPaintLibrary() : m_impl(std::make_unique<Impl>()) {}
TerrainPaintLibrary::~TerrainPaintLibrary()
{
    m_impl->Release();
}

void* TerrainPaintLibrary::Thumbnail(EditorContext& context,const std::string& reference)
{
    m_impl->Begin(context);
    const auto path=asset::AssetManager::ResolveAssetPath(reference);
    if(asset::ClassifyAssetPath(path) != asset::AssetKind::TerrainPaint) {
        return nullptr;
    }
    const auto* source=m_impl->Source(path);
    return source?m_impl->Preview(context,path,*source,false):nullptr;
}

void* TerrainPaintLibrary::GroundThumbnail(EditorContext& context,const std::string& reference)
{
    if(!context.resources||!context.imguiRenderer) {
        return nullptr;
    }
    const auto material=asset::ReadMaterialAuthoring(asset::AssetManager::Load<asset::MaterialAsset>(reference));
    if(!material) {
        return nullptr;
    }
    const auto path=matpreview::RepresentativeTexturePath(material->Data());
    if(path.empty()) {
        return nullptr;
    }
    const auto texture=context.resources->Textures().Load(matpreview::TextureLoadPath(path,context.projectRoot));
    return texture.IsValid()?context.imguiRenderer->GetImTextureID(texture,*context.resources):nullptr;
}

void* TerrainPaintLibrary::MixThumbnail(EditorContext& ctx,const std::string& key,std::span<const std::string> references,std::span<const float> weights)
{
    auto& state=*m_impl;
    state.Begin(ctx);
    if(!ctx.renderer||!ctx.resources||!ctx.imguiRenderer||references.empty()||references.size()>16||references.size()!=weights.size()) {
        return nullptr;
    }
    std::string signature;
    float total = 0;
    std::vector<const asset::TerrainPaintAsset*> sources;
    for(size_t i=0;i<references.size();++i){if(!std::isfinite(weights[i])||weights[i]<0||weights[i]>100)return nullptr;const auto path=asset::AssetManager::ResolveAssetPath(references[i]);if(asset::ClassifyAssetPath(path) != asset::AssetKind::TerrainPaint)return nullptr;const auto* value=state.Source(path);if(!value)return nullptr;
        sources.push_back(value);
        signature+=TerrainPaintAssetFingerprint(*value)+std::to_string(weights[i]);
        total+=weights[i];}
    if(total<=0) {
        return nullptr;
    }
    auto& thumbnails=state.Thumbnails();
    if(thumbnails.size()>=48&&!thumbnails.contains(key)){
        auto oldest = std::min_element(thumbnails.begin(), thumbnails.end(), [](const auto& a, const auto& b) { return a.second.usedFrame < b.second.usedFrame; });
        if(oldest==thumbnails.end()||oldest->second.usedFrame>=state.frame-1) {
            return nullptr;
        }
        if(oldest->second.target.IsValid()) {
            ctx.resources->Release(oldest->second.target);
        }
        thumbnails.erase(oldest);
    }
    auto& thumb=thumbnails[key];
    thumb.usedFrame=state.frame;
    const int generation=asset::AssetManager::GetAssetGeneration();
    if(thumb.signature!=signature||thumb.assetGeneration!=generation) {
        thumb.rendered=false;
        thumb.attempted=false;
    }
    if(!thumb.target.IsValid()) {
        thumb.target=ctx.resources->RenderTargets().Create(128,128,renderer::CameraDepthTargetDesc(1));
    }
    if(!thumb.rendered&&!thumb.attempted&&state.renderedThisFrame<2&&thumb.target.IsValid()){
        thumb.attempted=true;
        ++state.renderedThisFrame;
        struct Specimen {
            const asset::TerrainPaintAsset* source; ///< 描画するペイントアセット。所有しない。
            math::Matrix4 world; ///< ワールド行列。
        };
        std::vector<Specimen> specimens;
        float spacing = 1;
        for(const auto* source:sources) {
            spacing=std::max(spacing,std::min(12.0f,source->placement.spacing));
        }
        math::Vector3 lo{INFINITY,INFINITY,INFINITY},hi{-INFINITY,-INFINITY,-INFINITY};
        for(size_t n=0;n<12;++n){float pick=(static_cast<float>(n)+0.5f)/12*total;size_t index=0;
            while(index+1<weights.size()&&pick>=weights[index]) {
                pick-=weights[index];
                ++index;
            }
            const auto* source=sources[index];
            const float scale=(source->placement.minScale+source->placement.maxScale)*0.5f;
            const math::Vector3 position{(static_cast<float>(n%4)-1.5f)*spacing,0,(static_cast<float>(n/4)-1)*spacing};
            const auto world=math::Matrix4::TRS(position,math::Quaternion::FromEuler({0,static_cast<float>(n)*0.81f,0}),{scale,scale,scale});
            specimens.push_back({source,world});
            for(const auto& part:source->definition.Parts())if(part.lod==0)if(const auto* mesh=scene::ResolveMeshPath(part.meshPath,*ctx.resources)){
                const auto c=world*math::Vector4{mesh->boundsCenter,1};
                const float r=mesh->boundsRadius*scale;
                lo.x=std::min(lo.x,c.x-r);
                lo.y=std::min(lo.y,c.y-r);
                lo.z=std::min(lo.z,c.z-r);
                hi.x=std::max(hi.x,c.x+r);
                hi.y=std::max(hi.y,c.y+r);
                hi.z=std::max(hi.z,c.z+r);
            }
        }
        const auto center=(lo+hi)*0.5f;
        const float radius=(hi-lo).Length()*0.5f;
        bool clear=true,valid=std::isfinite(radius)&&radius>0;
        for(const auto& specimen:specimens)for(const auto& part:specimen.source->definition.Parts()){
            if(part.lod!=0) {
                continue;
            }
            auto* mesh=scene::ResolveMeshPath(part.meshPath,*ctx.resources);
            const auto material=asset::ReadMaterialAuthoring(asset::AssetManager::Load<asset::MaterialAsset>(part.materialPath));
            if(!mesh||!material) {
                valid=false;
                continue;
            }
            matpreview::GpuData gpu;
            const auto values = std::make_shared<const asset::MaterialAssetAuthoring>(material->Data());
            if(!matpreview::BuildGpuData(gpu,*values,*ctx.resources,ctx.projectRoot)) {
                matpreview::ResetGpuData(gpu,ctx.resources);
                valid=false;
                continue;
            }
            matpreview::RenderDesc desc;
            desc.target = thumb.target;
            desc.mesh = mesh;
            desc.material = values;
            desc.gpu = &gpu;
            desc.clear = clear;
            desc.world=specimen.world;
            desc.overrideCenter=center;
            desc.overrideRadius=radius;
            desc.rig.preset=matpreview::LightPreset::Outdoor;
            valid=matpreview::Render(*ctx.renderer,*ctx.resources,desc)&&valid;
            matpreview::ResetGpuData(gpu,ctx.resources);
            clear=false;
        }
        thumb.rendered=valid;
        thumb.signature=signature;
        thumb.assetGeneration=generation;
    }
    return thumb.rendered?ctx.imguiRenderer->GetImTextureID(thumb.target,*ctx.resources,0):nullptr;
}

void TerrainPaintLibrary::OpenCreate(const std::string& directory)
{
    auto& state = *m_impl;
    state.form = {};
    state.form.value.name = "New Paint";
    state.form.path = directory + "/New Paint.terrainpaint";
    state.openForm = true;
}

bool TerrainPaintLibrary::Draw(EditorContext& context, std::span<const std::string> selected, std::vector<std::string>& next)
{
    auto& state = *m_impl;
    state.Begin(context);
    AssetSearch::SetProjectRoot(context.projectRoot);
    next.assign(selected.begin(), selected.end());
    bool changed = false;
    ImGui::SeparatorText(LOC("Paint Library"));
    widgets::InputString("Search Paint Assets", state.search);
    constexpr const char* categories[]{"All", "Grass", "Trees", "Rocks", "Other"};
    property::Combo("Filter", &state.category, categories, IM_ARRAYSIZE(categories));
    if (ImGui::Button(LOC("+ Create Paint Asset"))) {
        OpenCreate("Assets/Terrain/Paint");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Refresh Library"))) {
        AssetSearch::Rebuild();
        state.Release();
    }
    const auto& entries = AssetSearch::Entries();
    const int columns = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / 96.0f));
    size_t shown = 0;
    ImGui::BeginChild("##PaintAssetLibrary", {0.0f, 260.0f}, true);
    if (ImGui::BeginTable("##PaintAssetTiles", columns, ImGuiTableFlags_SizingStretchSame)) {
        for (const auto& entry : entries) {
            if (asset::ClassifyAssetExtension(entry.extension) != asset::AssetKind::TerrainPaint) {
                continue;
            }
            const auto* value = state.Source(entry.absolutePath);
            if (!value || (state.category && static_cast<int>(value->category) != state.category - 1)
                || (!state.search.empty() && !AssetSearch::Match(value->name + " " + entry.relativePath, state.search))) {
                continue;
            }
            ++shown;
            const auto guid = asset::AssetDatabase::TryGetGuidFromPath(entry.absolutePath);
            if (guid.empty()) {
                continue;
            }
            const auto reference = "guid:" + guid + "|" + entry.relativePath;
            bool checked = std::any_of(next.begin(), next.end(), [&](const auto& item) { return asset::AssetDatabase::GuidFromRef(item) == guid; });
            ImGui::TableNextColumn();
            ImGui::PushID(guid.c_str());
            const auto origin = ImGui::GetCursorScreenPos();
            const float size = std::min(88.0f, ImGui::GetContentRegionAvail().x);
            ImGui::InvisibleButton("##PaintThumbnail", {size, size});
            if (void* texture = ImGui::IsItemVisible() ? state.Preview(context, entry.absolutePath, *value, false) : nullptr) {
                ImGui::GetWindowDrawList()->AddImage(widgets::ToImTextureID(texture), origin, {origin.x + size, origin.y + size});
            } else {
                ImGui::GetWindowDrawList()->AddText({origin.x + 6.0f, origin.y + size * 0.4f}, ImGui::GetColorU32(ImGuiCol_TextDisabled), "Preview");
            }
            if (ImGui::IsItemClicked()) {
                if (!ImGui::GetIO().KeyCtrl) {
                    next = {reference};
                    checked = true;
                } else if (checked) {
                    std::erase_if(next, [&](const auto& item) { return asset::AssetDatabase::GuidFromRef(item) == guid; });
                    checked = false;
                } else if (next.size() < 16) {
                    next.push_back(reference);
                    checked = true;
                }
                state.active = entry.absolutePath;
                changed = true;
            }
            bool choose = checked;
            if (ImGui::Checkbox(value->name.c_str(), &choose)) {
                if (choose && next.size() < 16) {
                    next.push_back(reference);
                } else if (!choose) {
                    std::erase_if(next, [&](const auto& item) { return asset::AssetDatabase::GuidFromRef(item) == guid; });
                }
                state.active = entry.absolutePath;
                changed = true;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", entry.relativePath.c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (shown == 0) {
        widgets::TextWrapped("%s", LOCT("No matching .terrainpaint assets. Create one from a mesh and material, or copy an existing Instance Set."));
    }
    ImGui::EndChild();
    ImGui::TextDisabled("%s", LOCT("Select up to 16 assets to mix. Click a thumbnail to inspect it."));
    if (!state.active.empty()) {
        if (const auto* value = state.Source(state.active)) {
            ImGui::SeparatorText(value->name.c_str());
            if (void* texture = state.Preview(context, state.active + "#detail", *value, true)) {
                const float size = std::min(192.0f, ImGui::GetContentRegionAvail().x);
                ImGui::Image(widgets::ToImTextureID(texture), {size, size});
                if (ImGui::IsItemHovered() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                    state.orbit.yaw += ImGui::GetIO().MouseDelta.x * 0.01f;
                    state.orbit.pitch = std::clamp(state.orbit.pitch + ImGui::GetIO().MouseDelta.y * 0.01f, -1.4f, 1.4f);
                }
            }
            if (ImGui::Button(LOC("Edit Paint Asset"))) {
                LoadForm(state.form, state.active, *value);
                state.openForm = true;
            }
        }
    }
    if (state.openForm) {
        ImGui::OpenPopup(LOC("Paint Asset Settings"));
        state.openForm = false;
    }
    ImGui::SetNextWindowSize({520.0f, 650.0f}, ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal(LOC("Paint Asset Settings"), nullptr, ImGuiWindowFlags_None)) {
        auto candidate = state.form.value;
        if (candidate.definition.Replace(state.form.parts, state.form.heights, {})) {
            if (void* texture = state.Preview(context, "#form", candidate, true)) {
                ImGui::Image(widgets::ToImTextureID(texture), {128, 128});
            }
        }
        const bool create = state.form.create;
        if (DrawForm(context, state.form, true) && create) {
            const auto path = ToProjectAssetDiskPath(context.projectRoot, state.form.path);
            state.active = path;
            const auto guid = asset::AssetDatabase::TryGetGuidFromPath(path);
            if (!guid.empty() && next.size() < 16) {
                next.push_back("guid:" + guid + "|" + NormalizeAssetPath(path));
                changed = true;
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    return changed;
}

void TerrainPaintLibrary::DrawInspector(EditorContext& context, const std::string& path)
{
    m_impl->Begin(context);
    auto& form = m_impl->inspector;
    if (m_impl->inspectorPath != path) {
        const auto* source = Resolve(path);
        if (!source) {
            widgets::TextWrapped("%s", LOCT("This Paint asset could not be loaded."));
            return;
        }
        LoadForm(form, path, *source);
        m_impl->inspectorPath = path;
    }
    ImGui::TextDisabled("%s", LOCT("Terrain Paint Asset"));
    auto candidate = form.value;
    if (candidate.definition.Replace(form.parts, form.heights, {})) {
        if (void* texture = m_impl->Preview(context, "#inspector", candidate, true)) {
            ImGui::Image(widgets::ToImTextureID(texture), {192, 192});
        }
    }
    (void)DrawForm(context, form, false);
}

void DrawTerrainPaintAssetInspector(EditorContext& context, const std::string& path)
{
    if (context.terrainTool) {
        context.terrainTool->InstancePaint().DrawAssetInspector(context, path);
        return;
    }
    // Inspector 側は GPU キャッシュを作らず、共通の編集フォームだけを使う。
    static PaintForm form;
    static std::string currentProject;
    if (currentProject != context.projectRoot || form.path != path) {
        const auto* source = Resolve(path);
        if (!source) {
            widgets::TextWrapped("%s", LOCT("This Paint asset could not be loaded."));
            return;
        }
        LoadForm(form, path, *source);
        currentProject = context.projectRoot;
    }
    ImGui::TextDisabled("%s", LOCT("Terrain Paint Asset"));
    (void)DrawForm(context, form, false);
}

void DrawMeshInstancesAssetInspector(EditorContext& context, const std::string& path)
{
    const auto* value = asset::AssetManager::Get(asset::AssetManager::Load<asset::MeshInstancesAsset>(path));
    if (!value || !value->instances.Snapshot()) {
        widgets::TextWrapped("%s", LOCT("This mesh placement asset could not be loaded."));
        return;
    }
    ImGui::TextDisabled("%s", LOCT("Mesh Instances"));
    ImGui::Text(LOCT("Instances: %zu"), value->instances.Snapshot()->placements.size());
    ImGui::Text(LOCT("Mesh Parts: %zu"), value->instances.Parts().size());
    widgets::TextWrapped(LOCT("Paint Source: %s"), value->terrainPaintRef.c_str());
    widgets::TextWrapped("%s", LOCT("Edit placements through Terrain Paint or the Instanced Mesh component."));
    (void)context;
}
} // namespace fbzz::editor
