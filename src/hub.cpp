// 收纳集：长按 Ctrl+Win 弹出，屏幕正中、宽高各占当前屏幕一半的玻璃面板。
//
// 最上面是标签栏：点 + 新建标签，双击标签重命名，鼠标停在标签上点右边的 × 删除（要先确认）。
// 标签下面是这个标签里的应用程序和文件夹：点一下打开，鼠标停在项目上时右上角出现 ×，点了移除。
// 末尾两个格子用来添加程序和文件夹。右上角是关闭按钮：点它或者打开一个项目才收起，不会因为失去焦点自己关。
// 按住面板空白处可以把它拖到别的地方，位置记在设置文件里，下次还在那儿。
//
// 外观跟着设置里的「外观」：材质、深浅、底色、圆角、透明度、图标大小、图标间距、显示标题行。
// 和迷你任务栏一样，玻璃底下亮的时候换成深色字（反过来也一样），免得深色玻璃压在亮窗口上变成一块黑。
// 所有改动马上存进设置文件，设置窗口开着时同步刷新那边显示的标签。
#include "common.h"

#include <cmath>
#include <memory>

using namespace Gdiplus;

namespace app {
namespace {

constexpr wchar_t kClassName[] = L"TaskbarPopupHub";
constexpr wchar_t kPromptClass[] = L"TaskbarPopupHubPrompt";
constexpr wchar_t kPromptHostClass[] = L"TaskbarPopupHubPromptHost";
constexpr int kMaxTabs = 64;

HWND s_hwnd = nullptr;
bool s_open = false;

Glass s_glass;
HDC s_canvasDC = nullptr;
HBITMAP s_canvas = nullptr;
HGDIOBJ s_canvasOld = nullptr;
DWORD* s_bits = nullptr;
int s_canvasW = 0, s_canvasH = 0;
std::vector<DWORD> s_base;  // 画好的玻璃，悬停变化时直接复制
bool s_baseValid = false;

int s_width = 0, s_height = 0;
POINT s_pos = {0, 0};
float s_scale = 1;
float s_radius = 0;
int s_margin = 0;
int s_panelW = 0, s_panelH = 0;
int s_pad = 0, s_topH = 0, s_gap = 0, s_tileW = 0, s_tileH = 0, s_iconPx = 0, s_footerH = 0;
int s_cols = 1;
int s_scroll = 0, s_maxScroll = 0;
RectF s_content;
std::vector<RectF> s_tabRects;
RectF s_addTabRect, s_closeRect;
int s_tab = -1;  // 现在显示的标签，没有标签时是 -1
int s_hoverTab = -1;
int s_hoverTile = -1;
bool s_hoverRemove = false;
bool s_hoverTabDelete = false;  // 鼠标在标签的删除图标上
bool s_hoverAddTab = false;
bool s_hoverClose = false;
bool s_toneValid = false;         // 玻璃底下亮不亮算过没有
bool s_toneFlip = false;          // 字和主题反过来了（深色主题压在亮背景上）
bool s_tonePaletteLight = false;  // 用浅色那套配色（深色字）
bool s_dragging = false;          // 正拖着面板挪位置
POINT s_dragCursor = {0, 0};
POINT s_dragStart = {0, 0};

std::unique_ptr<FontFamily> s_font;
bool s_tracking = false;

enum class TileKind { Item, AddApp, AddFolder };
struct Tile {
    TileKind kind = TileKind::Item;
    std::wstring path;
    std::wstring name;
    std::shared_ptr<Bitmap> icon;
};
std::vector<Tile> s_tiles;

void Present();  // 定义在下面

std::wstring FileStem(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.resize(dot);
    return name;
}

float TextWidth(const std::wstring& text, float sizePx) {
    if (!s_font || text.empty()) return 0;
    Bitmap bmp(1, 1, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    Font font(s_font.get(), sizePx, FontStyleRegular, UnitPixel);
    StringFormat format(StringFormatFlagsNoWrap);
    RectF r;
    g.MeasureString(text.c_str(), -1, &font, PointF(0, 0), &format, &r);
    return r.Width;
}

int TabCount() { return static_cast<int>(g_settings.hubTabs.size()); }

void ClampTab() {
    if (TabCount() == 0) s_tab = -1;
    else if (s_tab < 0 || s_tab >= TabCount()) s_tab = 0;
}

void ReleaseCanvas() {
    if (s_canvasDC) {
        if (s_canvasOld && s_canvasOld != HGDI_ERROR) SelectObject(s_canvasDC, s_canvasOld);
        DeleteDC(s_canvasDC);
    }
    if (s_canvas) DeleteObject(s_canvas);
    s_canvasDC = nullptr;
    s_canvas = nullptr;
    s_canvasOld = nullptr;
    s_bits = nullptr;
    s_canvasW = s_canvasH = 0;
}

bool EnsureCanvas() {
    if (s_canvas && s_canvasW == s_width && s_canvasH == s_height) return true;
    ReleaseCanvas();
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = s_width;
    bi.bmiHeader.biHeight = -s_height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    s_canvas = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!s_canvas) return false;
    s_canvasDC = CreateCompatibleDC(nullptr);
    if (s_canvasDC) s_canvasOld = SelectObject(s_canvasDC, s_canvas);
    if (!bits || !s_canvasOld || s_canvasOld == HGDI_ERROR) {
        ReleaseCanvas();
        return false;
    }
    s_bits = static_cast<DWORD*>(bits);
    s_canvasW = s_width;
    s_canvasH = s_height;
    return true;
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

void StrokeRound(Graphics& g, const RectF& r, float radius, const Color& c, float width) {
    GraphicsPath p;
    AddRoundRect(p, r, radius);
    Pen pen(c, width);
    g.DrawPath(&pen, &p);
}

void DrawText(Graphics& g, const std::wstring& text, float sizePx, int style, const RectF& r, const Color& c,
              StringAlignment align = StringAlignmentNear) {
    Font font(s_font.get(), sizePx, style, UnitPixel);
    StringFormat format(StringFormatFlagsNoWrap);
    format.SetAlignment(align);
    format.SetLineAlignment(StringAlignmentCenter);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    SolidBrush brush(c);
    g.DrawString(text.c_str(), -1, &font, r, &format, &brush);
}

// 项目格子在面板里的位置（已经减掉滚动）
RectF TileRect(int index) {
    if (s_cols < 1) return RectF();
    int col = index % s_cols, row = index / s_cols;
    return RectF(s_content.X + col * (s_tileW + s_gap),
                 s_content.Y + row * (s_tileH + s_gap) - static_cast<float>(s_scroll),
                 static_cast<REAL>(s_tileW), static_cast<REAL>(s_tileH));
}

RectF RemoveBadge(const RectF& tile) {
    float d = 20 * s_scale;
    return RectF(tile.X + tile.Width - d - 2 * s_scale, tile.Y + 2 * s_scale, d, d);
}

// 标签右边的删除图标：鼠标停在标签上才显示（标签向右伸出去一点，给图标腾地方）
float TabDeleteSize() { return 16 * s_scale; }
float TabHoverExtra() { return 12 * s_scale; }
RectF TabDeleteRect(int index) {
    if (index < 0 || index >= static_cast<int>(s_tabRects.size())) return RectF();
    const RectF& tab = s_tabRects[index];
    float d = TabDeleteSize();
    return RectF(tab.X + tab.Width + TabHoverExtra() - d - 2 * s_scale, tab.Y + (tab.Height - d) / 2, d, d);
}

void BuildTiles() {
    s_tiles.clear();
    if (s_tab < 0 || s_tab >= TabCount()) return;
    for (const std::wstring& path : g_settings.hubTabs[s_tab].items) {
        Tile tile;
        tile.kind = TileKind::Item;
        tile.path = path;
        tile.name = ShortcutDisplayName(path);
        if (tile.name.empty()) tile.name = path;
        tile.icon = ShellItemIcon(path, s_iconPx);
        s_tiles.push_back(std::move(tile));
    }
    s_tiles.push_back(Tile{TileKind::AddApp, {}, {}});
    s_tiles.push_back(Tile{TileKind::AddFolder, {}, {}});
}

void LayoutTabs() {
    s_tabRects.clear();
    float tabH = 30 * s_scale;
    float y = s_margin + (s_topH - tabH) / 2;
    float closeSize = 32 * s_scale;
    s_closeRect = RectF(s_margin + s_panelW - s_pad - closeSize, s_margin + (s_topH - closeSize) / 2, closeSize, closeSize);
    float addW = 30 * s_scale;
    float avail = s_panelW - 2 * s_pad - closeSize - 2 * s_gap;
    int n = TabCount();
    std::vector<float> widths(n);
    float natural = addW;
    for (int i = 0; i < n; ++i) {
        widths[i] = TextWidth(g_settings.hubTabs[i].name, 12.5f * s_scale) + 30 * s_scale;
        natural += widths[i] + s_gap;
    }
    if (n > 0 && natural > avail) {
        float each = (avail - addW - (n - 1) * s_gap) / n;
        for (float& w : widths) w = std::max(46 * s_scale, std::min(w, each));
    }
    float x = static_cast<float>(s_margin + s_pad);
    for (int i = 0; i < n; ++i) {
        s_tabRects.push_back(RectF(x, y, widths[i], tabH));
        x += widths[i] + s_gap;
    }
    s_addTabRect = RectF(x, y, addW, tabH);
}

void Layout() {
    POINT cursor;
    GetCursorPos(&cursor);
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {sizeof(mi)};
    if (!GetMonitorInfoW(monitor, &mi)) {
        mi.rcMonitor = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    s_scale = MonitorScale(monitor);

    PopupLook look = LookFromSettings();
    s_radius = static_cast<float>(std::lround(look.radius * s_scale));
    if (s_radius < 1) s_radius = 1;

    // 面板宽高各占当前屏幕的一半
    s_panelW = (mi.rcMonitor.right - mi.rcMonitor.left) / 2;
    s_panelH = (mi.rcMonitor.bottom - mi.rcMonitor.top) / 2;

    s_pad = static_cast<int>(std::lround(18 * s_scale));
    s_topH = static_cast<int>(std::lround(48 * s_scale));
    s_footerH = static_cast<int>(std::lround(24 * s_scale));
    s_gap = static_cast<int>(std::lround((10 + g_settings.iconGap) * s_scale));
    // 图标别画太大：很多程序的图标只有 32 像素的，放大就糊，这里按 38 画
    s_iconPx = static_cast<int>(std::lround(38.0 * g_settings.iconSize / 100.0 * s_scale));
    s_tileW = std::max(static_cast<int>(std::lround(80 * s_scale)),
                       s_iconPx + static_cast<int>(std::lround(24 * s_scale)));
    s_tileH = s_iconPx + static_cast<int>(std::lround(34 * s_scale));
    s_margin = static_cast<int>(std::lround(26 * s_scale));

    s_width = s_panelW + 2 * s_margin;
    s_height = s_panelH + 2 * s_margin;

    // 内容区和上面的标签行之间留一点空，别贴着分隔线
    const int contentGap = static_cast<int>(std::lround(14 * s_scale));
    s_content = RectF(static_cast<REAL>(s_margin + s_pad), static_cast<REAL>(s_margin + s_topH + contentGap),
                      static_cast<REAL>(s_panelW - 2 * s_pad),
                      static_cast<REAL>(s_panelH - s_topH - s_pad - s_footerH - contentGap));

    BuildTiles();
    int count = static_cast<int>(s_tiles.size());
    s_cols = std::max(1, static_cast<int>((s_content.Width + s_gap) / (s_tileW + s_gap)));
    int rows = (count + s_cols - 1) / s_cols;
    float contentH = rows > 0 ? static_cast<float>(rows * s_tileH + (rows - 1) * s_gap) : 0.0f;
    s_maxScroll = std::max(0, static_cast<int>(std::ceil(contentH - s_content.Height)));
    s_scroll = std::clamp(s_scroll, 0, s_maxScroll);

    // 拖过就还在上次拖到的地方（还在鼠标这块屏上时），没拖过就居中
    bool restored = false;
    if (g_settings.hubPosX >= 0 && g_settings.hubPosY >= 0) {
        POINT center = {g_settings.hubPosX + s_width / 2, g_settings.hubPosY + s_height / 2};
        if (MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST) == monitor) {
            s_pos.x = std::clamp(static_cast<int>(g_settings.hubPosX), static_cast<int>(mi.rcMonitor.left),
                                 std::max(static_cast<int>(mi.rcMonitor.left),
                                          static_cast<int>(mi.rcMonitor.right) - s_width));
            s_pos.y = std::clamp(static_cast<int>(g_settings.hubPosY), static_cast<int>(mi.rcMonitor.top),
                                 std::max(static_cast<int>(mi.rcMonitor.top),
                                          static_cast<int>(mi.rcMonitor.bottom) - s_height));
            restored = true;
        }
    }
    if (!restored) {
        s_pos.x = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - s_width) / 2;
        s_pos.y = mi.rcMonitor.top + ((mi.rcMonitor.bottom - mi.rcMonitor.top) - s_height) / 2;
    }

    LayoutTabs();
}

void Commit() {
    SaveSettings();
    SettingsDialog_SettingsChanged();  // 设置窗口开着的话，标签跟着变
}

// ---- 标签操作 ----
bool PromptText(HWND owner, const wchar_t* title, std::wstring& value);  // 玻璃小输入框，定义在下面
bool PromptConfirm(HWND owner, const wchar_t* title, const std::wstring& message,
                   const wchar_t* okLabel);  // 玻璃确认框

void Rebuild() {  // 改了标签 / 项目以后：重排、重画（面板大小不变，玻璃不用重截）
    ClampTab();
    Layout();
    Present();
}

void AddTab() {
    std::wstring name;
    bool ok = PromptText(s_hwnd, Tr(L"新建标签"), name);
    if (!ok) return;
    if (name.empty()) name = Tr(L"新标签");
    if (TabCount() >= kMaxTabs) return;
    g_settings.hubTabs.push_back(HubTab{name, {}});
    s_tab = TabCount() - 1;
    Commit();
    Rebuild();
}

void RenameTab(int index) {
    if (index < 0 || index >= TabCount()) return;
    std::wstring name = g_settings.hubTabs[index].name;
    if (!PromptText(s_hwnd, Tr(L"重命名标签"), name) || name.empty()) return;
    g_settings.hubTabs[index].name = name;
    Commit();
    Rebuild();
}

void DeleteTab(int index) {
    if (index < 0 || index >= TabCount()) return;
    std::wstring text = TrF(L"删除标签「%ls」？里面的项目也会一起删除。", g_settings.hubTabs[index].name.c_str());
    if (!PromptConfirm(s_hwnd, Tr(L"删除标签"), text, L"删除")) return;
    g_settings.hubTabs.erase(g_settings.hubTabs.begin() + index);
    if (s_tab >= TabCount()) s_tab = TabCount() - 1;
    Commit();
    Rebuild();
}

void AddItems(bool folder) {
    std::vector<std::wstring> paths = folder ? Pinned_BrowseFolders(s_hwnd) : Pinned_BrowseShortcuts(s_hwnd);
    if (!s_hwnd || paths.empty() || s_tab < 0 || s_tab >= TabCount()) {
        if (s_hwnd) ForceForeground(s_hwnd);
        return;
    }
    std::vector<std::wstring>& items = g_settings.hubTabs[s_tab].items;
    bool added = false;
    for (const std::wstring& path : paths) {
        if (path.empty()) continue;
        std::wstring key = ToLower(path);
        bool exists = std::any_of(items.begin(), items.end(), [&](const std::wstring& item) { return ToLower(item) == key; });
        if (exists) continue;
        items.push_back(path);
        added = true;
    }
    if (added) {
        Commit();
        Rebuild();
    }
    ForceForeground(s_hwnd);
}

void RemoveItem(int index) {
    if (s_tab < 0 || s_tab >= TabCount()) return;
    std::vector<std::wstring>& items = g_settings.hubTabs[s_tab].items;
    if (index < 0 || index >= static_cast<int>(items.size())) return;
    items.erase(items.begin() + index);
    Commit();
    Rebuild();
}

// ---- 画 ----
struct Palette {
    Color text, subtle, hover, accent, onAccent, fill, stroke;
};

Palette Colors(bool light) {
    PopupLook look = LookFromSettings();
    Color accent = look.customAccent ? Color(255, GetRValue(look.accent), GetGValue(look.accent), GetBValue(look.accent))
                                     : SystemAccent(light);
    Palette p;
    p.text = light ? Color(255, 24, 24, 28) : Color(255, 255, 255, 255);
    p.subtle = light ? Color(165, 24, 24, 28) : Color(170, 255, 255, 255);
    p.hover = light ? Color(28, 0, 0, 0) : Color(38, 255, 255, 255);
    p.accent = accent;
    p.onAccent = ColorLuma(RGB(accent.GetR(), accent.GetG(), accent.GetB())) > 150 ? Color(255, 16, 22, 30)
                                                                                    : Color(255, 255, 255, 255);
    p.fill = light ? Color(22, 0, 0, 0) : Color(26, 255, 255, 255);
    p.stroke = light ? Color(48, 0, 0, 0) : Color(52, 255, 255, 255);
    return p;
}

void DrawBadge(Graphics& g, const RectF& r, const Palette& pal) {
    (void)pal;
    FillRound(g, r, r.Height / 2, Color(235, 200, 40, 30));
    float a = 4 * s_scale, cx = r.X + r.Width / 2, cy = r.Y + r.Height / 2;
    Pen pen(Color(255, 255, 255, 255), std::max(1.0f, 1.4f * s_scale));
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.DrawLine(&pen, cx - a, cy - a, cx + a, cy + a);
    g.DrawLine(&pen, cx - a, cy + a, cx + a, cy - a);
}

void DrawHeader(Graphics& g, const Palette& pal) {
    float tabH = 30 * s_scale;
    for (int i = 0; i < TabCount(); ++i) {
        if (i >= static_cast<int>(s_tabRects.size())) break;
        RectF r = s_tabRects[i];
        // 鼠标停在标签上时，标签向右伸出去一点，右边显示删除图标
        RectF pill = i == s_hoverTab ? RectF(r.X, r.Y, r.Width + TabHoverExtra(), r.Height) : r;
        if (i == s_tab) FillRound(g, pill, tabH / 2, pal.accent);
        else if (i == s_hoverTab) FillRound(g, pill, tabH / 2, pal.hover);
        DrawText(g, g_settings.hubTabs[i].name, 12.5f * s_scale, i == s_tab ? FontStyleBold : FontStyleRegular,
                 RectF(r.X + 10 * s_scale, r.Y, r.Width - 20 * s_scale, r.Height),
                 i == s_tab ? pal.onAccent : pal.text, StringAlignmentCenter);
        if (i == s_hoverTab) {
            RectF badge = TabDeleteRect(i);
            Color cross = i == s_tab ? pal.onAccent : pal.text;
            if (s_hoverTabDelete) {
                FillRound(g, badge, badge.Height / 2, Color(235, 200, 40, 30));
                cross = Color(255, 255, 255, 255);
            }
            float d = badge.Height / 2 - 4 * s_scale, cx = badge.X + badge.Width / 2, cy = badge.Y + badge.Height / 2;
            Pen pen(cross, std::max(1.0f, 1.3f * s_scale));
            pen.SetStartCap(LineCapRound);
            pen.SetEndCap(LineCapRound);
            g.DrawLine(&pen, cx - d, cy - d, cx + d, cy + d);
            g.DrawLine(&pen, cx - d, cy + d, cx + d, cy - d);
        }
    }
    // +
    float a = 7 * s_scale, cx = s_addTabRect.X + s_addTabRect.Width / 2, cy = s_addTabRect.Y + s_addTabRect.Height / 2;
    if (s_hoverAddTab) FillRound(g, s_addTabRect, tabH / 2, pal.hover);
    Pen pen(pal.text, std::max(1.0f, 1.6f * s_scale));
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.DrawLine(&pen, cx - a, cy, cx + a, cy);
    g.DrawLine(&pen, cx, cy - a, cx, cy + a);
    // 关闭按钮
    if (s_hoverClose) FillRound(g, s_closeRect, 8 * s_scale, Color(230, 196, 43, 28));
    float ca = 6 * s_scale, ccx = s_closeRect.X + s_closeRect.Width / 2, ccy = s_closeRect.Y + s_closeRect.Height / 2;
    Pen closePen(s_hoverClose ? Color(255, 255, 255, 255) : pal.text, std::max(1.0f, 1.5f * s_scale));
    closePen.SetStartCap(LineCapRound);
    closePen.SetEndCap(LineCapRound);
    g.DrawLine(&closePen, ccx - ca, ccy - ca, ccx + ca, ccy + ca);
    g.DrawLine(&closePen, ccx - ca, ccy + ca, ccx + ca, ccy - ca);
    // 标题栏底下的分隔线
    Pen line(pal.stroke, 1.0f);
    float y = s_margin + s_topH - 0.5f;
    g.DrawLine(&line, static_cast<REAL>(s_margin + s_pad), y, static_cast<REAL>(s_margin + s_panelW - s_pad), y);
}

void DrawTiles(Graphics& g, const Palette& pal) {
    for (int i = 0; i < static_cast<int>(s_tiles.size()); ++i) {
        RectF r = TileRect(i);
        const Tile& tile = s_tiles[i];
        if (tile.kind == TileKind::Item) {
            if (i == s_hoverTile) FillRound(g, r, 10 * s_scale, pal.hover);
            if (tile.icon) {
                // 画在整像素上，图标按这个大小取的，1:1 贴上去不发虚
                float icon = static_cast<float>(s_iconPx);
                float ix = std::floor(r.X + (r.Width - icon) / 2 + 0.5f);
                float iy = std::floor(r.Y + 8 * s_scale + 0.5f);
                DrawIcon(g, tile.icon.get(), RectF(ix, iy, icon, icon));
            }
            DrawText(g, tile.name, 11.5f * s_scale, FontStyleRegular,
                     RectF(r.X + 4 * s_scale, r.Y + s_iconPx + 10 * s_scale, r.Width - 8 * s_scale, 20 * s_scale),
                     pal.text, StringAlignmentCenter);
            if (i == s_hoverTile) DrawBadge(g, RemoveBadge(r), pal);
        } else {
            bool hot = i == s_hoverTile;
            FillRound(g, r, 10 * s_scale, hot ? pal.fill : Color(0, 0, 0, 0));
            StrokeRound(g, r, 10 * s_scale, pal.stroke, std::max(1.0f, s_scale));
            DrawText(g, Tr(tile.kind == TileKind::AddApp ? L"＋ 添加程序" : L"＋ 添加文件夹"), 12 * s_scale,
                     FontStyleRegular, RectF(r.X, r.Y + 8 * s_scale, r.Width, r.Height - 16 * s_scale), pal.accent,
                     StringAlignmentCenter);
        }
    }
}

void DrawFooter(Graphics& g, const Palette& pal) {
    float y = static_cast<float>(s_margin + s_panelH - s_pad - s_footerH);
    DrawText(g, Tr(L"双击标签重命名，鼠标停在标签上点 × 删除 · 点项目右上角的 × 移除"), 11 * s_scale, FontStyleRegular,
             RectF(static_cast<REAL>(s_margin + s_pad), y, static_cast<REAL>(s_panelW - 2 * s_pad),
                   static_cast<REAL>(s_footerH)),
             pal.subtle);
}

void DrawContent(Graphics& g) {
    Palette pal = Colors(s_tonePaletteLight);
    DrawHeader(g, pal);
    if (TabCount() == 0) {
        RectF area = s_content;
        float mid = area.Y + area.Height / 2;
        DrawText(g, Tr(L"还没有标签"), 15 * s_scale, FontStyleBold,
                 RectF(area.X, mid - 30 * s_scale, area.Width, 24 * s_scale), pal.text, StringAlignmentCenter);
        DrawText(g, Tr(L"点上面的 + 新建标签，再往里添加程序和文件夹"), 12 * s_scale, FontStyleRegular,
                 RectF(area.X, mid, area.Width, 22 * s_scale), pal.subtle, StringAlignmentCenter);
    } else {
        GraphicsState state = g.Save();
        g.SetClip(s_content);
        DrawTiles(g, pal);
        g.Restore(state);
    }
    DrawFooter(g, pal);
}

void Blend(const std::vector<DWORD>& layer) {
    const int w = s_width, h = s_height;
    for (int y = 0; y < h; ++y) {
        const DWORD* src = layer.data() + static_cast<size_t>(y) * w;
        DWORD* dst = s_bits + static_cast<size_t>(y) * w;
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

// 和迷你任务栏一样：玻璃底下亮的时候深色玻璃会显得很闷，这时换成浅色那套配色（深色字），
// 玻璃也跟着提亮；反过来也一样。整块面板一起判断，用一张 1×1 的表交给玻璃。
// 返回：配色或玻璃有没有变（变了的话缓存的玻璃要重画）
bool UpdateTone() {
    const bool theme = s_glass.Light();
    float luma = s_glass.BaseLuma(RectF(static_cast<REAL>(s_margin), static_cast<REAL>(s_margin),
                                        static_cast<REAL>(s_panelW), static_cast<REAL>(s_panelH)),
                                  s_pos);
    // 上次已经反过来了：要多越回去一点才换回主题，背景在分界附近变来变去时不闪
    bool flip = theme ? luma < (s_toneFlip ? 126.0f : 116.0f) : luma > (s_toneFlip ? 118.0f : 128.0f);
    const bool paletteLight = flip ? !theme : theme;
    const bool changed = !s_toneValid || flip != s_toneFlip || paletteLight != s_tonePaletteLight;
    s_toneValid = true;
    s_toneFlip = flip;
    s_tonePaletteLight = paletteLight;
    const float cell = std::max(1.0f, static_cast<float>(std::max(s_width, s_height)));
    bool glassChanged = flip ? s_glass.SetFlip(std::vector<float>{1.0f}, std::vector<float>{1.0f}, 1, 1, cell)
                             : s_glass.SetFlip({}, {}, 0, 0, 1);
    return changed || glassChanged;
}

void Present() {
    if (!s_hwnd || s_width <= 0 || s_height <= 0 || !EnsureCanvas()) return;
    size_t count = static_cast<size_t>(s_width) * s_height;
    if (UpdateTone()) s_baseValid = false;  // 配色反过来了：玻璃要按新的重画
    if (s_baseValid && s_base.size() == count) {
        memcpy(s_bits, s_base.data(), count * sizeof(DWORD));
    } else {
        s_glass.SetScale(s_scale);
        s_glass.Prepare(s_width, s_height,
                        RectF(static_cast<REAL>(s_margin), static_cast<REAL>(s_margin), static_cast<REAL>(s_panelW),
                              static_cast<REAL>(s_panelH)),
                        s_radius);
        s_glass.Render(s_bits, s_pos, 0, 0);
        s_base.assign(s_bits, s_bits + count);
        s_baseValid = true;
    }

    std::vector<DWORD> layer(count, 0);
    Bitmap bmp(s_width, s_height, s_width * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(layer.data()));
    Graphics g(&bmp);
    SetupGraphics(g);
    DrawContent(g);
    Blend(layer);

    SIZE size = {s_width, s_height};
    POINT src = {0, 0};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(s_hwnd, nullptr, &s_pos, &size, s_canvasDC, &src, 0, &blend, ULW_ALPHA);
}

// ---- 新建 / 重命名标签的输入框：和面板一样的玻璃小窗，不用系统对话框 ----
constexpr int kPromptDpiW = 420;  // 96 DPI 下面的面板大小
constexpr int kPromptDpiH = 168;

struct PromptState {
    std::wstring* value = nullptr;
    bool ok = false;
    bool confirm = false;  // 确认框：不显示输入框，只显示一段话
    HWND window = nullptr;
    HWND host = nullptr;  // 盖在玻璃上的圆角输入框（里面是真正的 EDIT，能用输入法）
    HWND edit = nullptr;
    float scale = 1;
    float radius = 16;
    int width = 0, height = 0, margin = 0, pad = 0, panelW = 0, panelH = 0;
    RectF field, okButton, cancelButton;
    bool hoverOk = false, hoverCancel = false;
    bool light = false;
    Glass glass;
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    DWORD* bits = nullptr;
    POINT pos = {};
    std::vector<DWORD> base;
    bool baseValid = false;
    std::wstring title;
    std::wstring message;
    const wchar_t* okLabel = L"确定";
    HBRUSH editBrush = nullptr;
    COLORREF editBg = RGB(44, 44, 50), editText = RGB(255, 255, 255);
    HFONT editFont = nullptr;
};
PromptState s_prompt;
WNDPROC s_promptOldEditProc = nullptr;

void PromptReleaseCanvas() {
    if (s_prompt.dc) {
        if (s_prompt.oldBitmap && s_prompt.oldBitmap != HGDI_ERROR) SelectObject(s_prompt.dc, s_prompt.oldBitmap);
        DeleteDC(s_prompt.dc);
    }
    if (s_prompt.bitmap) DeleteObject(s_prompt.bitmap);
    s_prompt.dc = nullptr;
    s_prompt.bitmap = nullptr;
    s_prompt.oldBitmap = nullptr;
    s_prompt.bits = nullptr;
}

bool PromptEnsureCanvas() {
    if (s_prompt.dc) return true;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = s_prompt.width;
    bi.bmiHeader.biHeight = -s_prompt.height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    s_prompt.bitmap = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!s_prompt.bitmap) return false;
    s_prompt.dc = CreateCompatibleDC(nullptr);
    if (s_prompt.dc) s_prompt.oldBitmap = SelectObject(s_prompt.dc, s_prompt.bitmap);
    if (!bits || !s_prompt.oldBitmap || s_prompt.oldBitmap == HGDI_ERROR) {
        PromptReleaseCanvas();
        return false;
    }
    s_prompt.bits = static_cast<DWORD*>(bits);
    return true;
}

void PromptBlend(const std::vector<DWORD>& layer) {
    const int w = s_prompt.width, h = s_prompt.height;
    for (int y = 0; y < h; ++y) {
        const DWORD* src = layer.data() + static_cast<size_t>(y) * w;
        DWORD* dst = s_prompt.bits + static_cast<size_t>(y) * w;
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

void PromptRender() {
    if (!s_prompt.window || s_prompt.width <= 0 || !PromptEnsureCanvas()) return;
    size_t count = static_cast<size_t>(s_prompt.width) * s_prompt.height;
    if (s_prompt.baseValid && s_prompt.base.size() == count) {
        memcpy(s_prompt.bits, s_prompt.base.data(), count * sizeof(DWORD));
    } else {
        s_prompt.glass.SetScale(s_prompt.scale);
        s_prompt.glass.Prepare(s_prompt.width, s_prompt.height,
                               RectF(static_cast<REAL>(s_prompt.margin), static_cast<REAL>(s_prompt.margin),
                                     static_cast<REAL>(s_prompt.panelW), static_cast<REAL>(s_prompt.panelH)),
                               s_prompt.radius);
        s_prompt.glass.Render(s_prompt.bits, s_prompt.pos, 0, 0);
        s_prompt.base.assign(s_prompt.bits, s_prompt.bits + count);
        s_prompt.baseValid = true;
    }

    std::vector<DWORD> layer(count, 0);
    Bitmap bmp(s_prompt.width, s_prompt.height, s_prompt.width * 4, PixelFormat32bppPARGB,
               reinterpret_cast<BYTE*>(layer.data()));
    Graphics g(&bmp);
    SetupGraphics(g);
    Palette pal = Colors(s_prompt.light);
    float s = s_prompt.scale;
    float left = static_cast<float>(s_prompt.margin + s_prompt.pad);
    DrawText(g, s_prompt.title, 14 * s, FontStyleBold,
             RectF(left, static_cast<REAL>(s_prompt.margin + s_prompt.pad),
                   static_cast<REAL>(s_prompt.panelW - 2 * s_prompt.pad), 26 * s),
             pal.text);
    // 输入框（真正的 EDIT 盖在上面）；确认框就显示一段话
    if (s_prompt.confirm) {
        Font font(s_font.get(), 12.5f * s, FontStyleRegular, UnitPixel);
        StringFormat format;
        format.SetLineAlignment(StringAlignmentCenter);
        format.SetTrimming(StringTrimmingEllipsisWord);
        SolidBrush brush(pal.subtle);
        g.DrawString(s_prompt.message.c_str(), -1, &font, s_prompt.field, &format, &brush);
    } else {
        FillRound(g, s_prompt.field, 8 * s, s_prompt.light ? Color(255, 244, 244, 246) : Color(255, 34, 34, 40));
        StrokeRound(g, s_prompt.field, 8 * s, pal.stroke, 1.0f);
    }
    auto button = [&](const RectF& r, bool primary, bool hover, const wchar_t* label) {
        if (primary) {
            FillRound(g, r, 8 * s, pal.accent);
            if (hover) FillRound(g, r, 8 * s, Color(28, 255, 255, 255));
        } else {
            FillRound(g, r, 8 * s, hover ? pal.hover : pal.fill);
        }
        DrawText(g, Tr(label), 12.5f * s, FontStyleRegular, r, primary ? pal.onAccent : pal.text, StringAlignmentCenter);
    };
    button(s_prompt.okButton, true, s_prompt.hoverOk, s_prompt.okLabel);
    button(s_prompt.cancelButton, false, s_prompt.hoverCancel, L"取消");

    PromptBlend(layer);
    SIZE size = {s_prompt.width, s_prompt.height};
    POINT src = {0, 0};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(s_prompt.window, nullptr, &s_prompt.pos, &size, s_prompt.dc, &src, 0, &blend, ULW_ALPHA);
}

void PromptFinish(bool ok) {
    if (!s_prompt.window) return;
    if (ok && s_prompt.edit && s_prompt.value) {
        wchar_t buf[256] = {};
        GetWindowTextW(s_prompt.edit, buf, ARRAYSIZE(buf));
        *s_prompt.value = buf;
    }
    s_prompt.ok = ok;
    HWND host = s_prompt.host;
    s_prompt.host = nullptr;
    s_prompt.edit = nullptr;
    if (host) DestroyWindow(host);  // 里面的 EDIT 一起销毁
    HWND window = s_prompt.window;
    s_prompt.window = nullptr;
    DestroyWindow(window);
}

LRESULT CALLBACK PromptEditProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN && (wParam == VK_RETURN || wParam == VK_ESCAPE)) {
        PromptFinish(wParam == VK_RETURN);
        return 0;
    }
    return CallWindowProcW(s_promptOldEditProc, h, msg, wParam, lParam);
}

// 输入框那层：只负责给里面的 EDIT 一个背景色（圆角由窗口区域切出来）
LRESULT CALLBACK PromptHostProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CTLCOLOREDIT:
            SetTextColor(reinterpret_cast<HDC>(wParam), s_prompt.editText);
            SetBkColor(reinterpret_cast<HDC>(wParam), s_prompt.editBg);
            return reinterpret_cast<LRESULT>(s_prompt.editBrush);
        case WM_ERASEBKGND: {
            RECT r;
            GetClientRect(h, &r);
            FillRect(reinterpret_cast<HDC>(wParam), &r, s_prompt.editBrush);
            return 1;
        }
    }
    return DefWindowProcW(h, msg, wParam, lParam);
}

LRESULT CALLBACK PromptProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_KEYDOWN:
            if (wParam == VK_RETURN) {
                PromptFinish(true);
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                PromptFinish(false);
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            SetFocus(h);  // 点在小窗空白处也能用键盘
            return 0;
        case WM_MOUSEMOVE: {
            PointF p(static_cast<REAL>(GET_X_LPARAM(lParam)), static_cast<REAL>(GET_Y_LPARAM(lParam)));
            bool ok = s_prompt.okButton.Contains(p), cancel = s_prompt.cancelButton.Contains(p);
            if (ok != s_prompt.hoverOk || cancel != s_prompt.hoverCancel) {
                s_prompt.hoverOk = ok;
                s_prompt.hoverCancel = cancel;
                PromptRender();
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            PointF p(static_cast<REAL>(GET_X_LPARAM(lParam)), static_cast<REAL>(GET_Y_LPARAM(lParam)));
            if (s_prompt.okButton.Contains(p)) {
                PromptFinish(true);
                return 0;
            }
            if (s_prompt.cancelButton.Contains(p)) {
                PromptFinish(false);
                return 0;
            }
            return 0;
        }
        case WM_CLOSE:
            PromptFinish(false);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_DESTROY:
            PromptReleaseCanvas();
            s_prompt.base.clear();
            s_prompt.base.shrink_to_fit();
            s_prompt.baseValid = false;
            s_prompt.glass = Glass();
            if (s_prompt.editBrush) {
                DeleteObject(s_prompt.editBrush);
                s_prompt.editBrush = nullptr;
            }
            if (s_prompt.editFont) {
                DeleteObject(s_prompt.editFont);
                s_prompt.editFont = nullptr;
            }
            s_prompt.window = nullptr;
            return 0;
    }
    return DefWindowProcW(h, msg, wParam, lParam);
}

// value 为空时是确认框：只显示 message，不建输入框；okLabel 是主按钮上的字
bool PromptRun(HWND owner, const wchar_t* title, std::wstring* value, const std::wstring& message,
               const wchar_t* okLabel) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = PromptProc;
        wc.hInstance = g_instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kPromptClass;
        RegisterClassExW(&wc);
        wc = WNDCLASSEXW{sizeof(wc)};
        wc.lpfnWndProc = PromptHostProc;
        wc.hInstance = g_instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kPromptHostClass;
        RegisterClassExW(&wc);
        registered = true;
    }
    if (s_prompt.window) return false;

    float scale = owner ? MonitorScale(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)) : 1;
    PopupLook look = LookFromSettings();
    s_prompt = PromptState{};
    s_prompt.scale = scale;
    s_prompt.value = value;
    s_prompt.confirm = value == nullptr;
    s_prompt.message = message;
    s_prompt.okLabel = okLabel;
    s_prompt.title = title;
    s_prompt.light = look.light;
    s_prompt.radius = std::max(10.0f, static_cast<float>(std::lround(look.radius * scale)));
    s_prompt.margin = static_cast<int>(std::lround(22 * scale));
    s_prompt.pad = static_cast<int>(std::lround(18 * scale));
    s_prompt.panelW = static_cast<int>(std::lround(kPromptDpiW * scale));
    s_prompt.panelH = static_cast<int>(std::lround(kPromptDpiH * scale));
    s_prompt.width = s_prompt.panelW + 2 * s_prompt.margin;
    s_prompt.height = s_prompt.panelH + 2 * s_prompt.margin;

    RECT ownerRect = {0, 0, 0, 0};
    if (owner) GetWindowRect(owner, &ownerRect);
    MONITORINFO mi = {sizeof(mi)};
    HMONITOR monitor = owner ? MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)
                             : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (!GetMonitorInfoW(monitor, &mi)) mi.rcWork = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    int x = owner ? (ownerRect.left + ownerRect.right) / 2 - s_prompt.width / 2
                  : mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - s_prompt.width) / 2;
    int y = owner ? (ownerRect.top + ownerRect.bottom) / 2 - s_prompt.height / 2
                  : mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - s_prompt.height) / 2;
    x = std::clamp(x, static_cast<int>(mi.rcWork.left), std::max(static_cast<int>(mi.rcWork.left),
                                                               static_cast<int>(mi.rcWork.right) - s_prompt.width));
    y = std::clamp(y, static_cast<int>(mi.rcWork.top), std::max(static_cast<int>(mi.rcWork.top),
                                                               static_cast<int>(mi.rcWork.bottom) - s_prompt.height));
    s_prompt.pos = {x, y};

    s_prompt.window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kPromptClass, L"TaskbarPopup",
                                      WS_POPUP, x, y, s_prompt.width, s_prompt.height, owner, nullptr, g_instance, nullptr);
    if (!s_prompt.window) return false;
    BOOL disable = TRUE;
    DwmSetWindowAttribute(s_prompt.window, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));

    // 标题下面放输入框，右下角两个按钮；确认框这块放一段话
    s_prompt.field = RectF(static_cast<REAL>(s_prompt.margin + s_prompt.pad),
                           static_cast<REAL>(s_prompt.margin + s_prompt.pad + std::lround(36 * scale)),
                           static_cast<REAL>(s_prompt.panelW - 2 * s_prompt.pad),
                           static_cast<REAL>(s_prompt.confirm ? std::lround(50 * scale) : std::lround(34 * scale)));
    float bw = static_cast<float>(std::lround(78 * scale)), bh = static_cast<float>(std::lround(28 * scale));
    float by = static_cast<float>(s_prompt.margin + s_prompt.panelH - s_prompt.pad) - bh;
    s_prompt.okButton = RectF(static_cast<REAL>(s_prompt.margin + s_prompt.panelW - s_prompt.pad) - bw, by, bw, bh);
    s_prompt.cancelButton = RectF(s_prompt.okButton.X - 10 * scale - bw, by, bw, bh);

    if (!s_prompt.confirm) {
        s_prompt.editBg = look.light ? RGB(248, 248, 250) : RGB(38, 38, 44);
        s_prompt.editText = look.light ? RGB(24, 24, 28) : RGB(255, 255, 255);
        s_prompt.editBrush = CreateSolidBrush(s_prompt.editBg);
        s_prompt.editFont =
            CreateFontW(-static_cast<int>(std::lround(14 * scale)), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                        DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

        int hx = s_prompt.pos.x + static_cast<int>(s_prompt.field.X);
        int hy = s_prompt.pos.y + static_cast<int>(s_prompt.field.Y);
        int hw = static_cast<int>(s_prompt.field.Width), hh = static_cast<int>(s_prompt.field.Height);
        s_prompt.host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kPromptHostClass, L"", WS_POPUP | WS_CLIPCHILDREN,
                                        hx, hy, hw, hh, s_prompt.window, nullptr, g_instance, nullptr);
        if (!s_prompt.host) {
            PromptFinish(false);
            return false;
        }
        HRGN region = CreateRoundRectRgn(0, 0, hw + 1, hh + 1, std::lround(16 * scale), std::lround(16 * scale));
        SetWindowRgn(s_prompt.host, region, TRUE);

        int insetX = static_cast<int>(std::lround(10 * scale)), insetY = static_cast<int>(std::lround(5 * scale));
        s_prompt.edit =
            CreateWindowExW(0, L"EDIT", value->c_str(), WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, insetX, insetY,
                            hw - 2 * insetX, hh - 2 * insetY, s_prompt.host, nullptr, g_instance, nullptr);
        if (!s_prompt.edit) {
            PromptFinish(false);
            return false;
        }
        SendMessageW(s_prompt.edit, WM_SETFONT, reinterpret_cast<WPARAM>(s_prompt.editFont), TRUE);
        SendMessageW(s_prompt.edit, EM_SETLIMITTEXT, 60, 0);
        s_promptOldEditProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(s_prompt.edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(PromptEditProc)));
    }

    // 截一张背后的玻璃
    RECT window = {s_prompt.pos.x, s_prompt.pos.y, s_prompt.pos.x + s_prompt.width, s_prompt.pos.y + s_prompt.height};
    s_prompt.glass = Glass();
    s_prompt.glass.SetLight(look.light);
    s_prompt.glass.SetStyle(look.style);
    s_prompt.glass.SetTransparency(look.transparency);
    s_prompt.glass.SetTint(look.customTint, look.tint);
    s_prompt.glass.SetScale(scale);
    s_prompt.glass.Capture(window, scale);
    s_prompt.baseValid = false;
    PromptRender();

    ShowWindow(s_prompt.window, SW_SHOW);
    if (s_prompt.host) {
        int hx = s_prompt.pos.x + static_cast<int>(s_prompt.field.X);
        int hy = s_prompt.pos.y + static_cast<int>(s_prompt.field.Y);
        int hw = static_cast<int>(s_prompt.field.Width), hh = static_cast<int>(s_prompt.field.Height);
        ShowWindow(s_prompt.host, SW_SHOW);
        SetWindowPos(s_prompt.host, HWND_TOPMOST, hx, hy, hw, hh, SWP_SHOWWINDOW);
        SetForegroundWindow(s_prompt.host);
        SetFocus(s_prompt.edit);
        SendMessageW(s_prompt.edit, EM_SETSEL, 0, -1);
    } else {
        ForceForeground(s_prompt.window);
        SetFocus(s_prompt.window);
    }
    if (owner) EnableWindow(owner, FALSE);

    MSG msg;
    while (IsWindow(s_prompt.window)) {
        BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (got < 0) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (s_prompt.window) {  // 直接退出了：把残留的窗口收掉
        HWND window2 = s_prompt.window;
        s_prompt.window = nullptr;
        DestroyWindow(window2);
    }
    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    return s_prompt.ok;
}

bool PromptText(HWND owner, const wchar_t* title, std::wstring& value) {
    return PromptRun(owner, title, &value, std::wstring(), L"确定");
}

bool PromptConfirm(HWND owner, const wchar_t* title, const std::wstring& message, const wchar_t* okLabel) {
    return PromptRun(owner, title, nullptr, message, okLabel);
}

void HideHub() {
    if (!s_hwnd || !s_open) return;
    s_open = false;
    s_dragging = false;
    if (GetCapture() == s_hwnd) ReleaseCapture();
    s_hoverTab = s_hoverTile = -1;
    s_hoverRemove = s_hoverAddTab = s_hoverClose = s_hoverTabDelete = false;
    s_tracking = false;
    ShowWindow(s_hwnd, SW_HIDE);
}

void ShowHub() {
    if (!s_hwnd) return;
    if (s_open) HideHub();
    ClampTab();
    s_scroll = 0;
    Layout();

    PopupLook look = LookFromSettings();
    SetWindowPos(s_hwnd, HWND_TOPMOST, s_pos.x, s_pos.y, s_width, s_height, SWP_NOACTIVATE);
    ShowWindow(s_hwnd, SW_HIDE);  // 截图时面板自己不能盖在上面

    RECT window = {s_pos.x, s_pos.y, s_pos.x + s_width, s_pos.y + s_height};
    s_glass = Glass();
    s_glass.SetLight(look.light);
    s_glass.SetStyle(look.style);
    s_glass.SetTransparency(look.transparency);
    s_glass.SetTint(look.customTint, look.tint);
    s_glass.SetScale(s_scale);
    s_glass.Capture(window, s_scale);

    s_baseValid = false;
    s_base.clear();
    s_toneValid = false;
    s_hoverTab = s_hoverTile = -1;
    s_hoverRemove = s_hoverAddTab = s_hoverClose = s_hoverTabDelete = false;
    Present();

    s_open = true;
    ShowWindow(s_hwnd, SW_SHOW);
    ForceForeground(s_hwnd);
    SetFocus(s_hwnd);
    Log(L"收纳集弹出：%d 个标签，当前标签 %d 个项目", TabCount(), s_tab >= 0 ? static_cast<int>(s_tiles.size()) - 2 : 0);
}

void Toggle() {
    if (s_open) HideHub();
    else ShowHub();
}

int HitTab(POINT pt) {
    PointF p(static_cast<REAL>(pt.x), static_cast<REAL>(pt.y));
    for (int i = 0; i < static_cast<int>(s_tabRects.size()); ++i)
        if (s_tabRects[i].Contains(p)) return i;
    return -1;
}

// 鼠标悬停用：标签右边伸出去的那一条（删除图标在那儿）也算在这个标签上
int HitTabHover(POINT pt) {
    int direct = HitTab(pt);
    if (direct >= 0) return direct;
    PointF p(static_cast<REAL>(pt.x), static_cast<REAL>(pt.y));
    for (int i = 0; i < static_cast<int>(s_tabRects.size()); ++i) {
        const RectF& t = s_tabRects[i];
        if (p.X >= t.X && p.X <= t.X + t.Width + TabHoverExtra() && p.Y >= t.Y && p.Y <= t.Y + t.Height) return i;
    }
    return -1;
}

// 内容区里第几个格子，没有返回 -1
int HitTile(POINT pt) {
    PointF p(static_cast<REAL>(pt.x), static_cast<REAL>(pt.y));
    if (!s_content.Contains(p)) return -1;
    int col = static_cast<int>((pt.x - s_content.X) / (s_tileW + s_gap));
    int row = static_cast<int>((pt.y - s_content.Y + s_scroll) / (s_tileH + s_gap));
    if (col < 0 || col >= s_cols || row < 0) return -1;
    int index = row * s_cols + col;
    if (index < 0 || index >= static_cast<int>(s_tiles.size())) return -1;
    if (!TileRect(index).Contains(p)) return -1;
    return index;
}

// 面板上能拖着挪位置的地方：标签、+、关闭按钮、项目格子都有自己要做的事，其余（空白处、标题栏底边）都能拖
bool Draggable(POINT pt) {
    PointF p(static_cast<REAL>(pt.x), static_cast<REAL>(pt.y));
    if (s_closeRect.Contains(p) || s_addTabRect.Contains(p)) return false;
    if (HitTabHover(pt) >= 0) return false;
    if (HitTile(pt) >= 0) return false;
    return true;
}

// 跟着鼠标挪窗口，不超出当前这块屏幕
void DragTo(POINT cursor) {
    int x = s_dragStart.x + (cursor.x - s_dragCursor.x);
    int y = s_dragStart.y + (cursor.y - s_dragCursor.y);
    RECT window = {x, y, x + s_width, y + s_height};
    MONITORINFO mi = {sizeof(mi)};
    if (GetMonitorInfoW(MonitorFromRect(&window, MONITOR_DEFAULTTONEAREST), &mi)) {
        x = std::clamp(x, static_cast<int>(mi.rcMonitor.left),
                       std::max(static_cast<int>(mi.rcMonitor.left), static_cast<int>(mi.rcMonitor.right) - s_width));
        y = std::clamp(y, static_cast<int>(mi.rcMonitor.top),
                       std::max(static_cast<int>(mi.rcMonitor.top), static_cast<int>(mi.rcMonitor.bottom) - s_height));
    }
    if (x == s_pos.x && y == s_pos.y) return;
    s_pos = {x, y};
    SetWindowPos(s_hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// 拖完了：按新位置重新截背景、重画（截图时窗口不能盖在上面）
void Recapture() {
    if (!s_hwnd || s_width <= 0 || s_height <= 0) return;
    ShowWindow(s_hwnd, SW_HIDE);
    RECT window = {s_pos.x, s_pos.y, s_pos.x + s_width, s_pos.y + s_height};
    s_glass.Capture(window, s_scale);
    s_baseValid = false;
    s_base.clear();
    s_toneValid = false;
    Present();
    ShowWindow(s_hwnd, SW_SHOWNA);
}

void UpdateHover(POINT pt) {
    PointF p(static_cast<REAL>(pt.x), static_cast<REAL>(pt.y));
    bool close = s_closeRect.Contains(p);
    bool add = s_addTabRect.Contains(p);
    int tab = HitTabHover(pt);
    int tile = HitTile(pt);
    bool remove = false;
    if (tile >= 0 && s_tiles[tile].kind == TileKind::Item && RemoveBadge(TileRect(tile)).Contains(p)) remove = true;
    bool tabDelete = tab >= 0 && TabDeleteRect(tab).Contains(p);
    if (close == s_hoverClose && add == s_hoverAddTab && tab == s_hoverTab && tile == s_hoverTile &&
        remove == s_hoverRemove && tabDelete == s_hoverTabDelete)
        return;
    s_hoverClose = close;
    s_hoverAddTab = add;
    s_hoverTab = add || close ? -1 : tab;
    s_hoverTile = tile;
    s_hoverRemove = remove;
    s_hoverTabDelete = tabDelete;
    Present();
}

LRESULT CALLBACK HubProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_ACTIVATE;

        // 失去焦点不收起：只有右上角的关闭按钮，或者打开了里面的项目才会收起
        case WM_LBUTTONDOWN: {
            POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (Draggable(pt)) {  // 按住面板空白处拖动它
                s_dragging = true;
                GetCursorPos(&s_dragCursor);
                s_dragStart = s_pos;
                SetCapture(hwnd);
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (s_dragging) {
                POINT cursor;
                GetCursorPos(&cursor);
                DragTo(cursor);
                return 0;
            }
            if (!s_tracking) {
                TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                s_tracking = true;
            }
            UpdateHover(pt);
            return 0;
        }

        case WM_MOUSELEAVE:
            s_tracking = false;
            if (s_hoverTab != -1 || s_hoverTile != -1 || s_hoverAddTab || s_hoverClose || s_hoverRemove ||
                s_hoverTabDelete) {
                s_hoverTab = s_hoverTile = -1;
                s_hoverAddTab = s_hoverClose = s_hoverRemove = s_hoverTabDelete = false;
                Present();
            }
            return 0;

        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            int next = std::clamp(s_scroll - delta / WHEEL_DELTA * static_cast<int>(40 * s_scale), 0, s_maxScroll);
            if (next != s_scroll) {
                s_scroll = next;
                Present();
            }
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            int tab = HitTab(pt);
            if (tab >= 0) RenameTab(tab);
            return 0;
        }

        case WM_LBUTTONUP: {
            POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (s_dragging) {  // 拖动结束：记下位置，按新位置重画
                s_dragging = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                Recapture();
                g_settings.hubPosX = s_pos.x;
                g_settings.hubPosY = s_pos.y;
                SaveSettings();
                return 0;
            }
            PointF p(static_cast<REAL>(pt.x), static_cast<REAL>(pt.y));
            if (s_closeRect.Contains(p)) {
                HideHub();
                return 0;
            }
            if (s_addTabRect.Contains(p)) {
                AddTab();
                return 0;
            }
            int hoverTab = HitTabHover(pt);
            if (hoverTab >= 0 && TabDeleteRect(hoverTab).Contains(p)) {  // 标签右边的删除图标
                DeleteTab(hoverTab);
                return 0;
            }
            int tab = HitTab(pt);
            if (tab >= 0) {
                if (tab != s_tab) {
                    s_tab = tab;
                    s_scroll = 0;
                    Layout();
                    Present();
                }
                return 0;
            }
            int tile = HitTile(pt);
            if (tile < 0) return 0;
            const Tile& item = s_tiles[tile];
            if (item.kind != TileKind::Item) {
                AddItems(item.kind == TileKind::AddFolder);
                return 0;
            }
            if (RemoveBadge(TileRect(tile)).Contains(p)) {
                RemoveItem(tile);
                return 0;
            }
            std::wstring path = item.path;
            HideHub();
            LaunchApp(path);
            return 0;
        }

        case WM_CAPTURECHANGED:
            if (s_dragging) {  // 拖动被别的事情打断：照现在的位置重画
                s_dragging = false;
                Recapture();
            }
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_DESTROY:
            if (GetCapture() == hwnd) ReleaseCapture();
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

void Hub_Init() {
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.style = CS_DBLCLKS;  // 双击标签重命名要用
    wc.lpfnWndProc = HubProc;
    wc.hInstance = g_instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);
    s_hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClassName, L"TaskbarPopup", WS_POPUP, 0, 0,
                             0, 0, nullptr, nullptr, g_instance, nullptr);
    if (s_hwnd) {
        BOOL disable = TRUE;
        DwmSetWindowAttribute(s_hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable, sizeof(disable));
    }

    for (const wchar_t* name : {L"Microsoft YaHei UI", L"Segoe UI"}) {
        s_font = std::make_unique<FontFamily>(name);
        if (s_font->GetLastStatus() == Ok && s_font->IsAvailable()) break;
        s_font.reset();
    }
    if (!s_font) s_font.reset(FontFamily::GenericSansSerif()->Clone());
}

void Hub_Destroy() {
    if (s_hwnd) {
        DestroyWindow(s_hwnd);
        s_hwnd = nullptr;
    }
    s_open = false;
    s_tiles.clear();  // 图标是 GDI+ 位图，要在 GDI+ 关掉之前放掉
    ReleaseCanvas();
    s_base.clear();
    s_base.shrink_to_fit();
    s_baseValid = false;
    s_glass = Glass();
    s_font.reset();
}

void Hub_Configure() {
    if (s_open) ShowHub();  // 外观之类改了：按新的重开一遍
}

void Hub_Refresh() {
    if (s_open) {
        ClampTab();
        Layout();
        Present();
    }
}

void Hub_Show() { ShowHub(); }

void Hub_Hide() { HideHub(); }

void Hub_Toggle() { Toggle(); }

}  // namespace app
