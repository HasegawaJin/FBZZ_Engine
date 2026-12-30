/// @file    RenderTargetCapture.cpp
/// @brief   ScratchImage → PNG (WIC) 変換の共通実装。
/// @author  Hasegawa Jin
/// @date    2026-07-20
#include "RenderTargetCapture.hpp"
#include "ScopedComApartment.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#include <Core/Logger/Logger.hpp>
#include <DirectXTex.h>

#include <cstring>

/// @note DirectXTex/WIC が内部で CoCreateInstance を呼ぶため ole32.lib をリンクする。
#pragma comment(lib, "ole32.lib")

namespace fbzz::renderer::detail {
namespace {

/// @brief プロセスが終わるまで COM を残す。何度呼んでも、頼むのは最初の 1 度だけ。
/// @note DirectXTex は WIC のファクトリをプロセスで 1 度だけ作り、作り直さない。COM が片付くとファクトリが無効になり、次の読み書きが落ちる。
/// @note 終了処理の途中で CoDecrementMTAUsage を呼ぶことは禁じられているので、戻さずに OS の後始末へ任せる。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coincrementmtausage CoIncrementMTAUsage
void KeepComForProcessLifetime()
{
    static const bool kept = [] {
        CO_MTA_USAGE_COOKIE cookie = nullptr;
        const HRESULT result = CoIncrementMTAUsage(&cookie);
        if (FAILED(result)) {
            FBZZ_LOG_WARN("CoIncrementMTAUsage failed: 0x%08X", static_cast<unsigned int>(result));
        }
        return SUCCEEDED(result);
    }();
    static_cast<void>(kept);
}

} // namespace

/// @note S_FALSE も解除が必要。既存の STA でも WIC は使用できる。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex Return value
// COM (Windows の部品呼び出しの仕組み) をこのスレッドで使えるようにする。
// WIC (Windows の画像コーデック) は COM 経由で動くため、PNG 変換の前に初期化が要る。
// オブジェクトが生きている間だけ有効で、寿命はスコープに従う (RAII)。
ScopedComApartment::ScopedComApartment()
{
    // COINIT_MULTITHREADED で初期化する。成功なら「自分が初期化した」ので、デストラクターで解除する責任を持つ。
    const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    m_ownsApartment = SUCCEEDED(result);
    // すでに別のモード (STA) で初期化済みの場合 (RPC_E_CHANGED_MODE) は、自分では解除しないが WIC は使えるので利用可能とみなす。
    m_usable = m_ownsApartment || result == RPC_E_CHANGED_MODE;

    // このスレッドの分は終わりに解除するが、使い回す WIC のファクトリのために、プロセスの COM は残しておく。
    if (m_usable) {
        KeepComForProcessLifetime();
    }
}

// 自分が初期化した場合だけ COM を解除する。CoInitializeEx と CoUninitialize の呼び出し回数を対にするため。
ScopedComApartment::~ScopedComApartment()
{
    if (m_ownsApartment) {
        CoUninitialize();
    }
}

// GPU から読み戻した画像 (ScratchImage) を PNG のバイト列へ変換する。
// スクリーンショットや AI へのプレビュー画像を作るときに呼ばれる。成功したときだけ out 引数を書き換える。
bool EncodeCapturedImageToPng(const DirectX::ScratchImage& captured,
                              std::vector<std::uint8_t>& outPng,
                              std::uint32_t& outWidth, std::uint32_t& outHeight)
{
    // 先頭の画像 (ミップ 0・配列 0・スライス 0) を取り出す。無ければ変換できないので失敗を返す。
    const DirectX::Image* source = captured.GetImage(0, 0, 0);
    if (source == nullptr) {
        return false;
    }
    // WIC を呼ぶ間だけ COM を有効にする。関数を抜けると自動で解除される。
    const ScopedComApartment apartment;
    if (!apartment.IsUsable()) {
        return false;
    }

    // PNG は 8bit 前提。Scene View RT は HDR (R16G16B16A16_FLOAT) なので UNORM へ変換する。
    // 変換は [0,1] へクランプする (トーンマップは行わない ― AI へのプレビュー用途として十分)。
    DirectX::ScratchImage converted;
    const DirectX::Image* toSave = source;
    const bool alreadyByte = source->format == DXGI_FORMAT_R8G8B8A8_UNORM
                          || source->format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
                          || source->format == DXGI_FORMAT_B8G8R8A8_UNORM
                          || source->format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    if (!alreadyByte) {
        const HRESULT hr = DirectX::Convert(*source, DXGI_FORMAT_R8G8B8A8_UNORM,
                                            DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, converted);
        if (FAILED(hr)) {
            return false;
        }
        toSave = converted.GetImage(0, 0, 0);
        if (toSave == nullptr) {
            return false;
        }
    }

    DirectX::Blob blob;
    // WIC の PNG エンコーダーでメモリ上へ PNG を書き出す (ファイルは作らない)。
    const HRESULT hr = DirectX::SaveToWICMemory(*toSave, DirectX::WIC_FLAGS_NONE,
                                                DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG), blob);
    if (FAILED(hr)) {
        FBZZ_LOG_ERROR("RenderTargetCapture: WIC PNG encoding failed (0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    // エンコード結果のバッファーを呼び出し側の配列へコピーする。blob はこの関数を出ると破棄されるため。
    const auto* bytes = static_cast<const std::uint8_t*>(blob.GetBufferPointer());
    outPng.assign(bytes, bytes + blob.GetBufferSize());
    outWidth  = static_cast<std::uint32_t>(toSave->width);
    outHeight = static_cast<std::uint32_t>(toSave->height);
    return true;
}

// 読み戻した画像を「線形の float RGBA」の配列として取り出す。
// 画像の比較 (回帰テストの指標計算) で、元の形式に依存せず同じ意味の数値を得るために使う。成功したときだけ out 引数を書き換える。
bool ReadCapturedImageAsLinearRGBA(const DirectX::ScratchImage& captured,
                                   std::vector<float>& outRgba,
                                   std::uint32_t& outWidth, std::uint32_t& outHeight)
{
    const DirectX::Image* source = captured.GetImage(0, 0, 0);
    if (source == nullptr) {
        return false;
    }

    // R32G32B32A32_FLOAT へ正規化してから読む。DirectX::Convert は sRGB 形式なら
    // 線形へ戻すので、バックエンドや RT 形式が変わっても指標の意味が揺れない。
    DirectX::ScratchImage converted;
    const DirectX::Image* toRead = source;
    if (source->format != DXGI_FORMAT_R32G32B32A32_FLOAT) {
        const HRESULT hr = DirectX::Convert(*source, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                            DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, converted);
        if (FAILED(hr)) {
            return false;
        }
        toRead = converted.GetImage(0, 0, 0);
        if (toRead == nullptr) {
            return false;
        }
    }

    // 幅・高さ・ピクセル本体のどれかが無効なら読めないので失敗を返す。
    const auto width  = static_cast<std::uint32_t>(toRead->width);
    const auto height = static_cast<std::uint32_t>(toRead->height);
    if (width == 0 || height == 0 || toRead->pixels == nullptr) {
        return false;
    }

    outRgba.resize(static_cast<std::size_t>(width) * height * 4u);
    // rowPitch はアライメントのため width*16 より大きいことがある。行ごとにコピーする。
    for (std::uint32_t y = 0; y < height; ++y) {
        const auto* row = toRead->pixels + static_cast<std::size_t>(y) * toRead->rowPitch;
        std::memcpy(outRgba.data() + static_cast<std::size_t>(y) * width * 4u, row,
                    static_cast<std::size_t>(width) * 4u * sizeof(float));
    }
    outWidth  = width;
    outHeight = height;
    return true;
}

} // namespace fbzz::renderer::detail
