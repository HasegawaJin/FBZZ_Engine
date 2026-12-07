/// @file    DecalConstantsCB.hpp
/// @brief   デカールの定数バッファ (DecalCB・DecalMaterialCB・DecalReceiverCB)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstdint>


namespace fbzz::renderer {


/// @note デカールの受信レイヤーフィルタが有効であることを示す DecalCB::flags のビット。
inline constexpr uint32_t kDecalFlagReceiverFilter = 1u;

/// @note DecalConstants (b10) — Material/Decal/DecalCommon.hlsli と完全に一致させること。
/// @note b2 は "MaterialConstants" として .mat のリフレクション対象なので、投影データを
/// @note そこへ置くとデカールだけマテリアルを持てない例外になる (Common/Binding.hlsli 参照)。
struct DecalCB {
    math::Matrix4 invDecalWorld; ///< 面のワールド座標をデカールの投影範囲へ移す逆行列。
    math::Vector3 decalTangent; ///< デカールの接線方向。法線マップの向きをワールド空間に合わせる。
    float         _pad0 = 0.0f; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    math::Vector3 decalBitangent; ///< デカールの従接線方向。
    float         _pad1 = 0.0f; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    math::Vector3 decalNormal; ///< デカールの投影面の法線方向。
    float         _pad2 = 0.0f; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    float         alpha = 1.0f; ///< デカールを受け面に重ねる不透明度。
    /// @note 角度フェード。受け面の法線が投影軸から傾くほどデカールを薄くする。
    /// @note OBB 投影は斜めの面でテクスチャが引き伸ばされて長い筋になる (壁の角をまたいだ
    /// @note 着弾痕が「伸びた汚れ」に見える)。角度で薄めれば破綻する範囲がそのまま消える。
    float         angleFadeStrength = 1.0f; ///< 0 = フェードなし
    float         angleFadeCos      = 0.34f; ///< この cos より寝た面では完全に消える (既定 70 度)
    uint32_t      flags             = 0; ///< レイヤーフィルターなどデカール描画の設定ビット。
    uint32_t      receiverLayerMask = ~0u; ///< デカールの投影を許可する受け面のレイヤービット。
    /// @note フリップブック。1 コマぶんの UV スケールと、今のコマ番号。
    /// @note 無効時は (1, 1) / 0 で、シェーダー側の変換が恒等になる。
    /// @note «スケール + 番号» にするのは旧 _pad3 の 3 float に収まり cbuffer サイズが
    /// @note 変わらないため。伸ばすと DecalCommon.hlsli の 4 コピーと static_assert を
    /// @note 同時に直す必要があり、直し忘れると黙って別の値を読む。
    float         frameScale[2] = { 1.0f, 1.0f };
    float         frameIndex    = 0.0f; ///< シートアニメーションで表示するコマ番号。
};
static_assert(sizeof(DecalCB) == 144, "DecalCB size mismatch");

/// @note 組み込み Decal.hlsl の MaterialConstants (b2)。
/// @note .mat を割り当てていない DecalComponent へは DecalPass がこの形で値を流す。
/// @note LAYOUT: Assets/Shaders/Material/Decal/Decal.hlsl と完全に一致させること。
struct DecalMaterialCB {
    float    albedoTint[4]    = { 1.0f, 1.0f, 1.0f, 1.0f }; ///< ベース色テクスチャに掛ける色とアルファ。
    float    emissiveColor[3] = { 1.0f, 1.0f, 1.0f }; ///< 発光に使う RGB 色。
    float    emissiveScale    = 0.0f; ///< 発光色の強度に掛ける倍率。
    float    uvTiling[2]      = { 1.0f, 1.0f }; ///< テクスチャを繰り返す U、V 方向の倍率。
    float    uvOffset[2]      = { 0.0f, 0.0f }; ///< テクスチャ座標に加える U、V 方向のずれ。
    float    normalStrength   = 1.0f; ///< 受け面の照明にデカール法線を反映する強さ。
    /// @note Material::Upload と同じ規則: bit i = テクスチャスロット i が有効。
    /// @note bit0=albedo(t0) bit1=normal(t1) bit3=emissive(t3)
    uint32_t textureMask      = 0;
    float    _pad[2]          = { 0.0f, 0.0f }; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(DecalMaterialCB) == 64, "DecalMaterialCB size mismatch");

/// @note 受信レイヤーバッファを描くドローの b10。DecalMask(.Skinned).hlsl と一致させること。
struct DecalReceiverCB {
    /// @note レイヤー番号 + 1。0 はクリア値 (未描画) と衝突するため使わない。
    float layerEncoded = 0.0f;
    float _pad[3]      = { 0.0f, 0.0f, 0.0f }; ///< HLSL 側の定数配置に合わせて確保する予約領域。
};
static_assert(sizeof(DecalReceiverCB) == 16, "DecalReceiverCB size mismatch");

}
