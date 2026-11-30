// 迷你任务栏空白处右键的玻璃小菜单：材质、圆角、透明度、配色都跟着设置里的外观走，
// 和迷你任务栏、收纳集看起来是一套。鼠标停在项上高亮，左键选中，
// Esc、点到别处、失去焦点（WM_ACTIVATE 的 WA_INACTIVE / WM_KILLFOCUS）都取消。
#include "common.h"

#include <cmath>
#include <memory>

using namespace Gdiplus;

namespace app {
namespace {

constexpr wchar_t kClassName[] = L"TaskbarPopupGlassMenu";

struct MenuState {
    HWND window = nullptr;
    int result = -1;
    bool done = false;
    bool tracking = false;  // 已经登记了鼠标离开的通知
    bool lostActivation = false;  // 点到别处关掉的：外面那个窗口要留着前台
    float scale = 1;
    float radius = 10;
    int width = 0, height = 0;  // 窗口大小（含阴影留边）
    int margin = 0, padX = 0, padY = 0, itemH = 0, panelW = 0, panelH = 0;
    std::vector<std::wstring> items;
    std::vector<RectF> textRects;
    std::vector<RectF> hotRects;
    int hover = -1;
    bool themeLight = false;    // 设置里的深浅
    bool paletteLight = false;  // 文字实际用的配色（背景一亮就反过来）
    Glass glass;
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    DWORD* bits = nullptr;
    POINT pos = {};
    std::vector<DWORD> base;  // 画好的玻璃，悬停变化时直接复制
    bool baseValid = false;
    std::unique_ptr<FontFamily> font;
};

MenuState s_menu;

void Render();
void Finish(int index);

void ReleaseCanvas() {
    if (s_menu.dc) {
        if (s_menu.oldBitmap && s_menu.oldBitmap != HGDI_ERROR) SelectObject(s_menu.dc, s_menu.oldBitmap);
        DeleteDC(s_menu.dc);
    }
    if (s_menu.bitmap) DeleteObject(s_menu.bitmap);
    s_menu.dc = nullptr;
    s_menu.bitmap = nullptr;
    s_menu.oldBitmap = nullptr;
    s_menu.bits = nullptr;
}

bool EnsureCanvas() {
    if (s_menu.dc) return true;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = s_menu.width;
    bi.bmiHeader.biHeight = -s_menu.height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    s_menu.bitmap = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!s_menu.bitmap) return false;
    s_menu.dc = CreateCompatibleDC(nullptr);
    if (s_menu.dc) s_menu.oldBitmap = SelectObject(s_menu.dc, s_menu.bitmap);
    if (!bits || !s_menu.oldBitmap || s_menu.oldBitmap == HGDI_ERROR) {
        ReleaseCanvas();
        return false;
    }
    s_menu.bits = static_cast<DWORD*>(bits);
    return true;
}

void Blend(const std::vector<DWORD>& layer) {
    const int w = s_menu.width, h = s_menu.height;
    for (int y = 0; y < h; ++y) {
        const DWORD* src = layer.data() + static_cast<size_t>(y) * w;
        DWORD* dst = s_menu.bits + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            DWORD p = src[x];
            DWORD a = p >> 24;
            if (a == 0) continue;
            if (a == 255) {
                dst[x] = p;
                continue;
            }
            DWORD d = dst[x], out = 0, keep = 255 - a;
            for (int shift = 0; shift < 32; shift += 8)
                out |= std::min<DWORD>(255, ((p >> shift) & 0xFF) + (((d >> shift) & 0xFF) * keep + 127) / 255) << shift;
            dst[x] = out;
        }
    }
}

void SetupGraphics(Graphics& g) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
}

void FillRound(Graphics& g, const RectF& r, float radius, const Color& c) {
    GraphicsPath p;
    AddRoundRect(p, r, radius);
    SolidBrush b(c);
    g.FillPath(&b, &p);
}

// 和迷你任务栏、收纳集一样的配色：深色玻璃配白字，浅色玻璃配深色字；悬停是 10% ~ 15% 的半透明色
struct MenuColors {
    Color text, hot;
};
MenuColors Colors() {
    MenuColors c;
    c.text = s_menu.paletteLight ? Color(255, 24, 24, 28) : Color(255, 255, 255, 255);
    c.hot = s_menu.paletteLight ? Color(28, 0, 0, 0) : Color(38, 255, 255, 255);
    return c;
}

float MeasureWidth(const std::wstring& text, float sizePx) {
    if (!s_menu.font || text.empty()) return 0;
    Bitmap bmp(1, 1, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    Font font(s_menu.font.get(), sizePx, FontStyleRegular, UnitPixel);
    StringFormat format(StringFormatFlagsNoWrap);
    RectF r;
    g.MeasureString(text.c_str(), -1, &font, PointF(0, 0), &format, &r);
    return r.Width;
}

void DrawItemText(Graphics& g, const std::wstring& text, const RectF& r, const Color& c) {
    Font font(s_menu.font.get(), 12.5f * s_menu.scale, FontStyleRegular, UnitPixel);
    StringFormat format(StringFormatFlagsNoWrap);
    format.SetLineAlignment(StringAlignmentCenter);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    SolidBrush brush(c);
    g.DrawString(text.c_str(), -1, &font, r, &format, &brush);
}

// 背景亮的时候换成浅色那套配色（深色字），玻璃也跟着 SetFlip，和收纳集的 UpdateTone 一样
void ApplyTone() {
    const float luma = s_menu.glass.BaseLuma(
        RectF(static_cast<REAL>(s_menu.margin), static_cast<REAL>(s_menu.margin),
              static_cast<REAL>(s_menu.panelW), static_cast<REAL>(s_menu.panelH)),
        s_menu.pos);
    const bool flip = s_menu.themeLight ? luma < 116.0f : luma > 128.0f;
    s_menu.paletteLight = flip ? !s_menu.themeLight : s_menu.themeLight;
    const float cell = std::max(1.0f, static_cast<float>(std::max(s_menu.width, s_menu.height)));
    if (flip)
        s_menu.glass.SetFlip(std::vector<float>{1.0f}, std::vector<float>{1.0f}, 1, 1, cell);
    else
        s_menu.glass.SetFlip({}, {}, 0, 0, 1);
}

void Render() {
    if (!s_menu.window || s_menu.width <= 0 || s_menu.height <= 0 || !EnsureCanvas()) return;
    const size_t count = static_cast<size_t>(s_menu.width) * static_cast<size_t>(s_menu.height);
    if (s_menu.baseValid && s_menu.base.size() == count) {
        memcpy(s_menu.bits, s_menu.base.data(), count * sizeof(DWORD));
    } else {
        s_menu.glass.SetScale(s_menu.scale);
        s_menu.glass.Prepare(s_menu.width, s_menu.height,
                             RectF(static_cast<REAL>(s_menu.margin), static_cast<REAL>(s_menu.margin),
                                   static_cast<REAL>(s_menu.panelW), static_cast<REAL>(s_menu.panelH)),
                             s_menu.radius);
        s_menu.glass.Render(s_menu.bits, s_menu.pos, 0, 0);
        s_menu.base.assign(s_menu.bits, s_menu.bits + count);
        s_menu.baseValid = true;
    }

    std::vector<DWORD> layer(count, 0);
    Bitmap bmp(s_menu.width, s_menu.height, s_menu.width * 4, PixelFormat32bppPARGB,
               reinterpret_cast<BYTE*>(layer.data()));
    Graphics g(&bmp);
    SetupGraphics(g);
    const MenuColors colors = Colors();
    const float hotRadius = std::max(4.0f, 6.0f * s_menu.scale);
    for (size_t i = 0; i < s_menu.items.size(); ++i) {
        if (static_cast<int>(i) == s_menu.hover) FillRound(g, s_menu.hotRects[i], hotRadius, colors.hot);
        DrawItemText(g, s_menu.items[i], s_menu.textRects[i], colors.text);
    }

    Blend(layer);
    SIZE size = {s_menu.width, s_menu.height};
    POINT src = {0, 0};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(s_menu.window, nullptr, &s_menu.pos, &size, s_menu.dc, &src, 0, &blend, ULW_ALPHA);
}

// 鼠标在哪一项上，没有时 -1
int ItemAt(int x, int y) {
    if (x < s_menu.margin || x >= s_menu.margin + s_menu.panelW) return -1;
    const int local = y - s_menu.margin - s_menu.padY;
    const int count = static_cast<int>(s_menu.items.size());
    if (local < 0 || local >= s_menu.itemH * count) return -1;
    return local / s_menu.itemH;
}

void Finish(int index) {
    if (s_menu.done) return;
    s_menu.done = true;
    s_menu.result = index;
    HWND window = s_menu.window;
    s_menu.window = nullptr;
    if (window) DestroyWindow(window);
}

LRESULT CALLBACK MenuProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEMOVE: {
            const int hover = ItemAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (hover != s_menu.hover) {
                s_menu.hover = hover;
                Render();
            }
            if (!s_menu.tracking) {
                TRACKMOUSEEVENT track = {sizeof(track)};
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = h;
                TrackMouseEvent(&track);
                s_menu.tracking = true;
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            s_menu.tracking = false;
            if (s_menu.hover != -1) {
                s_menu.hover = -1;
                Render();
            }
            return 0;
        case WM_LBUTTONDOWN:
            return 0;
        case WM_LBUTTONUP: {
            const int item = ItemAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            if (item >= 0) Finish(item);
            return 0;
        }
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                Finish(-1);
                return 0;
            }
            break;
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && !s_menu.done) {
                s_menu.lostActivation = true;
                Finish(-1);
                return 0;
            }
            break;
        case WM_KILLFOCUS:
            if (!s_menu.done) {
                s_menu.lostActivation = true;
                Finish(-1);
            }
            return 0;
        case WM_CLOSE:
            Finish(-1);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_DESTROY:
            ReleaseCanvas();
            s_menu.base.clear();
            s_menu.base.shrink_to_fit();
            s_menu.baseValid = false;
            s_menu.glass = Glass();
            s_menu.window = nullptr;
            return 0;
    }
    return DefWindowProcW(h, msg, wParam, lParam);
}

}  // namespace

int GlassMenu_Show(HWND owner, POINT screenPt, const std::vector<std::wstring>& items) {
    if (items.empty() || s_menu.window) return -1;

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = MenuProc;
        wc.hInstance = g_instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    const HMONITOR monitor = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    const float scale = MonitorScale(monitor);
    const PopupLook look = LookFromSettings();

    s_menu = MenuState{};
    s_menu.scale = scale;
    s_menu.items = items;
    s_menu.themeLight = look.light;
    s_menu.paletteLight = look.light;

    for (const wchar_t* name : {L"Microsoft YaHei UI", L"Segoe UI"}) {
        s_menu.font = std::make_unique<FontFamily>(name);
        if (s_menu.font->GetLastStatus() == Ok && s_menu.font->IsAvailable()) break;
        s_menu.font.reset();
    }
    if (!s_menu.font) s_menu.font.reset(FontFamily::GenericSansSerif()->Clone());

    // 尺寸：文字最宽的那一项加左右内边距，每项 30（按缩放），最小宽度 140
    float textW = 0;
    for (const std::wstring& item : s_menu.items) textW = std::max(textW, MeasureWidth(item, 12.5f * scale));
    s_menu.itemH = static_cast<int>(std::lround(30 * scale));
    s_menu.padX = static_cast<int>(std::lround(14 * scale));
    s_menu.padY = static_cast<int>(std::lround(7 * scale));
    s_menu.margin = std::max(10, static_cast<int>(std::lround(14 * scale)));
    s_menu.panelW = std::max(static_cast<int>(std::lround(140 * scale)),
                             static_cast<int>(std::lround(textW)) + 2 * s_menu.padX);
    s_menu.panelH = 2 * s_menu.padY + s_menu.itemH * static_cast<int>(s_menu.items.size());
    s_menu.width = s_menu.panelW + 2 * s_menu.margin;
    s_menu.height = s_menu.panelH + 2 * s_menu.margin;
    int radius = std::max(1, static_cast<int>(std::lround(look.radius * scale)));
    radius = std::min(radius, s_menu.panelH / 2);
    s_menu.radius = static_cast<float>(radius);

    const int insetX = std::max(4, static_cast<int>(std::lround(5 * scale)));
    for (size_t i = 0; i < s_menu.items.size(); ++i) {
        const float top = static_cast<float>(s_menu.margin + s_menu.padY + static_cast<int>(i) * s_menu.itemH);
        s_menu.textRects.emplace_back(static_cast<REAL>(s_menu.margin + s_menu.padX), top,
                                      static_cast<REAL>(s_menu.panelW - 2 * s_menu.padX),
                                      static_cast<REAL>(s_menu.itemH));
        s_menu.hotRects.emplace_back(static_cast<REAL>(s_menu.margin + insetX), top,
                                     static_cast<REAL>(s_menu.panelW - 2 * insetX),
                                     static_cast<REAL>(s_menu.itemH));
    }

    // 摆在鼠标那里；右边 / 下边放不下就向左 / 向上翻，最后夹在工作区里
    MONITORINFO mi = {sizeof(mi)};
    if (!GetMonitorInfoW(monitor, &mi))
        mi.rcWork = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    int x = screenPt.x, y = screenPt.y;
    if (x + s_menu.width > mi.rcWork.right) x = screenPt.x - s_menu.width;
    if (y + s_menu.height > mi.rcWork.bottom) y = screenPt.y - s_menu.height;
    x = std::clamp(x, static_cast<int>(mi.rcWork.left),
                   std::max(static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right) - s_menu.width));
    y = std::clamp(y, static_cast<int>(mi.rcWork.top),
                   std::max(static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - s_menu.height));
    s_menu.pos = {x, y};

    s_menu.window =
        CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kClassName, L"TaskbarPopup", WS_POPUP, x, y,
                        s_menu.width, s_menu.height, owner, nullptr, g_instance, nullptr);
    if (!s_menu.window) {
        s_menu.font.reset();
        s_menu.items.clear();
        return -1;
    }
    BOOL disable = TRUE;
    DwmSetWindowAttribute(s_menu.window, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));

    // 截一张背后的玻璃（这时窗口还没显示，截到的是底下的迷你任务栏）
    RECT window = {x, y, x + s_menu.width, y + s_menu.height};
    s_menu.glass = Glass();
    s_menu.glass.SetLight(look.light);
    s_menu.glass.SetStyle(look.style);
    // 透明度最小按 50 画：再透（不透明度低于一半）菜单上的字就看不清了
    s_menu.glass.SetTransparency(std::min(look.transparency, 50));
    s_menu.glass.SetTint(look.customTint, look.tint);
    s_menu.glass.SetScale(scale);
    s_menu.glass.Capture(window, scale);
    ApplyTone();
    s_menu.baseValid = false;
    Render();

    ShowWindow(s_menu.window, SW_SHOW);
    ForceForeground(s_menu.window);
    SetFocus(s_menu.window);

    MSG msg;
    while (IsWindow(s_menu.window)) {
        BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (got < 0) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (s_menu.window) {  // 直接退出了：把残留的窗口收掉
        HWND window2 = s_menu.window;
        s_menu.window = nullptr;
        DestroyWindow(window2);
    }
    const int result = s_menu.result;
    const bool lostActivation = s_menu.lostActivation;
    s_menu.items.clear();
    s_menu.textRects.clear();
    s_menu.hotRects.clear();
    s_menu.font.reset();
    s_menu = MenuState{};
    // 菜单关了，前台还回迷你任务栏；点到别处关掉时外面那个窗口留着前台
    if (owner && !lostActivation) SetForegroundWindow(owner);
    return result;
}

}  // namespace app
