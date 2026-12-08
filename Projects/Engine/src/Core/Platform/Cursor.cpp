/// @file    Cursor.cpp
/// @brief   Win32 カーソル状態を Engine API として一元管理する。
/// @author  Hasegawa Jin
/// @date    2026-06-26
#include <Engine/Core/Platform/Cursor.hpp>
#include <Engine/Application.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Input/InputActionMap.hpp>
#include <Engine/Input/Gamepad.hpp>
#include "CursorContext.hpp"
#include "WindowClientCursor.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <type_traits>
#include <cassert>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>

/// @note Engine に画像デコーダーが無く、カーソル画像のためだけに Renderer 経由の texture ロードへ
/// @note 依存すると «core が上位を見る» ことになるため、ここで展開する。STB_IMAGE_STATIC で内部
/// @note リンケージに閉じ Editor 側の stb 実装と衝突させない (このファイルは CMake の unity build から除外)。
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_TGA
#define STBI_ONLY_BMP
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include <stb_image.h>

namespace fbzz::core {

namespace cursor_detail {
namespace {
/// @note プロセス既定のカーソル状態。テストが ScopedCursorContext で差し替えない限りこれが現在になる。
CursorContext g_defaultContext;
CursorContext* g_currentContext = &g_defaultContext;
} // namespace

CursorContext& CurrentCursorContext()
{
    return *g_currentContext;
}

CursorContext* SetCurrentCursorContext(CursorContext* context)
{
    CursorContext* const previous = g_currentContext;
    g_currentContext = context ? context : &g_defaultContext;
    return previous;
}
} // namespace cursor_detail

namespace {

using Request = cursor_detail::CursorRequest;

RECT ToRect(const cursor_detail::ScreenRect& rect)
{
    return RECT{rect.left, rect.top, rect.right, rect.bottom};
}

cursor_detail::ScreenRect FromRect(const RECT& rect)
{
    return cursor_detail::ScreenRect{rect.left, rect.top, rect.right, rect.bottom};
}

/// @brief 現在の状態。Cursor の static 関数はここへ転送する。
cursor_detail::CursorContext& Context()
{
    return cursor_detail::CurrentCursorContext();
}

/// @see https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-destroycursor 使用中と共有カーソルの破棄制約。
void DestroyShapeCursor(HCURSOR retired)
{
    if (!retired) {
        return;
    }
    // 現在のカーソルを破棄する前に、選択中なら共有の矢印に戻す。
    if (GetCursor() == retired) {
        SetCursor(LoadCursor(nullptr, IDC_ARROW));
    }
    DestroyCursor(retired);
}

std::size_t ShapeIndex(CursorShape shape)
{
    const auto index = static_cast<std::size_t>(shape);
    return index < kCursorShapeCount ? index : 0;
}

/// @brief 実効値を決めている要求。優先度が最大で、同値なら «後から積んだ方»。
/// @note 同じ強さの主張が 2 つ並ぶのは «今開いたダイアログ» と «その裏に残っている画面» の
/// @note 関係で、手前に出したものを見せるのが自然なため後勝ちにする。
const Request* WinningRequest()
{
    const Request* best = nullptr;
    for (const Request& r : Context().requests)
        if (!best || r.priority >= best->priority) {
            best = &r;
        }
    return best;
}

/// @brief 拘束矩形をスクリーン座標で解く。
/// @return false ならウィンドウが無く、拘束できない。
/// @note Editor の Game View は Dock から引き剥がすと独立した OS ウィンドウになりメインウィンドウの
/// @note クライアント領域外へ出るため、指定矩形をウィンドウで挟まない。矩形は既に «見えている絵» そのもの。
bool ResolveClipRect(bool hasRegion, float rx, float ry, float rw, float rh, RECT& outRect)
{
    if (hasRegion) {
        if (!(rw >= 1.0f && rh >= 1.0f) || !std::isfinite(rx) || !std::isfinite(ry)
            || !std::isfinite(rw) || !std::isfinite(rh)) {
            return false;
        }
        const double left = rx, top = ry;
        const double right = left + rw, bottom = top + rh;
        if (left < std::numeric_limits<LONG>::min() || top < std::numeric_limits<LONG>::min()
            || right > std::numeric_limits<LONG>::max() || bottom > std::numeric_limits<LONG>::max()) {
            return false;
        }
        outRect = { static_cast<LONG>(rx),
                    static_cast<LONG>(ry),
                    static_cast<LONG>(rx + rw),
                    static_cast<LONG>(ry + rh) };
        return true;
    }

    HWND hwnd = Application::Get().GetWindow().GetHandle();
    if (!hwnd) {
        return false;
    }

    RECT client{};
    GetClientRect(hwnd, &client);
    POINT topLeft{ client.left, client.top };
    POINT bottomRight{ client.right, client.bottom };
    ClientToScreen(hwnd, &topLeft);
    ClientToScreen(hwnd, &bottomRight);
    if (bottomRight.x <= topLeft.x || bottomRight.y <= topLeft.y) {
        return false;
    }

    outRect = { topLeft.x, topLeft.y, bottomRight.x, bottomRight.y };
    return true;
}

void ReleaseClip(bool& clipActive)
{
    Context().lockedMouseMotion = {};
    // 既に外していれば触らない。ClipCursor(nullptr) は «誰の拘束でも» 外す API なので、
    // 自分が張っていないときに毎フレーム呼ぶと他アプリの拘束まで剥がしてしまう。
    if (!clipActive) {
        return;
    }
    RECT current{};
    // ClipCursor は他のアプリケーションと共有される。後から他の所有者が設定した領域は解除しない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-clipcursor カーソルのクリップ領域を所有するアプリケーションの責務。
    const RECT applied = ToRect(Context().appliedClip);
    if (GetClipCursor(&current) && EqualRect(&current, &applied)) {
        ClipCursor(nullptr);
    }
    clipActive = false;
    Context().appliedLock = CursorLockMode::None;
}

/// @note PNG / TGA / BMP から HCURSOR を作る。失敗したら nullptr。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/wingdi/ns-wingdi-bitmapv5header アルファマスク付きの V5 ヘッダー。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/wingdi/nf-wingdi-createdibsection BITMAPINFO の先頭から DIB ヘッダーを渡す契約。
HCURSOR CreateCursorFromImage(const char* path, int hotspotX, int hotspotY)
{
    int width = 0, height = 0, channels = 0;
    unsigned char* pixels = stbi_load(path, &width, &height, &channels, 4);
    if (!pixels || width <= 0 || height <= 0) {
        if (pixels) {
            stbi_image_free(pixels);
        }
        return nullptr;
    }

    // 32bit DIB は BGRA 並び。stb は RGBA で返すので R と B を入れ替える。
    BITMAPV5HEADER header{};
    header.bV5Size        = sizeof(BITMAPV5HEADER);
    header.bV5Width       = width;
    // 負で «上から下» の並びになる
    header.bV5Height      = -height;
    header.bV5Planes      = 1;
    header.bV5BitCount    = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask     = 0x00FF0000;
    header.bV5GreenMask   = 0x0000FF00;
    header.bV5BlueMask    = 0x000000FF;
    header.bV5AlphaMask   = 0xFF000000;

    // API に実在する BITMAPINFO を渡し、その後ろに V5 の残りのバイトを連続して保持する。
    struct Version5BitmapInfo {
        BITMAPINFO info; ///< API へ渡す BITMAPINFO。
        std::array<std::byte, sizeof(BITMAPV5HEADER) - sizeof(BITMAPINFO)> remaining;
    };
    static_assert(std::is_standard_layout_v<Version5BitmapInfo>);
    static_assert(sizeof(Version5BitmapInfo) == sizeof(BITMAPV5HEADER));
    static_assert(offsetof(Version5BitmapInfo, info) == 0);
    static_assert(offsetof(Version5BitmapInfo, remaining) == sizeof(BITMAPINFO));
    static_assert(offsetof(BITMAPV5HEADER, bV5RedMask) == offsetof(BITMAPINFO, bmiColors));
    Version5BitmapInfo bitmap{};
    std::memcpy(&bitmap, &header, sizeof(header));

    void* bits = nullptr;
    HDC screenDC = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screenDC, &bitmap.info, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDC);
    if (!color || !bits) {
        if (color) {
            DeleteObject(color);
        }
        stbi_image_free(pixels);
        return nullptr;
    }

    auto* dst = static_cast<std::uint8_t*>(bits);
    const std::size_t texels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    for (std::size_t i = 0; i < texels; ++i) {
        dst[i * 4 + 0] = pixels[i * 4 + 2];
        dst[i * 4 + 1] = pixels[i * 4 + 1];
        dst[i * 4 + 2] = pixels[i * 4 + 0];
        dst[i * 4 + 3] = pixels[i * 4 + 3];
    }
    stbi_image_free(pixels);

    // ICONINFO はカラーとマスクの両方を要求する。アルファ付き 32bit では
    // マスクは使われないが、渡さないと作成そのものが失敗する。
    HBITMAP mask = CreateBitmap(width, height, 1, 1, nullptr);
    if (!mask) {
        DeleteObject(color);
        return nullptr;
    }

    ICONINFO info{};
    // FALSE = カーソル (ホットスポットが効く)
    info.fIcon    = FALSE;
    info.xHotspot = static_cast<DWORD>(std::clamp(hotspotX, 0, width  - 1));
    info.yHotspot = static_cast<DWORD>(std::clamp(hotspotY, 0, height - 1));
    info.hbmMask  = mask;
    info.hbmColor = color;

    HCURSOR cursor = static_cast<HCURSOR>(CreateIconIndirect(&info));
    DeleteObject(mask);
    DeleteObject(color);
    return cursor;
}

} // namespace

const char* ToString(CursorLockMode mode)
{
    switch (mode) {
    case CursorLockMode::Confined:
        return "Confined";
    case CursorLockMode::Locked:
        return "Locked";
    default:
        return "None";
    }
}

const char* ToString(CursorShape shape)
{
    switch (shape) {
    case CursorShape::Clickable:
        return "Clickable";
    case CursorShape::Grab:
        return "Grab";
    case CursorShape::Text:
        return "Text";
    case CursorShape::Aim:
        return "Aim";
    case CursorShape::Busy:
        return "Busy";
    default:
        return "Default";
    }
}

void Cursor::SetVisible(bool visible)
{
    Context().base.visible = visible;
    Refresh();
}

bool Cursor::Effective()
{
    return Context().control.OwnsGameInput() && Context().windowActive && !Context().suppressed;
}

CursorPolicy Cursor::GetRequestedPolicy()
{
    if (const Request* winner = WinningRequest()) {
        return winner->policy;
    }
    return Context().base;
}

CursorPolicy Cursor::GetEffectivePolicy()
{
    return GetRequestedPolicy();
}

CursorState Cursor::GetState()
{
    auto state = Context().control.Resolve(GetRequestedPolicy(), Context().suppressed, Context().targetAvailable);
    state.effective = {Context().appliedLock, Context().osVisible};
    return state;
}

bool Cursor::IsGameInputOwned()
{
    return Context().control.OwnsGameInput();
}
bool Cursor::CanReadGameInput()
{
    return Context().control.OwnsGameInput();
}

bool Cursor::IsPhysicalInputAllowed()
{
    return Context().control.IsPhysicalInputAllowed();
}

void Cursor::SetPhysicalInputAllowed(bool allowed)
{
    const bool wasOwned = Context().control.OwnsGameInput();
    Context().control.SetPhysicalInputAllowed(allowed);
    if (wasOwned && !allowed) {
        input::Input::CancelGameInput();
        input::InputActionMap::ResetRuntime();
        input::Gamepad::StopAllVibration();
    }
    Context().recenterPending = true;
    Refresh();
}

bool Cursor::AcquireGameInput()
{
    if (Context().control.OwnsGameInput()) {
        return true;
    }
    if (!Context().control.Acquire()) {
        return false;
    }
    input::Input::ConsumeGameInput();
    input::InputActionMap::ResetRuntime();
    Context().recenterPending = true;
    Refresh();
    return true;
}

void Cursor::ReleaseGameInput(CursorSuspendReason reason)
{
    const bool wasOwned = Context().control.OwnsGameInput();
    Context().control.Release(reason);
    if (wasOwned) {
        input::Input::CancelGameInput();
        input::InputActionMap::ResetRuntime();
        input::Gamepad::StopAllVibration();
    }
    Context().recenterPending = true;
    Refresh();
}

const char* ToString(CursorInputOwner owner)
{
    return owner == CursorInputOwner::GAME ? "Game" : "Host";
}

const char* ToString(CursorSuspendReason reason)
{
    switch (reason) {
    case CursorSuspendReason::NONE:
        return "None";
    case CursorSuspendReason::NOT_PLAYING:
        return "Not playing";
    case CursorSuspendReason::RELEASED:
        return "Released";
    case CursorSuspendReason::WINDOW_INACTIVE:
        return "Window focus lost; click to reacquire";
    case CursorSuspendReason::GAME_VIEW_UNFOCUSED:
        return "Game View unfocused";
    case CursorSuspendReason::PAUSED:
        return "Paused";
    case CursorSuspendReason::HOST_OVERRIDE:
        return "Cursor override: Free";
    case CursorSuspendReason::TARGET_UNAVAILABLE:
        return "Game target unavailable";
    case CursorSuspendReason::WINDOW_MOVING:
        return "Window moving";
    default:
        return "Unknown";
    }
}

CursorPolicy Cursor::GetBasePolicy()
{
    return Context().base;
}

void Cursor::Refresh()
{
    ApplyLock();
    ApplyVisibility();
    ApplyShape();
}

void Cursor::ApplyVisibility(bool force)
{
    // 効かせない状況では隠したままにしない。ShowCursor はスレッド単位なので実害は薄いが、
    // 復帰失敗でカーソルが消えたまま残る事故を構造的に潰しておく。
    const bool wanted = Context().control.Resolve(GetRequestedPolicy(), Context().suppressed, Context().targetAvailable).effective.visible;
    if (!force && wanted == Context().osVisible) {
        return;
    }
    Context().osVisible = wanted;

    // ShowCursor は内部カウンタ式の API なので目的の表示状態になるまで補正する。Editor と
    // GameView の両方がカーソルを触るため、1 回呼ぶだけでは実表示状態とずれることがある。
    int count = ShowCursor(wanted ? TRUE : FALSE);
    if (wanted) {
        while (count < 0) {
            count = ShowCursor(TRUE);
        }
    } else {
        while (count >= 0) {
            count = ShowCursor(FALSE);
        }
    }
}

bool Cursor::IsVisible()
{
    return GetEffectivePolicy().visible;
}

void Cursor::SetLockMode(CursorLockMode mode)
{
    if (Context().base.lockMode != mode) {
        Context().recenterPending = true;
    }
    Context().base.lockMode = mode;
    Refresh();
}

CursorLockMode Cursor::GetLockMode()
{
    return GetEffectivePolicy().lockMode;
}

void Cursor::Apply(const CursorPolicy& policy)
{
    if (Context().base.lockMode != policy.lockMode) {
        Context().recenterPending = true;
    }
    Context().base = policy;
    Refresh();
}

CursorRequestId Cursor::Push(const CursorPolicy& policy, int priority,
                             std::uint32_t owner, const char* label)
{
    assert(Context().nextRequestId != kInvalidCursorRequest && "Cursor request identity exhausted");
    if (Context().nextRequestId == kInvalidCursorRequest) {
        std::abort();
    }
    Request request{};
    request.id       = Context().nextRequestId++;
    request.priority = priority;
    request.policy   = policy;
    request.owner    = owner;
    request.label    = label ? label : "";
    Context().requests.push_back(std::move(request));
    Refresh();
    return Context().requests.back().id;
}

void Cursor::UpdateRequest(CursorRequestId id, const CursorPolicy& policy)
{
    if (id == kInvalidCursorRequest) {
        return;
    }
    for (Request& r : Context().requests) {
        if (r.id != id) {
            continue;
        }
        if (r.policy.lockMode == policy.lockMode && r.policy.visible == policy.visible) {
            return;
        }
        r.policy = policy;
        Refresh();
        return;
    }
}

void Cursor::Release(CursorRequestId id)
{
    if (id == kInvalidCursorRequest) {
        return;
    }
    const auto it = std::find_if(Context().requests.begin(), Context().requests.end(),
                                 [id](const Request& r) { return r.id == id; });
    if (it == Context().requests.end()) {
        return;
    }
    Context().requests.erase(it);
    Refresh();
}

bool Cursor::IsRequestActive(CursorRequestId id)
{
    return id != kInvalidCursorRequest && std::any_of(Context().requests.begin(), Context().requests.end(),
                                              [id](const Request& request) { return request.id == id; });
}

void Cursor::ClearRequests()
{
    Context().requests.clear();
    Context().base = CursorPolicy{};
    Context().shape = CursorShape::Default;
    Refresh();
}

std::size_t Cursor::GetRequestCount()
{
    return Context().requests.size();
}

bool Cursor::GetRequest(std::size_t index, CursorRequestInfo& out)
{
    if (index >= Context().requests.size()) {
        return false;
    }

    // 優先度の高い順・同値なら後から積んだ順。実効値を決めている要求が必ず先頭に来る。
    std::vector<const Request*> sorted;
    sorted.reserve(Context().requests.size());
    for (const Request& r : Context().requests) {
        sorted.push_back(&r);
    }
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const Request* a, const Request* b) {
                         if (a->priority != b->priority) {
                             return a->priority > b->priority;
                         }
                         return a->id > b->id;
                     });

    const Request& r = *sorted[index];
    const Request* winner = WinningRequest();

    out          = CursorRequestInfo{};
    out.id       = r.id;
    out.priority = r.priority;
    out.policy   = r.policy;
    out.owner    = r.owner;
    out.active   = winner && winner->id == r.id;
    std::snprintf(out.label, sizeof(out.label), "%s", r.label.c_str());
    return true;
}

bool Cursor::SetShapeImage(CursorShape shape, const char* path, float hotspotX, float hotspotY)
{
    const std::size_t index = ShapeIndex(shape);
    HCURSOR created = (path && *path)
        ? CreateCursorFromImage(path, static_cast<int>(hotspotX), static_cast<int>(hotspotY))
        : nullptr;
    if (path && *path && !created) {
        FBZZ_LOG_WARN("Cursor: failed to load cursor image '%s' for shape %s.",
                      path, ToString(shape));
        return false;
    }

    const HCURSOR retired = Context().shapeCursors[index];
    Context().shapeCursors[index] = created;
    ApplyShape();
    DestroyShapeCursor(retired);
    return created != nullptr;
}

void Cursor::ClearShapeImages()
{
    std::array<HCURSOR, kCursorShapeCount> retired{};
    std::copy_n(Context().shapeCursors, retired.size(), retired.begin());
    std::fill_n(Context().shapeCursors, retired.size(), nullptr);
    ApplyShape();
    for (const HCURSOR cursor : retired) {
        DestroyShapeCursor(cursor);
    }
}

void Cursor::SetShape(CursorShape shape)
{
    if (Context().shape == shape) {
        return;
    }
    Context().shape = shape;
    ApplyShape();
}

CursorShape Cursor::GetShape()
{
    return Context().shape;
}

bool cursor_detail::TrySetWindowClientCursor(HWND window)
{
    if (!Context().appliedCursor || window != Context().cursorWindow) {
        return false;
    }
    SetCursor(Context().appliedCursor);
    return true;
}

void Cursor::ApplyShape()
{
    const HCURSOR wanted = Effective() ? Context().shapeCursors[ShapeIndex(Context().shape)] : nullptr;
    if (!wanted && !Context().appliedCursor) {
        return;
    }

    const HWND window = wanted ? Application::Get().GetWindow().GetHandle() : Context().cursorWindow;
    Context().cursorWindow = wanted ? window : nullptr;
    Context().appliedCursor = window ? wanted : nullptr;

    // ポインターが停止中でも、対象のクライアント領域ではゲームの形状変更を即時反映する。
    /// @see https://learn.microsoft.com/en-us/windows/win32/menurc/wm-setcursor クライアント判定と既定処理。
    POINT screen{};
    if (!window || GetCapture() || !GetCursorPos(&screen) || WindowFromPoint(screen) != window) {
        return;
    }
    POINT client = screen;
    RECT bounds{};
    if (!ScreenToClient(window, &client) || !GetClientRect(window, &bounds) || !PtInRect(&bounds, client)) {
        return;
    }
    SetCursor(Context().appliedCursor ? Context().appliedCursor : LoadCursor(nullptr, IDC_ARROW));
}

void Cursor::SetClipRegion(float x, float y, float width, float height)
{
    if (!Context().hasClipRegion || Context().clipX != x || Context().clipY != y || Context().clipWidth != width || Context().clipHeight != height) {
        Context().recenterPending = true;
    }
    Context().hasClipRegion = true;
    Context().clipX      = x;
    Context().clipY      = y;
    Context().clipWidth  = width;
    Context().clipHeight = height;
}

void Cursor::ClearClipRegion()
{
    if (Context().hasClipRegion) {
        Context().recenterPending = true;
    }
    Context().hasClipRegion = false;
}

void Cursor::SetWindowActive(bool active)
{
    if (Context().windowActive == active) {
        return;
    }
    Context().windowActive = active;
    Context().control.SetWindowActive(active);
    if (!active) {
        input::Input::ResetNativeState();
        input::InputActionMap::ResetRuntime();
        input::Gamepad::StopAllVibration();
    }
    Context().recenterPending = true;
    Refresh();
}

void Cursor::SetSuppressed(bool suppressed)
{
    if (Context().suppressed == suppressed) {
        return;
    }
    Context().suppressed = suppressed;
    Context().recenterPending = true;
    Refresh();
}

bool Cursor::IsSuppressed()
{
    return Context().suppressed;
}

namespace {

/// @note 相対移動を優先し、座標差は相対パケットが届かないフレームにだけ使う。
bool RecenterLockedCursor(const RECT& clip, bool sampleMovement)
{
    const int centerX = (clip.left + clip.right) / 2;
    const int centerY = (clip.top + clip.bottom) / 2;
    math::Vector2 delta{};
    POINT position{};
    const auto relative = Context().lockedMouseMotion.Take();
    if (sampleMovement) {
        if (relative) {
            delta = *relative;
        } else if (GetCursorPos(&position)) {
            delta = { static_cast<float>(position.x - centerX),
                      static_cast<float>(position.y - centerY) };
        }
    }
    if (!SetCursorPos(centerX, centerY)) {
        input::Input::OverrideMouseDelta({});
        return false;
    }
    input::Input::OverrideMouseDelta(delta);
    return true;
}

} // namespace

void cursor_detail::HandleRelativeMouseMotion(int x, int y)
{
    if (Context().appliedLock == CursorLockMode::Locked && !Context().recenterPending) {
        Context().lockedMouseMotion.Add(x, y);
    }
}

void Cursor::SampleLockedMouseDelta()
{
    if (Context().appliedLock != CursorLockMode::Locked || Context().recenterPending || !Effective()) {
        return;
    }
    Context().recenterPending = !RecenterLockedCursor(ToRect(Context().appliedClip), true);
}

void Cursor::ApplyLock()
{
    const CursorLockMode lockMode = GetRequestedPolicy().lockMode;
    Context().targetAvailable = true;
    if (!Effective() || lockMode == CursorLockMode::None) {
        ReleaseClip(Context().clipActive);
        Context().appliedLock = CursorLockMode::None;
        Context().recenterPending = true;
        ApplyVisibility();
        return;
    }

    RECT clipRect{};
    if (!ResolveClipRect(Context().hasClipRegion, Context().clipX, Context().clipY, Context().clipWidth, Context().clipHeight, clipRect)) {
        ReleaseClip(Context().clipActive);
        Context().targetAvailable = false;
        Context().recenterPending = true;
        ApplyVisibility();
        return;
    }

    const RECT previousClip = ToRect(Context().appliedClip);
    const bool modeChanged = Context().appliedLock != lockMode || !EqualRect(&clipRect, &previousClip);
    if (modeChanged) {
        Context().lockedMouseMotion = {};
    }
    if (!ClipCursor(&clipRect)) {
        ReleaseClip(Context().clipActive);
        Context().targetAvailable = false;
        Context().recenterPending = true;
        ApplyVisibility();
        return;
    }
    Context().appliedClip = FromRect(clipRect);
    Context().clipActive = true;
    Context().appliedLock = lockMode;

    if (lockMode == CursorLockMode::Locked && (modeChanged || Context().recenterPending)) {
        if (!RecenterLockedCursor(clipRect, false)) {
            ReleaseClip(Context().clipActive);
            Context().targetAvailable = false;
            Context().recenterPending = true;
            ApplyVisibility();
            return;
        }
        Context().recenterPending = false;
    }
    ApplyVisibility();
}

void Cursor::ResetForEditor()
{
    // 安全復元なので、追跡している状態が実際とずれていても必ず表示へ戻す。
    // ここが «カーソルが消えたまま帰ってこない» の最後の砦。要求そのものを畳むので、
    // 一時的な取り上げ (SetSuppressed) とは別物。Play の終了時にだけ呼ぶこと。
    Context().control.Release(CursorSuspendReason::NOT_PLAYING);
    input::Input::CancelGameInput();
    input::InputActionMap::ResetRuntime();
    input::Gamepad::StopAllVibration();
    Context().recenterPending = true;
    Context().suppressed = false;
    Context().requests.clear();
    Context().base = CursorPolicy{};
    Context().shape = CursorShape::Default;
    ClearShapeImages();
    ClearClipRegion();
    ApplyLock();
    ApplyVisibility(true);
}

} // namespace fbzz::core
