/// @file    RenderState.hpp
/// @brief   Renderer のパイプライン状態記述。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note トポロジー・ブレンド・深度・カリングなどをバックエンド非依存で表す。
/// @note PipelineState の生成キーとして使うため、値型として扱う。
#pragma once

#include <Core/Util/EnumTable.hpp>
#include <cstddef>
#include <cstdint>
#include <string_view>

/// @note wingdi.h が OPAQUE=2 を定義するため、公開 API 名には接尾辞を付ける。
/// @note `#undef` に依存すると include 順で再定義される危険が残るため、名前自体を衝突しない形にする。

namespace fbzz::renderer {

    enum class RasterizerMode {
        SOLID,            ///< 塗りつぶしと背面カリングを行う既定の経路。
        WIREFRAME,        ///< 背面をカリングし、三角形を辺だけで描く。
        SOLID_NOCULL,     ///< スカイドーム内面など、両面を塗りつぶす。
        SOLID_FRONT_CULL, ///< 選択アウトラインなどで正面をカリングする。
        WIREFRAME_NOCULL, ///< 両面の三角形を辺だけで描く。
    };

    /// @note ブレンド方程式の唯一の正本。DX12PsoCache は「ここに書いてある式をそれぞれの API 語彙へ
    /// @note 翻訳するだけ」で、バックエンド間で式を変えてはならない (過去に DX12 だけ ADDITIVE の
    /// @note SrcBlend が ONE になり、出力アルファが消えて加算パーティクルが白飛びした)。
    /// @note OPAQUE_BLEND  : ブレンドなし
    /// @note ALPHA_BLEND   : rgb = src.rgb * src.a + dst.rgb * (1 - src.a)
    /// @note ADDITIVE      : rgb = src.rgb * src.a + dst.rgb  (1 本の PS が blendMode だけで
    /// @note 3 モードに差し替わるため非事前乗算に統一。ONE にすると PREMULTIPLIED と区別できない)
    /// @note PREMULTIPLIED : rgb = src.rgb + dst.rgb * (1 - src.a)  (アルファ共通 a = src.a + dst.a*(1-src.a))
    enum class BlendMode {
        OPAQUE_BLEND, ///< 既存の出力色を新しいソース色で置き換える。
        ALPHA_BLEND,  ///< ソースのアルファで半透明合成する。
        ADDITIVE,     ///< ソース色にアルファを掛けて既存の出力色へ加算する。
        /// @note 事前乗算アルファ: out = src.rgb + dst.rgb * (1 - src.a)
        /// @note 1 枚のテクスチャの中で「発光する芯」と「煙のように背景を隠す縁」を同時に
        /// @note 表現できる (alpha=0 かつ RGB>0 の画素が加算として振る舞う)。Alpha と Additive
        /// @note を別エミッターに分ける必要がなく、爆炎のようなコアと煙の連続表現でも崩れない。
        PREMULTIPLIED, ///< ソース色にアルファを掛けた状態の入力を半透明合成する。
    };

    /// @brief ブレンド係数。バックエンドが自分の API 語彙へ翻訳する、BlendMode 方程式の部品。
    enum class BlendFactor : uint8_t {
        ONE,           ///< 係数 1。
        SRC_ALPHA,     ///< 係数 src.a。
        INV_SRC_ALPHA, ///< 係数 1 - src.a。
    };

    /// @brief BlendMode ごとの性質。種別ごとの分岐はここから引き、呼び出し側で case / == を書かない。
    /// @note rgb 方程式は out = src.rgb * srcColor + dst.rgb * dstColor。出力アルファは全モード共通で
    /// @note a = src.a + dst.a * (1 - src.a) (SrcBlendAlpha = ONE, DestBlendAlpha = INV_SRC_ALPHA)。
    struct BlendModeTraits {
        bool        blends;       ///< false なら既存の出力色を置き換える (ブレンド無効)。
        BlendFactor srcColor;     ///< ソース色に掛ける係数。
        BlendFactor dstColor;     ///< 既存の出力色に掛ける係数。
        bool        accumulates;  ///< 既存の出力色へ加算する (背景を隠さない) モードか。
        int32_t     bridgeValue;  ///< マネージド API (C#) へ渡す整数。列挙値と一致させ、保存値と同じ番号を保つ。
        const char* serializedName; ///< .mat の blend_mode へ書く綴り。ファイル形式の一部なので変えない。
        const char* displayName;  ///< UI 表示名。空なら serializedName を使う。
    };

    /// @brief BlendMode の性質表。種別の一覧は BlendMode の定義とこの表の 2 か所だけに書く。
    /// @note 添字は BlendMode の列挙値。列挙の並びを変えると static_assert が落ちる。
    inline constexpr BlendModeTraits BLEND_MODE_TRAITS[4] = {
        /* OPAQUE_BLEND  */ {false, BlendFactor::ONE,       BlendFactor::ONE,           false, 0, "Opaque", ""},
        /* ALPHA_BLEND   */ {true,  BlendFactor::SRC_ALPHA, BlendFactor::INV_SRC_ALPHA, false, 1, "AlphaBlend", ""},
        /* ADDITIVE      */ {true,  BlendFactor::SRC_ALPHA, BlendFactor::ONE,           true,  2, "Additive", ""},
        /* PREMULTIPLIED */ {true,  BlendFactor::ONE,       BlendFactor::INV_SRC_ALPHA, false, 3, "Premultiplied", ""},
    };

    /// @brief BlendMode の名前表。保存名は .mat の blend_mode に書く綴り、読み込みでは手書きの綴りの揺れも受け付ける。
    /// @note 保存名は BLEND_MODE_TRAITS の serializedName から作る。読み込み別名だけをここに書く。手書きの変換関数を足さず、この表から引く。
    /// @note 未知の綴りを読むと FromString は std::nullopt を返す。呼び出し側が Opaque に落とすと、
    /// @note 半透明のつもりで書いた .mat が不透明に描かれる (濃く出るだけで綴り違いに気付けない)。
    /// @note 手書きされる綴りの揺れは別名として足す。
    inline constexpr util::EnumTable<BlendMode, 4, 5> BLEND_MODE_TABLE{
        util::EntriesFromTraits<BlendMode>(BLEND_MODE_TRAITS),
        util::EnumNameCase::Sensitive,
        {{
            {"Alpha Blend",        BlendMode::ALPHA_BLEND},
            {"Alpha",              BlendMode::ALPHA_BLEND},
            {"Transparent",        BlendMode::ALPHA_BLEND},
            {"Add",                BlendMode::ADDITIVE},
            {"PremultipliedAlpha", BlendMode::PREMULTIPLIED},
        }}};

    /// @brief 指定ブレンドモードの性質を返す。
    constexpr const BlendModeTraits& GetBlendModeTraits(BlendMode mode) noexcept
    {
        return BLEND_MODE_TRAITS[static_cast<size_t>(mode)];
    }

    /// @brief ブレンドなし (出力色の置き換え) のモードか。不透明パス・深度書き込み可否の判定に使う。
    constexpr bool IsOpaqueBlend(BlendMode mode) noexcept { return !GetBlendModeTraits(mode).blends; }

    static_assert(static_cast<int>(BlendMode::OPAQUE_BLEND) == 0 && static_cast<int>(BlendMode::ALPHA_BLEND) == 1
        && static_cast<int>(BlendMode::ADDITIVE) == 2 && static_cast<int>(BlendMode::PREMULTIPLIED) == 3,
        "BlendMode の列挙値は保存値・マネージド API と一致させる");
    static_assert(IsOpaqueBlend(BlendMode::OPAQUE_BLEND) && !IsOpaqueBlend(BlendMode::ALPHA_BLEND)
        && !IsOpaqueBlend(BlendMode::ADDITIVE) && !IsOpaqueBlend(BlendMode::PREMULTIPLIED));
    static_assert(std::string_view(GetBlendModeTraits(BlendMode::OPAQUE_BLEND).serializedName) == "Opaque"
        && std::string_view(GetBlendModeTraits(BlendMode::ALPHA_BLEND).serializedName) == "AlphaBlend"
        && std::string_view(GetBlendModeTraits(BlendMode::ADDITIVE).serializedName) == "Additive"
        && std::string_view(GetBlendModeTraits(BlendMode::PREMULTIPLIED).serializedName) == "Premultiplied",
        "BlendMode の保存名は .mat の形式。変えない");
    static_assert(GetBlendModeTraits(BlendMode::ADDITIVE).accumulates && !GetBlendModeTraits(BlendMode::PREMULTIPLIED).accumulates);
    static_assert(GetBlendModeTraits(BlendMode::PREMULTIPLIED).srcColor == BlendFactor::ONE
        && GetBlendModeTraits(BlendMode::PREMULTIPLIED).dstColor == BlendFactor::INV_SRC_ALPHA);
    static_assert(GetBlendModeTraits(BlendMode::ADDITIVE).srcColor == BlendFactor::SRC_ALPHA
        && GetBlendModeTraits(BlendMode::ADDITIVE).dstColor == BlendFactor::ONE);
    static_assert(GetBlendModeTraits(BlendMode::ALPHA_BLEND).srcColor == BlendFactor::SRC_ALPHA
        && GetBlendModeTraits(BlendMode::ALPHA_BLEND).dstColor == BlendFactor::INV_SRC_ALPHA);

    /// @note 比較の向きは束縛中の RT が決める (RenderTargetDesc::reversedZ)。
    /// @note 通常の Z では LESS / LESS_EQUAL、Reversed-Z では GREATER / GREATER_EQUAL になる。
    enum class DepthMode {
        DEPTH_ON,   ///< 深度テストと書き込みを行う既定の経路。
        DEPTH_READ, ///< 深度をテストするが書き込まない。半透明などで使う。
        DEPTH_OFF,  ///< 深度のテストも書き込みも省く。UI などで使う。
        DEPTH_SKY,  ///< 最遠と等しい深度も通し、深度を書き込まない。
        DEPTH_WRITE_NO_PS, ///< 深度専用ターゲットにピクセルシェーダーなしで深度を書き込む。
        DEPTH_PREPASS, ///< 色の面を持つ描画先へ、ピクセルシェーダーなしで深度だけを書き込む。色は変わらない。
    };

    enum class PrimitiveTopology {
        TRIANGLE_LIST,  ///< 3 頂点ごとに独立した三角形を作る。
        LINE_LIST,      ///< 2 頂点ごとに独立した線分を作る。
        TRIANGLE_STRIP, ///< 32 ビットインデックスの 0xFFFFFFFF でストリップを再開する。
    };

    enum class StencilMode { OFF, COUNT_DEPTH_FAIL, SHADE_NONZERO };

    struct PipelineStateDesc {
        RasterizerMode rasterizer = RasterizerMode::SOLID; ///< 面の塗り方と正面・背面のカリング方式。
        BlendMode      blend      = BlendMode::OPAQUE_BLEND; ///< 出力色を既存のレンダーターゲットと合成する方式。
        DepthMode      depth      = DepthMode::DEPTH_ON; ///< 描画先の深度をテスト・更新する方式。
        /// @note 単位は D32_FLOAT の 1 ULP (プリミティブ内の最大深度の指数で決まる)。符号は束縛中の RT の向きでバックエンドが裏返す。
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-output-merger-stage-depth-bias (Depth Bias)
        int32_t        depthBias      = 0; ///< 深度バイアスの定数項。正値はカメラ側へ寄せる。
        float          depthBiasSlope = 0.0f; ///< 最大深度勾配に掛ける深度バイアス係数。
        StencilMode stencil = StencilMode::OFF; ///< 深度失敗面の集計、または影内の画素への照明を選ぶ。正値はカメラ側へ寄せる。
    };

} // namespace fbzz::renderer
