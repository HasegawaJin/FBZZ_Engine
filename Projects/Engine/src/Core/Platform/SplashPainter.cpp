/// @file    SplashPainter.cpp
/// @brief   初回描画前の背景・ロゴ・進捗を WIC と GDI で合成する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include "SplashPainter.hpp"
#include <Engine/Core/Platform/SplashSettings.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <numbers>

namespace fbzz::core {
namespace {

using Microsoft::WRL::ComPtr;
constexpr COLORREF ACCENT = RGB(79, 143, 247);
constexpr COLORREF FOREGROUND = RGB(237, 242, 251);

/// @brief 上から下へ並ぶ 32 bit DIB と、それを選択したメモリー DC を対で持つ。
struct SplashSurface {
    HDC dc = nullptr; ///< このバッファを読み書きする専用 DC。
    HBITMAP bitmap = nullptr; ///< 所有する BGRA ビットマップ。
    HGDIOBJ previous = nullptr; ///< 破棄前に戻す既定ビットマップ。非所有。
    void* pixels = nullptr; ///< bitmap が所有する先頭画素。
    int width = 0; ///< 有効な幅 [px]。
    int height = 0; ///< 有効な高さ [px]。

    SplashSurface() = default;
    SplashSurface(const SplashSurface&) = delete;
    SplashSurface& operator=(const SplashSurface&) = delete;
    ~SplashSurface() { Reset(); }

    void Reset()
    {
        if (previous) {
            SelectObject(dc, previous);
            previous = nullptr;
        }
        if (bitmap) {
            DeleteObject(bitmap);
            bitmap = nullptr;
        }
        if (dc) {
            DeleteDC(dc);
            dc = nullptr;
        }
        pixels = nullptr;
        width = 0;
        height = 0;
    }

    bool Create(int w, int h)
    {
        Reset();
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        dc = CreateCompatibleDC(nullptr);
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!dc || !bitmap || !pixels) {
            Reset();
            return false;
        }
        previous = SelectObject(dc, bitmap);
        if (!previous) {
            Reset();
            return false;
        }
        width = w;
        height = h;
        return true;
    }
};

/// @brief 背景は中央を切り抜き、ロゴは縦横比を保って枠内に収める。
bool ScaleImage(IWICImagingFactory& factory, IWICBitmapFrameDecode& image, SplashSurface& target,
                int width, int height, bool cover)
{
    // 元画像が極端に細長くても、画面からはみ出す画素を展開しない。
    UINT w = 0;
    UINT h = 0;
    constexpr UINT MAX_SIDE = 16384;
    if (FAILED(image.GetSize(&w, &h)) || !w || !h || w > MAX_SIDE || h > MAX_SIDE) {
        return false;
    }
    const double sx = static_cast<double>(width) / w;
    const double sy = static_cast<double>(height) / h;
    const double scale = cover ? std::max(sx, sy) : std::min(sx, sy);
    WICRect crop{0, 0, static_cast<int>(w), static_cast<int>(h)};
    if (cover) {
        crop.Width = std::max(1L, std::lround(width / scale));
        crop.Height = std::max(1L, std::lround(height / scale));
        crop.X = (static_cast<int>(w) - crop.Width) / 2;
        crop.Y = (static_cast<int>(h) - crop.Height) / 2;
    } else {
        width = std::max(1L, std::lround(w * scale));
        height = std::max(1L, std::lround(h * scale));
    }

    // 縮小前に乗算済みアルファへ変換して、透明なロゴの輪郭に色がにじむのを防ぐ。
    ComPtr<IWICBitmapClipper> clipped;
    ComPtr<IWICFormatConverter> premultiplied;
    ComPtr<IWICBitmapScaler> scaled;
    if (FAILED(factory.CreateBitmapClipper(&clipped)) || FAILED(clipped->Initialize(&image, &crop))) {
        return false;
    }
    if (FAILED(factory.CreateFormatConverter(&premultiplied))
        || FAILED(premultiplied->Initialize(clipped.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
        return false;
    }
    if (FAILED(factory.CreateBitmapScaler(&scaled))
        || FAILED(scaled->Initialize(premultiplied.Get(), width, height, WICBitmapInterpolationModeFant))) {
        return false;
    }
    if (!target.Create(width, height)) {
        return false;
    }
    const UINT stride = width * 4u;
    return SUCCEEDED(scaled->CopyPixels(nullptr, stride, stride * height, static_cast<BYTE*>(target.pixels)));
}

bool LoadSplashImage(const std::filesystem::path& root, const std::string& path, SplashSurface& target,
                     int width, int height, bool cover)
{
    target.Reset();
    if (path.empty() || !SplashSettings::IsValidImagePath(path)) {
        return false;
    }

    // 起動画面の画像は省略可能。未配布・未対応・破損時も初期化を止めず、背景色に戻す。
    const auto absolute = root / util::path_util::FromUtf8(path);
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> image;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
        || FAILED(factory->CreateDecoderFromFilename(absolute.c_str(), nullptr, GENERIC_READ,
                                                    WICDecodeMetadataCacheOnDemand, &decoder))
        || FAILED(decoder->GetFrame(0, &image))
        || !ScaleImage(*factory.Get(), *image.Get(), target, width, height, cover)) {
        FBZZ_LOG_WARN("Splash: could not load '%s'.", path.c_str());
        target.Reset();
        return false;
    }
    return true;
}

void Fill(HDC dc, RECT area, COLORREF color)
{
    SetDCBrushColor(dc, color);
    FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

/// @brief 1 行の文字の見た目。描く位置は Label の引数で別に渡す。
struct TextStyle {
    int size = 0; ///< 文字の高さ [px]。CreateFontW へ負の値で渡し、行間を除いた字面の高さとして扱う。
    int weight = FW_NORMAL; ///< 文字の太さ。FW_NORMAL や FW_SEMIBOLD などの GDI の値。
    COLORREF color = FOREGROUND; ///< 文字の色。
    UINT align = DT_LEFT; ///< 枠の中での横の揃え方。DT_LEFT・DT_CENTER・DT_RIGHT のいずれか。
};

/// @brief 枠の中で縦に中央揃えした 1 行の文字を描く。収まらない分は末尾を省略記号にする。
/// @param[in] dc 描画先。呼び出し側が所有する。
/// @param[in] text 表示する文字列。
/// @param[in] area 文字を収める枠 [px]。
/// @param[in] style 文字の大きさ・太さ・色・横の揃え方。
void Label(HDC dc, const std::wstring& text, RECT area, const TextStyle& style)
{
    HFONT font = CreateFontW(-style.size, 0, 0, 0, style.weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, style.color);
    DrawTextW(dc, text.c_str(), -1, &area, style.align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old);
    DeleteObject(font);
}

/// @brief GameHub の Logo.tsx と同じ六角形と Z を、画像ファイルなしで描く。
void EngineLogo(HDC dc, int left, int top, int size, COLORREF textColor = FOREGROUND)
{
    const auto point = [=](double x, double y) -> POINT {
        return {left + std::lround(x * size / 24), top + std::lround(y * size / 24)};
    };
    const POINT hexagon[]{point(12, 2.2), point(20.5, 7), point(20.5, 17), point(12, 21.8),
                          point(3.5, 17), point(3.5, 7), point(12, 2.2)};
    const POINT letter[]{point(8.6, 9.2), point(15.4, 9.2), point(8.6, 14.8), point(15.4, 14.8)};
    HPEN pen = CreatePen(PS_SOLID, std::max(1, size / 15), ACCENT);
    HGDIOBJ old = SelectObject(dc, pen);
    Polyline(dc, hexagon, static_cast<int>(std::size(hexagon)));
    Polyline(dc, letter, static_cast<int>(std::size(letter)));
    SelectObject(dc, old);
    DeleteObject(pen);
    Label(dc, L"FBZZ Engine", {left + size * 5 / 4, top, left + size * 6, top + size},
          {size * 5 / 8, FW_SEMIBOLD, textColor});
}

/// @brief 画面右側に地形の等高線を描く。再計算は表示サイズが変わったときだけ。
void EditorBackdrop(SplashSurface& surface, const std::wstring& project)
{
    const int w = surface.width;
    const int h = surface.height;
    auto* pixels = static_cast<std::uint32_t*>(surface.pixels);
    for (int x = 0; x < w; ++x) {
        const float u = static_cast<float>(x) / w;
        const float ridge = 0.45f + 0.11f * std::sin(6.5f * u) + 0.055f * std::cos(19.0f * u);
        const float tilt = 0.045f + 0.02f * std::sin(10.0f * u);
        for (int y = 0; y < h; ++y) {
            const float v = (static_cast<float>(y) / h - ridge) / tilt;
            const float distance = std::abs(v - std::round(v)) * tilt * h;
            const float weight = u * u / (1.0f + 0.06f * v * v);
            const float light = weight * (0.26f + 0.74f * std::max(0.0f, 1.0f - distance));
            pixels[y * w + x] = 0x0B101B + static_cast<unsigned>(light * 53) * 65536u
                               + static_cast<unsigned>(light * 152) * 256u + static_cast<unsigned>(light * 228);
        }
    }

    const int margin = w / 18;
    EngineLogo(surface.dc, margin, h / 12, h / 10);
    Label(surface.dc, util::StringUtils::ToWide(FBZZ_ENGINE_VERSION_STRING),
          {w / 2, h / 12, w - margin, h / 12 + h / 10}, {h / 25, FW_MEDIUM, FOREGROUND, DT_RIGHT});
    Label(surface.dc, project, {margin, h / 2, w - margin, h * 7 / 10}, {h / 10, FW_SEMIBOLD, FOREGROUND});
}

/// @brief 進捗バーの 1 回分の描画に使う値。
struct ProgressView {
    const std::wstring& status; ///< エディターで左に出す現在の処理名。ゲームでは描かない。
    float progress = 0.0f; ///< バーの塗る割合 [0, 1]。
    float seconds = 0.0f; ///< 表示開始からの経過時間 [秒]。流れる光の位置を決める。
    bool editor = false; ///< true ならエディター用の幅・色で、処理名と百分率も描く。
};

/// @brief 画面下部に進捗バーを描く。エディターでは処理名と百分率を添える。
/// @param[in] dc 描画先。呼び出し側が所有する。
/// @param[in] width 描画先の幅 [px]。
/// @param[in] height 描画先の高さ [px]。
/// @param[in] view 処理名・進捗・経過時間・レイアウトの種類。
void Progress(HDC dc, int width, int height, const ProgressView& view)
{
    const int left = view.editor ? width / 18 : width / 3;
    const int right = width - left;
    const int y = height - height / 10;
    const int thickness = std::max(2, height / 120);
    const int end = left + static_cast<int>((right - left) * view.progress);
    if (view.editor) {
        Label(dc, view.status, {left, y - height / 8, right - width / 9, y},
              {height / 24, FW_NORMAL, RGB(177, 196, 221)});
        Label(dc, std::to_wstring(std::lround(view.progress * 100)) + L"%",
              {right - width / 9, y - height / 8, right, y}, {height / 24, FW_SEMIBOLD, FOREGROUND, DT_RIGHT});
    }
    Fill(dc, {left, y, right, y + thickness}, RGB(43, 55, 74));
    Fill(dc, {left, y, end, y + thickness}, view.editor ? ACCENT : FOREGROUND);

    // 長い処理でも動作中だと分かるよう、到達済みの区間だけに光を流す。
    const int span = (right - left) / 9;
    const int x = left - span + static_cast<int>((end - left + span) * std::fmod(view.seconds / 1.6f, 1.0f));
    Fill(dc, {std::max(left, x), y, std::min(end, x + span), y + thickness}, RGB(143, 209, 255));
}

void Spinner(HDC dc, int width, int height, float seconds)
{
    const int radius = std::max(6, std::min(width, height) / 56);
    const int x = width - radius * 4;
    const int y = height - radius * 4;
    constexpr int COUNT = 12;
    const int tick = static_cast<int>(seconds * COUNT);
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
    const int dot = std::max(1, radius / 6);
    for (int i = 0; i < COUNT; ++i) {
        const double angle = (tick + i) * (2.0 * std::numbers::pi / COUNT);
        const long cx = x + std::lround(radius * std::cos(angle));
        const long cy = y + std::lround(radius * std::sin(angle));
        const int grey = 46 + 19 * i;
        SetDCBrushColor(dc, RGB(grey, grey, grey));
        Ellipse(dc, cx - dot, cy - dot, cx + dot + 1, cy + dot + 1);
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
}

} // namespace

struct SplashPainter::State {
    SplashSettings settings; ///< 起動時点のプレイヤー設定。
    std::filesystem::path root; ///< 画像の読み込み元。
    bool editor; ///< エディター用レイアウトを使うか。
    std::wstring project; ///< エディターのプロジェクト名、またはゲームの表示名。
    SplashSurface backdrop; ///< 背景色・背景画像・固定の文字を合成したキャッシュ。
    SplashSurface frame; ///< 転送前の完成画像。
    SplashSurface logo; ///< 表示解像度に合わせた乗算済みロゴ。
    BYTE previousAlpha = 0; ///< frame に合成済みのロゴの不透明度。

    bool Prepare(int width, int height, COLORREF color)
    {
        if (!backdrop.Create(width, height) || !frame.Create(width, height)) {
            return false;
        }
        if (editor) {
            EditorBackdrop(backdrop, project);
        } else {
            Fill(backdrop.dc, {0, 0, width, height}, color);
            // 背景を画面いっぱいに配置する。初回合成後は展開した画像を保持しない。
            SplashSurface background;
            const bool hasBackground = LoadSplashImage(root, settings.backgroundImage, background, width, height, true);
            if (hasBackground) {
                AlphaBlend(backdrop.dc, 0, 0, width, height, background.dc, 0, 0, width, height,
                           {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
            }

            // 基準キャンバスを画面に収め、その幅の 44%、高さの 25% をタイトルロゴの上限とする。
            const double scale = std::min(width / 1280.0, height / 720.0);
            const int logoWidth = std::lround(1280 * 0.44 * scale);
            const int logoHeight = std::lround(720 * 0.25 * scale);
            const bool hasLogo = LoadSplashImage(root, settings.logo, logo, logoWidth, logoHeight, false);
            const int luma = 299 * GetRValue(color) + 587 * GetGValue(color) + 114 * GetBValue(color);
            const COLORREF textColor = !hasBackground && luma > 150000 ? RGB(19, 27, 40) : FOREGROUND;
            if (!hasLogo && !hasBackground) {
                const TextStyle titleStyle{static_cast<int>(std::lround(46 * scale)), FW_SEMIBOLD, textColor, DT_CENTER};
                Label(backdrop.dc, project, {width / 10, 0, width - width / 10, height}, titleStyle);
            }
            if (settings.showEngineLogo) {
                const int size = std::lround(28 * scale);
                EngineLogo(backdrop.dc, width / 2 - size * 5 / 2, height * 4 / 5, size, textColor);
            }
        }

        previousAlpha = 0;
        if (!BitBlt(frame.dc, 0, 0, width, height, backdrop.dc, 0, 0, SRCCOPY)) {
            frame.Reset();
            return false;
        }
        return true;
    }

    void AnimateLogo(float seconds)
    {
        if (!logo.dc || previousAlpha == 255) {
            return;
        }
        const float fade = settings.fadeDuration;
        const float t = fade > 0 ? std::clamp(seconds / fade, 0.0f, 1.0f) : 1.0f;
        const auto alpha = static_cast<BYTE>(std::lround(255 * t * t * (3 - 2 * t)));
        if (alpha == previousAlpha) {
            return;
        }
        const int x = (frame.width - logo.width) / 2;
        const int y = (frame.height - logo.height) / 2;
        BitBlt(frame.dc, x, y, logo.width, logo.height, backdrop.dc, x, y, SRCCOPY);
        AlphaBlend(frame.dc, x, y, logo.width, logo.height, logo.dc, 0, 0, logo.width, logo.height,
                   {AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA});
        previousAlpha = alpha;
    }
};

SplashPainter::SplashPainter(const SplashSettings& settings, const std::filesystem::path& projectRoot,
                             bool editor, const std::wstring& projectName)
    : m_state(std::make_unique<State>(settings, projectRoot, editor, projectName))
{
}

SplashPainter::~SplashPainter() = default;

void SplashPainter::Paint(HDC dc, int width, int height, const std::wstring& status, float progress, float elapsedSeconds)
{
    if (!dc || width <= 0 || height <= 0) {
        return;
    }
    State& state = *m_state;
    auto& frame = state.frame;
    if (frame.width != width || frame.height != height) {
        const auto rgb = state.settings.BackgroundRgb();
        const COLORREF color = RGB(rgb >> 16, rgb >> 8, rgb);
        if (!state.Prepare(width, height, color)) {
            Fill(dc, {0, 0, width, height}, color);
            return;
        }
    }

    // 4K でも毎回更新するのはロゴとインジケーターの範囲だけに絞る。
    state.AnimateLogo(elapsedSeconds);
    if (state.editor || state.settings.indicator == SplashIndicator::BAR) {
        const int y = height * 3 / 4;
        BitBlt(frame.dc, 0, y, width, height - y, state.backdrop.dc, 0, y, SRCCOPY);
        const ProgressView view{status, std::clamp(progress, 0.0f, 1.0f), elapsedSeconds, state.editor};
        Progress(frame.dc, width, height, view);
    } else if (state.settings.indicator == SplashIndicator::SPINNER) {
        const int size = std::max(36, std::min(width, height) / 9);
        BitBlt(frame.dc, width - size, height - size, size, size, state.backdrop.dc,
               width - size, height - size, SRCCOPY);
        Spinner(frame.dc, width, height, elapsedSeconds);
    }
    BitBlt(dc, 0, 0, width, height, frame.dc, 0, 0, SRCCOPY);
}

} // namespace fbzz::core
