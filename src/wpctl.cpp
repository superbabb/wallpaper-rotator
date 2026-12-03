// wpctl.exe — 可配置 Windows 壁纸轮换工具（引擎 + GUI 一体）
// 无第三方依赖，Win32 API + C++17 静态链接。
//
// 用法（命令行）：
//   wpctl.exe              双击打开 GUI（无参数）
//   wpctl.exe apply [--dry-run]  按配置选当天壁纸并设置
//   wpctl.exe next               下一张（洗牌/顺序模式，遍历完前不重复）
//   wpctl.exe set <图片路径>      设置指定图片为壁纸
//   wpctl.exe enable              保存配置 + 注册计划任务 + 立即应用
//   wpctl.exe disable             移除计划任务（保留当前壁纸）
//   wpctl.exe restore             还原备份壁纸并停用
//   wpctl.exe status              显示配置/当天图片/计划任务状态
//   wpctl.exe install             安装到 %LOCALAPPDATA%\WallpaperRotator 并启用
//   wpctl.exe uninstall           还原壁纸、删除任务与安装目录
//   wpctl.exe <命令> --config <ini>  用指定配置文件

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <algorithm>
#include <filesystem>
#include <cwchar>
#include <cstdio>
#include <cstdint>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shcore.lib")
#pragma comment(lib, "uuid.lib")

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// 基础工具
// ---------------------------------------------------------------------------

static std::wstring lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static std::wstring normPath(std::wstring s) {
    for (auto& c : s) if (c == L'/') c = L'\\';
    return lower(s);
}

// 通配符匹配（'*' 跨分隔符，'?' 单字符；大小写不敏感）
static bool wildmatch(const std::wstring& pat, const std::wstring& s) {
    size_t p = 0, si = 0, star = std::wstring::npos, mark = 0;
    while (si < s.size()) {
        if (p < pat.size() && (pat[p] == L'?' || towlower(pat[p]) == towlower(s[si]))) { p++; si++; }
        else if (p < pat.size() && pat[p] == L'*') { star = p++; mark = si; }
        else if (star != std::wstring::npos) { p = star + 1; si = ++mark; }
        else return false;
    }
    while (p < pat.size() && pat[p] == L'*') p++;
    return p == pat.size();
}

static std::wstring trim(std::wstring s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    size_t b = s.find_last_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    return s.substr(a, b - a + 1);
}

static std::wstring GetExeDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p = buf;
    size_t i = p.find_last_of(L'\\');
    return (i == std::wstring::npos) ? p : p.substr(0, i);
}

static void logline(const std::wstring& msg) {
    std::wstring dir = GetExeDir();
    std::wstring file = dir + L"\\wpctl.log";
    HANDLE h = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        SYSTEMTIME st; GetLocalTime(&st);
        wchar_t head[64];
        swprintf_s(head, L"[%04d-%02d-%02d %02d:%02d:%02d] ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        std::wstring line = head + msg + L"\r\n";
        DWORD w = 0;
        WriteFile(h, line.c_str(), (DWORD)(line.size() * sizeof(wchar_t)), &w, nullptr);
        CloseHandle(h);
    }
}

// 控制台输出（GUI 子系统程序：控制台用 WriteConsole，管道/重定向用 UTF-8 字节）
static std::string toUtf8(const std::wstring& w);
static HANDLE g_out = nullptr;
static bool g_outIsConsole = false;
static void ensureConsole() {
    if (g_out) return;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE) {
        g_out = h;
        g_outIsConsole = (GetFileType(h) == FILE_TYPE_CHAR);
        return;
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h && h != INVALID_HANDLE_VALUE) { g_out = h; g_outIsConsole = (GetFileType(h) == FILE_TYPE_CHAR); }
    }
}
static void print(const std::wstring& s) {
    ensureConsole();
    if (!g_out) return;
    if (g_outIsConsole) {
        DWORD w = 0;
        WriteConsoleW(g_out, s.c_str(), (DWORD)s.size(), &w, nullptr);
    } else {
        std::string u8 = toUtf8(s);
        DWORD w = 0;
        WriteFile(g_out, u8.data(), (DWORD)u8.size(), &w, nullptr);
    }
}
static void println(const std::wstring& s) { print(s + L"\r\n"); }

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------

struct Pattern {
    std::wstring pat;      // 已规范化小写
    bool hasWildcard;
};

struct Config {
    std::wstring mode = L"date";         // date | sequence | shuffle
    std::wstring fit = L"fill";          // fill | fit | stretch | center | tile | span
    std::wstring extensions = L"jpg,jpeg,png,bmp";
    std::vector<std::wstring> include;
    std::vector<Pattern> exclude;
};

static std::wstring g_configPath;

static std::wstring ConfigPath() {
    if (!g_configPath.empty()) return g_configPath;
    std::wstring exe = GetExeDir();
    std::wstring portable = exe + L"\\wpctl.ini";
    if (fs::exists(portable)) return portable;
    wchar_t appdata[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appdata)))
        return std::wstring(appdata) + L"\\WallpaperRotator\\wpctl.ini";
    return portable;
}

static void parsePatterns(const std::vector<std::wstring>& src, std::vector<Pattern>& out) {
    out.clear();
    for (auto& s : src) {
        std::wstring t = trim(s);
        if (t.empty()) continue;
        Pattern p;
        p.hasWildcard = (t.find(L'*') != std::wstring::npos || t.find(L'?') != std::wstring::npos);
        p.pat = normPath(t);
        out.push_back(p);
    }
}

static bool isExcluded(const std::wstring& lowerFullPath, const std::vector<Pattern>& pats) {
    for (auto& p : pats) {
        if (p.hasWildcard) {
            if (wildmatch(p.pat, lowerFullPath)) return true;
        } else {
            if (lowerFullPath == p.pat) return true;
            if (p.pat.size() < lowerFullPath.size() &&
                lowerFullPath.compare(0, p.pat.size(), p.pat) == 0 &&
                lowerFullPath[p.pat.size()] == L'\\') return true;
        }
    }
    return false;
}

static Config LoadConfig() {
    Config c;
    std::wstring path = ConfigPath();
    std::wstring section;
    std::vector<std::wstring> include, exclude;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") == 0 && f) {
        char buf[8192];
        while (fgets(buf, sizeof(buf), f)) {
            std::wstring w;
            int len = (int)strlen(buf);
            w.resize(MultiByteToWideChar(CP_UTF8, 0, buf, len, nullptr, 0));
            MultiByteToWideChar(CP_UTF8, 0, buf, len, &w[0], (int)w.size());
            std::wstring t = trim(w);
            if (t.empty()) continue;
            if (t[0] == L';' || t[0] == L'#') continue;
            if (t[0] == L'[' && t.back() == L']') { section = lower(trim(t.substr(1, t.size() - 2))); continue; }
            if (section == L"general") {
                size_t eq = t.find(L'=');
                if (eq == std::wstring::npos) continue;
                std::wstring k = lower(trim(t.substr(0, eq)));
                std::wstring v = trim(t.substr(eq + 1));
                if (k == L"mode") c.mode = lower(v);
                else if (k == L"fit") c.fit = lower(v);
                else if (k == L"extensions") c.extensions = lower(v);
            } else if (section == L"include") {
                std::wstring v = t;
                size_t eq = t.find(L'=');
                if (eq != std::wstring::npos) v = trim(t.substr(eq + 1));
                if (!v.empty()) include.push_back(v);
            } else if (section == L"exclude") {
                std::wstring v = t;
                size_t eq = t.find(L'=');
                if (eq != std::wstring::npos) v = trim(t.substr(eq + 1));
                if (!v.empty()) exclude.push_back(v);
            }
        }
        fclose(f);
    }
    if (c.mode != L"date" && c.mode != L"sequence" && c.mode != L"shuffle") c.mode = L"date";
    if (include.empty()) include.push_back(L"D:\\Wallpapers\\1920x1080");
    if (exclude.empty()) {
        exclude.push_back(L"**\\thumbnails\\**");
        exclude.push_back(L"**\\素材库\\**");
        exclude.push_back(L"**\\其他尺寸\\**");
        exclude.push_back(L"**\\_*");
    }
    c.include = include;
    parsePatterns(exclude, c.exclude);
    return c;
}

static bool WriteFileText(const std::wstring& path, const std::string& utf8) {
    std::wstring dir = path;
    size_t i = dir.find_last_of(L'\\');
    if (i != std::wstring::npos) {
        std::wstring d = dir.substr(0, i);
        fs::create_directories(d);
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    fwrite(utf8.data(), 1, utf8.size(), f);
    fclose(f);
    return true;
}

static std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static void SaveConfig(const Config& c) {
    std::string out;
    out += "[general]\n";
    out += "mode=" + toUtf8(c.mode) + "\n";
    out += "fit=" + toUtf8(c.fit) + "\n";
    out += "extensions=" + toUtf8(c.extensions) + "\n\n";
    out += "[include]\n";
    for (auto& p : c.include) out += "path=" + toUtf8(p) + "\n";
    out += "\n[exclude]\n";
    for (auto& p : c.exclude) out += "pattern=" + toUtf8(p.pat) + "\n";
    WriteFileText(ConfigPath(), out);
}

// ---------------------------------------------------------------------------
// 状态（备份壁纸 / 洗牌牌堆与游标）
// ---------------------------------------------------------------------------

struct State {
    std::wstring backup;      // 启用前壁纸
    std::wstring lastDate;    // sequence/shuffle：上次自动换图的日期 YYYYMMDD
    std::vector<int> deck;    // 图片索引的排列（sequence 为恒等序，shuffle 为洗牌序）
    long long pos = 0;        // 游标：deck 中的当前位置
    std::wstring deckSig;     // 图片列表指纹（列表变化时重建牌堆）
    std::wstring deckMode;    // 牌堆是给哪个 mode 建的
};

static std::wstring StatePath() {
    std::wstring p = ConfigPath();
    size_t i = p.find_last_of(L'\\');
    return p.substr(0, i) + L"\\wpctl.state";
}

// 解析逗号分隔的整数序列
static std::vector<int> parseDeck(const std::wstring& s) {
    std::vector<int> v;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t c = s.find(L',', pos);
        std::wstring one = (c == std::wstring::npos) ? s.substr(pos) : s.substr(pos, c - pos);
        std::wstring t = trim(one);
        if (!t.empty()) v.push_back(_wtoi(t.c_str()));
        if (c == std::wstring::npos) break;
        pos = c + 1;
    }
    return v;
}

static State LoadState() {
    State s;
    std::wstring path = StatePath();
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") == 0 && f) {
        char buf[8192];
        while (fgets(buf, sizeof(buf), f)) {
            std::wstring w;
            int len = (int)strlen(buf);
            w.resize(MultiByteToWideChar(CP_UTF8, 0, buf, len, nullptr, 0));
            MultiByteToWideChar(CP_UTF8, 0, buf, len, &w[0], (int)w.size());
            std::wstring t = trim(w);
            size_t eq = t.find(L'=');
            if (eq == std::wstring::npos) continue;
            std::wstring k = trim(t.substr(0, eq));
            std::wstring v = trim(t.substr(eq + 1));
            if (k == L"backup") s.backup = v;
            else if (k == L"lastDate") s.lastDate = v;
            else if (k == L"deck") s.deck = parseDeck(v);
            else if (k == L"pos") s.pos = _wtoi64(v.c_str());
            else if (k == L"deckSig") s.deckSig = v;
            else if (k == L"deckMode") s.deckMode = v;
        }
        fclose(f);
    }
    return s;
}

static std::wstring deckToStr(const std::vector<int>& d) {
    std::wstring out;
    for (size_t i = 0; i < d.size(); ++i) {
        if (i) out += L",";
        out += std::to_wstring(d[i]);
    }
    return out;
}

static void SaveState(const State& s) {
    std::string out;
    out += "backup=" + toUtf8(s.backup) + "\n";
    out += "lastDate=" + toUtf8(s.lastDate) + "\n";
    out += "pos=" + std::to_string(s.pos) + "\n";
    out += "deckSig=" + toUtf8(s.deckSig) + "\n";
    out += "deckMode=" + toUtf8(s.deckMode) + "\n";
    out += "deck=" + toUtf8(deckToStr(s.deck)) + "\n";
    WriteFileText(StatePath(), out);
}

// ---------------------------------------------------------------------------
// 壁纸 API（IDesktopWallpaper，多显示器；失败回退 SystemParametersInfo）
// ---------------------------------------------------------------------------

static int FitToPosition(const std::wstring& fit) {
    if (fit == L"fit") return DWPOS_FIT;
    if (fit == L"stretch") return DWPOS_STRETCH;
    if (fit == L"center") return DWPOS_CENTER;
    if (fit == L"tile") return DWPOS_TILE;
    if (fit == L"span") return DWPOS_SPAN;
    return DWPOS_FILL;
}

static bool SetWallpaperFile(const std::wstring& file, const std::wstring& fit) {
    if (!fs::exists(file)) return false;
    bool ok = false;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool comInit = SUCCEEDED(hr);
    if (SUCCEEDED(hr)) {
        IDesktopWallpaper* dw = nullptr;
        hr = CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_IDesktopWallpaper, (void**)&dw);
        if (SUCCEEDED(hr) && dw) {
            dw->SetPosition((DESKTOP_WALLPAPER_POSITION)FitToPosition(fit));
            UINT count = 0;
            dw->GetMonitorDevicePathCount(&count);
            bool any = false;
            for (UINT i = 0; i < count; ++i) {
                LPWSTR mid = nullptr;
                if (SUCCEEDED(dw->GetMonitorDevicePathAt(i, &mid)) && mid) {
                    if (SUCCEEDED(dw->SetWallpaper(mid, file.c_str()))) any = true;
                    CoTaskMemFree(mid);
                }
            }
            if (count == 0) any = SUCCEEDED(dw->SetWallpaper(nullptr, file.c_str()));
            ok = any;
            dw->Release();
        }
        if (comInit) CoUninitialize();
    }
    if (!ok) {
        SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (PVOID)file.c_str(), SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
        ok = true;
    }
    return ok;
}

static std::wstring GetCurrentWallpaper() {
    std::wstring result;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool comInit = SUCCEEDED(hr);
    if (SUCCEEDED(hr)) {
        IDesktopWallpaper* dw = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_IDesktopWallpaper, (void**)&dw)) && dw) {
            UINT count = 0;
            dw->GetMonitorDevicePathCount(&count);
            LPCWSTR target = nullptr;
            LPWSTR mid = nullptr;
            if (count > 0 && SUCCEEDED(dw->GetMonitorDevicePathAt(0, &mid)) && mid) target = mid;
            LPWSTR wp = nullptr;
            if (SUCCEEDED(dw->GetWallpaper(target, &wp)) && wp) { result = wp; CoTaskMemFree(wp); }
            if (mid) CoTaskMemFree(mid);
            dw->Release();
        }
        if (comInit) CoUninitialize();
    }
    if (result.empty()) {
        wchar_t buf[1024] = { 0 };
        if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, 1024, buf, 0)) result = buf;
    }
    if (result.empty() || result == L"TranscodedWallpaper") {
        wchar_t buf[1024] = { 0 };
        DWORD sz = sizeof(buf);
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_READ, &k) == ERROR_SUCCESS) {
            if (RegQueryValueExW(k, L"WallPaper", nullptr, nullptr, (LPBYTE)buf, &sz) == ERROR_SUCCESS) result = buf;
            RegCloseKey(k);
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// 文件枚举与选图
// ---------------------------------------------------------------------------

static bool extOk(const std::wstring& name, const Config& c) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring e = lower(name.substr(dot));
    std::wstring list = lower(c.extensions);
    size_t pos = 0;
    while (pos <= list.size()) {
        size_t cc = list.find(L',', pos);
        std::wstring one = (cc == std::wstring::npos) ? list.substr(pos) : list.substr(pos, cc - pos);
        if (!one.empty()) {
            std::wstring ext = (one[0] == L'.') ? one : (L"." + one);
            if (ext == e) return true;
        }
        if (cc == std::wstring::npos) break;
        pos = cc + 1;
    }
    return false;
}

static std::vector<std::wstring> GatherImages(const Config& c) {
    std::vector<std::wstring> out;
    for (auto& inc : c.include) {
        std::wstring p = trim(inc);
        if (p.empty()) continue;
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) {
            if (extOk(p, c)) {
                if (!isExcluded(normPath(p), c.exclude)) out.push_back(p);
            }
        } else if (fs::is_directory(p, ec)) {
            for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                if (it->is_regular_file(ec)) {
                    std::wstring f = it->path().wstring();
                    if (extOk(f, c)) {
                        if (!isExcluded(normPath(f), c.exclude)) out.push_back(f);
                    }
                }
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const std::wstring& a, const std::wstring& b) {
        return lower(a) < lower(b);
    });
    return out;
}

static int DayOfYear(const SYSTEMTIME& st) {
    static const int mdays[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    bool leap = (st.wYear % 4 == 0 && st.wYear % 100 != 0) || (st.wYear % 400 == 0);
    int doy = 0;
    for (int m = 1; m < st.wMonth; ++m) doy += mdays[m - 1] + ((m == 2 && leap) ? 1 : 0);
    return doy + st.wDay;
}

static std::wstring TodayStr() {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[16]; swprintf_s(b, L"%04d%02d%02d", st.wYear, st.wMonth, st.wDay);
    return b;
}

// FNV-1a 64 位指纹（UTF-16 码元）
static std::wstring fnvHex(const std::wstring& s) {
    uint64_t h = 1469598103934665603ull;
    for (wchar_t ch : s) {
        h ^= (uint64_t)(unsigned short)ch;
        h *= 1099511628211ull;
    }
    wchar_t buf[24];
    swprintf_s(buf, L"%016llx", (unsigned long long)h);
    return buf;
}

// 图片列表指纹（排序后小写路径拼接）
static std::wstring ListSig(const std::vector<std::wstring>& files) {
    std::wstring all;
    for (auto& f : files) all += lower(f) + L"\n";
    return fnvHex(all);
}

// 生成 0..N-1 的排列（shuffled 为洗牌序，否则恒等序）
static std::vector<int> MakeOrder(size_t n, bool shuffled) {
    std::vector<int> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = (int)i;
    if (shuffled && n > 1) {
        uint64_t seed = GetTickCount64();
        LARGE_INTEGER pc; QueryPerformanceCounter(&pc);
        seed ^= (uint64_t)pc.QuadPart;
        seed ^= (uint64_t)GetCurrentProcessId() << 32;
        auto rnd = [&]() -> uint64_t {
            seed += 0x9E3779B97F4A7C15ull;
            uint64_t z = seed;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            return z ^ (z >> 31);
        };
        for (size_t i = n - 1; i > 0; --i) {
            size_t j = (size_t)(rnd() % (i + 1));
            std::swap(v[i], v[j]);
        }
    }
    return v;
}

// 确保牌堆与当前图片列表/mode 匹配；返回当前游标（会修正越界，可能重建牌堆）
static size_t EnsureDeck(const Config& c, State& s, const std::vector<std::wstring>& files, bool* rebuilt = nullptr) {
    size_t n = files.size();
    std::wstring sig = ListSig(files);
    bool shuffled = (c.mode == L"shuffle");
    bool r = (s.deck.size() != n || s.deckSig != sig || s.deckMode != c.mode);
    if (r) {
        s.deck = MakeOrder(n, shuffled);
        s.pos = 0;
        s.deckSig = sig;
        s.deckMode = c.mode;
    }
    if (s.pos < 0 || (size_t)s.pos >= n) s.pos = 0;
    if (rebuilt) *rebuilt = r;
    return (size_t)s.pos;
}

// 游标 +1；shuffle 模式下走完一圈（回到 0）时重新洗牌
static void AdvanceCursor(const Config& c, State& s, const std::vector<std::wstring>& files) {
    size_t n = files.size();
    if (n == 0) return;
    s.pos = (s.pos + 1) % (long long)n;
    if (s.pos == 0 && c.mode == L"shuffle") {
        s.deck = MakeOrder(n, true);
        // deckSig 不变（文件集合未变）
    }
}

// 只读预览：当前会展示的图（不修改状态）
static std::wstring PreviewPick(const Config& c, const State& s, const std::vector<std::wstring>& files) {
    if (files.empty()) return L"";
    size_t n = files.size();
    if (c.mode == L"date") {
        SYSTEMTIME st; GetLocalTime(&st);
        return files[((size_t)(DayOfYear(st) - 1)) % n];
    }
    if (s.deck.size() == n && (size_t)s.pos >= 0 && (size_t)s.pos < n) {
        return files[s.deck[(size_t)s.pos]];
    }
    return files[0];
}

// ---------------------------------------------------------------------------
// 计划任务（schtasks + XML）
// ---------------------------------------------------------------------------

static std::wstring TaskName() { return L"WallpaperRotator"; }

static bool RunSchTasks(const std::wstring& args) {
    std::wstring cmd = L"schtasks.exe " + args;
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (!ok) return false;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return code == 0;
}

static bool EnableSchedule() {
    std::wstring exe = GetExeDir() + L"\\wpctl.exe";
    std::wstring xmlPath = GetExeDir() + L"\\task.xml";
    std::wstring xml =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.4\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <RegistrationInfo><Description>WallpaperRotator 每日壁纸轮换</Description></RegistrationInfo>\r\n"
        L"  <Triggers>\r\n"
        L"    <LogonTrigger><Enabled>true</Enabled><Delay>PT30S</Delay></LogonTrigger>\r\n"
        L"    <CalendarTrigger><StartBoundary>2020-01-01T00:05:00</StartBoundary><Enabled>true</Enabled><ScheduleByDay><DaysInterval>1</DaysInterval></ScheduleByDay></CalendarTrigger>\r\n"
        L"    <SessionStateChangeTrigger><Enabled>true</Enabled><StateChange>SessionUnlock</StateChange></SessionStateChangeTrigger>\r\n"
        L"  </Triggers>\r\n"
        L"  <Principals><Principal id=\"Author\"><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>\r\n"
        L"  <Settings>\r\n"
        L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n"
        L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n"
        L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n"
        L"    <AllowHardTerminate>true</AllowHardTerminate>\r\n"
        L"    <StartWhenAvailable>false</StartWhenAvailable>\r\n"
        L"    <Enabled>true</Enabled>\r\n"
        L"    <Hidden>true</Hidden>\r\n"
        L"  </Settings>\r\n"
        L"  <Actions Context=\"Author\"><Exec><Command>" + exe + L"</Command><Arguments>apply</Arguments></Exec></Actions>\r\n"
        L"</Task>\r\n";

    std::wstring dir = xmlPath;
    size_t i = dir.find_last_of(L'\\');
    fs::create_directories(dir.substr(0, i));
    FILE* f = nullptr;
    if (_wfopen_s(&f, xmlPath.c_str(), L"wb") != 0 || !f) return false;
    unsigned char bom[2] = { 0xFF, 0xFE };
    fwrite(bom, 1, 2, f);
    fwrite(xml.c_str(), 1, xml.size() * sizeof(wchar_t), f);
    fclose(f);

    std::wstring a = L"/Create /TN \"" + TaskName() + L"\" /XML \"" + xmlPath + L"\" /F";
    bool ok = RunSchTasks(a);
    DeleteFileW(xmlPath.c_str());
    return ok;
}

static bool DisableSchedule() {
    return RunSchTasks(L"/Delete /TN \"" + TaskName() + L"\" /F");
}

static bool ScheduleExists() {
    std::wstring cmd = L"schtasks.exe /Query /TN \"" + TaskName() + L"\"";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return code == 0;
}

// ---------------------------------------------------------------------------
// CLI
// ---------------------------------------------------------------------------

static int runApply(bool dryRun) {
    Config c = LoadConfig();
    auto files = GatherImages(c);
    println(L"匹配到壁纸: " + std::to_wstring(files.size()) + L" 张");
    if (files.empty()) { println(L"错误：没有可用图片（检查 include/exclude 配置）"); logline(L"apply: no images"); return 1; }
    State s = LoadState();
    std::wstring today = TodayStr();
    std::wstring pick;
    if (c.mode == L"date") {
        SYSTEMTIME st; GetLocalTime(&st);
        pick = files[((size_t)(DayOfYear(st) - 1)) % files.size()];
    } else {
        bool rebuilt = false;
        EnsureDeck(c, s, files, &rebuilt);
        if (rebuilt) {
            s.lastDate = today;
        } else if (s.lastDate != today) {
            AdvanceCursor(c, s, files);
            s.lastDate = today;
        }
        pick = files[s.deck[(size_t)s.pos]];
    }
    println(L"今天(" + today + L")壁纸: " + pick);
    if (dryRun) return 0;
    bool ok = SetWallpaperFile(pick, c.fit);
    SaveState(s);
    logline(L"apply: " + pick + (ok ? L" OK" : L" FAILED"));
    println(ok ? L"已设置。" : L"设置失败。");
    return ok ? 0 : 1;
}

static int runNext() {
    Config c = LoadConfig();
    if (c.mode == L"date") {
        println(L"date 模式按日期映射，没有“下一张”；请把 [general] 的 mode 改为 shuffle 或 sequence。");
        return 0;
    }
    auto files = GatherImages(c);
    if (files.empty()) { println(L"错误：没有可用图片。"); return 1; }
    State s = LoadState();
    bool rebuilt = false;
    EnsureDeck(c, s, files, &rebuilt);
    if (!rebuilt) AdvanceCursor(c, s, files);
    size_t p = (size_t)s.pos;
    std::wstring pick = files[s.deck[p]];
    bool ok = SetWallpaperFile(pick, c.fit);
    SaveState(s);
    println(ok ? L"下一张(" + std::to_wstring(p + 1) + L"/" + std::to_wstring(files.size()) + L"): " + pick
              : L"设置失败: " + pick);
    logline(L"next: " + pick + (ok ? L" OK" : L" FAILED"));
    return ok ? 0 : 1;
}

static int runSet(const std::wstring& file) {
    Config c = LoadConfig();
    bool ok = SetWallpaperFile(file, c.fit);
    println(ok ? L"已设置: " + file : L"设置失败: " + file);
    logline(L"set: " + file + (ok ? L" OK" : L" FAILED"));
    return ok ? 0 : 1;
}

static int runEnable() {
    Config c = LoadConfig();
    State s = LoadState();
    s.backup = GetCurrentWallpaper();
    s.lastDate = L"";
    s.deck.clear();
    s.pos = 0;
    s.deckSig.clear();
    s.deckMode.clear();
    SaveState(s);
    bool ok = EnableSchedule();
    println(ok ? L"计划任务已注册。" : L"计划任务注册失败。");
    int r = runApply(false);
    return (ok && r == 0) ? 0 : 1;
}

static int runDisable() {
    bool ok = DisableSchedule();
    println(ok ? L"计划任务已删除（保留当前壁纸）。" : L"计划任务删除失败或不存在。");
    return ok ? 0 : 1;
}

static int runRestore() {
    State s = LoadState();
    DisableSchedule();
    if (!s.backup.empty() && fs::exists(s.backup)) {
        Config c = LoadConfig();
        bool ok = SetWallpaperFile(s.backup, c.fit);
        println(ok ? L"已还原壁纸: " + s.backup : L"还原失败: " + s.backup);
        logline(L"restore: " + s.backup);
    } else {
        println(L"未找到备份壁纸，仅停用了计划任务。");
    }
    return 0;
}

static int runStatus() {
    Config c = LoadConfig();
    State s = LoadState();
    auto files = GatherImages(c);
    println(L"配置文件: " + ConfigPath());
    println(L"模式: " + c.mode + L"   填充: " + c.fit + L"   扩展名: " + c.extensions);
    println(L"包含目录:");
    for (auto& p : c.include) println(L"  + " + p);
    println(L"排除规则:");
    for (auto& p : c.exclude) println(L"  - " + p.pat);
    println(L"匹配图片: " + std::to_wstring(files.size()) + L" 张");
    std::wstring pick = PreviewPick(c, s, files);
    if (!pick.empty()) {
        if (c.mode == L"date") println(L"今天壁纸: " + pick);
        else println(L"当前(" + std::to_wstring(s.pos + 1) + L"/" + std::to_wstring(files.size()) + L"): " + pick);
    }
    println(L"计划任务: " + std::wstring(ScheduleExists() ? L"已启用" : L"未启用"));
    println(L"备份壁纸: " + (s.backup.empty() ? L"(无)" : s.backup));
    return 0;
}

static int runGet() {
    std::wstring w = GetCurrentWallpaper();
    println(w.empty() ? L"(无/纯色)" : w);
    return 0;
}

static void ShowHelp() {
    println(L"wpctl — 壁纸轮换工具");
    println(L"  wpctl               打开 GUI");
    println(L"  wpctl apply         按配置设置当天壁纸（--dry-run 仅预览）");
    println(L"  wpctl next          下一张（shuffle/sequence，遍历完前不重复）");
    println(L"  wpctl set <图片>     设置指定图片");
    println(L"  wpctl enable        保存配置并注册计划任务 + 立即应用");
    println(L"  wpctl disable       删除计划任务");
    println(L"  wpctl restore       还原备份壁纸并停用");
    println(L"  wpctl status        查看状态");
    println(L"  wpctl get           显示当前壁纸路径");
    println(L"  wpctl install       安装到 %LOCALAPPDATA%\\WallpaperRotator 并启用");
    println(L"  wpctl uninstall     还原并卸载");
    println(L"  wpctl <命令> --config <ini> 用指定配置文件");
}

// ---------------------------------------------------------------------------
// 安装 / 卸载
// ---------------------------------------------------------------------------

static std::wstring EnvLocalAppData();
static std::wstring InstallDir() { return EnvLocalAppData() + L"\\WallpaperRotator"; }

static std::wstring EnvLocalAppData() {
    wchar_t appdata[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appdata)))
        return std::wstring(appdata);
    return L"";
}

static int runInstall() {
    std::wstring src = GetExeDir() + L"\\wpctl.exe";
    std::wstring dstDir = InstallDir();
    fs::create_directories(dstDir);
    std::wstring dst = dstDir + L"\\wpctl.exe";
    std::error_code ec;
    bool same = false;
    if (fs::exists(dst)) { same = fs::equivalent(src, dst, ec); }
    if (!same) {
        if (fs::exists(dst)) DeleteFileW(dst.c_str());
        if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
            println(L"复制失败，无法安装。");
            return 1;
        }
    }
    std::wstring srcIni = GetExeDir() + L"\\wpctl.ini";
    if (fs::exists(srcIni) && !fs::exists(dstDir + L"\\wpctl.ini")) CopyFileW(srcIni.c_str(), (dstDir + L"\\wpctl.ini").c_str(), FALSE);
    std::wstring cmd = L"\"" + dst + L"\" enable";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
    CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    WaitForSingleObject(pi.hProcess, 30000);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    println(L"已安装到: " + dstDir);
    println(L"已启用计划任务并应用壁纸。");
    return 0;
}

static int runUninstall() {
    std::wstring exe = InstallDir() + L"\\wpctl.exe";
    if (fs::exists(exe)) {
        std::wstring cmd = L"\"" + exe + L"\" restore";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
        std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
        CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        WaitForSingleObject(pi.hProcess, 30000);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    } else {
        DisableSchedule();
    }
    std::error_code ec;
    fs::remove_all(InstallDir(), ec);
    println(L"已卸载：还原壁纸、删除计划任务与安装目录。");
    return 0;
}

// ---------------------------------------------------------------------------
// GUI
// ---------------------------------------------------------------------------

#define IDC_INCLUDE  1001
#define IDC_EXCLUDE  1002
#define IDC_MODE     1003
#define IDC_FIT      1004
#define IDC_STATUS   1005
#define IDC_ENABLE   1010
#define IDC_APPLY    1011
#define IDC_RESTORE  1012
#define IDC_CLOSE    1013
#define IDC_ADDFOLDER 1014
#define IDC_NEXT     1015

static HWND g_include, g_exclude, g_mode, g_fit, g_status;

static void SetEditText(HWND h, const std::wstring& s) { SetWindowTextW(h, s.c_str()); }

static std::wstring GetEditText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n, L'\0');
    GetWindowTextW(h, &s[0], n + 1);
    s.resize(n);
    return s;
}

static int CALLBACK BrowseCallback(HWND hwnd, UINT msg, LPARAM, LPARAM data) {
    if (msg == BFFM_INITIALIZED && data) SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, data);
    return 0;
}

static void AddFolder() {
    BROWSEINFOW bi{};
    bi.hwndOwner = GetParent(g_include);
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    bi.lpfn = BrowseCallback;
    PIDLIST_ABSOLUTE pid = SHBrowseForFolderW(&bi);
    if (pid) {
        wchar_t path[MAX_PATH];
        if (SHGetPathFromIDListW(pid, path)) {
            std::wstring cur = GetEditText(g_include);
            if (!cur.empty() && cur.back() != L'\n') cur += L"\r\n";
            SetEditText(g_include, cur + path);
        }
        CoTaskMemFree(pid);
    }
}

static void RefreshStatus() {
    Config c = LoadConfig();
    State s = LoadState();
    auto files = GatherImages(c);
    std::wstring pick = PreviewPick(c, s, files);
    std::wstring txt = L"配置: " + ConfigPath() + L"\r\n";
    txt += L"匹配图片: " + std::to_wstring(files.size()) + L" 张\r\n";
    if (!pick.empty()) {
        if (c.mode == L"date") txt += L"今天壁纸: " + pick + L"\r\n";
        else txt += L"当前(" + std::to_wstring(s.pos + 1) + L"/" + std::to_wstring(files.size()) + L"): " + pick + L"\r\n";
    }
    txt += L"计划任务: " + std::wstring(ScheduleExists() ? L"已启用" : L"未启用") + L"\r\n";
    SetEditText(g_status, txt);
}

static void ReadControlsToConfig(Config& c) {
    c.include.clear();
    {
        std::wstring s = GetEditText(g_include);
        size_t pos = 0;
        while (pos <= s.size()) {
            size_t e = s.find(L"\r\n", pos);
            if (e == std::wstring::npos) e = s.size();
            std::wstring line = trim(s.substr(pos, e - pos));
            if (!line.empty()) c.include.push_back(line);
            if (e == s.size()) break;
            pos = e + 2;
        }
    }
    std::vector<std::wstring> ex;
    {
        std::wstring s = GetEditText(g_exclude);
        size_t pos = 0;
        while (pos <= s.size()) {
            size_t e = s.find(L"\r\n", pos);
            if (e == std::wstring::npos) e = s.size();
            std::wstring line = trim(s.substr(pos, e - pos));
            if (!line.empty()) ex.push_back(line);
            if (e == s.size()) break;
            pos = e + 2;
        }
    }
    parsePatterns(ex, c.exclude);
    int mi = (int)SendMessageW(g_mode, CB_GETCURSEL, 0, 0);
    static const wchar_t* modes[] = { L"date", L"sequence", L"shuffle" };
    c.mode = (mi >= 0 && mi < 3) ? modes[mi] : L"date";
    int fi = (int)SendMessageW(g_fit, CB_GETCURSEL, 0, 0);
    static const wchar_t* fits[] = { L"fill", L"fit", L"stretch", L"center", L"tile", L"span" };
    c.fit = (fi >= 0 && fi < 6) ? fits[fi] : L"fill";
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE hi = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);
        CreateWindowExW(0, L"STATIC", L"包含文件夹（每行一个）", WS_CHILD | WS_VISIBLE, 12, 12, 240, 18, hwnd, nullptr, hi, nullptr);
        g_include = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL,
            12, 32, 500, 120, hwnd, (HMENU)IDC_INCLUDE, hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"添加文件夹...", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            12, 156, 110, 26, hwnd, (HMENU)IDC_ADDFOLDER, hi, nullptr);
        CreateWindowExW(0, L"STATIC", L"排除规则（每行一个；* 任意层，无通配符则视为目录前缀）", WS_CHILD | WS_VISIBLE, 12, 194, 470, 18, hwnd, nullptr, hi, nullptr);
        g_exclude = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL,
            12, 214, 500, 90, hwnd, (HMENU)IDC_EXCLUDE, hi, nullptr);
        CreateWindowExW(0, L"STATIC", L"模式", WS_CHILD | WS_VISIBLE, 12, 312, 60, 18, hwnd, nullptr, hi, nullptr);
        g_mode = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 12, 330, 140, 200, hwnd, (HMENU)IDC_MODE, hi, nullptr);
        SendMessageW(g_mode, CB_ADDSTRING, 0, (LPARAM)L"date 按日期");
        SendMessageW(g_mode, CB_ADDSTRING, 0, (LPARAM)L"sequence 顺序");
        SendMessageW(g_mode, CB_ADDSTRING, 0, (LPARAM)L"shuffle 洗牌(不重复)");
        CreateWindowExW(0, L"STATIC", L"填充", WS_CHILD | WS_VISIBLE, 170, 312, 60, 18, hwnd, nullptr, hi, nullptr);
        g_fit = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 170, 330, 140, 200, hwnd, (HMENU)IDC_FIT, hi, nullptr);
        SendMessageW(g_fit, CB_ADDSTRING, 0, (LPARAM)L"fill 填充");
        SendMessageW(g_fit, CB_ADDSTRING, 0, (LPARAM)L"fit 适应");
        SendMessageW(g_fit, CB_ADDSTRING, 0, (LPARAM)L"stretch 拉伸");
        SendMessageW(g_fit, CB_ADDSTRING, 0, (LPARAM)L"center 居中");
        SendMessageW(g_fit, CB_ADDSTRING, 0, (LPARAM)L"tile 平铺");
        SendMessageW(g_fit, CB_ADDSTRING, 0, (LPARAM)L"span 跨屏");
        g_status = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
            12, 360, 500, 96, hwnd, (HMENU)IDC_STATUS, hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"保存并启用", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 12, 464, 96, 30, hwnd, (HMENU)IDC_ENABLE, hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"立即应用", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 112, 464, 84, 30, hwnd, (HMENU)IDC_APPLY, hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"下一张", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 200, 464, 76, 30, hwnd, (HMENU)IDC_NEXT, hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"还原并停用", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 280, 464, 112, 30, hwnd, (HMENU)IDC_RESTORE, hi, nullptr);
        CreateWindowExW(0, L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 396, 464, 96, 30, hwnd, (HMENU)IDC_CLOSE, hi, nullptr);

        Config c = LoadConfig();
        std::wstring inc;
        for (auto& p : c.include) inc += p + L"\r\n";
        SetEditText(g_include, inc);
        std::wstring ex;
        for (auto& p : c.exclude) ex += p.pat + L"\r\n";
        SetEditText(g_exclude, ex);
        int mi = 0; if (c.mode == L"sequence") mi = 1; else if (c.mode == L"shuffle") mi = 2;
        SendMessageW(g_mode, CB_SETCURSEL, mi, 0);
        int fitpos = 0;
        if (c.fit == L"fit") fitpos = 1;
        else if (c.fit == L"stretch") fitpos = 2;
        else if (c.fit == L"center") fitpos = 3;
        else if (c.fit == L"tile") fitpos = 4;
        else if (c.fit == L"span") fitpos = 5;
        SendMessageW(g_fit, CB_SETCURSEL, fitpos, 0);
        RefreshStatus();
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        Config c;
        switch (id) {
        case IDC_ADDFOLDER: AddFolder(); break;
        case IDC_ENABLE:
            ReadControlsToConfig(c); SaveConfig(c);
            runEnable();
            RefreshStatus(); break;
        case IDC_APPLY:
            ReadControlsToConfig(c); SaveConfig(c);
            runApply(false);
            RefreshStatus(); break;
        case IDC_NEXT:
            ReadControlsToConfig(c); SaveConfig(c);
            runNext();
            RefreshStatus(); break;
        case IDC_RESTORE:
            runRestore();
            RefreshStatus(); break;
        case IDC_CLOSE:
            DestroyWindow(hwnd); break;
        }
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int RunGUI(HINSTANCE hi) {
    InitCommonControls();
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"WPCTL_WND";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, L"WPCTL_WND", L"壁纸轮换 wpctl", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 536, 540, nullptr, nullptr, hi, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hwnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// 入口
// ---------------------------------------------------------------------------

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR cmdLine, int) {
    {
        typedef BOOL(WINAPI* SetDpiCtx_t)(HANDLE);
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        auto fn = (SetDpiCtx_t)(void*)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
        if (fn) fn((HANDLE)-4);
    }

    std::wstring cl = cmdLine ? cmdLine : L"";
    bool hasArgs = (cl.find_first_not_of(L" \t\r\n") != std::wstring::npos);

    int rc = 0;
    if (!hasArgs) {
        rc = RunGUI(hi);
    } else {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(cl.c_str(), &argc);
        std::vector<std::wstring> args;
        for (int i = 0; i < argc; ++i) args.push_back(argv[i]);
        if (argv) LocalFree(argv);
        std::wstring cmd = (argc > 0) ? args[0] : L"";
        for (size_t i = 1; i + 1 < args.size(); ++i) {
            if (args[i] == L"--config") g_configPath = args[i + 1];
        }
        if (cmd == L"apply") rc = runApply((args.size() > 1 && args[1] == L"--dry-run"));
        else if (cmd == L"next") rc = runNext();
        else if (cmd == L"set" && args.size() > 1) rc = runSet(args[1]);
        else if (cmd == L"enable") rc = runEnable();
        else if (cmd == L"disable") rc = runDisable();
        else if (cmd == L"restore") rc = runRestore();
        else if (cmd == L"status") rc = runStatus();
        else if (cmd == L"get") rc = runGet();
        else if (cmd == L"install") rc = runInstall();
        else if (cmd == L"uninstall") rc = runUninstall();
        else if (cmd == L"help" || cmd == L"--help" || cmd == L"/?") ShowHelp();
        else { ShowHelp(); rc = 1; }
    }
    return rc;
}
