// 读取迷你任务栏最前面的快捷方式，支持两种来源：
//
//   - 系统任务栏固定应用：普通程序读 TaskBar 文件夹里的 .lnk，应用商店应用从
//     注册表 Taskband\Favorites 里的 AppUserModelID 解析；
//   - 用户自定义快捷方式：读设置里保存的 .lnk / .url / .exe 完整路径。
//
// 两种模式由 Settings::pinnedSource 切换，具体加载逻辑互不影响。
#include "common.h"

#include <commoncontrols.h>

#include <map>

namespace app {
namespace {

constexpr wchar_t kTaskbandKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Taskband";
constexpr wchar_t kExplorerAppId[] = L"microsoft.windows.explorer";
constexpr size_t kNotFound = static_cast<size_t>(-1);
// IID_IImageList，MinGW 的 uuid 库里没有，自己定义
constexpr IID kIidImageList = {0x46EB5926, 0x582E, 0x4017, {0x9F, 0xDF, 0xE8, 0x99, 0x8D, 0xAA, 0x09, 0x50}};

struct SystemCache {
    FILETIME folderTime = {};
    std::vector<BYTE> favorites;
    int iconPx = 0;
    bool valid = false;
    std::vector<PinnedApp> apps;
};
struct CustomCache {
    int iconPx = 0;
    std::vector<std::wstring> shortcuts;
    bool valid = false;
    std::vector<PinnedApp> apps;
};
SystemCache s_systemCache;
CustomCache s_customCache;
std::map<std::wstring, std::shared_ptr<Gdiplus::Bitmap>> s_iconCache;  // key: 启动路径 + 尺寸

// ---------------- 系统任务栏固定应用 ----------------

std::wstring PinnedFolder() {
    wchar_t appdata[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH)) return {};
    return std::wstring(appdata) + L"\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar";
}

FILETIME FolderWriteTime(const std::wstring& folder) {
    WIN32_FILE_ATTRIBUTE_DATA data = {};
    GetFileAttributesExW(folder.c_str(), GetFileExInfoStandard, &data);
    return data.ftLastWriteTime;
}

std::vector<BYTE> ReadFavorites() {
    std::vector<BYTE> data;
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kTaskbandKey, 0, KEY_READ, &key) != ERROR_SUCCESS) return data;
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(key, L"Favorites", nullptr, &type, nullptr, &size) == ERROR_SUCCESS && type == REG_BINARY &&
        size > 0) {
        data.resize(size);
        if (RegQueryValueExW(key, L"Favorites", nullptr, nullptr, data.data(), &size) != ERROR_SUCCESS) data.clear();
        else data.resize(size);
    }
    RegCloseKey(key);
    return data;
}

wchar_t CharAt(const std::vector<BYTE>& blob, size_t offset) {
    return static_cast<wchar_t>(blob[offset] | (blob[offset + 1] << 8));
}

bool ShortcutNameAt(const std::vector<BYTE>& blob, size_t start, size_t end, const std::wstring& name) {
    if (end - start < (name.size() + 1) * 2 || CharAt(blob, start + name.size() * 2) != 0) return false;
    std::wstring candidate;
    candidate.reserve(name.size());
    for (size_t i = 0; i < name.size(); ++i) {
        wchar_t ch = CharAt(blob, start + i * 2);
        if (ch == 0) return false;
        candidate += ch;
    }
    int length = static_cast<int>(name.size());
    return CompareStringOrdinal(candidate.c_str(), length, name.c_str(), length, TRUE) == CSTR_EQUAL;
}

size_t ShortcutPosition(const std::vector<BYTE>& blob, const std::wstring& name) {
    // 外壳文件项的 0xbeef0004 扩展记录了长文件名偏移。名称前面是元数据，
    // 不能只凭前面是不是 NUL 判断，也不能把 Code.lnk 匹配成 Visual Studio Code.lnk。
    constexpr size_t kLongNameOffset = 16;
    constexpr size_t kHeaderSize = kLongNameOffset + 2;
    for (size_t i = 0; i + kHeaderSize <= blob.size(); ++i) {
        if (CharAt(blob, i + 4) != 0x0004 || CharAt(blob, i + 6) != 0xbeef) continue;
        size_t size = CharAt(blob, i);
        size_t offset = CharAt(blob, i + kLongNameOffset);
        if (size > blob.size() - i || offset < kHeaderSize || offset >= size) continue;
        if (ShortcutNameAt(blob, i + offset, i + size, name)) return i + offset;
    }
    // 兼容存为单独文件名或带路径的完整字符串的记录。
    for (size_t i = 0; i + (name.size() + 1) * 2 <= blob.size(); ++i) {
        wchar_t before = i >= 2 ? CharAt(blob, i - 2) : 0;
        if ((before == 0 || before == L'\\' || before == L'/') && ShortcutNameAt(blob, i, blob.size(), name))
            return i;
    }
    return kNotFound;
}

bool IsAumidChar(wchar_t c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'.' ||
           c == L'_' || c == L'-' || c == L'!';
}

// 应用商店应用的 AppUserModelID 形如 Microsoft.WindowsStore_8wekyb3d8bbwe!App：
// 包名 + "_" + 13 位发布者哈希 + "!" + 应用 ID
bool LooksLikeAumid(const std::wstring& s) {
    size_t bang = s.find(L'!');
    if (bang == std::wstring::npos || bang + 1 >= s.size() || s.find(L'!', bang + 1) != std::wstring::npos) return false;
    size_t underscore = s.rfind(L'_', bang);
    if (underscore == std::wstring::npos || underscore == 0 || bang - underscore - 1 != 13) return false;
    for (size_t i = underscore + 1; i < bang; ++i)
        if (!((s[i] >= L'a' && s[i] <= L'z') || (s[i] >= L'0' && s[i] <= L'9'))) return false;
    return true;
}

// 找出 Favorites 里所有 AppUserModelID，返回 (位置, 小写 ID)
std::vector<std::pair<size_t, std::wstring>> FindAumids(const std::vector<BYTE>& blob) {
    std::map<std::wstring, size_t> found;
    auto flush = [&](std::wstring& run, size_t start) {
        if (run.size() >= 16 && LooksLikeAumid(run)) {
            std::wstring id = ToLower(run);
            auto it = found.find(id);
            if (it == found.end() || start < it->second) found[id] = start;
        }
        run.clear();
    };
    for (size_t align = 0; align < 2; ++align) {
        std::wstring run;
        size_t start = 0;
        for (size_t o = align; o + 1 < blob.size(); o += 2) {
            wchar_t c = CharAt(blob, o);
            if (IsAumidChar(c)) {
                if (run.empty()) start = o;
                run += c;
            } else {
                flush(run, start);
            }
        }
        flush(run, start);
    }
    std::vector<std::pair<size_t, std::wstring>> result;
    for (auto& [id, pos] : found) result.emplace_back(pos, id);
    return result;
}

// ---------------- 图标与外壳项 ----------------

// IShellItemImageFactory 给的 32 位 DIB → GDI+ 位图。
// 外壳给的是直通 alpha（ARGB）不是预乘的：实测半透明像素里 RGB 经常大于 alpha，
// 当预乘画的话边缘会发白发亮（看上去就是毛刺），所以这里按 ARGB 存。
std::shared_ptr<Gdiplus::Bitmap> BitmapFromDib(HBITMAP hbmp) {
    DIBSECTION ds = {};
    if (GetObjectW(hbmp, sizeof(ds), &ds) != sizeof(ds) || ds.dsBm.bmBitsPixel != 32 || !ds.dsBm.bmBits) return nullptr;
    int w = ds.dsBm.bmWidth, h = ds.dsBm.bmHeight;
    bool bottomUp = ds.dsBmih.biHeight > 0;
    auto bmp = std::make_shared<Gdiplus::Bitmap>(w, h, PixelFormat32bppARGB);
    Gdiplus::Rect rect(0, 0, w, h);
    Gdiplus::BitmapData data;
    if (bmp->LockBits(&rect, Gdiplus::ImageLockModeWrite, PixelFormat32bppARGB, &data) != Gdiplus::Ok) return nullptr;
    bool anyAlpha = false;
    for (int y = 0; y < h; ++y) {
        int srcRow = bottomUp ? h - 1 - y : y;
        BYTE* dst = static_cast<BYTE*>(data.Scan0) + y * data.Stride;
        memcpy(dst, static_cast<const BYTE*>(ds.dsBm.bmBits) + static_cast<size_t>(srcRow) * ds.dsBm.bmWidthBytes, w * 4);
        for (int x = 0; x < w && !anyAlpha; ++x) anyAlpha = dst[x * 4 + 3] != 0;
    }
    // 没有 alpha 通道：全黑说明没取到图（交给调用方换别的办法），否则当成不透明
    bool blank = !anyAlpha;
    if (!anyAlpha) {
        for (int y = 0; y < h; ++y) {
            BYTE* row = static_cast<BYTE*>(data.Scan0) + y * data.Stride;
            for (int x = 0; x < w; ++x) {
                if (row[x * 4] || row[x * 4 + 1] || row[x * 4 + 2]) blank = false;
                row[x * 4 + 3] = 0xFF;
            }
        }
    }
    bmp->UnlockBits(&data);
    return blank ? nullptr : bmp;
}

// .lnk：直接取链接目标（或它指定的图标）的大图标，取最大的一张再缩到实际大小。
// 不取 .lnk 自己的图标，那张是带快捷方式小箭头的合成图，缩到二三十像素时箭头会糊成一团
bool ShortcutIcon(const std::wstring& lnk, int srcPx, std::shared_ptr<Gdiplus::Bitmap>& icon) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return false;
    std::wstring source;
    int index = 0;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        if (SUCCEEDED(file->Load(lnk.c_str(), STGM_READ))) {
            wchar_t iconPath[MAX_PATH * 2] = {};
            if (SUCCEEDED(link->GetIconLocation(iconPath, ARRAYSIZE(iconPath), &index)) && iconPath[0])
                source = iconPath;
            else {
                wchar_t target[MAX_PATH * 2] = {};
                if (SUCCEEDED(link->GetPath(target, ARRAYSIZE(target), nullptr, 0)) && target[0]) source = target;
            }
        }
        file->Release();
    }
    link->Release();
    if (source.empty() || GetFileAttributesW(source.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

    HICON large = nullptr;
    UINT size = static_cast<UINT>(MAKELONG(std::min(srcPx, 256), 16));
    if (FAILED(SHDefExtractIconW(source.c_str(), index, 0, &large, nullptr, size)) || !large) return false;
    icon = BitmapFromIcon(large);
    DestroyIcon(large);
    return icon != nullptr;
}

// 备用：从系统图像列表取图标（32 / 48 / 256 像素）
std::shared_ptr<Gdiplus::Bitmap> IconFromImageList(IShellItem* item, int iconPx) {
    std::shared_ptr<Gdiplus::Bitmap> result;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHGetIDListFromObject(item, &pidl))) return result;
    SHFILEINFOW sfi = {};
    if (SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &sfi, sizeof(sfi), SHGFI_PIDL | SHGFI_SYSICONINDEX)) {
        IImageList* list = nullptr;
        int shil = iconPx > 64 ? 0x4 : (iconPx > 32 ? SHIL_EXTRALARGE : SHIL_LARGE);  // 0x4 = SHIL_JUMBO（256）
        if (SUCCEEDED(SHGetImageList(shil, kIidImageList, reinterpret_cast<void**>(&list))) ||
            (shil == 0x4 && SUCCEEDED(SHGetImageList(SHIL_EXTRALARGE, kIidImageList, reinterpret_cast<void**>(&list))))) {
            HICON icon = nullptr;
            if (SUCCEEDED(list->GetIcon(sfi.iIcon, ILD_TRANSPARENT, &icon)) && icon) {
                result = BitmapFromIcon(icon);
                DestroyIcon(icon);
            }
            list->Release();
        }
    }
    CoTaskMemFree(pidl);
    return result;
}

std::wstring ExtensionOf(const std::wstring& path);  // 定义在下面

// 通过外壳取显示名称和图标；.lnk、.url、.exe、shell:AppsFolder\<AUMID> 都能用
bool DescribeItem(const std::wstring& parsingName, int iconPx, std::wstring& name,
                  std::shared_ptr<Gdiplus::Bitmap>& icon) {
    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromParsingName(parsingName.c_str(), nullptr, IID_PPV_ARGS(&item)))) return false;

    PWSTR display = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &display)) && display) {
        name = display;
        CoTaskMemFree(display);
    }

    std::wstring key = ToLower(parsingName) + L"|" + std::to_wstring(iconPx);
    auto cached = s_iconCache.find(key);
    if (cached != s_iconCache.end()) {
        icon = cached->second;
    } else {
        // .lnk 先取链接目标（或它指定的图标）最大的那张，别用快捷方式自己带小箭头的合成图
        if (ExtensionOf(parsingName) == L".lnk") ShortcutIcon(parsingName, 256, icon);
        IShellItemImageFactory* factory = nullptr;
        if (!icon && SUCCEEDED(item->QueryInterface(IID_PPV_ARGS(&factory)))) {
            HBITMAP hbmp = nullptr;
            // 按实际要画的像素尺寸要：外壳会从最合适的那张图标缩放出这个大小
            if (SUCCEEDED(factory->GetImage(SIZE{iconPx, iconPx}, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbmp)) && hbmp) {
                icon = BitmapFromDib(hbmp);
                DeleteObject(hbmp);
            }
            factory->Release();
        }
        if (!icon) icon = IconFromImageList(item, iconPx);
        // 从大图取来的统一缩到实际显示的像素大小（只缩一次）
        if (icon) icon = FitIcon(icon, iconPx);
        // 取不到图标时先不缓存，下次弹出再试一次，避免一次失败后一直显示空白
        if (icon) s_iconCache[key] = icon;
    }
    item->Release();
    return true;
}

// ---------------- 系统固定应用加载 ----------------

std::vector<PinnedApp> LoadSystem(const std::wstring& folder, const std::vector<BYTE>& favorites, int iconPx) {
    struct Entry {
        size_t order;
        std::wstring sortName;
        PinnedApp app;
    };
    std::vector<Entry> entries;
    // 1. 固定列表里确认过的 .lnk，跳过取消固定后可能残留在文件夹中的文件
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW((folder + L"\\*.lnk").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            Entry e;
            e.order = ShortcutPosition(favorites, fd.cFileName);
            if (e.order == kNotFound) continue;
            e.sortName = ToLower(fd.cFileName);
            e.app.launch = folder + L"\\" + fd.cFileName;
            ReadShortcut(e.app.launch, e.app.exePath, e.app.aumid);
            e.app.exePath = ToLower(e.app.exePath);
            e.app.aumid = ToLower(e.app.aumid);
            if (!DescribeItem(e.app.launch, iconPx, e.app.name, e.app.icon) || e.app.name.empty()) {
                e.app.name = fd.cFileName;
                e.app.name.resize(e.app.name.size() - 4);  // 去掉 .lnk
            }
            entries.push_back(std::move(e));
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    // 2. Favorites 里的应用商店应用（.lnk 已经代表了的跳过）
    for (auto& [pos, id] : FindAumids(favorites)) {
        bool dup = std::any_of(entries.begin(), entries.end(), [&](const Entry& e) { return e.app.aumid == id; });
        if (dup) continue;
        Entry e;
        e.order = pos;
        e.sortName = id;
        e.app.aumid = id;
        e.app.launch = L"shell:AppsFolder\\" + id;
        // 拿不到名称说明这个应用已经卸载了；名称就是 ID 本身的是外壳给认不出的 ID 临时建的项
        if (!DescribeItem(e.app.launch, iconPx, e.app.name, e.app.icon) || e.app.name.empty() ||
            _wcsicmp(e.app.name.c_str(), id.c_str()) == 0)
            continue;
        entries.push_back(std::move(e));
    }
    // 按 Favorites 里的顺序排，同一位置按名称排
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.sortName < b.sortName;
    });
    std::vector<PinnedApp> apps;
    for (auto& e : entries) apps.push_back(std::move(e.app));
    return apps;
}

std::vector<PinnedApp> LoadSystemPinned(int iconPx) {
    std::wstring folder = PinnedFolder();
    FILETIME folderTime = FolderWriteTime(folder);
    std::vector<BYTE> favorites = ReadFavorites();
    // 固定的应用没变就直接用上次的结果，弹出更快
    if (s_systemCache.valid && s_systemCache.iconPx == iconPx &&
        CompareFileTime(&s_systemCache.folderTime, &folderTime) == 0 && s_systemCache.favorites == favorites)
        return s_systemCache.apps;
    s_systemCache.apps = LoadSystem(folder, favorites, iconPx);
    s_systemCache.folderTime = folderTime;
    s_systemCache.favorites = std::move(favorites);
    s_systemCache.iconPx = iconPx;
    s_systemCache.valid = true;
    return s_systemCache.apps;
}

// ---------------- 自定义快捷方式加载 ----------------

std::wstring FileStem(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.resize(dot);
    return name;
}

// 外壳命名空间里的项：回收站、此电脑、网络这类，写成 ::{CLSID}，磁盘上没有这个文件
bool IsShellItemPath(const std::wstring& path) { return path.size() >= 2 && path[0] == L':' && path[1] == L':'; }

std::wstring ExtensionOf(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
    return ToLower(path.substr(dot));
}

std::vector<PinnedApp> LoadCustom(const std::vector<std::wstring>& shortcuts, int iconPx) {
    std::vector<PinnedApp> apps;
    apps.reserve(shortcuts.size());
    for (const std::wstring& path : shortcuts) {
        if (path.empty()) continue;
        // 回收站、网络这类是外壳项（::{...}），不是文件，不能按文件属性过滤掉
        if (!IsShellItemPath(path)) {
            DWORD attrs = GetFileAttributesW(path.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) continue;
        }

        PinnedApp app;
        app.launch = path;
        std::wstring ext = ExtensionOf(path);
        if (ext == L".lnk") {
            ReadShortcut(app.launch, app.exePath, app.aumid);
            app.exePath = ToLower(app.exePath);
            app.aumid = ToLower(app.aumid);
        } else if (ext == L".exe") {
            app.exePath = ToLower(path);
        }
        if (!DescribeItem(app.launch, iconPx, app.name, app.icon) || app.name.empty()) app.name = FileStem(path);
        if (!app.icon && !app.exePath.empty()) {  // .lnk 的图标拿不到时，按目标程序再试一次
            std::wstring ignored;
            DescribeItem(app.exePath, iconPx, ignored, app.icon);
        }
        if (app.name.empty()) app.name = path;
        apps.push_back(std::move(app));
    }
    return apps;
}

std::vector<PinnedApp> LoadCustomPinned(int iconPx) {
    // 快捷方式没变、图标尺寸没变就直接用上次的结果，弹出更快
    if (s_customCache.valid && s_customCache.iconPx == iconPx && s_customCache.shortcuts == g_settings.shortcuts)
        return s_customCache.apps;
    s_customCache.apps = LoadCustom(g_settings.shortcuts, iconPx);
    s_customCache.shortcuts = g_settings.shortcuts;
    s_customCache.iconPx = iconPx;
    s_customCache.valid = true;
    return s_customCache.apps;
}

}  // namespace

// 自定义快捷方式显示的名字：外壳项问外壳要（“回收站”“网络”），普通文件用文件名去掉扩展名
std::wstring ShortcutDisplayName(const std::wstring& path) {
    if (IsShellItemPath(path)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
            PWSTR name = nullptr;
            std::wstring out;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) {
                out = name;
                CoTaskMemFree(name);
            }
            item->Release();
            if (!out.empty()) return out;
        }
    }
    return FileStem(path);
}

std::vector<PinnedApp> LoadPinnedApps(int iconPx) {
    if (g_settings.pinnedSource == kPinnedSourceCustom) return LoadCustomPinned(iconPx);
    return LoadSystemPinned(iconPx);
}

// 判断一个窗口是不是这个快捷方式的：两边都有 AppUserModelID 时比较 ID，否则比较程序路径
bool PinMatchesWindow(const PinnedApp& pin, const WindowEntry& window) {
    if (!pin.aumid.empty() && !window.aumid.empty()) return pin.aumid == window.aumid;
    if (!pin.exePath.empty()) return pin.exePath == window.exePath;
    // 系统的资源管理器快捷方式可能是外壳项目，只有 AppUserModelID，没有 exe 目标。
    if (pin.aumid != kExplorerAppId || window.exePath.empty()) return false;
    static const std::wstring explorerPath = [] {
        wchar_t folder[MAX_PATH];
        UINT length = GetWindowsDirectoryW(folder, ARRAYSIZE(folder));
        if (!length || length >= ARRAYSIZE(folder)) return std::wstring{};
        std::wstring path(folder, length);
        if (path.back() != L'\\') path += L'\\';
        return ToLower(path + L"explorer.exe");
    }();
    return window.exePath == explorerPath;
}

void LaunchApp(const std::wstring& target) { LaunchAsUser(target); }

// 读 .lnk 的目标程序和 AppUserModelID，原样大小写（和窗口比较时由调用方转小写）
void ReadShortcut(const std::wstring& path, std::wstring& exePath, std::wstring& aumid) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
        if (SUCCEEDED(file->Load(path.c_str(), STGM_READ))) {
            wchar_t target[MAX_PATH * 2] = {};
            if (SUCCEEDED(link->GetPath(target, ARRAYSIZE(target), nullptr, 0)) && target[0]) exePath = target;
            IPropertyStore* store = nullptr;
            if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&store)))) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(store->GetValue(kPkeyAppUserModelId, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                    aumid = pv.pwszVal;
                PropVariantClear(&pv);
                store->Release();
            }
        }
        file->Release();
    }
    link->Release();
}

std::shared_ptr<Gdiplus::Bitmap> ShellItemIcon(const std::wstring& parsingName, int iconPx) {
    // 打字筛选时每打一个字都要取一遍，取过的（包括没取到的）直接用缓存，不再创建外壳对象
    auto cached = s_iconCache.find(ToLower(parsingName) + L"|" + std::to_wstring(iconPx));
    if (cached != s_iconCache.end()) return cached->second;
    std::wstring name;
    std::shared_ptr<Gdiplus::Bitmap> icon;
    DescribeItem(parsingName, iconPx, name, icon);
    return icon;
}

void Pinned_ClearCache() {
    s_systemCache = SystemCache();
    s_customCache = CustomCache();
    s_iconCache.clear();
}

std::vector<std::wstring> Pinned_BrowseShortcuts(HWND owner) {
    std::vector<std::wstring> result;
    // 先选从哪加：回收站、网络这类是外壳命名空间里的项，文件选择框里选不到，单独列出来
    POINT at;
    GetCursorPos(&at);
    std::vector<std::wstring> places = {Tr(L"浏览文件..."), Tr(L"回收站"), Tr(L"此电脑"), Tr(L"网络"), Tr(L"控制面板")};
    int pick = GlassMenu_Show(owner, at, places);
    if (pick < 0) return result;
    static const wchar_t* const kShellItems[] = {
        L"::{645FF040-5081-101B-9F08-00AA002F954E}",  // 回收站
        L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}",  // 此电脑
        L"::{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}",  // 网络
        L"::{5399E694-6CE5-4D6C-8FCE-1D8870FDCBA0}",  // 控制面板
    };
    if (pick > 0 && pick <= static_cast<int>(ARRAYSIZE(kShellItems))) {
        result.emplace_back(kShellItems[pick - 1]);
        return result;
    }
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return result;
    // 从“桌面”打开：自己的桌面和公用桌面的快捷方式都在（装在公用桌面的程序像 HeidiSQL 也能选到）
    IShellItem* desktop = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(L"shell:Desktop", nullptr, IID_PPV_ARGS(&desktop)))) {
        dialog->SetFolder(desktop);
        desktop->Release();
    }
    COMDLG_FILTERSPEC filter[] = {{Tr(L"快捷方式 (*.lnk;*.url)"), L"*.lnk;*.url"},
                                  {Tr(L"程序 (*.exe)"), L"*.exe"},
                                  {Tr(L"所有文件 (*.*)"), L"*.*"}};
    dialog->SetFileTypes(static_cast<UINT>(ARRAYSIZE(filter)), filter);
    dialog->SetTitle(Tr(L"添加快捷方式"));
    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options)))
        dialog->SetOptions(static_cast<FILEOPENDIALOGOPTIONS>(options | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST));
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(dialog->GetResults(&items))) {
            DWORD count = 0;
            items->GetCount(&count);
            for (DWORD i = 0; i < count; ++i) {
                IShellItem* item = nullptr;
                if (FAILED(items->GetItemAt(i, &item))) continue;
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    result.emplace_back(path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            items->Release();
        }
    }
    dialog->Release();
    return result;
}

std::vector<std::wstring> Pinned_BrowseFolders(HWND owner) {
    std::vector<std::wstring> result;
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return result;
    dialog->SetTitle(Tr(L"选择文件夹"));
    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options)))
        dialog->SetOptions(static_cast<FILEOPENDIALOGOPTIONS>(options | FOS_PICKFOLDERS | FOS_ALLOWMULTISELECT |
                                                             FOS_FILEMUSTEXIST));
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(dialog->GetResults(&items))) {
            DWORD count = 0;
            items->GetCount(&count);
            for (DWORD i = 0; i < count; ++i) {
                IShellItem* item = nullptr;
                if (FAILED(items->GetItemAt(i, &item))) continue;
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    result.emplace_back(path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
            items->Release();
        }
    }
    dialog->Release();
    return result;
}

bool Pinned_AddShortcuts(const std::vector<std::wstring>& paths) {
    bool added = false;
    for (const std::wstring& path : paths) {
        if (path.empty()) continue;
        std::wstring key = ToLower(path);
        bool exists = std::any_of(g_settings.shortcuts.begin(), g_settings.shortcuts.end(),
                                  [&](const std::wstring& item) { return ToLower(item) == key; });
        if (exists) continue;
        g_settings.shortcuts.push_back(path);
        added = true;
    }
    if (added) {
        SaveSettings();
        Pinned_ClearCache();
        SettingsDialog_SettingsChanged();  // 设置页开着的话，列表跟着更新
        Popup_Refresh();
    }
    return added;
}

bool Pinned_RemoveShortcut(const std::wstring& launch) {
    std::wstring key = ToLower(launch);
    auto it = std::find_if(g_settings.shortcuts.begin(), g_settings.shortcuts.end(),
                           [&](const std::wstring& item) { return ToLower(item) == key; });
    if (it == g_settings.shortcuts.end()) return false;
    g_settings.shortcuts.erase(it);
    SaveSettings();
    Pinned_ClearCache();
    SettingsDialog_SettingsChanged();
    Popup_Refresh();
    return true;
}

}  // namespace app
