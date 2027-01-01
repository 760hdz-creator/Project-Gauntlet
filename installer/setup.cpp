// Project Gauntlet installer. Ships no game code or data: it installs the build kit (our lifter, runtime source,
// embedded Python) and builds the game on this PC from the player's own Gauntlet: Dark Legacy (Xbox, USA) disc image.
//   1. copy the "files" folder beside this exe (RecompLauncher zip), or unpack the embedded payload.zip
//      (System32\tar.exe), into the install folder
//   2. python\python.exe -I tools\gt_build.py --root <dir> --iso <image> (extract, check, lift, compile;
//      it downloads the llvm-mingw compiler to <dir>\toolchain once: no administrator rights)
//   3. shortcuts, per-user record HKCU\Software\ProjectGauntlet, uninstall entry
// Over an existing install it offers an update: new kit + rebuild from the installed game data (no disc needed).
// Command line: --update [--dir <folder>] (what the game's updater runs), --uninstall [--dir <folder>],
// --iso <image> [--dir <folder>] [--hd <pack folder>] (full install, starts at once: testing).
// The install keeps a copy of this exe as <install>\launcher.exe; "--launcher" opens the game launcher (Play, update
// check, display settings, HD texture pack) instead of the setup. Settings go to <install>\settings.ini [settings] as
// GT_* environment variable names, which the game reads at start (runtime/src/main.c load_settings).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <wincodec.h>
#include <gdiplus.h>
#include <winhttp.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "resource.h"
#include "../runtime/src/uilang_tab.h"

#ifndef GT_SETUP_VERSION
#define GT_SETUP_VERSION "0.0.0"
#endif
#define W2(x) L##x
#define W1(x) W2(x)
static const wchar_t kVersion[] = W1(GT_SETUP_VERSION);
static const wchar_t kAppName[] = L"Project Gauntlet";
static const wchar_t kRegKey[] = L"Software\\ProjectGauntlet";
static const wchar_t kUninstKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\ProjectGauntlet";
static const wchar_t kShortcut[] = L"Project Gauntlet.lnk";

enum { ID_ISO_EDIT = 200, ID_ISO_BROWSE, ID_DIR_EDIT, ID_DIR_BROWSE, ID_DESKTOP, ID_STARTMENU, ID_INSTALL, ID_PROGRESS,
       ID_STATUS, ID_HD_EDIT, ID_HD_BROWSE, ID_HD_USE, ID_HD_MOVIES, ID_HD_GET, ID_HD_STATUS, ID_HD_ZIP, ID_HDM_EDIT, ID_HDM_BROWSE, ID_HDM_ZIP, ID_HDM_STATUS, ID_HDA_USE, ID_HDA_EDIT, ID_HDA_BROWSE, ID_HDA_STATUS, ID_HDC_USE, ID_HDC_EDIT, ID_HDC_BROWSE, ID_HDC_ZIP, ID_HDC_STATUS, ID_HD_LAST, ID_HD_SUM, ID_HD_WORK, ID_PLAY, ID_UPDATE, ID_UNINSTALL, ID_FULLSCREEN,
       ID_WIDESCREEN, ID_SCALE, ID_MSAA, ID_ANISO, ID_PADS, ID_SHARPEN, ID_FXAA, ID_CRT, ID_CONTROLS, ID_CTL_BACK,
       ID_CTL_DEFAULTS, ID_FPS60, ID_HITFLASH, ID_LOGS, ID_CHEATS, ID_CH_BACK, ID_MONITOR, ID_DRAWDIST, ID_ANDROID, ID_CLASSICINV, ID_GORE, ID_RADAR, ID_HUDTINT, ID_HUDSTYLE, ID_ITEMS, ID_LETTERBOX, ID_LIGHTING, ID_FRAMEGEN, ID_REFLEX, ID_FSR, ID_QUALITY, ID_ZOOM, ID_FOG, ID_WEATHER, ID_BLUR, ID_MOOD, ID_BRIGHT, ID_CONTRAST, ID_COLOR, ID_PG_EFFECTS, ID_HDR, ID_HDRWHITE, ID_HDRHL, ID_HDRPEAK, ID_PBR, ID_SMOOTH, ID_REFLECT,
       ID_SETTINGS, ID_EXIT, ID_PG_DISPLAY, ID_PG_GRAPHICS, ID_PG_GAMEPLAY, ID_PG_HD, ID_PG_TOOLS, ID_HUB_BACK, ID_PG_ONLINE, ID_NET_PLAYERS, ID_NET_HOST, ID_NET_CODE, ID_NET_COPY, ID_NET_STATUS, ID_NET_ADDR, ID_NET_JOIN, ID_NET_PEER, ID_NET_LETIN, ID_NET_STOP, ID_BUGS, ID_STEAM, ID_PADPLAYER, ID_LANG, ID_LANG_ADD, ID_LANG_STATUS, ID_UILANG, ID_ITEMS_GET, ID_ITEMS_ZIP, ID_ITEMS_STATUS, ID_CH0 = 1900, ID_KEY0 = 2000, ID_PADM0 = 2100, ID_BACK0 = 2200 };
// launcher pages: main and Recomp Settings are menus painted on the art; the others hold controls on a dark panel
enum { PG_MAIN, PG_CONTROLS, PG_CHEATS, PG_HUB, PG_DISPLAY, PG_GRAPHICS, PG_GAMEPLAY, PG_HD, PG_TOOLS, PG_EFFECTS, PG_ONLINE, PG_COUNT };
#define WM_APP_STATUS (WM_APP + 1)
#define WM_APP_PROGRESS (WM_APP + 2)
#define WM_APP_DONE (WM_APP + 3)
#define WM_APP_UPDATE (WM_APP + 4)   // launcher: update check finished (wp 1 = newer version in g_upd)
#define WM_APP_UPDATING (WM_APP + 5) // launcher: wp 1 = new setup started (close), 0 = download failed
#define WM_APP_ANDROID (WM_APP + 6)  // launcher: Android APK build finished (wp 1 = ok; g_error / g_apk)
#define WM_APP_NVGET (WM_APP + 8)    // launcher: NVIDIA's DLSS files came (wp 1 = ok; g_error)
#define WM_APP_LANG (WM_APP + 9)     // launcher: the languages of a European disc came (wp 1 = ok; g_error)
#define WM_APP_HDGET (WM_APP + 7)    // launcher: HD pack download / zip unpack finished (wp 1 = ok; g_error; lp = the packs that came, kPack bits)

static HWND g_wnd, g_status, g_progress, g_iso, g_dir, g_install, g_hd, g_hdStatus, g_hdUse, g_hdMov, g_hdMovStatus, g_hdAud, g_hdAudStatus, g_hdChr, g_hdChrStatus, g_hdLast, g_hdSum, g_hdWork, g_itemsStatus, g_itemsGet;
static bool g_updAvail, g_updBusy;   // launcher: a newer version exists / it is downloading (the UPDATE menu item)
static bool g_updating, g_running, g_ok, g_launcher;
static bool g_portable;   // started by RecompLauncher: everything stays in its data folder (no registry, shortcuts or updates)
static std::wstring g_instDir;   // launcher: the install folder (the exe's own folder)
// Buttons are owner-drawn (dark, on the art). GWLP_USERDATA: 1 push button, 2 toggle (checkbox), | 4 when ticked.
static bool IsOn(int id) { return (GetWindowLongPtrW(GetDlgItem(g_wnd, id), GWLP_USERDATA) & 4) != 0; }
static void SetOn(int id, bool on) {
    HWND c = GetDlgItem(g_wnd, id);
    LONG_PTR v = GetWindowLongPtrW(c, GWLP_USERDATA);
    SetWindowLongPtrW(c, GWLP_USERDATA, on ? v | 4 : v & ~4);
    InvalidateRect(c, nullptr, FALSE);
}
static std::wstring g_error, g_doneDir;
static std::thread g_worker;

// ---- the launcher's language (settings.ini GT_UILANG, which the game's RECOMP SETTINGS page follows; texts: uilang_tab.h) ----
// Only the launcher: the setup's own window stays English. All texts are written in English here and looked up when they are shown.
static const wchar_t* const kUiCodes[] = {L"", L"fr", L"de"};   // the columns of kUiTab
static const int kNumUi = sizeof kUiCodes / sizeof kUiCodes[0];
static int g_ui;
static std::wstring WideU8(const char* s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), (int)w.size());
    w.pop_back();
    return w;
}
// The text in the launcher's language; en itself when there is none. The pointer stays good. Window thread only.
static const wchar_t* T(const wchar_t* en) {
    static std::map<std::wstring, std::wstring> tab[kNumUi];
    static std::set<std::wstring> made;
    const wchar_t* bar = wcschr(en, L'|');   // "BACK|menu": a second meaning of the same word
    if (!g_ui) return bar ? made.insert(std::wstring(en, bar)).first->c_str() : en;
    auto& m = tab[g_ui];
    if (m.empty()) for (auto& r : kUiTab) m[WideU8(r[0])] = WideU8(r[g_ui]);
    auto it = m.find(en);
    if (it != m.end()) return it->second.c_str();
    std::wstring s = en;
    for (const wchar_t* end : {L" (default)", L" (main)"}) {   // "4x MSAA (default)"
        size_t n = wcslen(end);
        if (s.size() > n && !s.compare(s.size() - n, n, end)) return made.insert(T(made.insert(s.substr(0, s.size() - n)).first->c_str()) + std::wstring(T(end))).first->c_str();
    }
    if (!s.compare(0, 8, L"Monitor ") && s.size() > 8) return made.insert(T(L"Monitor ") + s.substr(8)).first->c_str();   // "Monitor 1: 3840 x 2160"
    return en;
}
typedef std::vector<std::wstring> Args;
static std::wstring Tf(const std::wstring& en, const Args& args) {   // {0} {1}: the values (translated too when they are words)
    std::wstring t = T(en.c_str()), o;
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i] == L'{' && i + 2 < t.size() && t[i + 2] == L'}' && t[i + 1] >= L'0' && t[i + 1] < L'0' + (wchar_t)args.size()) { o += T(args[t[i + 1] - L'0'].c_str()); i += 2; }
        else o += t[i];
    }
    return o;
}
// A control's text, remembered in English so that the language button can change it in place (Relabel).
struct Said { std::wstring en; Args args; };
static std::map<HWND, Said> g_said;
static void Say(HWND w, const std::wstring& en, const Args& args = {}) {
    if (!w) return;
    g_said[w] = {en, args};
    SetWindowTextW(w, Tf(en, args).c_str());
}
static std::wstring Filter(const wchar_t* name, const wchar_t* pattern) {   // a file window's list: this kind, all files
    std::wstring z(1, L'\0');
    return T(name) + z + pattern + z + T(L"All files") + z + L"*.*" + z;
}

// ---- small helpers ----
// The status line is on the main page: what concerns the HD packs also goes to the HD page, where its buttons are.
static void HdWork(const std::wstring& s, const Args& args = {}) {
    Say(g_status, s, args);
    if (!g_hdWork) return;
    Say(g_hdWork, s, args);
    InvalidateRect(g_hdWork, nullptr, TRUE);
}
static void PostStatus(const std::wstring& s) { if (g_wnd) PostMessageW(g_wnd, WM_APP_STATUS, 0, (LPARAM) new std::wstring(s)); }
static void PostProgress(int pct) { if (g_wnd) PostMessageW(g_wnd, WM_APP_PROGRESS, pct, 0); }
static std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}
static std::wstring KnownDir(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}
static bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static std::wstring GetText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n, 0);
    GetWindowTextW(h, s.data(), n + 1);
    return s;
}
static void SetReg(HKEY root, const wchar_t* key, const wchar_t* name, const std::wstring& v) {
    HKEY k;
    if (RegCreateKeyExW(root, key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)v.c_str(), DWORD((v.size() + 1) * 2));
        RegCloseKey(k);
    }
}
static std::wstring GetReg(const wchar_t* name) {
    wchar_t buf[1024];
    DWORD n = sizeof buf;
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_SZ, nullptr, buf, &n) == ERROR_SUCCESS) return buf;
    return L"";
}
static bool WriteResource(int id, const std::wstring& path) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    if (!g) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0, n = SizeofResource(nullptr, r);
    bool ok = WriteFile(f, LockResource(g), n, &w, nullptr) && w == n;
    CloseHandle(f);
    return ok;
}
static void MakeShortcut(const std::wstring& lnk, const std::wstring& target, const std::wstring& workDir,
                         const wchar_t* args = L"") {
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl)))) return;
    sl->SetPath(target.c_str());
    sl->SetArguments(args);
    sl->SetWorkingDirectory(workDir.c_str());
    sl->SetIconLocation(target.c_str(), 0);
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_PPV_ARGS(&pf)))) { pf->Save(lnk.c_str(), TRUE); pf->Release(); }
    sl->Release();
}
// settings.ini next to the game: [settings] holds GT_* variables for the game, [launcher] the launcher's own state.
// An empty value deletes the key (the game then uses its default, so a later default change reaches the player).
static std::wstring IniGet(const std::wstring& dir, const wchar_t* sec, const wchar_t* key) {
    wchar_t b[1024];
    GetPrivateProfileStringW(sec, key, L"", b, 1024, (dir + L"\\settings.ini").c_str());
    return b;
}
static void IniSet(const std::wstring& dir, const wchar_t* sec, const wchar_t* key, const std::wstring& v) {
    WritePrivateProfileStringW(sec, key, v.empty() ? nullptr : v.c_str(), (dir + L"\\settings.ini").c_str());
}
// PNG files under d (the game's HD texture loader scans the folder recursively).
static int CountPngs(const std::wstring& d, int depth = 0) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((d + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (fd.cFileName[0] == L'.') continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 8) n += CountPngs(d + L"\\" + fd.cFileName, depth + 1);
        } else {
            size_t l = wcslen(fd.cFileName);
            if (l > 4 && !_wcsicmp(fd.cFileName + l - 4, L".png")) n++;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}
static std::wstring ExeDir() {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring d = self;
    return d.substr(0, d.find_last_of(L'\\'));
}
// The game runs from its exe: it cannot be replaced while it is open. Waits up to 15 s (the game may be closing for this update).
static bool GameClosed(const std::wstring& dir) {
    std::wstring exe = dir + L"\\gauntlet.exe";
    for (int i = 0; i < 30; i++) {
        HANDLE h = CreateFileW(exe.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return true; }
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return true;
        Sleep(500);
    }
    return false;
}
// Ends the games still running from dir\gauntlet.exe, so the update can replace that file. A game with no window (an
// online host that waited for players after its launcher was closed, a game that hung on exit) is ended without a
// question. A game with a window is the player's: with ask they choose (No = false), without ask it is left alone.
static bool CloseGames(const std::wstring& dir, bool ask) {
    std::wstring exe = dir + L"\\gauntlet.exe";
    std::vector<HANDLE> plain, windowed;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe = {sizeof pe};
    if (snap != INVALID_HANDLE_VALUE && Process32FirstW(snap, &pe)) do {
        if (_wcsicmp(pe.szExeFile, L"gauntlet.exe")) continue;
        HANDLE p = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (!p) continue;
        wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
        if (!QueryFullProcessImageNameW(p, 0, path, &n) || _wcsicmp(path, exe.c_str())) { CloseHandle(p); continue; }
        struct Find { DWORD pid; bool seen; } f = {pe.th32ProcessID, false};
        EnumWindows([](HWND w, LPARAM lp) -> BOOL {
            Find* q = (Find*)lp; DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid == q->pid && IsWindowVisible(w)) { q->seen = true; return FALSE; }
            return TRUE;
        }, (LPARAM)&f);
        (f.seen ? windowed : plain).push_back(p);
    } while (Process32NextW(snap, &pe));
    if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
    bool go = windowed.empty() || (ask && MessageBoxW(g_wnd, L"Project Gauntlet is still open.\n\nClose it now and update? Anything since your last save in the Tower is lost.",
                                                    kAppName, MB_YESNO | MB_ICONQUESTION) == IDYES);
    for (HANDLE p : plain) TerminateProcess(p, 0);
    if (go) for (HANDLE p : windowed) TerminateProcess(p, 0);
    for (auto* v : {&plain, &windowed}) for (HANDLE p : *v) { if (go || v == &plain) WaitForSingleObject(p, 5000); CloseHandle(p); }
    return go && GameClosed(dir);
}
// Copies this exe to <dir>\launcher.exe. Retries for 15 s: the launcher that started this update may still be closing.
static bool InstallLauncher(const std::wstring& dir) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring l = dir + L"\\launcher.exe";
    if (!_wcsicmp(self, l.c_str())) return true;
    for (int i = 0; i < 30; i++) {
        if (CopyFileW(self, l.c_str(), FALSE)) return true;
        Sleep(500);
    }
    return false;
}

// Runs cmd (hidden), feeding each output line to onLine. Returns the exit code (or -1).
template <class F> static int RunLines(std::wstring cmd, const std::wstring& cwd, F onLine) {
    SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                        cwd.empty() ? nullptr : cwd.c_str(), &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        return -1;
    }
    CloseHandle(wr);
    std::string buf;
    char chunk[4096];
    DWORD n;
    while (ReadFile(rd, chunk, sizeof chunk, &n, nullptr) && n) {
        buf.append(chunk, n);
        size_t p;
        while ((p = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, p);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            onLine(line);
            buf.erase(0, p + 1);
        }
    }
    if (!buf.empty()) onLine(buf);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}

// ---- install / update worker ----
static std::wstring ErrorText(DWORD e) {
    wchar_t* m = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e,
                   0, (LPWSTR)&m, 0, nullptr);
    std::wstring s = m ? m : L"";
    LocalFree(m);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ')) s.pop_back();
    return s + L" (error " + std::to_wstring(e) + L")";
}
// Unpacks the kit into dir. On failure g_error says which step failed and why; the same text and tar's output go to
// %TEMP%\ProjectGauntlet-setup.log (dir\build\setup.log does not exist yet at this point).
static bool Unpack(const std::wstring& dir) {
    PostStatus(L"Copying files...");
    wchar_t tmp[MAX_PATH] = L"";
    GetTempPathW(MAX_PATH, tmp);
    std::wstring tlog = std::wstring(tmp) + L"ProjectGauntlet-setup.log", out;
    auto fail = [&](const std::wstring& what) {
        g_error = L"Could not write the files to " + dir + L".\n\n" + what + L"\n\nDetails: " + tlog;
        if (FILE* f = _wfopen(tlog.c_str(), L"w, ccs=UTF-8")) {
            fwprintf(f, L"Project Gauntlet setup %ls\nfolder: %ls\n%ls\n\ntar output:\n%ls\n", kVersion, dir.c_str(),
                     what.c_str(), out.c_str());
            fclose(f);
        }
        return false;
    };
    int r = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    if (r != ERROR_SUCCESS && r != ERROR_ALREADY_EXISTS && r != ERROR_FILE_EXISTS)
        return fail(L"Creating the folder failed: " + ErrorText(r));
    std::wstring open = ExeDir() + L"\\files";
    if (Exists(open + L"\\VERSION")) {   // the RecompLauncher zip: nothing is packed into the program, the files lie beside it
        DeleteFileW((dir + L"\\VERSION").c_str());
        std::error_code e;
        std::filesystem::copy(open, dir, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, e);
        if (e) return fail(L"Copying the files failed: " + ErrorText((DWORD)e.value()));
        WriteResource(IDR_SETUP_ICON, dir + L"\\gauntlet.ico");
        return true;
    }
    if (!FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_PAYLOAD), RT_RCDATA))
        return fail(L"The \"files\" folder is missing. Unpack the whole zip and keep it next to the program.");
    std::wstring zip = dir + L"\\payload.zip";
    if (!WriteResource(IDR_PAYLOAD, zip)) return fail(L"Writing payload.zip failed: " + ErrorText(GetLastError()));
    DeleteFileW((dir + L"\\VERSION").c_str());   // comes back from this payload: proof the unpack wrote the new kit
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    int code = RunLines(L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf \"" + zip + L"\" -C \"" + dir + L"\"", L"",
                        [&](const std::string& l) { out += Widen(l) + L"\n"; });
    DeleteFileW(zip.c_str());
    WriteResource(IDR_SETUP_ICON, dir + L"\\gauntlet.ico");
    // tar also exits non-zero on warnings (file times or attributes it cannot set, e.g. on some USB drives):
    // the unpack counts as done when the kit's key files are there
    if (code == 0 || (Exists(dir + L"\\VERSION") && Exists(dir + L"\\python\\python.exe") &&
                      Exists(dir + L"\\tools\\gt_build.py")))
        return true;
    std::wstring last = out;   // tar's last lines say what went wrong
    if (last.size() > 400) last = L"..." + last.substr(last.size() - 400);
    return fail(L"Unpacking failed (tar exit code " + std::to_wstring(code) + L")." + (last.empty() ? L"" : L"\n" + last));
}

// Shortcuts (the ticked ones, and the existing ones: older ones pointed at gauntlet.exe or at a folder the player has
// since moved), the per-user record and the uninstall entry, all for the install in dir.
static void Register(const std::wstring& dir, bool desktop, bool startMenu) {
    std::wstring un = dir + L"\\launcher.exe";
    std::wstring desk = KnownDir(FOLDERID_Desktop) + L"\\" + kShortcut, sm = KnownDir(FOLDERID_Programs) + L"\\" + kShortcut;
    if (desktop || Exists(desk)) MakeShortcut(desk, un, dir, L"--launcher");
    if (startMenu || Exists(sm)) MakeShortcut(sm, un, dir, L"--launcher");
    SetReg(HKEY_CURRENT_USER, kRegKey, L"InstallLocation", dir);
    SetReg(HKEY_CURRENT_USER, kRegKey, L"Version", kVersion);
    SetReg(HKEY_CURRENT_USER, kUninstKey, L"DisplayName", kAppName);
    SetReg(HKEY_CURRENT_USER, kUninstKey, L"DisplayVersion", kVersion);
    SetReg(HKEY_CURRENT_USER, kUninstKey, L"Publisher", L"8gram Labs");
    SetReg(HKEY_CURRENT_USER, kUninstKey, L"DisplayIcon", dir + L"\\gauntlet.ico");
    SetReg(HKEY_CURRENT_USER, kUninstKey, L"InstallLocation", dir);
    SetReg(HKEY_CURRENT_USER, kUninstKey, L"UninstallString", L"\"" + un + L"\" --uninstall --dir \"" + dir + L"\"");
}

static void Work(std::wstring iso, std::wstring dir, std::wstring hd, bool desktop, bool startMenu, bool update) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_error.clear();
    g_ok = false;
    auto done = [&](bool ok) { g_ok = ok; g_doneDir = dir; PostMessageW(g_wnd, WM_APP_DONE, ok, 0); CoUninitialize(); };
    PostProgress(2);
    if (!CloseGames(dir, true)) {   // before anything is changed: a running game keeps gauntlet.exe from being replaced
        g_error = L"Project Gauntlet is still running. Close the game, then try again.";
        return done(false);
    }
    if (!Unpack(dir)) return done(false);
    PostProgress(5);
    std::wstring cmd = L"\"" + dir + L"\\python\\python.exe\" -I \"" + dir + L"\\tools\\gt_build.py\" --root \"" + dir +
                       L"\" --version " + kVersion;
    if (!update) cmd += L" --iso \"" + iso + L"\"";
    // weights: extract 10-30, match 30-38, lift 38-50, compiler download 50-55, compile 55-97
    int base = 10;
    HANDLE log = CreateFileW((dir + L"\\build\\setup.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                             CREATE_ALWAYS, 0, nullptr);
    if (log == INVALID_HANDLE_VALUE) {
        CreateDirectoryW((dir + L"\\build").c_str(), nullptr);
        log = CreateFileW((dir + L"\\build\\setup.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                          CREATE_ALWAYS, 0, nullptr);
    }
    std::wstring err;
    int code = RunLines(cmd, dir, [&](const std::string& l) {
        DWORD w;
        if (log != INVALID_HANDLE_VALUE) { WriteFile(log, l.data(), (DWORD)l.size(), &w, nullptr); WriteFile(log, "\r\n", 2, &w, nullptr); }
        if (!l.compare(0, 3, "## ")) {
            std::wstring s = Widen(l.substr(3));
            PostStatus(s + L"...");
            if (s.rfind(L"Extracting", 0) == 0) base = 12;
            else if (s.rfind(L"Checking", 0) == 0) base = 30;
            else if (s.rfind(L"Matching", 0) == 0) base = 32;
            else if (s.rfind(L"Translating", 0) == 0) base = 40;
            else if (s.rfind(L"Getting", 0) == 0) base = 50;
            else if (s.rfind(L"Compiling", 0) == 0) base = 55;
            else if (s.rfind(L"Linking", 0) == 0) base = 97;
            PostProgress(base);
        } else if (!l.compare(0, 7, "ERROR: ")) {
            err = Widen(l.substr(7));
        } else if (!l.compare(0, 9, "compiled ")) {
            int a = 0, b = 0;
            size_t p = l.rfind('(');
            if (p != std::string::npos && sscanf(l.c_str() + p, "(%d/%d)", &a, &b) == 2 && b)
                PostProgress(55 + 42 * a / b);
        }
    });
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    if (code != 0 || !Exists(dir + L"\\gauntlet.exe")) {
        DeleteFileW((dir + L"\\VERSION").c_str());   // the new kit is unpacked but the game is not built from it: not this version yet
        g_error = (err.empty() ? L"The build failed." : err) + L"\n\nLog: " + dir + L"\\build\\setup.log";
        return done(false);
    }
    // the launcher (a copy of this setup) is what the shortcuts and the uninstall entry run
    if (!g_portable && !InstallLauncher(dir)) {
        g_error = L"Could not write " + dir + L"\\launcher.exe (is the launcher still open?).";
        return done(false);
    }
    DeleteFileW((dir + L"\\uninstall.exe").c_str());   // 0.1.0 kept the uninstaller there
    if (!hd.empty()) {
        IniSet(dir, L"launcher", L"HdFolder", hd);
        IniSet(dir, L"settings", L"GT_HDTEX", hd);
    }
    if (g_portable) { PostProgress(100); return done(true); }
    Register(dir, desktop, startMenu);
    PostProgress(100);
    done(true);
}

static int Uninstall(const std::wstring& dir) {
    if (dir.empty() || !Exists(dir + L"\\gauntlet.ico")) {
        MessageBoxW(nullptr, L"Project Gauntlet is not installed.", kAppName, MB_OK);
        return 1;
    }
    if (MessageBoxW(nullptr, Tf(L"Remove Project Gauntlet from {0}?\n\nYour saves (out\\hdd) are kept. An HD "
                                L"texture pack in its own folder is not touched.", {dir}).c_str(),
                    kAppName, MB_YESNO | MB_ICONQUESTION) != IDYES)
        return 1;
    // shortcuts and registry entries are shared: only remove them when they belong to this folder
    wchar_t a[MAX_PATH] = L"", b[MAX_PATH] = L"";
    std::wstring reg = GetReg(L"InstallLocation");
    bool registered = reg.empty() || (GetFullPathNameW(reg.c_str(), MAX_PATH, a, nullptr) &&
                                      GetFullPathNameW(dir.c_str(), MAX_PATH, b, nullptr) && !_wcsicmp(a, b));
    if (registered) {
        DeleteFileW((KnownDir(FOLDERID_Desktop) + L"\\" + kShortcut).c_str());
        DeleteFileW((KnownDir(FOLDERID_Programs) + L"\\" + kShortcut).c_str());
    }
    const wchar_t* parts[] = {L"build", L"game", L"lang", L"HUDs", L"python", L"recomp", L"runtime", L"tools", L"installer", L"licenses", L"toolchain",
                              L"sdl3", L"fsr3", L"android\\ndk", L"android\\template.apk", L"android\\include",
                              L"android\\libgtrt.a"};   // keeps android\signing-key.json (a new APK installs over the old one)
    for (auto p : parts) {
        std::wstring from = dir + L"\\" + p + std::wstring(1, L'\0');
        SHFILEOPSTRUCTW op = {nullptr, FO_DELETE, from.c_str(), nullptr, FOF_NO_UI};
        SHFileOperationW(&op);
    }
    for (auto f : {L"gauntlet.exe", L"gauntlet.ico", L"README.md", L"VERSION", L"settings.ini", L"SDL3.dll",
                   L"gamecontrollerdb.txt", L"amd_fidelityfx_vk.dll"})
        DeleteFileW((dir + L"\\" + f).c_str());
    if (registered) {
        RegDeleteTreeW(HKEY_CURRENT_USER, kRegKey);
        RegDeleteTreeW(HKEY_CURRENT_USER, kUninstKey);
    }
    MessageBoxW(nullptr, T(L"Project Gauntlet was removed. Your saves are kept in the install folder's out\\hdd."), kAppName,
                MB_OK);
    // the launcher (or an old uninstall.exe) is deleted once this process has exited
    std::wstring cmd = L"cmd /c ping -n 3 127.0.0.1 >nul & del \"" + dir + L"\\launcher.exe\" & del \"" + dir +
                       L"\\uninstall.exe\" & rmdir \"" + dir + L"\"";
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    }
    return 0;
}

// ---- update check (forge releases, as in runtime/src/updater.c) ----
// GET https url; body to *out, or to the file `to`.
static bool g_allowHttp;   // GT_UPDATE_API test override only; releases are always fetched over https
static bool HttpGet(const std::wstring& url, std::string* out, const wchar_t* to, DWORD* status = nullptr) {
    URL_COMPONENTS uc = {sizeof uc};
    wchar_t host[256], path[2048];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    bool secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure && !g_allowHttp) return false;
    HINTERNET s = WinHttpOpen((L"ProjectGauntlet/" + std::wstring(kVersion)).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              nullptr, nullptr, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 10000, 10000, 15000, 60000);
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, nullptr, nullptr, secure ? WINHTTP_FLAG_SECURE : 0) : nullptr;
    bool ok = r && WinHttpSendRequest(r, L"Accept: application/json\r\n", (DWORD)-1, nullptr, 0, 0, 0) &&
              WinHttpReceiveResponse(r, nullptr);
    DWORD code = 0, cl = sizeof code;
    if (ok) WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &cl, nullptr);
    if (status) *status = code;
    ok = ok && code == 200;
    FILE* f = nullptr;
    if (ok && to) ok = (f = _wfopen(to, L"wb")) != nullptr;
    char chunk[65536];
    DWORD got;
    while (ok && WinHttpReadData(r, chunk, sizeof chunk, &got) && got) {
        if (f) ok = fwrite(chunk, 1, got, f) == got;
        else if (out) out->append(chunk, got);
    }
    if (f) fclose(f);
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}
// The JSON string value after "key": from pos (advanced past it); unescapes \x to x and \n.
static bool JsonStr(const std::string& j, const char* key, size_t& pos, std::string& v) {
    size_t p = j.find(std::string("\"") + key + "\"", pos);
    if (p == std::string::npos) return false;
    p = j.find('"', p + strlen(key) + 2);
    if (p == std::string::npos) return false;
    v.clear();
    for (p++; p < j.size() && j[p] != '"'; p++) {
        char ch = j[p];
        if (ch == '\\' && p + 1 < j.size()) {
            ch = j[++p];
            if (ch == 'n') ch = '\n';
            else if (ch == 't') ch = ' ';
            else if (ch == 'r') continue;
            else if (ch == 'u' && p + 4 < j.size()) {   // the forge writes < > & like this
                wchar_t u = (wchar_t)strtoul(j.substr(p + 1, 4).c_str(), nullptr, 16);
                char o[8];
                int n = WideCharToMultiByte(CP_UTF8, 0, &u, 1, o, 8, nullptr, nullptr);
                v.append(o, n);
                p += 4;
                continue;
            }
        }
        v += ch;
    }
    pos = p;
    return true;
}
static unsigned long long VerNum(const char* v) {
    unsigned a = 0, b = 0, c = 0;
    if (*v == 'v' || *v == 'V') v++;
    sscanf(v, "%u.%u.%u", &a, &b, &c);
    return ((unsigned long long)a << 40) | ((unsigned long long)b << 20) | c;
}
struct UpdInfo { std::string tag, url, notes; };
static UpdInfo g_upd;
static void CheckUpdates() {
    const char *repo = getenv("GT_UPDATE_REPO"), *asset = getenv("GT_UPDATE_ASSET");   // testing overrides
    if (!asset) asset = "ProjectGauntlet-Setup";
    std::wstring api = L"https://git.8gramlabs.com/api/v1/repos/" +
                       (repo ? Widen(repo) : std::wstring(L"8gramlabs/Project-Gauntlet")) + L"/releases/latest";
    if (const char* t = getenv("GT_UPDATE_API")) { api = Widen(t); g_allowHttp = true; }   // test server (may be http)
    std::string body, name;
    DWORD status = 0;
    bool ok = HttpGet(api, &body, nullptr, &status), newer = false;
    if (ok) {
        size_t pos = 0;
        JsonStr(body, "tag_name", pos, g_upd.tag);
        if (!g_upd.tag.empty() && (g_upd.tag[0] == 'v' || g_upd.tag[0] == 'V')) g_upd.tag.erase(0, 1);   // "v0.2.0" -> "0.2.0"
        pos = 0;
        JsonStr(body, "body", pos, g_upd.notes);
        pos = 0;
        while (JsonStr(body, "name", pos, name))   // assets: "name" ... "browser_download_url"
            if (!name.compare(0, strlen(asset), asset) && name.find(".exe") != std::string::npos) {
                JsonStr(body, "browser_download_url", pos, g_upd.url);
                break;
            }
        newer = !g_upd.tag.empty() && !g_upd.url.empty() && VerNum(g_upd.tag.c_str()) > VerNum(GT_SETUP_VERSION);
    }
    PostMessageW(g_wnd, WM_APP_UPDATE, newer, ok || status == 404);   // 404: no release published yet
}
// Downloads the new setup to %TEMP% and starts it as "--update --dir <install>"; the launcher then closes.
static void DownloadUpdate() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring setup = std::wstring(tmp) + L"ProjectGauntlet-Setup-" + Widen(g_upd.tag) + L".exe";
    bool ok = HttpGet(Widen(g_upd.url), nullptr, setup.c_str());
    if (ok) {
        std::wstring cmd = L"\"" + setup + L"\" --update --dir \"" + g_instDir + L"\"";
        STARTUPINFOW si = {sizeof si};
        PROCESS_INFORMATION pi;
        ok = CreateProcessW(setup.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
        if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    }
    PostMessageW(g_wnd, WM_APP_UPDATING, ok, 0);
}

// ---- Android: tools\gt_android.py builds an APK from this install (NDK downloaded once into <install>\android) ----
static std::wstring g_apk;
static HWND g_androidBtn;
static void BuildAndroid() {
    g_error.clear();
    g_apk.clear();
    std::wstring cmd = L"\"" + g_instDir + L"\\python\\python.exe\" -I \"" + g_instDir + L"\\tools\\gt_android.py\" --root \"" +
                       g_instDir + L"\" --accept-ndk-license";
    HANDLE log = CreateFileW((g_instDir + L"\\build\\android.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                             CREATE_ALWAYS, 0, nullptr);
    std::wstring err;
    int code = RunLines(cmd, g_instDir, [&](const std::string& l) {
        DWORD w;
        if (log != INVALID_HANDLE_VALUE) { WriteFile(log, l.data(), (DWORD)l.size(), &w, nullptr); WriteFile(log, "\r\n", 2, &w, nullptr); }
        if (!l.compare(0, 3, "## ")) PostStatus(L"Android: " + Widen(l.substr(3)) + L"...");
        else if (!l.compare(0, 7, "ERROR: ")) err = Widen(l.substr(7));
        else if (!l.compare(0, 5, "APK: ")) g_apk = Widen(l.substr(5));
        else if (!l.compare(0, 9, "compiled ") || !l.compare(0, 11, "downloaded ") || !l.compare(0, 9, "unpacked ")) {
            PostStatus(L"Android: " + Widen(l) + L"...");
        }
    });
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    bool ok = code == 0 && !g_apk.empty() && Exists(g_apk);
    if (!ok) g_error = (err.empty() ? L"The Android build failed." : err) + L"\n\nLog: " + g_instDir + L"\\build\\android.log";
    PostMessageW(g_wnd, WM_APP_ANDROID, ok, 0);
}

// HD movie files (.gtm) in d itself (the game's HD movie loader reads one folder, not its subfolders).
static int CountGtms(const std::wstring& d) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((d + L"\\*.gtm").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n += !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY); while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}
// ---- HD pack: tools\gt_hdget.py downloads the textures (and the movies) into <install>\textures and \movies ----
static HWND g_hdGetBtn;
enum { kPackTex = 1, kPackMov = 2, kPackAud = 4, kPackChr = 8, kPackItm = 16, kPackAll = 31 };
static const int kItemsVersion = 1;   // the newest HD World Items pack: the same number as assets\Items\version.txt (tools\items\pack.py checks it)
// What gt_hdget.py calls a pack (its --<name> switch and its "DONE: <name>" line), the player's name for it, its size in GB.
static const struct { int bit; const char* key; const wchar_t* name; double gb; } kPacks[5] = {
    {kPackTex, "textures", L"HD textures", 2.8}, {kPackMov, "movies", L"HD movies", 1.8}, {kPackAud, "audio", L"HD audio", 2.0}, {kPackChr, "models", L"HD characters", 1.5}, {kPackItm, "items", L"HD world items", 0.072}};
static void RunHdGet(const std::wstring& args, int want, const wchar_t* fallback) {
    g_error.clear();
    std::wstring cmd = L"\"" + g_instDir + L"\\python\\python.exe\" -I \"" + g_instDir + L"\\tools\\gt_hdget.py\" --root \"" + g_instDir + L"\"" + args, err;
    int got = 0;
    int code = RunLines(cmd, g_instDir, [&](const std::string& l) {
        if (!l.compare(0, 3, "## ")) PostStatus(L"HD pack: " + Widen(l.substr(3)) + L"...");
        else if (!l.compare(0, 7, "ERROR: ")) err = Widen(l.substr(7));
        else for (auto& p : kPacks)
            if (!l.compare(0, 6 + strlen(p.key), std::string("DONE: ") + p.key)) got |= p.bit;
    });
    bool ok = code == 0 && got == want;
    if (!ok) g_error = err.empty() ? fallback : err;
    PostMessageW(g_wnd, WM_APP_HDGET, ok, got);   // packs that came before a later one failed are used all the same
}
// A pack zip the player already has (the Zip... buttons): gt_hdget.py checks that it is the pack of that row (textures\*.png,
// movies\*.gtm or models\players\... inside) before it unpacks it into the game's folder.
static void UnpackHdZip(std::wstring zip, int pack) {
    for (auto& p : kPacks)
        if (p.bit == pack) RunHdGet(L" --zip \"" + zip + L"\" --as " + Widen(p.key), pack, L"The zip could not be unpacked.");
}
static void GetHdPack(int packs) {
    std::wstring args;
    for (auto& p : kPacks)
        if (packs & p.bit) args += L" --" + Widen(p.key);
    RunHdGet(args, packs, L"The HD pack download failed.");
}

// ---- French and German voices and texts: tools\gt_lang.py takes them from the player's European disc into <install>\lang ----
static HWND g_langBtn, g_langStatus;
static bool HaveLang(const wchar_t* code) { return Exists(g_instDir + L"\\lang\\" + code + L"\\AUDIO\\VOICE1.vbk"); }
static bool HaveLangText(const wchar_t* code) { return Exists(g_instDir + L"\\lang\\" + code + L"\\STRINGS.TXT"); }   // imports before 12-30 had no texts
static void UpdateLangStatus() {
    if (!g_langStatus) return;
    bool fr = HaveLang(L"fr"), de = HaveLang(L"de");
    int sel = (int)SendDlgItemMessageW(g_wnd, ID_LANG, CB_GETCURSEL, 0, 0);
    Say(g_langStatus, (sel == 1 && !fr) || (sel == 2 && !de) ? L"Not there yet: the game stays English until you add your European disc."
                                 : (fr || de) && !(HaveLangText(L"fr") && HaveLangText(L"de")) ? L"Voices only so far. Add your European disc again to get the texts too."
                                 : fr && de ? L"French and German are ready. Used when the game starts." : L"Drop your European disc's .iso on this window, or use the button.");
}
static void GetLang(std::wstring iso) {
    g_error.clear();
    std::wstring cmd = L"\"" + g_instDir + L"\\python\\python.exe\" -I \"" + g_instDir + L"\\tools\\gt_lang.py\" --root \"" + g_instDir + L"\" --iso \"" + iso + L"\"", err;
    bool done = false;
    int code = RunLines(cmd, g_instDir, [&](const std::string& l) {
        if (!l.compare(0, 7, "ERROR: ")) err = Widen(l.substr(7));
        else if (!l.compare(0, 6, "DONE: ")) done = true;
    });
    bool ok = code == 0 && done;
    if (!ok) g_error = err.empty() ? L"The languages could not be copied." : err;
    PostMessageW(g_wnd, WM_APP_LANG, ok, 0);
}

// ---- NVIDIA DLSS: tools\gt_nvget.py takes NVIDIA's own files out of NVIDIA's Streamline release into <install>\nvidia ----
static bool HaveNvidiaFiles() {
    return Exists(g_instDir + L"\\nvidia\\sl.interposer.dll") && Exists(g_instDir + L"\\nvidia\\nvngx_dlss.dll") && Exists(g_instDir + L"\\nvidia\\sl.reflex.dll") &&
           Exists(g_instDir + L"\\nvidia\\sl.dlss_g.dll");
}
static void GetNvidiaFiles() {
    g_error.clear();
    std::wstring cmd = L"\"" + g_instDir + L"\\python\\python.exe\" -I \"" + g_instDir + L"\\tools\\gt_nvget.py\" --root \"" + g_instDir + L"\"";
    std::wstring err;
    bool got = false;
    int code = RunLines(cmd, g_instDir, [&](const std::string& l) {
        if (!l.compare(0, 3, "## ")) PostStatus(L"NVIDIA files: " + Widen(l.substr(3)) + L"...");
        else if (!l.compare(0, 7, "ERROR: ")) err = Widen(l.substr(7));
        else if (!l.compare(0, 6, "DONE: ")) got = true;
    });
    bool ok = code == 0 && got;
    if (!ok) g_error = err.empty() ? L"NVIDIA's files could not be downloaded." : err;
    PostMessageW(g_wnd, WM_APP_NVGET, ok, 0);
}

// ---- launcher settings (settings.ini [settings], GT_* names the game reads) ----
struct Choice { const wchar_t* label; const wchar_t* value; };   // value nullptr: the game's default (key removed)
// A number in steps of 1, as in the game's RECOMP SETTINGS (invui.c NUMROW: the same ranges). first: a choice before the numbers
// that stands for the default ("Auto"), or nullptr: then def is the default.
struct Nums {
    std::vector<std::wstring> text; std::vector<Choice> c;
    Nums(int lo, int hi, int def, const wchar_t* unit, bool sign, const wchar_t* low, const wchar_t* first) {
        for (int i = lo; i <= hi; i++) {
            text.push_back((i == lo && low ? std::wstring(low) : (sign && i > 0 ? L"+" : L"") + std::to_wstring(i) + unit) + (!first && i == def ? L" (default)" : L""));
            text.push_back(std::to_wstring(i));
        }
        if (first) c.push_back({first, nullptr});
        for (int i = lo; i <= hi; i++) c.push_back({text[(size_t)(i - lo) * 2].c_str(), !first && i == def ? nullptr : text[(size_t)(i - lo) * 2 + 1].c_str()});
    }
    int n() const { return (int)c.size(); }
};
static const Choice kScale[] = {{L"Auto (fits your screen)", nullptr}, {L"2x  (960 lines)", L"2"}, {L"3x  (1440 lines)", L"3"},
                                {L"4x  (1920 lines)", L"4"}, {L"5x  (2400 lines)", L"5"}, {L"6x  (2880 lines)", L"6"}};
static const Choice kMsaa[] = {{L"Off", L"1"}, {L"2x MSAA", L"2"}, {L"4x MSAA (default)", nullptr}, {L"8x MSAA", L"8"}};
static const Choice kAniso[] = {{L"Trilinear", L"1"}, {L"2x anisotropic", L"2"}, {L"4x anisotropic", L"4"},
                                {L"8x anisotropic", L"8"}, {L"16x anisotropic (default)", nullptr}};
static const Choice kPads[] = {{L"1 (default)", nullptr}, {L"2", L"2"}, {L"3", L"3"}, {L"4", L"4"}};
static const Choice kLighting[] = {{L"Original (default)", nullptr}, {L"Enhanced", L"1"}, {L"Ray traced (RTX, RX 6000+)", L"2"}, {L"Path traced (RTX, RX 6000+)", L"3"}};
static const Choice kFrameGen[] = {{L"Off (default)", nullptr}, {L"AMD FSR 3 (120 Hz screens)", L"1"}, {L"Recomp (any fast screen)", L"3"},
                                   {L"NVIDIA DLSS (RTX 40 and newer)", L"4"}};   // only listed with an RTX card (g_nFsr == 16)
static const Choice kHdr[] = {{L"Off (default)", nullptr}, {L"On (Windows HDR screens)", L"1"}};
static const Nums kHdrWhite(80, 500, 0, L" nits", false, nullptr, L"Auto, as Windows (default)");
static const Choice kHdrHl[] = {{L"Off", L"0"}, {L"Medium (default)", nullptr}, {L"Strong", L"2"}};
static const Choice kHdrPeak[] = {{L"Auto, as the screen says (default)", nullptr}, {L"400 nits", L"400"}, {L"600 nits", L"600"}, {L"800 nits", L"800"}, {L"1000 nits", L"1000"}, {L"1500 nits", L"1500"}, {L"2000 nits", L"2000"}, {L"3000 nits", L"3000"}, {L"4000 nits", L"4000"}};
// FSR 1 is for slow cards; FSR 3 (Vulkan) gives the smoothest picture and replaces MSAA
static const Choice kFsr[] = {{L"Off (default)", nullptr}, {L"FSR 1 Quality", L"1"}, {L"FSR 1 Balanced", L"2"}, {L"FSR 1 Performance (fastest)", L"3"},
                              {L"FSR 3 Native (smoothest)", L"4"}, {L"FSR 3 Quality", L"5"}, {L"FSR 3 Balanced", L"6"}, {L"FSR 3 Performance", L"7"},
                              // NVIDIA Image Scaling: the same sizes as FSR 1, NVIDIA's scaler (any card)
                              {L"NVIDIA NIS Quality", L"8"}, {L"NVIDIA NIS Balanced", L"9"}, {L"NVIDIA NIS Performance", L"10"},
                              // NVIDIA DLSS: only listed on an NVIDIA RTX card (HasRtx); NVIDIA's files are downloaded on the first pick
                              {L"NVIDIA DLAA (RTX, sharpest)", L"11"}, {L"NVIDIA DLSS Quality (RTX)", L"12"}, {L"NVIDIA DLSS Balanced (RTX)", L"13"},
                              {L"NVIDIA DLSS Performance (RTX)", L"14"}, {L"NVIDIA DLSS Ultra Performance (RTX)", L"15"}};
static int g_nFsr = 11;   // 16 with an NVIDIA RTX card
// NVIDIA Reflex: only shown with an NVIDIA card (g_nvidia); NVIDIA's files are downloaded on the first pick
static const Choice kReflex[] = {{L"Off (default)", nullptr}, {L"On", L"1"}, {L"On + Boost", L"2"}};
static bool g_nvidia;
static const Choice kPbr[] = {{L"Off (default)", nullptr}, {L"On", L"1"}};
static const Choice kLang[] = {{L"English (default)", nullptr}, {L"French", L"fr"}, {L"German", L"de"}};
static const Choice kFogs[] = {{L"Off (default)", nullptr}, {L"Light", L"1"}, {L"Strong", L"2"}, {L"Living", L"3"}};
static const Choice kWeather[] = {{L"Off (default)", nullptr}, {L"Subtle", L"1"}, {L"Strong", L"2"}};
static const Choice kFog[] = {{L"Off (default)", nullptr}, {L"Light", L"1"}, {L"Strong", L"2"}};
static const Choice kMood[] = {{L"Original (default)", nullptr}, {L"Warm", L"1"}, {L"Cold", L"2"}, {L"Gothic", L"3"}, {L"Vivid", L"4"}};
static const Nums kPercent(-50, 50, 0, L"%", true, nullptr, nullptr);
static const Choice kQuality[] = {{L"Low", nullptr}, {L"Medium (default)", nullptr}, {L"High", nullptr}, {L"Ultra (RTX, RX 6000+)", nullptr},
                                  {L"Custom", nullptr}, {L"Auto-detect now", nullptr}};
static const Nums kZoom(100, 150, 100, L"%", false, L"Off", nullptr);
static const Choice kHudStyle[] = {{L"Gothic V2 (default)", nullptr}, {L"Gothic V1", L"v1"}, {L"Classic", L"classic"}};
static const Choice kHitFlash[] = {{L"Soft (default)", nullptr}, {L"Full (original)", L"100"}, {L"Off", L"0"}};
static const Choice kDrawDist[] = {{L"Normal (default)", nullptr}, {L"Far (1.5x)", L"150"}, {L"Very far (2x)", L"200"},
                                   {L"Max (3x)", L"300"}};
static const Nums kSharpen(0, 100, 0, L"%", false, L"Off", nullptr);
// Monitors in EnumDisplayMonitors order (the game's GT_MONITOR uses the same order); filled by InitMonitors.
static Choice kMonitor[10] = {{L"Main monitor (default)", nullptr}};
static std::wstring g_monLabels[9];
static const wchar_t* kMonValues[9] = {L"0", L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8"};
static int g_nMonitors = 1;
static BOOL CALLBACK MonEnum(HMONITOR m, HDC, LPRECT, LPARAM) {
    int i = g_nMonitors - 1;
    if (i >= 9) return FALSE;
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoW(m, &mi);
    g_monLabels[i] = L"Monitor " + std::to_wstring(i + 1) + L": " + std::to_wstring(mi.rcMonitor.right - mi.rcMonitor.left) +
                     L" x " + std::to_wstring(mi.rcMonitor.bottom - mi.rcMonitor.top) +
                     ((mi.dwFlags & MONITORINFOF_PRIMARY) ? L" (main)" : L"");
    kMonitor[g_nMonitors] = {g_monLabels[i].c_str(), kMonValues[i]};
    g_nMonitors++;
    return TRUE;
}
struct ComboSetting { int id; const wchar_t* key; const Choice* c; int n; };
static ComboSetting kCombos[] = {{ID_SCALE, L"GT_SCALE", kScale, 6}, {ID_MSAA, L"GT_MSAA", kMsaa, 4},
                                       {ID_ANISO, L"GT_ANISO", kAniso, 5},
                                       {ID_SHARPEN, L"GT_SHARPEN", kSharpen.c.data(), kSharpen.n()},
                                       {ID_HITFLASH, L"GT_HITFLASH", kHitFlash, 3}, {ID_HUDSTYLE, L"GT_HUDSTYLE", kHudStyle, 3},
                                       {ID_LIGHTING, L"GT_FX", kLighting, 4},
                                       {ID_FRAMEGEN, L"GT_FG", kFrameGen, 3 /* InitMonitors: 4 with an RTX card */}, {ID_REFLEX, L"GT_REFLEX", kReflex, 3},
                                       {ID_HDR, L"GT_HDR", kHdr, 2}, {ID_HDRWHITE, L"GT_HDRWHITE", kHdrWhite.c.data(), kHdrWhite.n()}, {ID_HDRHL, L"GT_HDRHL", kHdrHl, 3}, {ID_HDRPEAK, L"GT_HDRPEAK", kHdrPeak, 9}, {ID_PBR, L"GT_PBR", kPbr, 2}, {ID_SMOOTH, L"GT_SMOOTH", kPbr, 2}, {ID_REFLECT, L"GT_REFLECT", kPbr, 2},
                                       {ID_FSR, L"GT_FSR", kFsr, 11 /* InitMonitors: g_nFsr */}, {ID_ZOOM, L"GT_ZOOM", kZoom.c.data(), kZoom.n()},
                                       {ID_FOG, L"GT_FOG", kFogs, 4}, {ID_WEATHER, L"GT_WEATHER", kWeather, 3}, {ID_BLUR, L"GT_BLUR", kFog, 3}, {ID_MOOD, L"GT_MOOD", kMood, 5},
                                       {ID_BRIGHT, L"GT_BRIGHT", kPercent.c.data(), kPercent.n()}, {ID_CONTRAST, L"GT_CONTRAST", kPercent.c.data(), kPercent.n()}, {ID_COLOR, L"GT_COLOR", kPercent.c.data(), kPercent.n()},
                                       {ID_MONITOR, L"GT_MONITOR", kMonitor, 1},
                                       {ID_DRAWDIST, L"GT_DRAWDIST", kDrawDist, 4}, {ID_LANG, L"GT_LANG", kLang, 3}};
// An NVIDIA RTX card is in the PC: the DLSS choices are listed. Any NVIDIA card (g_nvidia): the Reflex row is shown.
static bool HasRtx() {
    HMODULE dx = LoadLibraryW(L"dxgi.dll");
    auto make = dx ? (HRESULT(WINAPI*)(REFIID, void**))(void*)GetProcAddress(dx, "CreateDXGIFactory1") : nullptr;
    IDXGIFactory1* f = nullptr;
    if (!make || FAILED(make(__uuidof(IDXGIFactory1), (void**)&f))) return false;
    IDXGIAdapter1* a = nullptr;
    bool rtx = false;
    for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(a->GetDesc1(&d)) && d.VendorId == 0x10DE) { g_nvidia = true; if (wcsstr(d.Description, L"RTX")) rtx = true; }
        a->Release();
    }
    f->Release();
    return rtx;
}
static void InitMonitors() {
    EnumDisplayMonitors(nullptr, nullptr, MonEnum, 0);
    g_nFsr = HasRtx() ? 16 : 11;
    for (auto& cs : kCombos) if (cs.id == ID_MONITOR) cs.n = g_nMonitors; else if (cs.id == ID_FSR) cs.n = g_nFsr; else if (cs.id == ID_FRAMEGEN) cs.n = g_nFsr == 16 ? 4 : 3;
}

// Cheats (settings.ini GT_* read by the game's hle.c). Each toggle sets its keys to the values, or removes them.
struct Cheat { const wchar_t* label; const wchar_t* key1; const wchar_t* val1; const wchar_t* key2; const wchar_t* val2; };
static const Cheat kCheats[] = {
    {L"God mode (health always full)", L"GT_GOD", L"1", nullptr, nullptr},
    {L"Max level (99)", L"GT_MAXLEVEL", L"1", nullptr, nullptr},
    {L"Max gold (99,999)", L"GT_GOLD", L"1", nullptr, nullptr},
    {L"Open all Tower gates (all crystals)", L"GT_CRYSTALS", L"1", nullptr, nullptr},
    {L"All shards and runes (unlocks the final worlds)", L"GT_SHARDS", L"7FE", L"GT_RUNES", L"FFFF"},
    {L"Unlock all characters (secret characters)", L"GT_ALLCHARS", L"1", nullptr, nullptr},
    {L"Levels as for 4 players (harder; achievements still unlock)", L"GT_FULLLEVELS", L"1", nullptr, nullptr},
    {L"Normal item timers in boss fights (not 3x faster)", L"GT_BOSSTIMER", L"1", nullptr, nullptr},
    // Cloud9 skip (GT_SKIPCLOUD9) is hidden until it is tested in the Spire (K1):
    // {L"Skip the Cloud9 bonus level (counts as completed)", L"GT_SKIPCLOUD9", L"1", nullptr, nullptr},
};
static const int kNumCheats = sizeof kCheats / sizeof kCheats[0];

// ---- HD content: is it on, is it in the right place, are the files good, and did the last game really use it ----
// A status line's colour: 0 off / nothing there, 1 on and good, 2 on but it will not work.
static int g_hdState[5];   // textures, movies, audio, characters, world items
static int g_hdHave;   // kPack bits: the packs whose files are there and good (also when switched off)
static void HdLine(HWND w, int which, int state, const std::wstring& t) {
    g_hdState[which] = state;
    SetWindowTextW(w, t.c_str());
    InvalidateRect(w, nullptr, TRUE);
}
static void UpdateHdSummary() {   // main page: two lines for all five
    if (!g_hdSum) return;
    static const wchar_t* const names[5] = {L"HD textures", L"HD movies", L"HD audio", L"HD characters", L"HD world items"};
    std::wstring t;
    for (int i = 0; i < 5; i++)
        t += std::wstring(i == 3 ? L"\n" : i ? L"    " : L"") + T(names[i]) + T(g_hdState[i] == 1 ? L": on" : g_hdState[i] == 2 ? L": PROBLEM" : L": off");
    SetWindowTextW(g_hdSum, t.c_str());
    InvalidateRect(g_hdSum, nullptr, TRUE);
}
// One .gtm (runtime hdmovie.c): the header, the whole picture table against the file's size, the first and last picture.
static bool GoodGtm(const std::wstring& p) {
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return false;
    uint32_t h[5] = {};
    bool ok = fread(h, 4, 5, f) == 5 && !memcmp(h, "GTMV", 4) && h[1] == 1 && h[2] && h[3] && h[2] <= 4096 && h[3] <= 4096 && h[4] && h[4] < 1000000;
    if (ok) {
        std::vector<uint32_t> t((size_t)h[4] * 2);
        ok = fread(t.data(), 8, h[4], f) == h[4];
        _fseeki64(f, 0, SEEK_END);
        long long size = _ftelli64(f);
        for (uint32_t i = 0; ok && i < h[4]; i++) ok = t[i * 2 + 1] && (long long)t[i * 2] + t[i * 2 + 1] <= size;
        for (uint32_t i : {0u, h[4] - 1}) {
            unsigned char b[2] = {};
            ok = ok && !_fseeki64(f, t[(size_t)i * 2], SEEK_SET) && fread(b, 1, 2, f) == 2 && b[0] == 0xFF && b[1] == 0xD8;
        }
    }
    fclose(f);
    return ok;
}
struct HdMovCheck { int good = 0, bad = 0, game = 0, missing = 0; std::wstring badName; };
static HdMovCheck CheckGtms(const std::wstring& d) {
    HdMovCheck c;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((d + L"\\*.gtm").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (GoodGtm(d + L"\\" + fd.cFileName)) c.good++;
            else { c.bad++; if (c.badName.empty()) c.badName = fd.cFileName; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    h = FindFirstFileW((g_instDir + L"\\game\\MOVIES\\*.wmv").c_str(), &fd);   // the game's own movies: which have an HD file
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = fd.cFileName;
            c.game++;
            c.missing += !Exists(d + L"\\" + n.substr(0, n.size() - 4) + L".gtm");
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return c;
}
// hdaudio.pak (runtime hdaudio.c Head, Snd, Tune): 0 not there, 1 good, 2 damaged or not finished copying.
static int CheckHdAudio(const std::wstring& p, uint32_t& sounds, uint32_t& tunes) {
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return 0;
    uint8_t h[64] = {};
    auto u32 = [](const uint8_t* b) { uint32_t v; memcpy(&v, b, 4); return v; };
    auto u64 = [](const uint8_t* b) { uint64_t v; memcpy(&v, b, 8); return v; };
    bool ok = fread(h, 1, 64, f) == 64 && !memcmp(h, "GTHDAU01", 8);
    sounds = u32(h + 8); tunes = u32(h + 12);
    ok = ok && sounds && sounds < 100000 && tunes < 10000;
    if (ok) {
        uint64_t need = u64(h + 48), data = u64(h + 56);
        std::vector<uint8_t> snd((size_t)sounds * 40), tun((size_t)tunes * 32);
        ok = fread(snd.data(), 1, snd.size(), f) == snd.size() && fread(tun.data(), 1, tun.size(), f) == tun.size();
        for (uint32_t i = 0; ok && i < tunes; i++) {
            const uint8_t* t = &tun[(size_t)i * 32];
            need = std::max(need, u64(t + 24) + (uint64_t)u32(t + 12) * u32(t + 8) * 2);   // at + frames * channels * 2 bytes
        }
        _fseeki64(f, 0, SEEK_END);
        ok = ok && (uint64_t)_ftelli64(f) >= data + need;
    }
    fclose(f);
    return ok ? 1 : 2;
}
// One character model (runtime hdmesh.c load_thread): the sizes of all its parts against the file, and its pictures beside it.
static bool GoodPng(const std::wstring& p) {
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return false;
    uint8_t a[8] = {}, b[8] = {};
    bool ok = fread(a, 1, 8, f) == 8 && !memcmp(a, "\x89PNG\r\n\x1a\n", 8) && !_fseeki64(f, -8, SEEK_END) && fread(b, 1, 8, f) == 8 && !memcmp(b, "IEND", 4);
    fclose(f);
    return ok;
}
static bool GoodModel(const std::wstring& p) {
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return false;
    uint32_t h[4] = {};
    bool ok = fread(h, 4, 4, f) == 4 && (!memcmp(h, "GTM2", 4) || !memcmp(h, "GTM3", 4)) && h[1] >= 1 && h[1] <= 64 && h[2] >= 1 && h[2] <= 3 && h[3] >= 1 && h[3] <= 8;
    long long at = 16 + (long long)h[1] * 56;   // the bones
    for (uint32_t l = 0; ok && l < h[2]; l++) {
        uint32_t c[3] = {};
        ok = !_fseeki64(f, at, SEEK_SET) && fread(c, 4, 3, f) == 3 && c[0] && c[0] < 400000 && c[1] && c[1] < 2400000 && c[2] >= 1 && c[2] <= 8;
        at += 12 + (long long)c[2] * 20 + (long long)c[0] * (!memcmp(h, "GTM3", 4) ? 41 : 40) + (long long)c[1] * 4;
    }
    _fseeki64(f, 0, SEEK_END);
    ok = ok && _ftelli64(f) >= at;
    fclose(f);
    for (uint32_t i = 0; ok && i < h[3]; i++) ok = GoodPng(p.substr(0, p.size() - 4) + L"_" + std::to_wstring(i) + L".png");
    return ok;
}
// Every folder\players\<class>\*.gtm.
static int CheckModels(const std::wstring& d, int& bad, std::wstring& badName) {
    int good = 0;
    bad = 0;
    WIN32_FIND_DATAW cd, fd;
    HANDLE c = FindFirstFileW((d + L"\\players\\*").c_str(), &cd);
    if (c == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(cd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || cd.cFileName[0] == L'.') continue;
        std::wstring k = d + L"\\players\\" + cd.cFileName;
        HANDLE h = FindFirstFileW((k + L"\\*.gtm").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (GoodModel(k + L"\\" + fd.cFileName)) good++;
            else { bad++; if (badName.empty()) badName = std::wstring(cd.cFileName) + L"\\" + fd.cFileName; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    } while (FindNextFileW(c, &cd));
    FindClose(c);
    return good;
}
static void HdHave(int pack, bool have) { g_hdHave = have ? g_hdHave | pack : g_hdHave & ~pack; }
// The HD characters row: empty = the models folder next to the game.
static void UpdateHdChrStatus() {
    if (!g_hdChrStatus) return;
    std::wstring d = GetText(g_hdChr), badName, t;
    bool own = !d.empty(), on = IsOn(ID_HDC_USE);
    if (!own) d = g_instDir + L"\\models";
    int bad = 0, good = CheckModels(d, bad, badName), state = !on ? 0 : 1;
    if (bad) {
        state = on ? 2 : 0;
        t = Tf(L"{0} of {1} characters are damaged ({2}): get the pack again.", {std::to_wstring(bad), std::to_wstring(good + bad), badName});
    } else if (good) t = Tf(on ? L"On: {0} HD characters checked, all files good." : L"Off. {0} HD characters are ready to use.", {std::to_wstring(good)});
    else {
        state = on && own ? 2 : 0;
        t = T(!state ? L"No HD characters yet: pick their folder or zip, or download the pack."
          : !Exists(d) ? L"Not working: this folder does not exist." : L"Not working: no HD characters (players folder) in this folder.");
    }
    HdHave(kPackChr, good && !bad);
    HdLine(g_hdChrStatus, 3, state, t);
    UpdateHdSummary();
}
static void UpdateHdStatus() {
    if (!g_hdStatus) return;
    std::wstring d = GetText(g_hd);
    bool on = !g_launcher || IsOn(ID_HD_USE);
    if (d.empty() && g_launcher && Exists(g_instDir + L"\\textures")) d = g_instDir + L"\\textures";   // what the game uses then
    if (d.empty()) {
        HdHave(kPackTex, false);
        HdLine(g_hdStatus, 0, 0, T(L"No pack yet: pick its folder or zip, or download it."));
        UpdateHdSummary();
        return;
    }
    int n = CountPngs(d);
    HdHave(kPackTex, n);
    HdLine(g_hdStatus, 0, !on ? 0 : n ? 1 : 2,
           Tf(n ? (on ? L"On: {0} HD textures found." : L"Off. {0} HD textures are ready to use.")
              : !on ? L"Off."
              : CountGtms(d) || CountGtms(d + L"\\movies") ? L"Not working: this folder holds HD movies. Pick it in the HD movies row."
              : !Exists(d) ? L"Not working: this folder does not exist." : L"Not working: no PNG files in this folder.", {std::to_wstring(n)}));
    UpdateHdSummary();
}
// The HD movies row: empty = the movies folder next to the game.
static void UpdateHdMovStatus() {
    if (!g_hdMovStatus) return;
    std::wstring d = GetText(g_hdMov);
    if (d.empty()) d = g_instDir + L"\\movies";
    bool on = IsOn(ID_HD_MOVIES);
    HdMovCheck c = CheckGtms(d);
    std::wstring t;
    int state = !on ? 0 : 1;
    if (c.bad) {
        state = on ? 2 : 0;
        t = Tf(L"{0} of {1} movie files are damaged ({2}): get the pack again.", {std::to_wstring(c.bad), std::to_wstring(c.good + c.bad), c.badName});
    } else if (c.good) {
        t = Tf(on ? L"On: {0} HD movies checked, all files good." : L"Off. {0} HD movies are ready to use.", {std::to_wstring(c.good)});
        if (c.game && c.missing == c.game) { state = on ? 2 : 0; t = T(L"Not working: none of these files belong to this game's movies."); }
        else if (c.missing) t += Tf(L" Originals without an HD version: {0}.", {std::to_wstring(c.missing)});
    } else {
        state = on && !GetText(g_hdMov).empty() ? 2 : 0;
        t = T(!Exists(d) && state ? L"Not working: this folder does not exist."
          : CountPngs(d) ? L"Not working: this folder holds HD textures. Pick it in the HD textures row."
          : state ? L"Not working: no HD movie files (.gtm) in this folder." : L"No HD movies yet: pick their folder or zip, or download the pack.");
    }
    HdHave(kPackMov, c.good && !c.bad);
    HdLine(g_hdMovStatus, 1, state, t);
    UpdateHdSummary();
}
// The HD audio row: empty = hdaudio.pak next to the game.
static void UpdateHdAudStatus() {
    if (!g_hdAudStatus) return;
    std::wstring p = GetText(g_hdAud);
    bool own = !p.empty(), on = IsOn(ID_HDA_USE);
    if (!own) p = g_instDir + L"\\hdaudio.pak";
    uint32_t snd = 0, tun = 0;
    int r = CheckHdAudio(p, snd, tun);
    std::wstring mode = IniGet(g_instDir, L"settings", L"GT_HDAUDIO");
    HdHave(kPackAud, r == 1);
    HdLine(g_hdAudStatus, 2, !on ? 0 : r == 1 ? 1 : r == 2 || own ? 2 : 0,
           Tf(r == 1 ? (!on ? L"Off. {0} sounds and {1} tunes are ready to use."
                        : mode == L"music" ? L"On (music only): {0} sounds and {1} tunes checked, the file is complete."
                        : mode == L"sounds" ? L"On (sounds only): {0} sounds and {1} tunes checked, the file is complete."
                        : L"On: {0} sounds and {1} tunes checked, the file is complete.")
              : r == 2 ? L"Not working: this file is damaged or not fully copied."
              : own ? L"Not working: this file does not exist." : L"No HD audio yet: hdaudio.pak is not next to the game.",
              {std::to_wstring(snd), std::to_wstring(tun)}));
    UpdateHdSummary();
}
// What the game wrote in its last run (runtime hdstatus.c): the proof that the packs were really used.
static void UpdateHdLast() {
    if (!g_hdLast) return;
    auto get = [](const wchar_t* k) {
        wchar_t b[128];
        GetPrivateProfileStringW(L"last", k, L"", b, 128, (g_instDir + L"\\out\\hdstatus.ini").c_str());
        return std::wstring(b);
    };
    std::wstring when = get(L"time"), t;
    if (when.empty()) t = T(L"Last play: nothing yet. Play once, and this shows what really ran in HD.");
    else {
        int hd = _wtoi(get(L"movies_hd").c_str()), orig = _wtoi(get(L"movies_original").c_str()), bad = _wtoi(get(L"movies_bad").c_str());
        t = Tf(L"Last play ({0})", {when}) + L"\n" +
            (hd ? Tf(L"Movies: {0} shown in HD, last one {1}", {std::to_wstring(hd), get(L"movies_last")}) : T(L"Movies: none shown in HD"));
        if (orig) t += Tf(L"; {0} original", {std::to_wstring(orig)});
        if (bad) t += Tf(L"; damaged: {0}", {get(L"movies_broken")});
        std::wstring pack = get(L"audio_pack"), snd = get(L"audio_sounds"), tun = get(L"audio_tunes");
        t += L"\n" + Tf(pack == L"1" && (snd != L"0" || tun != L"0") ? L"Audio: {0} HD sounds and {1} HD tunes played"
                        : pack == L"0" ? L"Audio: hdaudio.pak was not found" : pack == L"2" ? L"Audio: hdaudio.pak is damaged"
                        : L"Audio: none played in HD", {snd, tun});
        // characters: "players/kni/gre00" as the game knows them (a game from before the HD characters writes nothing)
        std::wstring chr = get(L"models"), last = get(L"models_last"), who;
        if (!chr.empty()) {
            static const wchar_t* const cls[14][2] = {{L"war", L"Warrior"}, {L"val", L"Valkyrie"}, {L"wiz", L"Wizard"}, {L"arc", L"Archer"}, {L"dwf", L"Dwarf"}, {L"kni", L"Knight"},
                {L"sor", L"Sorceress"}, {L"jes", L"Jester"}, {L"fal", L"Falconess"}, {L"med", L"Medusa"}, {L"hye", L"Hyena"},
                {L"min", L"Minotaur"}, {L"jac", L"Jackal"}, {L"tig", L"Tigress"}};
            static const wchar_t* const col[4][2] = {{L"red", L"red"}, {L"blu", L"blue"}, {L"gre", L"green"}, {L"yel", L"yellow"}};
            for (auto& q : col) if (last.size() > 12 && !last.compare(12, 3, q[0])) who = q[1];
            for (auto& q : cls) if (last.size() > 12 && !last.compare(8, 3, q[0])) who = who.empty() ? T(q[1]) : Tf(L"{0} {1}", {who, q[1]});
            int hd3 = _wtoi(get(L"models_hd").c_str()), orig3 = _wtoi(get(L"models_original").c_str());
            std::wstring broken = get(L"models_broken");
            t += L"\n" + Tf(hd3 ? L"Characters: {0} shown in HD, last one {1}" : chr == L"0" ? L"Characters: off or no pack" : L"Characters: none shown in HD", {std::to_wstring(hd3), who});
            if (orig3) t += Tf(L"; {0} original", {std::to_wstring(orig3)});
            if (!broken.empty()) t += Tf(L"; damaged: {0}", {broken});
        }
    }
    SetWindowTextW(g_hdLast, t.c_str());
}
// The HD world items row: always the folder Items next to the game. An older pack still works, and counts as missing.
static void UpdateItemsStatus() {
    if (!g_itemsStatus) return;
    std::wstring d = g_instDir + L"\\Items", badName;
    int good = 0, bad = 0, version = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((d + L"\\*.gtm").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (GoodModel(d + L"\\" + fd.cFileName)) good++;
            else { bad++; if (badName.empty()) badName = fd.cFileName; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (FILE* f = _wfopen((d + L"\\version.txt").c_str(), L"rb")) {
        if (fscanf(f, "%d", &version) != 1) version = 0;
        fclose(f);
    }
    bool on = IsOn(ID_ITEMS), there = good && Exists(d + L"\\items.txt");
    HdHave(kPackItm, there && !bad && version >= kItemsVersion);
    HdLine(g_itemsStatus, 4, !on || (!there && !bad) ? 0 : bad ? 2 : 1,
           bad ? Tf(L"{0} of {1} world items are damaged ({2}): get the pack again.", {std::to_wstring(bad), std::to_wstring(good + bad), badName})
           : !there ? std::wstring(T(L"No HD world items yet: download them (72 MB) or pick their zip."))
           : version < kItemsVersion ? std::wstring(T(L"There is a newer version of the HD world items: click Download."))
           : Tf(on ? L"On: {0} HD world items checked, all files good." : L"Off. {0} HD world items are ready to use.", {std::to_wstring(good)}));
    UpdateHdSummary();
}
static void UpdateHdAll() { UpdateItemsStatus(); UpdateHdStatus(); UpdateHdMovStatus(); UpdateHdAudStatus(); UpdateHdChrStatus(); UpdateHdLast(); }
// Quality: the choice each preset makes in these lists (the same table as the game's, runtime invui.c kRsPresets).
static const int kPresetIds[6] = {ID_FSR, ID_SCALE, ID_MSAA, ID_ANISO, ID_LIGHTING, ID_FOG};
static const int kPresets[4][6] = {{3, 0, 1, 2, 0, 0}, {0, 0, 2, 4, 0, 0}, {0, 0, 2, 4, 1, 1}, {4, 0, 2, 4, 2, 1}};
static void ShowQuality() {
    int q = 4;   // Custom
    for (int p = 0; p < 4; p++) {
        int k = 0;
        while (k < 6 && SendDlgItemMessageW(g_wnd, kPresetIds[k], CB_GETCURSEL, 0, 0) == kPresets[p][k]) k++;
        if (k == 6) q = p;
    }
    SendDlgItemMessageW(g_wnd, ID_QUALITY, CB_SETCURSEL, q, 0);
}
static void SetQuality(int p) {
    if (p >= 0 && p < 4)
        for (int k = 0; k < 6; k++) SendDlgItemMessageW(g_wnd, kPresetIds[k], CB_SETCURSEL, kPresets[p][k], 0);
    ShowQuality();
}
// The graphics card with the most memory of its own decides; Ultra also needs ray tracing and 16 GB.
static int DetectQuality() {
    HMODULE dx = LoadLibraryW(L"dxgi.dll"), d12 = LoadLibraryW(L"d3d12.dll");
    auto make = dx ? (HRESULT(WINAPI*)(REFIID, void**))(void*)GetProcAddress(dx, "CreateDXGIFactory1") : nullptr;
    auto dev = d12 ? (HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**))(void*)GetProcAddress(d12, "D3D12CreateDevice") : nullptr;
    IDXGIFactory1* f = nullptr;
    if (!make || FAILED(make(__uuidof(IDXGIFactory1), (void**)&f))) return 1;
    IDXGIAdapter1 *a = nullptr, *best = nullptr;
    SIZE_T mem = 0;
    for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(a->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && (!best || d.DedicatedVideoMemory > mem)) {
            if (best) best->Release();
            best = a;
            mem = d.DedicatedVideoMemory;
        } else a->Release();
    }
    bool rt = false;
    ID3D12Device* v = nullptr;
    if (best && dev && SUCCEEDED(dev(best, D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), (void**)&v))) {
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 o = {};
        rt = SUCCEEDED(v->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o, sizeof o)) && o.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1;
        v->Release();
    }
    if (best) best->Release();
    f->Release();
    double gb = mem / 1073741824.0;
    return gb < 1.5 ? 0 : gb < 5 ? 1 : rt && gb > 14 ? 3 : 2;   // Ultra ran at about 180 W on an RTX 4080 SUPER: 16 GB class cards only
}
static void LoadSettings() {
    for (auto& cs : kCombos) {
        std::wstring v = IniGet(g_instDir, L"settings", cs.key);
        int sel = 0;
        for (int i = 0; i < cs.n; i++)   // a value that is not in the list (another launcher's): the default
            if (!cs.c[i].value) sel = i;
        for (int i = 0; i < cs.n; i++)
            if (cs.c[i].value ? v == cs.c[i].value : v.empty()) sel = i;
        SendDlgItemMessageW(g_wnd, cs.id, CB_SETCURSEL, sel, 0);
    }
    ShowQuality();
    SetOn(ID_FULLSCREEN, IniGet(g_instDir, L"settings", L"GT_FULLSCREEN") == L"1");
    SetOn(ID_WIDESCREEN, IniGet(g_instDir, L"settings", L"GT_WIDESCREEN") != L"0");
    SetOn(ID_FXAA, IniGet(g_instDir, L"settings", L"GT_FXAA") == L"1");
    SetOn(ID_CRT, IniGet(g_instDir, L"settings", L"GT_CRT") == L"1");
    SetOn(ID_FPS60, IniGet(g_instDir, L"settings", L"GT_FPS") != L"30");   // 60 fps is the default
    SetOn(ID_CLASSICINV, IniGet(g_instDir, L"settings", L"GT_INVUI") == L"0");   // the HD item wheel is the default
    SetOn(ID_RADAR, IniGet(g_instDir, L"settings", L"GT_RADAR") == L"1");
    SetOn(ID_GORE, !IniGet(g_instDir, L"settings", L"GT_GORE").empty() && IniGet(g_instDir, L"settings", L"GT_GORE") != L"0");
    for (int i = 0; i < kNumCheats; i++) SetOn(ID_CH0 + i, !IniGet(g_instDir, L"settings", kCheats[i].key1).empty());
    std::wstring tex = IniGet(g_instDir, L"settings", L"GT_HDTEX"), folder = IniGet(g_instDir, L"launcher", L"HdFolder");
    if (folder.empty() && tex != L"0") folder = tex;
    SetOn(ID_HD_USE, tex != L"0");
    std::wstring mov = IniGet(g_instDir, L"settings", L"GT_HDMOVIES"), movFolder = IniGet(g_instDir, L"launcher", L"HdMovFolder");
    if (movFolder.empty() && mov != L"0") movFolder = mov;
    if ((movFolder.empty() || movFolder == L"movies") && Exists(g_instDir + L"\\movies")) movFolder = g_instDir + L"\\movies";   // the default: shown, so the box is never blank
    std::wstring chr = IniGet(g_instDir, L"settings", L"GT_HDMODEL"), chrFolder = IniGet(g_instDir, L"launcher", L"HdChrFolder");
    if (chrFolder.empty() && chr != L"0") chrFolder = chr;
    if ((chrFolder.empty() || chrFolder == L"models") && Exists(g_instDir + L"\\models")) chrFolder = g_instDir + L"\\models";
    SetOn(ID_ITEMS, IniGet(g_instDir, L"settings", L"GT_ITEMS") != L"0");
    SetOn(ID_HDC_USE, chr != L"0");   // on by default, as the movies
    SetWindowTextW(g_hdChr, chrFolder.c_str());
    SetOn(ID_HDA_USE, IniGet(g_instDir, L"settings", L"GT_HDAUDIO") != L"0");
    std::wstring pak = IniGet(g_instDir, L"settings", L"GT_HDAPAK");
    if (pak.empty() && Exists(g_instDir + L"\\hdaudio.pak")) pak = g_instDir + L"\\hdaudio.pak";
    SetWindowTextW(g_hdAud, pak.c_str());
    SetOn(ID_HD_MOVIES, mov != L"0");   // on by default: used when the folder (default <install>\movies) holds them
    SetWindowTextW(g_hdMov, movFolder.c_str());
    SetWindowTextW(g_hd, folder.c_str());
    UpdateHdAll();
}
static void SaveSettings() {
    for (auto& cs : kCombos) {
        int sel = (int)SendDlgItemMessageW(g_wnd, cs.id, CB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < cs.n) IniSet(g_instDir, L"settings", cs.key, cs.c[sel].value ? cs.c[sel].value : L"");
    }
    IniSet(g_instDir, L"settings", L"GT_FULLSCREEN", IsOn(ID_FULLSCREEN) ? L"1" : L"");
    IniSet(g_instDir, L"settings", L"GT_WIDESCREEN", IsOn(ID_WIDESCREEN) ? L"" : L"0");
    IniSet(g_instDir, L"settings", L"GT_FXAA", IsOn(ID_FXAA) ? L"1" : L"");
    IniSet(g_instDir, L"settings", L"GT_CRT", IsOn(ID_CRT) ? L"1" : L"");
    IniSet(g_instDir, L"settings", L"GT_FPS", IsOn(ID_FPS60) ? L"" : L"30");
    IniSet(g_instDir, L"settings", L"GT_INVUI", IsOn(ID_CLASSICINV) ? L"0" : L"");
    IniSet(g_instDir, L"settings", L"GT_GORE", IsOn(ID_GORE) ? L"3" : L"");
    IniSet(g_instDir, L"settings", L"GT_PADS", L"");   // the game finds the controllers itself now (old setting removed)
    IniSet(g_instDir, L"settings", L"GT_RADAR", IsOn(ID_RADAR) ? L"1" : L"");   // radar in the HUD bar
    IniSet(g_instDir, L"settings", L"GT_HUDTINT", L"");   // the HUD in the player's colour is always on now (old setting removed)
    for (int i = 0; i < kNumCheats; i++) {
        bool on = IsOn(ID_CH0 + i);
        IniSet(g_instDir, L"settings", kCheats[i].key1, on ? kCheats[i].val1 : L"");
        if (kCheats[i].key2) IniSet(g_instDir, L"settings", kCheats[i].key2, on ? kCheats[i].val2 : L"");
    }
    std::wstring folder = GetText(g_hd);
    IniSet(g_instDir, L"launcher", L"HdFolder", folder);
    IniSet(g_instDir, L"settings", L"GT_HDTEX", !IsOn(ID_HD_USE) ? L"0" : folder);
    std::wstring movFolder = GetText(g_hdMov);
    if (!_wcsicmp(movFolder.c_str(), (g_instDir + L"\\movies").c_str())) movFolder.clear();   // the default folder
    IniSet(g_instDir, L"launcher", L"HdMovFolder", movFolder);
    IniSet(g_instDir, L"settings", L"GT_HDMOVIES", !IsOn(ID_HD_MOVIES) ? L"0" : movFolder);
    std::wstring chrFolder = GetText(g_hdChr);
    if (!_wcsicmp(chrFolder.c_str(), (g_instDir + L"\\models").c_str())) chrFolder.clear();   // the default folder
    IniSet(g_instDir, L"launcher", L"HdChrFolder", chrFolder);
    IniSet(g_instDir, L"settings", L"GT_HDMODEL", !IsOn(ID_HDC_USE) ? L"0" : chrFolder);
    if (!IsOn(ID_ITEMS)) IniSet(g_instDir, L"settings", L"GT_ITEMS", L"0");
    else if (IniGet(g_instDir, L"settings", L"GT_ITEMS") == L"0") IniSet(g_instDir, L"settings", L"GT_ITEMS", L"");
    std::wstring pak = GetText(g_hdAud), aud = IniGet(g_instDir, L"settings", L"GT_HDAUDIO");
    if (!_wcsicmp(pak.c_str(), (g_instDir + L"\\hdaudio.pak").c_str())) pak.clear();   // the default file
    IniSet(g_instDir, L"settings", L"GT_HDAPAK", pak);
    if (!IsOn(ID_HDA_USE)) IniSet(g_instDir, L"settings", L"GT_HDAUDIO", L"0");
    else if (aud == L"0") IniSet(g_instDir, L"settings", L"GT_HDAUDIO", L"");   // "music" and "sounds" (the game's own page) stay
}
// Starts the game in dir and waits for it, also when it starts itself again (a first start does, as the Xbox reboots).
static int RunGame(const std::wstring& dir) {
    SetEnvironmentVariableW(L"GT_NOUPDATE", L"1");
    wchar_t mode[32] = L"";
    if (GetEnvironmentVariableW(L"RECOMPLAUNCHER_MODE", mode, 32) && !wcscmp(mode, L"bigpicture"))
        SetEnvironmentVariableW(L"GT_FULLSCREEN", L"1");
    std::wstring exe = dir + L"\\gauntlet.exe", cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, dir.c_str(), &si, &pi)) return 1;
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    DWORD code = 1;
    for (HANDLE p = pi.hProcess; p;) {
        WaitForSingleObject(p, INFINITE);
        GetExitCodeProcess(p, &code);
        CloseHandle(p);
        p = nullptr;
        JOBOBJECT_BASIC_PROCESS_ID_LIST l = {};
        if (job && QueryInformationJobObject(job, JobObjectBasicProcessIdList, &l, sizeof l, nullptr) && l.NumberOfProcessIdsInList)
            p = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)l.ProcessIdList[0]);
    }
    if (job) CloseHandle(job);
    return (int)code;
}
static bool PlayGame() {
    if (g_portable) {
        if (!Exists(g_instDir + L"\\gauntlet.exe")) return false;
        ShowWindow(g_wnd, SW_HIDE);
        RunGame(g_instDir);
        return true;
    }
    SetEnvironmentVariableW(L"GT_NOUPDATE", L"1");   // the launcher already checked
    std::wstring exe = g_instDir + L"\\gauntlet.exe", cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_instDir.c_str(), &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// Play Online: starts the game as host or guest (runtime net.c) and keeps the launcher open, showing the join code
// (out\netcode.txt, written by the host) and the game's latest [net] log line until the game window takes over.
static HANDLE g_netProc;
static std::wstring ReadSmall(const std::wstring& path, size_t cap) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    LARGE_INTEGER sz = {};
    GetFileSizeEx(f, &sz);
    if ((uint64_t)sz.QuadPart > cap) { LARGE_INTEGER o; o.QuadPart = sz.QuadPart - (LONGLONG)cap; SetFilePointerEx(f, o, nullptr, FILE_BEGIN); }
    std::string b((size_t)std::min<uint64_t>((uint64_t)sz.QuadPart, cap), '\0');
    DWORD got = 0;
    if (!b.empty()) ReadFile(f, b.data(), (DWORD)b.size(), &got, nullptr);
    CloseHandle(f);
    b.resize(got);
    return std::wstring(b.begin(), b.end());   // ASCII
}
static void NetPoll() {
    if (!g_netProc) return;
    std::wstring nc = ReadSmall(g_instDir + L"\\out\\netcode.txt", 4096), code, lan;
    for (size_t at = 0; at < nc.size();) {
        size_t e = nc.find(L'\n', at);
        std::wstring line = nc.substr(at, e == std::wstring::npos ? std::wstring::npos : e - at);
        if (!line.compare(0, 5, L"code=")) code = line.substr(5);
        if (!line.compare(0, 7, L"mycode=") && line.size() > 7) code = L"\x01" + line.substr(7);
        if (!line.compare(0, 4, L"lan=")) lan = line.substr(4);
        at = e == std::wstring::npos ? nc.size() : e + 1;
    }
    if (!code.empty() && code[0] == L'\x01') Say(GetDlgItem(g_wnd, ID_NET_CODE), L"Your code: {0}", {code.substr(1)});
    else if (!code.empty()) Say(GetDlgItem(g_wnd, ID_NET_CODE), L"Join code: {0}", {code});
    std::wstring log = ReadSmall(g_instDir + L"\\out\\gauntlet.log", 16384), last;
    for (size_t k = log.rfind(L"[net] "); k != std::wstring::npos;) {
        size_t e = log.find(L'\n', k);
        last = log.substr(k + 6, e == std::wstring::npos ? std::wstring::npos : e - k - 6);
        break;
    }
    if (!lan.empty()) Say(GetDlgItem(g_wnd, ID_NET_STATUS), L"{0}\r\nOn this network: {1}", {last, lan});   // the game's own line stays English
    else if (!last.empty()) Say(GetDlgItem(g_wnd, ID_NET_STATUS), last);
    if (WaitForSingleObject(g_netProc, 0) == WAIT_OBJECT_0) {   // the game ended
        CloseHandle(g_netProc);
        g_netProc = nullptr;
        KillTimer(g_wnd, 2);
        Say(GetDlgItem(g_wnd, ID_NET_CODE), L"");
        Say(GetDlgItem(g_wnd, ID_NET_STATUS), L"The game has ended.");
    }
}
static bool StartNetGame(bool host, const std::wstring& target) {
    if (g_netProc && WaitForSingleObject(g_netProc, 0) == WAIT_TIMEOUT) return true;   // already running
    DeleteFileW((g_instDir + L"\\out\\netcode.txt").c_str());
    wchar_t n[8] = L"2";
    int sel = (int)SendDlgItemMessageW(g_wnd, ID_NET_PLAYERS, CB_GETCURSEL, 0, 0);
    if (sel >= 0 && sel < 3) n[0] = (wchar_t)(L'2' + sel);
    SetEnvironmentVariableW(L"GT_NOUPDATE", L"1");
    SetEnvironmentVariableW(L"GT_NET", host ? L"host" : (L"join:" + target).c_str());
    SetEnvironmentVariableW(L"GT_NETPLAYERS", n);
    SetEnvironmentVariableW(L"GT_NETPARENT", std::to_wstring(GetCurrentProcessId()).c_str());   // a waiting host ends with this launcher (runtime net.c)
    std::wstring exe = g_instDir + L"\\gauntlet.exe", cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_instDir.c_str(), &si, &pi);
    SetEnvironmentVariableW(L"GT_NET", nullptr);
    SetEnvironmentVariableW(L"GT_NETPLAYERS", nullptr);
    SetEnvironmentVariableW(L"GT_NETPARENT", nullptr);
    if (!ok) return false;
    CloseHandle(pi.hThread);
    g_netProc = pi.hProcess;
    Say(GetDlgItem(g_wnd, ID_NET_CODE), host ? L"Join code: finding it..." : L"");
    Say(GetDlgItem(g_wnd, ID_NET_STATUS), host ? L"Starting..." : L"Joining {0}...", {target});
    SetTimer(g_wnd, 2, 500, nullptr);
    return true;
}

// ---- window ----
static const int kArtW = 1600, kArtH = 893;
static RECT kPanel = {60, 140, 760, 860};   // art pixels: the translucent control panel (dark left side)
static double g_scale = 1;
static HDC g_artDC;
static HBITMAP g_artBmp;
static HFONT g_font, g_titleFont, g_smallFont;
static HBRUSH g_fieldBrush, g_panelBrush, g_artBrush;   // g_artBrush: the panel art, behind labels
// the portal art's palette: wheat text, gold accents, firebrick for the selected item
static const COLORREF kText = RGB(245, 222, 179), kDim = RGB(200, 168, 128), kAccent = RGB(240, 192, 80);
static int S(int v) { return (int)lround(v * g_scale); }
static float SF(float v) { return (float)(v * g_scale); }

static HBITMAP LoadArt(int w, int h) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_INSTALLER_BG), RT_RCDATA);
    if (!r) return nullptr;
    IWICImagingFactory* f = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return nullptr;
    IWICStream* s = nullptr;
    IWICBitmapDecoder* d = nullptr;
    IWICBitmapFrameDecode* fr = nullptr;
    IWICBitmapScaler* sc = nullptr;
    IWICFormatConverter* cv = nullptr;
    HBITMAP bmp = nullptr;
    f->CreateStream(&s);
    if (s && SUCCEEDED(s->InitializeFromMemory((BYTE*)LockResource(LoadResource(nullptr, r)), SizeofResource(nullptr, r))) &&
        SUCCEEDED(f->CreateDecoderFromStream(s, nullptr, WICDecodeMetadataCacheOnLoad, &d)) &&
        SUCCEEDED(d->GetFrame(0, &fr)) && SUCCEEDED(f->CreateBitmapScaler(&sc)) &&
        SUCCEEDED(sc->Initialize(fr, w, h, WICBitmapInterpolationModeFant)) && SUCCEEDED(f->CreateFormatConverter(&cv)) &&
        SUCCEEDED(cv->Initialize(sc, GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, nullptr, 0,
                                 WICBitmapPaletteTypeCustom))) {
        BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
        void* bits = nullptr;
        bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp) cv->CopyPixels(nullptr, w * 4, w * h * 4, (BYTE*)bits);
    }
    if (cv) cv->Release();
    if (sc) sc->Release();
    if (fr) fr->Release();
    if (d) d->Release();
    if (s) s->Release();
    f->Release();
    return bmp;
}


// ---- controls page (settings.ini GT_KEYS / GT_PADMAP, GT_PADMAP2..4, read by the game's hle.c) ----
static const wchar_t* kActNames[18] = {L"D-pad up", L"D-pad down", L"D-pad left", L"D-pad right", L"START", L"BACK",
                                       L"A", L"B", L"X", L"Y", L"Black", L"White", L"Left trigger", L"Right trigger",
                                       L"Move up", L"Move down", L"Move left", L"Move right"};
static const int kKeyDef[18] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_BACK, 'Z', 'X', 'C', 'V', 'F', 'G',
                                'Q', 'E', 'W', 'S', 'A', 'D'};
static const int kPadDef[14] = {0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 9, 8, 16, 17};
struct PadSrc { const wchar_t* label; int v; };   // v: XInput wButtons bit, 16 LT, 17 RT, 18 none
static const PadSrc kSrc[] = {{L"D-pad up", 0}, {L"D-pad down", 1}, {L"D-pad left", 2}, {L"D-pad right", 3},
                              {L"START", 4}, {L"BACK", 5}, {L"Left stick click", 6}, {L"Right stick click", 7},
                              {L"LB", 8}, {L"RB", 9}, {L"A", 12}, {L"B", 13}, {L"X", 14}, {L"Y", 15}, {L"LT", 16},
                              {L"RT", 17}, {L"(none)", 18}};
static const int kNumSrc = sizeof kSrc / sizeof kSrc[0];
static const wchar_t* kPadKeys[4] = {L"GT_PADMAP", L"GT_PADMAP2", L"GT_PADMAP3", L"GT_PADMAP4"};
static int g_keys[18], g_padm[4][14], g_mapPlayer, g_capture = -1, g_page;   // g_mapPlayer: whose controller the page shows
static std::vector<HWND> g_pageCtl[PG_COUNT];   // each page's controls (PG_*)
static int g_menuSel, g_tick;   // painted menus: the selected item; ember animation frame
static bool Painted(int page) { return page == PG_MAIN || page == PG_HUB; }

static std::wstring KeyName(int vk) {
    if (!vk) return T(L"(none)");
    LONG l = (LONG)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16;
    switch (vk) {
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT: case VK_END: case VK_HOME:
    case VK_INSERT: case VK_DELETE: case VK_DIVIDE: case VK_NUMLOCK: case VK_RCONTROL: case VK_RMENU: l |= 1 << 24;
    }
    wchar_t b[64];
    if (GetKeyNameTextW(l, b, 64) > 0) return b;
    swprintf(b, 64, L"Key %02X", vk);
    return b;
}
static void LoadMaps() {
    std::copy(kKeyDef, kKeyDef + 18, g_keys);
    std::copy(kPadDef, kPadDef + 14, g_padm[0]);
    auto parse = [](const std::wstring& s, int* dst, int n, int base, int max) {
        if (s.empty()) return;
        std::vector<int> v;
        const wchar_t* p = s.c_str();
        while (*p) {
            wchar_t* e;
            long x = wcstol(p, &e, base);
            if (e == p || x < 0 || x > max) return;
            v.push_back((int)x);
            if (*e != L',') break;
            p = e + 1;
        }
        if ((int)v.size() == n) std::copy(v.begin(), v.end(), dst);
    };
    parse(IniGet(g_instDir, L"settings", L"GT_KEYS"), g_keys, 18, 16, 255);
    for (int p = 0; p < 4; p++) {   // a player without an own list has player 1's
        if (p) std::copy(g_padm[0], g_padm[0] + 14, g_padm[p]);
        parse(IniGet(g_instDir, L"settings", kPadKeys[p]), g_padm[p], 14, 10, 18);
    }
}
static void SaveMaps() {
    std::wstring k;
    for (int i = 0; i < 18; i++) { wchar_t b[8]; swprintf(b, 8, i ? L",%X" : L"%X", g_keys[i]); k += b; }
    IniSet(g_instDir, L"settings", L"GT_KEYS", std::equal(g_keys, g_keys + 18, kKeyDef) ? L"" : k);
    for (int p = 0; p < 4; p++) {   // no list = the default (player 1) or as player 1 (the others); the game writes the same
        std::wstring m;
        for (int i = 0; i < 14; i++) m += (i ? L"," : L"") + std::to_wstring(g_padm[p][i]);
        IniSet(g_instDir, L"settings", kPadKeys[p], std::equal(g_padm[p], g_padm[p] + 14, p ? g_padm[0] : kPadDef) ? L"" : m);
    }
}
static void RefreshMaps() {
    for (int i = 0; i < 18; i++)
        SetDlgItemTextW(g_wnd, ID_KEY0 + i, i == g_capture ? T(L"Press a key...") : KeyName(g_keys[i]).c_str());
    for (int i = 0; i < 14; i++) {
        int sel = kNumSrc - 1;
        for (int k = 0; k < kNumSrc; k++) if (kSrc[k].v == g_padm[g_mapPlayer][i]) sel = k;
        SendDlgItemMessageW(g_wnd, ID_PADM0 + i, CB_SETCURSEL, sel, 0);
    }
}
// Esc cancels; F8 / F11 are the game's own keys. A key bound elsewhere moves to this action.
static void CaptureKey(int vk) {
    int row = g_capture;
    g_capture = -1;
    if (vk != VK_ESCAPE && vk != VK_F8 && vk != VK_F11) {
        for (int i = 0; i < 18; i++) if (g_keys[i] == vk) g_keys[i] = 0;
        g_keys[row] = vk;
        SaveMaps();
    }
    RefreshMaps();
}
static void RebuildArt();
static void ShowPage(int page) {
    if (page == g_page) return;
    if (page == PG_HD || page == PG_MAIN) UpdateHdAll();   // the files and the last play may have changed
    for (HWND c : g_pageCtl[g_page]) ShowWindow(c, SW_HIDE);
    for (HWND c : g_pageCtl[page]) ShowWindow(c, SW_SHOW);
    g_page = page;
    g_capture = -1;
    g_menuSel = 0;
    RebuildArt();
    if (Painted(page)) SetFocus(g_wnd);
    else SetFocus(GetDlgItem(g_wnd, page == PG_CONTROLS ? ID_CTL_BACK : page == PG_CHEATS ? ID_CH_BACK : ID_BACK0 + page));
}

// GDI+ text centred on (cx, cy) in art pixels, size in art pixels (the launcher's title and menus)
static void GpText(Gdiplus::Graphics& g, const wchar_t* s, float cx, float cy, float size, const Gdiplus::Brush& b,
                   bool serif = true, float w = 640) {
    Gdiplus::FontFamily ff(serif ? L"Georgia" : L"Segoe UI");
    Gdiplus::Font f(&ff, SF(size), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    g.DrawString(s, -1, &f, Gdiplus::RectF(SF(cx - w / 2), SF(cy - size), SF(w), SF(size * 2)), &fmt, &b);
}
static const Gdiplus::Color kWheat(245, 222, 179), kBurly(222, 184, 135), kGold(255, 215, 0), kPeru(205, 133, 63),
    kChiffon(255, 250, 205);
static const float kMenuCX = 337;   // centre of the menu column (the dark wall left of the portal)

// The painted menus (main page, Recomp Settings)
struct MItem { const wchar_t* text; int id; };
static std::vector<MItem> MenuItems() {
    std::vector<MItem> v;
    if (g_page == PG_HUB)
        v = {{L"DISPLAY", ID_PG_DISPLAY}, {L"GRAPHICS", ID_PG_GRAPHICS}, {L"EFFECTS", ID_PG_EFFECTS}, {L"GAMEPLAY", ID_PG_GAMEPLAY},
             {L"HD CONTENT", ID_PG_HD}, {L"CONTROLS", ID_CONTROLS}, {L"CHEATS", ID_CHEATS}, {L"TOOLS", ID_PG_TOOLS},
             {L"BACK|menu", ID_HUB_BACK}};
    else {
        // LOGS and BUG REPORTS are on the front page: a player with a problem finds them without a search
        v = {{L"PLAY GAME", ID_PLAY}, {L"PLAY ONLINE", ID_PG_ONLINE}, {L"RECOMP SETTINGS", ID_SETTINGS}, {L"ADD TO STEAM", ID_STEAM},
             {L"LOGS", ID_LOGS}, {L"BUG REPORTS", ID_BUGS}};
        if (g_updAvail) v.push_back({g_updBusy ? L"DOWNLOADING..." : L"UPDATE", ID_UPDATE});
        v.push_back({L"EXIT", ID_EXIT});
        v.push_back({L"LANGUAGE: ENGLISH", ID_UILANG});   // last: MenuBox puts it in the top right corner
    }
    for (auto& i : v) i.text = T(i.text);
    return v;
}
struct MBox { float l, y, r, h; };   // art pixels
static MBox MenuBox(const std::vector<MItem>& v, int i) {
    if (v[i].id == ID_UILANG) return {1230, 34, 1566, 46};
    float y0 = 206, step = 67, h = 54;
    if (g_page != PG_HUB) {   // 7 or 8 items (UPDATE comes and goes) between the title and the status line (y 704)
        int n = (int)v.size() - 1;
        y0 = 330; step = n > 5 ? 372.0f / n : 75; h = step - (n > 5 ? 9 : 13);
    }
    return {kMenuCX - 222, y0 + i * step, kMenuCX + 222, h};
}
static int MenuHit(int px, int py) {   // client pixels -> item, -1 = none
    float x = px / (float)g_scale, y = py / (float)g_scale;
    auto items = MenuItems();
    for (int i = 0; i < (int)items.size(); i++) {
        MBox b = MenuBox(items, i);
        if (x >= b.l && x <= b.r && y >= b.y && y < b.y + b.h) return i;
    }
    return -1;
}
static void DrawMenu(Gdiplus::Graphics& g) {
    auto items = MenuItems();
    if (g_menuSel >= (int)items.size()) g_menuSel = (int)items.size() - 1;
    for (int i = 0; i < (int)items.size(); i++) {
        MBox b = MenuBox(items, i);
        float y = b.y, l = b.l, r = b.r, h = b.h, k = h * 0.37f;
        bool hot = i == g_menuSel;
        Gdiplus::PointF pt[6] = {{SF(l), SF(y + h / 2)}, {SF(l + k), SF(y)},     {SF(r - k), SF(y)},
                                 {SF(r), SF(y + h / 2)}, {SF(r - k), SF(y + h)}, {SF(l + k), SF(y + h)}};
        Gdiplus::LinearGradientBrush fill(Gdiplus::PointF(0, SF(y)), Gdiplus::PointF(0, SF(y + h)),
                                          hot ? Gdiplus::Color(178, 34, 34) : Gdiplus::Color(235, 51, 35, 43),
                                          hot ? Gdiplus::Color(65, 11, 6) : Gdiplus::Color(235, 0, 0, 0));
        g.FillPolygon(&fill, pt, 6);
        Gdiplus::Pen pen(hot ? kGold : kPeru, std::max(1.0f, SF(1.6f)));
        g.DrawPolygon(&pen, pt, 6);
        std::wstring t = hot ? std::wstring(L"\u25C6   ") + items[i].text + L"   \u25C6" : items[i].text;
        Gdiplus::SolidBrush tb(hot ? kChiffon : kWheat);
        GpText(g, t.c_str(), (l + r) / 2, y + h / 2, h * 0.37f, tb, true, r - l - 4);
    }
}
static std::string Utf8(const std::wstring& w);
// ---- patch notes on the main page: PATCHNOTES.md (packed into the program), above it the notes of an update that is ready ----
struct NoteLine { int kind; std::wstring text; };   // 0 paragraph, 1 version, 2 heading, 3 bullet
static std::vector<NoteLine> g_notes;
static float g_notesY, g_notesH, g_notesScale;      // scrolled by, whole height (art pixels), the scale that height was measured at
static const float kNL = 666, kNT = 300, kNR = 1166, kNB = 838, kNHead = 62, kNFoot = 14;
static void AddNotes(const std::string& md) {
    for (size_t a = 0; a < md.size();) {
        size_t e = md.find('\n', a);
        if (e == std::string::npos) e = md.size();
        std::string l = md.substr(a, e - a), t;
        a = e + 1;
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.empty()) continue;
        int kind = 0;
        if (!l.compare(0, 2, "- ")) { kind = 3; l.erase(0, 2); }
        else if (l[0] == '#') { kind = l.compare(0, 3, "## ") ? 2 : 1; l.erase(0, l.find_first_not_of("# ")); }
        else if (l.size() > 4 && !l.compare(0, 2, "**") && l.find("**", 2) == l.size() - 2) kind = 2;
        for (size_t i = 0; i < l.size(); i++) {   // plain text: no ** or `, [name](link) -> name
            if (l[i] == '*' && i + 1 < l.size() && l[i + 1] == '*') { i++; continue; }
            if (l[i] == '`') continue;
            size_t m = l[i] == '[' ? l.find("](", i) : std::string::npos, c = m == std::string::npos ? m : l.find(')', m);
            if (c != std::string::npos) { t += l.substr(i + 1, m - i - 1); i = c; continue; }
            t += l[i];
        }
        g_notes.push_back({kind, (kind == 1 ? L"Version " : L"") + Widen(t)});
    }
}
static std::string NotesFile(int id) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(nullptr, r) : nullptr;
    return g ? std::string((const char*)LockResource(g), SizeofResource(nullptr, r)) : std::string();
}
static std::string Section(const std::string& md, size_t a) {   // from the "## " at a to the next one
    size_t e = md.find("\n## ", a);
    return md.substr(a, e == std::string::npos ? e : e + 1 - a);
}
static void LoadNotes() {   // at the start, and again when the update check found something
    g_notes.clear();
    g_notesY = g_notesScale = 0;
    if (g_updAvail) {
        std::string n = g_upd.notes;
        for (const char* end : {"**Good to know**", "Installed copies update"}) n = n.substr(0, n.find(end));
        AddNotes("## " + Utf8(Tf(L"{0} is ready: choose UPDATE", {Widen(g_upd.tag)})) + "\n" + n);
    }
    std::string en = NotesFile(IDR_PATCHNOTES), tr = g_ui ? NotesFile(IDR_PATCHNOTES + g_ui) : std::string();
    for (size_t a = en.find("## "); a != std::string::npos && a < en.size();) {   // version by version: one without a translation stays English
        std::string s = Section(en, a), head = s.substr(0, s.find_first_of("\r\n"));
        a += s.size();
        size_t t = tr.find(head + "\n");
        if (t == std::string::npos) t = tr.find(head + "\r\n");
        AddNotes(t == std::string::npos ? s : Section(tr, t));
    }
}
static bool ScrollNotes(float by) {
    float most = std::max(0.0f, g_notesH - (kNB - kNT - kNHead - kNFoot)), y = std::min(most, std::max(0.0f, g_notesY + by));
    if (y == g_notesY) return false;
    g_notesY = y;
    return true;
}
static void DrawNotes(Gdiplus::Graphics& g) {
    if (g_notes.empty()) return;
    Gdiplus::RectF box(SF(kNL), SF(kNT), SF(kNR - kNL), SF(kNB - kNT));
    Gdiplus::SolidBrush back(Gdiplus::Color(222, 12, 6, 10)), gold(kGold), wheat(kWheat), burly(kBurly), peru(kPeru);
    Gdiplus::Pen pen(kPeru, std::max(1.0f, SF(1.6f)));
    g.FillRectangle(&back, box);
    g.DrawRectangle(&pen, box);
    GpText(g, (std::wstring(L"\u25C6   ") + T(L"WHAT'S NEW") + L"   \u25C6").c_str(), (kNL + kNR) / 2, kNT + 31, 23, wheat, true, kNR - kNL);
    g.DrawLine(&pen, SF(kNL + 24), SF(kNT + 56), SF(kNR - 24), SF(kNT + 56));
    Gdiplus::FontFamily serif(L"Georgia"), sans(L"Segoe UI");
    Gdiplus::Font fv(&serif, SF(23), Gdiplus::FontStyleBold, Gdiplus::UnitPixel), fh(&sans, SF(18), Gdiplus::FontStyleBold, Gdiplus::UnitPixel),
        ft(&sans, SF(18), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    float top = kNT + kNHead, view = kNB - top - kNFoot, y = top + 6 - g_notesY, k = (float)g_scale;
    bool measure = g_notesScale != k;
    g.SetClip(Gdiplus::RectF(SF(kNL), SF(top), SF(kNR - kNL), SF(view)));
    for (size_t i = 0; i < g_notes.size(); i++) {
        const NoteLine& n = g_notes[i];
        const Gdiplus::Font& f = n.kind == 1 ? fv : n.kind == 2 ? fh : ft;
        float x = kNL + (n.kind == 3 ? 44 : 24), w = kNR - 34 - x;
        y += n.kind == 1 ? (i ? 22 : 0) : n.kind == 2 ? 10 : 5;
        if (!measure && y > kNB) break;
        Gdiplus::RectF m;
        g.MeasureString(n.text.c_str(), -1, &f, Gdiplus::RectF(0, 0, SF(w), 10000), &m);
        float h = m.Height / k;
        if (y + h > top && y < kNB) {
            if (n.kind == 3) g.DrawString(L"\u2022", -1, &ft, Gdiplus::PointF(SF(kNL + 25), SF(y)), &peru);
            g.DrawString(n.text.c_str(), -1, &f, Gdiplus::RectF(SF(x), SF(y), SF(w), m.Height + 4), nullptr,
                         n.kind == 1 ? (Gdiplus::Brush*)&gold : n.kind == 2 ? &burly : &wheat);
        }
        y += h;
    }
    if (measure) { g_notesH = y + g_notesY - top + 8; g_notesScale = k; ScrollNotes(0); }
    g.ResetClip();
    if (g_notesH > view) {   // how far down
        float len = std::max(30.0f, view * view / g_notesH), at = (view - len) * g_notesY / (g_notesH - view);
        Gdiplus::SolidBrush rail(Gdiplus::Color(70, 205, 133, 63));
        g.FillRectangle(&rail, SF(kNR - 16), SF(top), SF(6), SF(view));
        g.FillRectangle(&peru, SF(kNR - 16), SF(top + at), SF(6), SF(len));
    }
}
// Embers rising from the portal (always on)
static void DrawEmbers(Gdiplus::Graphics& g) {
    float minX = Painted(g_page) || !g_launcher ? 0 : (float)kPanel.right + 12;
    for (int i = 0; i < 85; i++) {
        int t = (g_tick * (1 + i % 3) + i * 79) % 480;
        float x = (610 + (i * 103) % 660 + (float)std::sin(t * 0.025 + i) * 16) * 1.25f, y = (694 - t) * 1.25f;
        if (x < minX) continue;
        Gdiplus::SolidBrush b(Gdiplus::Color((BYTE)((480 - t) / 2), 255, 175, 60));
        g.FillEllipse(&b, SF(x), SF(y), SF((i % 3 + 1) * 1.9f), SF(4.2f));
    }
}

// The art with the darkened panel painted in (kept in g_artDC; WM_PAINT copies it).
static void BuildArt(int w, int h) {
    HDC screen = GetDC(nullptr);
    g_artDC = CreateCompatibleDC(screen);
    g_artBmp = LoadArt(w, h);
    if (!g_artBmp) g_artBmp = CreateCompatibleBitmap(screen, w, h);
    SelectObject(g_artDC, g_artBmp);
    ReleaseDC(nullptr, screen);
    if (g_launcher && Painted(g_page)) {   // title over the art; the menu itself is painted in WM_PAINT
        Gdiplus::Graphics g(g_artDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        Gdiplus::SolidBrush burly(kBurly), wheat(kWheat), brown(Gdiplus::Color(139, 69, 19));
        if (g_page == PG_MAIN) {
            GpText(g, L"\u25C6    R E C O M P I L E D    \u25C6", kMenuCX, 99, 17.5f, burly, false);
            GpText(g, L"GAUNTLET", kMenuCX, 192, 92, brown);
            Gdiplus::LinearGradientBrush gold(Gdiplus::PointF(0, SF(140)), Gdiplus::PointF(0, SF(236)), kChiffon,
                                              Gdiplus::Color(184, 134, 11));
            GpText(g, L"GAUNTLET", kMenuCX, 187, 92, gold);
            GpText(g, L"D A R K    L E G A C Y", kMenuCX, 268, 40, wheat);
        } else {
            GpText(g, T(L"RECOMP SETTINGS"), kMenuCX, 112, 50, brown);
            Gdiplus::LinearGradientBrush gold(Gdiplus::PointF(0, SF(80)), Gdiplus::PointF(0, SF(140)), kChiffon,
                                              Gdiplus::Color(184, 134, 11));
            GpText(g, T(L"RECOMP SETTINGS"), kMenuCX, 109, 50, gold);
            GpText(g, T(L"Saved at once. Many also change in game: pause, then Recomp Settings."), kMenuCX, 166, 16, burly,
                   false, 700);
        }
        std::wstring foot = L"8GRAM LABS    /    VERSION " + std::wstring(kVersion);
        GpText(g, foot.c_str(), kMenuCX, 852, 15, burly, false);
        return;
    }
    RECT p = {S(kPanel.left), S(kPanel.top), S(kPanel.right), S(kPanel.bottom)};
    HDC tmp = CreateCompatibleDC(g_artDC);
    HBITMAP b = CreateCompatibleBitmap(g_artDC, 1, 1);
    HGDIOBJ old = SelectObject(tmp, b);
    SetPixel(tmp, 0, 0, RGB(12, 6, 10));
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, 210, 0};
    GdiAlphaBlend(g_artDC, p.left, p.top, p.right - p.left, p.bottom - p.top, tmp, 0, 0, 1, 1, bf);
    SelectObject(tmp, old);
    DeleteObject(b);
    DeleteDC(tmp);
    HPEN pen = CreatePen(PS_SOLID, std::max(1, S(2)), RGB(205, 133, 63));
    HGDIOBJ op = SelectObject(g_artDC, pen), ob = SelectObject(g_artDC, GetStockObject(NULL_BRUSH));
    Rectangle(g_artDC, p.left, p.top, p.right, p.bottom);
    SelectObject(g_artDC, op); SelectObject(g_artDC, ob);
    DeleteObject(pen);
    // static labels
    SetBkMode(g_artDC, TRANSPARENT);
    auto text = [&](int x, int y, HFONT f, COLORREF c, const std::wstring& en) {
        const std::wstring s = T(en.c_str());
        SelectObject(g_artDC, f);
        SetTextColor(g_artDC, c);
        TextOutW(g_artDC, S(x), S(y), s.c_str(), (int)s.size());
    };
    int x = kPanel.left + 30, t = kPanel.top;
    if (g_launcher && g_page == 2) {
        text(x, t + 24, g_titleFont, kAccent, L"Cheats");
        text(x, t + 84, g_smallFont, kDim, L"Applied when the game starts. They change your save, so turn them off to play fair.");
        return;
    }
    if (g_launcher && g_page == 1) {
        text(x, t + 24, g_titleFont, kAccent, L"Controls");
        text(x, t + 84, g_smallFont, kDim, L"Click a key, then press the new one (Esc cancels). The keyboard is player 1.");
        text(x, t + 124, g_font, kAccent, L"Action");
        text(x + 250, t + 124, g_font, kAccent, L"Keyboard");
        for (int i = 0; i < 18; i++) {
            text(x, t + 168 + i * 32, g_smallFont, kText, kActNames[i]);
            if (i >= 14) text(x + 450, t + 168 + i * 32, g_smallFont, kDim, L"Left stick");
        }
        return;
    }
    auto rows = [&](const std::vector<std::pair<int, const wchar_t*>>& r) {
        for (auto& [y, l] : r) text(x, t + y, g_font, kText, l);
    };
    if (g_launcher && g_page == PG_DISPLAY) {
        text(x, t + 24, g_titleFont, kAccent, L"Display");
        text(x, t + 84, g_smallFont, kDim, L"Used when the game starts. F11 also switches fullscreen in game.");
        rows({{200, L"Monitor"}, {250, L"Resolution"}, {300, L"Draw distance"}, {350, L"Anti-aliasing"},
              {400, L"Texture filtering"}, {450, L"Upscaling"}, {500, L"Quality"}, {550, L"Camera zoom out"}});
        return;
    }
    if (g_launcher && g_page == PG_GRAPHICS) {
        text(x, t + 24, g_titleFont, kAccent, L"Graphics");
        text(x, t + 84, g_smallFont, kDim, L"These also change in game: pause, then Recomp Settings.");
        rows({{250, L"HUD style"}, {305, L"Sharpening"}, {355, L"Hit flash"}, {405, L"Frame generation"}, {455, L"HDR"}, {505, L"HDR paper white"},
              {555, L"HDR highlights"}, {605, L"HDR peak brightness"}});
        if (g_nvidia) rows({{655, L"NVIDIA Reflex"}});
        return;
    }
    if (g_launcher && g_page == PG_EFFECTS) {
        text(x, t + 24, g_titleFont, kAccent, L"Effects");
        text(x, t + 84, g_smallFont, kDim, L"These also change in game: pause, then Recomp Settings.");
        rows({{150, L"Lighting"}, {200, L"Fog and light beams"}, {250, L"Motion blur"}, {300, L"Colour mood"}, {350, L"Brightness"},
              {400, L"Contrast"}, {450, L"Colour strength"}, {500, L"Materials"}, {550, L"Smooth characters"}, {600, L"Water reflections"}, {650, L"Weather"}});
        return;
    }
    if (g_launcher && g_page == PG_GAMEPLAY) {
        text(x, t + 24, g_titleFont, kAccent, L"Gameplay");
        text(x, t + 84, g_smallFont, kDim, L"Off: the HD item wheel and shop. On: the game's own item menus.");
        text(x, t + 200, g_smallFont, kDim, L"Players: every connected controller can join (press START).");
        text(x, t + 270, g_font, kText, L"Game voices and text");
        text(x, t + 440, g_smallFont, kDim, L"French and German come from your own European disc (Xbox, En,Fr,De).");
        text(x, t + 468, g_smallFont, kDim, L"Launcher and Recomp Settings: use the LANGUAGE button on the front page.");
        return;
    }
    if (g_launcher && g_page == PG_HD) {
        text(x, t + 24, g_titleFont, kAccent, L"HD Content");
        text(x, t + 84, g_smallFont, kDim, L"Green: on, and the files were checked. Red: on, but it will not work.");
        return;
    }
    if (g_launcher && g_page == PG_ONLINE) {
        text(x, t + 24, g_titleFont, kAccent, L"Play Online");
        text(x, t + 84, g_smallFont, kDim, L"Windows and Linux players can play together. No account, no server.");
        text(x, t + 140, g_font, kText, L"Host a game");
        text(x, t + 190, g_smallFont, kDim, L"Players (you included)");
        text(x, t + 470, g_font, kText, L"Join a game");
        text(x, t + 520, g_smallFont, kDim, L"The host's join code, or address (IP or IP:port):");
        text(x, t + 640, g_smallFont, kDim, L"Everyone joins before the game starts. The host's saves and game settings are used.");
        text(x, t + 668, g_smallFont, kDim, L"No code? Forward UDP port 27450 to the host, or use Tailscale / ZeroTier.");
        return;
    }
    if (g_launcher && g_page == PG_TOOLS) {
        text(x, t + 24, g_titleFont, kAccent, L"Tools");
        text(x + 350, t + 165, g_smallFont, kDim, L"An APK for Android phones");
        text(x + 350, t + 235, g_smallFont, kDim, L"Removes the game from this PC");
        SelectObject(g_artDC, g_smallFont);
        SetTextColor(g_artDC, kDim);
        std::wstring v = L"Version " + std::wstring(kVersion) + L"   " + g_instDir;
        RECT r = {S(x), S(t + 400), S(kPanel.right - 20), S(t + 436)};
        DrawTextW(g_artDC, v.data(), (int)v.size(), &r, DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);
        return;
    }
    text(x, t + 24, g_titleFont, kAccent, g_updating ? L"Update Project Gauntlet" : L"Install Project Gauntlet");
    text(x, t + 84, g_smallFont, kDim, L"Builds the game on this PC from your own disc image. Version " + std::wstring(kVersion) + L".");
    if (!g_updating) text(x, t + 130, g_font, kText, L"Gauntlet: Dark Legacy disc image (Xbox, USA)");
    text(x, t + 230, g_font, kText, L"Install folder");
    if (!g_updating) text(x, t + 330, g_font, kText, L"HD texture pack folder (optional, PCSX2 format)");
}

// Every control's place in art pixels and its font, so a resized window can lay them out again (Relayout)
struct Placed { HWND c; int x, y, w, h, font; };   // font: 0 g_font, 1 g_smallFont, 2 g_titleFont
static std::vector<Placed> g_placed;
static HFONT FontOf(int f) { return f == 1 ? g_smallFont : f == 2 ? g_titleFont : g_font; }
static void MakeFonts() {
    for (HFONT f : {g_font, g_smallFont, g_titleFont}) if (f) DeleteObject(f);
    g_font = CreateFontW(-S(22), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_smallFont = CreateFontW(-S(18), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_titleFont = CreateFontW(-S(44), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Georgia");
}
static HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int id, int x, int y, int w, int h,
                 HFONT font = nullptr) {
    LONG_PTR kind = 0;
    if (!wcscmp(cls, L"BUTTON")) {
        kind = (style & BS_TYPEMASK) == BS_AUTOCHECKBOX ? 2 : 1;
        style = (style & ~BS_TYPEMASK) | BS_OWNERDRAW;
    }
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), g_wnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)(font ? font : g_font), TRUE);
    if (kind) SetWindowLongPtrW(c, GWLP_USERDATA, kind);
    if (*text && wcscmp(cls, L"EDIT")) Say(c, text);
    g_placed.push_back({c, x, y, w, h, font == g_smallFont ? 1 : font == g_titleFont ? 2 : 0});
    return c;
}
// Lines the art brush up with control c, so its background is the art behind it.
static HBRUSH ArtBrushFor(HDC dc, HWND c) {
    RECT rc;
    GetWindowRect(c, &rc);
    MapWindowPoints(nullptr, g_wnd, (POINT*)&rc, 2);
    SetBrushOrgEx(dc, -rc.left, -rc.top, nullptr);
    return g_artBrush;
}
static void DrawButton(const DRAWITEMSTRUCT* di) {
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    FillRect(dc, &r, ArtBrushFor(dc, di->hwndItem));
    LONG_PTR kind = GetWindowLongPtrW(di->hwndItem, GWLP_USERDATA);
    bool dis = di->itemState & ODS_DISABLED, focus = di->itemState & ODS_FOCUS, down = di->itemState & ODS_SELECTED;
    wchar_t text[128];
    GetWindowTextW(di->hwndItem, text, 128);
    SelectObject(dc, (HFONT)SendMessageW(di->hwndItem, WM_GETFONT, 0, 0));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, dis ? kDim : kText);
    HPEN pen = CreatePen(PS_SOLID, std::max(1, S(2)), focus ? kAccent : RGB(205, 133, 63));
    HGDIOBJ op = SelectObject(dc, pen);
    if (kind & 2) {   // toggle: box + label
        int b = S(24), y0 = (r.top + r.bottom - b) / 2;   // in focus: dark red box, golden label
        HBRUSH fill = CreateSolidBrush(focus ? RGB(150, 26, 26) : RGB(26, 16, 22));
        if (focus) SetTextColor(dc, kAccent);
        HGDIOBJ ob = SelectObject(dc, fill);
        Rectangle(dc, r.left + S(2), y0, r.left + S(2) + b, y0 + b);
        SelectObject(dc, ob);
        DeleteObject(fill);
        if (kind & 4) {
            RECT in = {r.left + S(2) + S(6), y0 + S(6), r.left + S(2) + b - S(6), y0 + b - S(6)};
            HBRUSH on = CreateSolidBrush(kAccent);
            FillRect(dc, &in, on);
            DeleteObject(on);
        }
        RECT tr = {r.left + b + S(14), r.top, r.right, r.bottom};
        DrawTextW(dc, text, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    } else {          // push button: the menu's hexagon
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        float L = r.left + 1.0f, T = r.top + 1.0f, R = r.right - 2.0f, B = r.bottom - 2.0f, M = (T + B) / 2, k = (B - T) * 0.37f;
        Gdiplus::PointF pt[6] = {{L, M}, {L + k, T}, {R - k, T}, {R, M}, {R - k, B}, {L + k, B}};
        bool hot = (focus || down) && !dis;
        Gdiplus::LinearGradientBrush fill(Gdiplus::PointF(0, T), Gdiplus::PointF(0, B + 1),
                                          dis ? Gdiplus::Color(30, 22, 26) : hot ? Gdiplus::Color(178, 34, 34) : Gdiplus::Color(51, 35, 43),
                                          dis ? Gdiplus::Color(10, 6, 8) : hot ? Gdiplus::Color(65, 11, 6) : Gdiplus::Color(0, 0, 0));
        g.FillPolygon(&fill, pt, 6);
        Gdiplus::Pen p(hot ? kGold : kPeru, std::max(1.0f, SF(1.6f)));
        g.DrawPolygon(&p, pt, 6);
        SetTextColor(dc, dis ? kDim : hot ? RGB(255, 250, 205) : kText);
        DrawTextW(dc, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    }
    SelectObject(dc, op);
    DeleteObject(pen);
}
static HWND MakeCheck(const wchar_t* text, int id, int x, int y, int w) {
    return Make(L"BUTTON", text, BS_AUTOCHECKBOX | WS_TABSTOP, id, x, y, w, 34);
}

static void BrowseIso() {
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW of = {sizeof of};
    of.hwndOwner = g_wnd;
    std::wstring kinds = Filter(L"Xbox disc image (*.iso;*.xiso)", L"*.iso;*.xiso");
    of.lpstrFilter = kinds.c_str();
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&of)) SetWindowTextW(g_iso, file);
}
static std::wstring BrowseFolder() {
    std::wstring r;
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return r;
    DWORD o;
    d->GetOptions(&o);
    d->SetOptions(o | FOS_PICKFOLDERS);
    IShellItem* it = nullptr;
    if (SUCCEEDED(d->Show(g_wnd)) && SUCCEEDED(d->GetResult(&it))) {
        PWSTR p = nullptr;
        if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) r = p;
        CoTaskMemFree(p);
        it->Release();
    }
    d->Release();
    return r;
}
static void BrowseDir() {
    std::wstring s = BrowseFolder();
    if (s.empty()) return;
    if (s.size() < 16 || _wcsicmp(s.c_str() + s.size() - 16, L"Project Gauntlet")) s += L"\\Project Gauntlet";
    SetWindowTextW(g_dir, s.c_str());
}
static void BrowseHd() {
    std::wstring s = BrowseFolder();
    if (s.empty()) return;
    if (!CountPngs(s) && (CountGtms(s) || CountGtms(s + L"\\movies"))) {   // the movie pack picked in the texture row
        MessageBoxW(g_wnd, g_launcher ? T(L"This folder holds HD movies, not HD textures.\n\nPick it in the HD movies row.")
                                      : L"This folder holds HD movies, not HD textures.", kAppName, MB_OK | MB_ICONWARNING);
        return;
    }
    SetWindowTextW(g_hd, s.c_str());
    UpdateHdStatus();
    if (g_launcher) {
        SetOn(ID_HD_USE, true);
        SaveSettings();
        UpdateHdStatus();
    }
}
static void BrowseHdMov() {
    std::wstring s = BrowseFolder();
    if (s.empty()) return;
    if (!CountGtms(s) && CountGtms(s + L"\\movies")) s += L"\\movies";   // the unpacked zip's top folder was picked
    if (!CountGtms(s)) {
        MessageBoxW(g_wnd, T(CountPngs(s) ? L"This folder holds HD textures, not HD movies.\n\nPick it in the HD textures row."
                                          : L"This folder has no HD movie files (.gtm)."), kAppName, MB_OK | MB_ICONWARNING);
        return;
    }
    SetWindowTextW(g_hdMov, s.c_str());
    SetOn(ID_HD_MOVIES, true);
    SaveSettings();
    UpdateHdMovStatus();
}
static void BrowseHdChr() {
    std::wstring s = BrowseFolder(), name;
    if (s.empty()) return;
    int bad = 0;
    if (!Exists(s + L"\\players") && Exists(s + L"\\models\\players")) s += L"\\models";   // the unpacked zip's top folder was picked
    else if (!Exists(s + L"\\players") && s.size() > 8 && !_wcsicmp(s.c_str() + s.size() - 8, L"\\players")) s.resize(s.size() - 8);   // or the folder inside
    if (!CheckModels(s, bad, name) && !bad) {
        MessageBoxW(g_wnd, T(L"This folder has no HD characters.\n\nPick the pack's \"models\" folder."), kAppName, MB_OK | MB_ICONWARNING);
        return;
    }
    SetWindowTextW(g_hdChr, s.c_str());
    SetOn(ID_HDC_USE, true);
    SaveSettings();
    UpdateHdChrStatus();
}
static void BrowseHdAud() {
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW o = {sizeof o};
    o.hwndOwner = g_wnd;
    std::wstring kinds = Filter(L"HD audio (hdaudio.pak)", L"*.pak");
    o.lpstrFilter = kinds.c_str();
    o.lpstrFile = file;
    o.nMaxFile = MAX_PATH;
    o.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&o)) return;
    uint32_t a, b;
    if (CheckHdAudio(file, a, b) != 1) {
        MessageBoxW(g_wnd, T(L"This is not a complete HD audio file."), kAppName, MB_OK | MB_ICONWARNING);
        return;
    }
    SetWindowTextW(g_hdAud, file);
    SetOn(ID_HDA_USE, true);
    SaveSettings();
    UpdateHdAudStatus();
}
// Zip... : a pack zip from the disk, unpacked into the game's folder by a worker (the result comes as WM_APP_HDGET).
static void PickHdZip(int pack) {
    if (g_worker.joinable()) { HdWork(L"Please wait: the launcher is still busy."); return; }
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW of = {sizeof of};
    of.hwndOwner = g_wnd;
    std::wstring kinds = Filter(L"HD pack zip (*.zip)", L"*.zip");
    of.lpstrFilter = kinds.c_str();
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&of)) return;
    EnableWindow(g_hdGetBtn, FALSE);
    HdWork(L"HD pack: checking the zip...");
    g_worker = std::thread(UnpackHdZip, std::wstring(file), pack);
}

// Add from a European disc...: its French and German voices and texts, copied by a worker (the result comes as WM_APP_LANG)
static void StartLangIso(const std::wstring& file) {
    if (g_worker.joinable()) { Say(g_langStatus, L"Please wait: the launcher is still busy."); return; }
    EnableWindow(g_langBtn, FALSE);
    Say(g_langStatus, L"Copying the French and German voices and texts...");
    g_worker = std::thread(GetLang, std::wstring(file));
}
static void PickLangIso() {
    if (g_worker.joinable()) { Say(g_langStatus, L"Please wait: the launcher is still busy."); return; }
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW of = {sizeof of};
    of.hwndOwner = g_wnd;
    std::wstring kinds = Filter(L"Xbox disc image (*.iso;*.xiso)", L"*.iso;*.xiso");
    of.lpstrFilter = kinds.c_str();
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return;
    StartLangIso(file);
}

static void Start() {
    std::wstring iso = g_iso ? GetText(g_iso) : L"", dir = GetText(g_dir), hd = g_hd ? GetText(g_hd) : L"";
    if (!g_updating && !Exists(iso)) { MessageBoxW(g_wnd, L"Choose your Gauntlet: Dark Legacy disc image.", kAppName, MB_OK); return; }
    if (dir.empty()) return;
    if (!hd.empty() && !CountPngs(hd) &&
        MessageBoxW(g_wnd, L"The HD texture folder has no PNG files. Install without HD textures?", kAppName,
                    MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    if (!hd.empty() && !CountPngs(hd)) hd.clear();
    g_running = true;
    EnableWindow(g_install, FALSE);
    bool desk = IsOn(ID_DESKTOP), sm = IsOn(ID_STARTMENU);
    g_worker = std::thread(Work, iso, dir, hd, desk, sm, g_updating);
}

// After an install: open the launcher.
static void Launch(const std::wstring& dir) {
    if (g_portable) {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        ShellExecuteW(nullptr, L"open", self, L"--launcher", nullptr, SW_SHOWNORMAL);
        return;
    }
    ShellExecuteW(nullptr, L"open", (dir + L"\\launcher.exe").c_str(), L"--launcher", dir.c_str(), SW_SHOWNORMAL);
}

static bool LauncherCommand(HWND h, int id, int code);
// ---- Add to Steam: an entry for this launcher in Steam's list of non-Steam games (userdata\<id>\config\shortcuts.vdf).
// Binary format: 0 name = a list, 1 name text = a string, 2 name int32, 8 = end of the list. Each game is a list "0", "1", ...
static bool VdfWalk(const std::string& d, size_t& p, int depth, int& items, std::vector<std::pair<std::string, std::string>>& strs) {
    while (p < d.size()) {
        unsigned char t = (unsigned char)d[p++];
        if (t == 8) return true;
        size_t e = d.find('\0', p);
        if (e == std::string::npos || depth > 8) return false;
        std::string name = d.substr(p, e - p);
        p = e + 1;
        if (t == 0) {
            if (depth == 1) items++;
            if (!VdfWalk(d, p, depth + 1, items, strs)) return false;
        } else if (t == 1) {
            e = d.find('\0', p);
            if (e == std::string::npos) return false;
            strs.push_back({name, d.substr(p, e - p)});
            p = e + 1;
        } else if (t == 2) { if (p + 4 > d.size()) return false; p += 4; }
        else return false;
    }
    return false;
}
static std::string Utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
static uint32_t Crc32(const std::string& s) {
    uint32_t c = ~0u;
    for (unsigned char b : s) { c ^= b; for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0); }
    return ~c;
}
static int SteamAddTo(const std::wstring& config, const std::string& exe, const std::string& start, const std::string& args) {   // 1 added, 2 was there, 0 failed
    std::wstring file = config + L"\\shortcuts.vdf";
    std::string d;
    if (Exists(file)) {
        HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return 0;
        LARGE_INTEGER z = {};
        GetFileSizeEx(f, &z);
        DWORD got = 0;
        if (z.QuadPart > 0 && z.QuadPart < 64 << 20) { d.resize((size_t)z.QuadPart); if (!ReadFile(f, d.data(), (DWORD)d.size(), &got, nullptr)) got = 0; }
        CloseHandle(f);
        if (got != d.size() || z.QuadPart >= 64 << 20) return 0;
    }
    if (d.empty()) d = std::string("\0shortcuts\0\x08\x08", 13);
    size_t p = 0;
    int items = 0;
    std::vector<std::pair<std::string, std::string>> strs;
    if (!VdfWalk(d, p, 0, items, strs) || p != d.size() || d.size() < 13 || d.compare(d.size() - 2, 2, "\x08\x08")) return 0;   // not as we know it: hands off
    for (auto& q : strs) if (!_stricmp(q.first.c_str(), "exe") && !_stricmp(q.second.c_str(), exe.c_str())) return 2;
    std::string e;
    auto str = [&](const char* k, const std::string& v) { e += '\x01'; e += k; e += '\0'; e += v; e += '\0'; };
    auto num = [&](const char* k, uint32_t v) { e += '\x02'; e += k; e += '\0'; e.append((const char*)&v, 4); };
    e += '\0'; e += std::to_string(items); e += '\0';
    num("appid", Crc32(exe + "Project Gauntlet") | 0x80000000u);
    str("AppName", "Project Gauntlet"); str("Exe", exe); str("StartDir", start);
    str("icon", Exists(g_instDir + L"\\gauntlet.ico") ? Utf8(g_instDir + L"\\gauntlet.ico") : "");
    str("ShortcutPath", ""); str("LaunchOptions", args);
    num("IsHidden", 0); num("AllowDesktopConfig", 1); num("AllowOverlay", 1); num("OpenVR", 0); num("Devkit", 0);
    str("DevkitGameID", ""); num("DevkitOverrideAppID", 0); num("LastPlayTime", 0); str("FlatpakAppID", "");
    e += '\0'; e += "tags"; e += '\0'; e += '\x08'; e += '\x08';
    d.insert(d.size() - 2, e);
    std::wstring tmp = file + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD w = 0;
    bool ok = WriteFile(f, d.data(), (DWORD)d.size(), &w, nullptr) && w == d.size();
    CloseHandle(f);
    if (ok && Exists(file)) ok = CopyFileW(file.c_str(), (file + L".bak-gauntlet").c_str(), FALSE);
    if (ok) ok = MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}
static void AddToSteam(HWND h) {
    wchar_t b[MAX_PATH] = L"", self[MAX_PATH];
    DWORD n = sizeof b, user = 0, pid = 0, z = sizeof user;
    bool test = GetEnvironmentVariableW(L"GT_STEAM_DIR", b, MAX_PATH) > 0;   // tests: another folder than the real Steam
    if (!test) {
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, b, &n);
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser", RRF_RT_REG_DWORD, nullptr, &user, &z);
        z = sizeof pid;
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"pid", RRF_RT_REG_DWORD, nullptr, &pid, &z);
    }
    std::wstring steam = b;
    for (auto& c : steam) if (c == L'/') c = L'\\';
    if (steam.empty() || !Exists(steam + L"\\userdata")) { Say(g_status, L"Steam was not found on this PC, or nobody has signed in to it yet."); return; }
    bool running = false;
    if (HANDLE p = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr) { running = WaitForSingleObject(p, 0) == WAIT_TIMEOUT; CloseHandle(p); }
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::string exe = "\"" + Utf8(self) + "\"", start = "\"" + Utf8(g_instDir) + "\"";
    std::string args = g_portable ? "--launcher --portable --dir " + start : "";
    int added = 0, there = 0, bad = 0;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((steam + L"\\userdata\\*").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {   // the user who is signed in; without one, everybody who used Steam here
            unsigned long id = wcstoul(fd.cFileName, nullptr, 10);
            std::wstring cfg = steam + L"\\userdata\\" + fd.cFileName + L"\\config";
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !id || (user && id != user) || !Exists(cfg)) continue;
            int k = SteamAddTo(cfg, exe, start, args);
            (k == 1 ? added : k == 2 ? there : bad)++;
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    Say(g_status, added ? (running ? L"Added to Steam. Now close Steam completely and start it again."
                                              : L"Added to Steam. You find it in your library.")
                             : there ? L"Project Gauntlet is already in your Steam library. Not there yet? Restart Steam."
                             : bad ? L"Steam's list of games could not be changed." : L"Nobody has signed in to Steam on this PC yet.");
    InvalidateRect(h, nullptr, FALSE);
}

// ---- Controller: D-pad / left stick moves, A chooses, B goes back. SDL3.dll next to the game reads every kind of controller.
static struct {
    HMODULE dll;
    bool (*Init)(uint32_t); void (*Quit)(); bool (*SetHint)(const char*, const char*); void (*Update)();
    uint32_t* (*Gamepads)(int*); void (*Free)(void*); void* (*Open)(uint32_t); void (*Close)(void*); bool (*Connected)(void*);
    bool (*Button)(void*, int); int16_t (*Axis)(void*, int); int (*Mappings)(const char*);
} g_sdl;
static std::vector<void*> g_pads;
static int g_padWas, g_padLook;
static ULONGLONG g_padAgain;
static void PadStop() {
    if (!g_sdl.dll) return;
    for (void* p : g_pads) g_sdl.Close(p);
    g_pads.clear();
    g_sdl.Quit();
    FreeLibrary(g_sdl.dll);
    g_sdl = {};
}
static void PadStart() {
    std::wstring f = g_instDir + L"\\SDL3.dll";
    if (g_sdl.dll || !Exists(f) || !(g_sdl.dll = LoadLibraryW(f.c_str()))) return;
    bool ok = true;
    auto get = [&](auto& fn, const char* name) { fn = (std::remove_reference_t<decltype(fn)>)(void*)GetProcAddress(g_sdl.dll, name); ok = ok && fn; };
    get(g_sdl.Init, "SDL_Init"); get(g_sdl.Quit, "SDL_Quit"); get(g_sdl.SetHint, "SDL_SetHint"); get(g_sdl.Update, "SDL_UpdateGamepads");
    get(g_sdl.Gamepads, "SDL_GetGamepads"); get(g_sdl.Free, "SDL_free"); get(g_sdl.Open, "SDL_OpenGamepad"); get(g_sdl.Close, "SDL_CloseGamepad");
    get(g_sdl.Connected, "SDL_GamepadConnected"); get(g_sdl.Button, "SDL_GetGamepadButton"); get(g_sdl.Axis, "SDL_GetGamepadAxis");
    get(g_sdl.Mappings, "SDL_AddGamepadMappingsFromFile");
    if (ok) {
        g_sdl.SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");   // there is no SDL window here; PadPoll looks who is in front
        ok = g_sdl.Init(0x2000);                                      // SDL_INIT_GAMEPAD
    }
    if (!ok) { FreeLibrary(g_sdl.dll); g_sdl = {}; return; }
    g_sdl.Mappings(Utf8(g_instDir + L"\\gamecontrollerdb.txt").c_str());
    g_padLook = 0;
}
enum { PAD_UP = 1, PAD_DOWN = 2, PAD_LEFT = 4, PAD_RIGHT = 8, PAD_A = 16, PAD_B = 32 };
static void PadMove(int dir) {   // the nearest control in that direction
    HWND cur = GetFocus(), best = nullptr;
    RECT c;
    if (!cur || !IsChild(g_wnd, cur) || !IsWindowVisible(cur)) { SetFocus(GetNextDlgTabItem(g_wnd, nullptr, FALSE)); return; }
    GetWindowRect(cur, &c);
    long bestCost = LONG_MAX;
    for (HWND w : g_pageCtl[g_page]) {
        wchar_t cls[16] = L"";
        GetClassNameW(w, cls, 16);
        if (w == cur || !IsWindowVisible(w) || !IsWindowEnabled(w) || !(GetWindowLongW(w, GWL_STYLE) & WS_TABSTOP)) continue;
        if (g_page == PG_HD && !_wcsicmp(cls, L"EDIT")) continue;   // a path cannot be typed with a controller
        RECT r;
        GetWindowRect(w, &r);
        bool vert = dir == PAD_UP || dir == PAD_DOWN;
        long cy = (r.top + r.bottom - c.top - c.bottom) / 2, cx = (r.left + r.right - c.left - c.right) / 2;
        long along = dir == PAD_DOWN ? cy : dir == PAD_UP ? -cy : dir == PAD_RIGHT ? cx : -cx;
        long gap = vert ? std::max({0L, r.left - c.right, c.left - r.right}) : std::max({0L, r.top - c.bottom, c.top - r.bottom});
        long off = vert ? std::labs(r.left - c.left) : std::labs(cy);
        if (along <= (vert ? (c.bottom - c.top) / 2 : 4) || (!vert && gap)) continue;
        long cost = along * 4 + gap * 8 + off;
        if (cost < bestCost) { bestCost = cost; best = w; }
    }
    if (best) SetFocus(best);
}
static void PadPress(HWND h, int k) {
    static const struct { int k; WORD vk; } keys[] = {{PAD_UP, VK_UP}, {PAD_DOWN, VK_DOWN}, {PAD_LEFT, VK_LEFT}, {PAD_RIGHT, VK_RIGHT}, {PAD_A, VK_RETURN}, {PAD_B, VK_ESCAPE}};
    WORD vk = 0;
    for (auto& q : keys) if (q.k == k) vk = q.vk;
    if (!IsWindowEnabled(h)) {   // a question or a file window is open: it gets the keys
        INPUT in[2] = {};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = vk;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof *in);
        return;
    }
    if (Painted(g_page)) {
        if (k == PAD_B && g_page == PG_MAIN) return;   // B by accident must not close the launcher
        if (g_page == PG_MAIN || (k != PAD_LEFT && k != PAD_RIGHT)) SendMessageW(h, WM_KEYDOWN, vk, 0);
        return;
    }
    HWND f = GetFocus();
    wchar_t cls[16] = L"";
    if (f) GetClassNameW(f, cls, 16);
    if (g_capture >= 0) { if (k == PAD_B) { g_capture = -1; RefreshMaps(); } return; }   // waits for a key of the keyboard
    if (!_wcsicmp(cls, L"COMBOBOX")) {
        bool open = SendMessageW(f, CB_GETDROPPEDSTATE, 0, 0);
        if (open || k == PAD_LEFT || k == PAD_RIGHT) { SendMessageW(f, WM_KEYDOWN, vk, 0); return; }
        if (k == PAD_A) { SendMessageW(f, CB_SHOWDROPDOWN, TRUE, 0); return; }
    }
    if (k == PAD_B) LauncherCommand(h, IDCANCEL, BN_CLICKED);
    else if (k == PAD_A) { if (!_wcsicmp(cls, L"BUTTON")) PostMessageW(f, BM_CLICK, 0, 0); }
    else PadMove(k);
}
static void PadPoll(HWND h) {
    static bool busy;
    int now = 0;
    static std::vector<int> script;   // tests: GT_LAUNCHER_PAD=<u d l r a b, one press each 0.6 s>
    static ULONGLONG next = GetTickCount64() + 2500;
    static bool read;
    if (!read) {
        read = true;
        wchar_t t[128];
        if (GetEnvironmentVariableW(L"GT_LAUNCHER_PAD", t, 128))
            for (wchar_t* q = t; *q; q++) { const wchar_t* i = wcschr(L"udlrab", *q); if (i) script.push_back(1 << (i - L"udlrab")); }
    }
    if (busy) return;
    if (!script.empty() && GetTickCount64() >= next) {
        int k = script[0];
        script.erase(script.begin());
        next = GetTickCount64() + 600;
        PadPress(h, k);
        return;
    }
    if (!g_sdl.dll) return;
    g_sdl.Update();
    if (g_padLook-- <= 0) {   // once a second: controllers that came or went
        g_padLook = 33;
        bool same = true;
        int n = 0;
        uint32_t* ids = g_sdl.Gamepads(&n);
        for (void* p : g_pads) if (!g_sdl.Connected(p)) same = false;
        if (!same || n != (int)g_pads.size()) {
            for (void* p : g_pads) g_sdl.Close(p);
            g_pads.clear();
            for (int i = 0; ids && i < n; i++) if (void* p = g_sdl.Open(ids[i])) g_pads.push_back(p);
            g_padWas = -1;    // what is held right now does not count
        }
        if (ids) g_sdl.Free(ids);
    }
    for (void* p : g_pads) {
        int x = g_sdl.Axis(p, 0), y = g_sdl.Axis(p, 1);
        if (g_sdl.Button(p, 11) || y < -18000) now |= PAD_UP;
        if (g_sdl.Button(p, 12) || y > 18000) now |= PAD_DOWN;
        if (g_sdl.Button(p, 13) || x < -18000) now |= PAD_LEFT;
        if (g_sdl.Button(p, 14) || x > 18000) now |= PAD_RIGHT;
        if (g_sdl.Button(p, 0) || g_sdl.Button(p, 6)) now |= PAD_A;   // the lower button (A, cross) or START
        if (g_sdl.Button(p, 1)) now |= PAD_B;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (g_padWas < 0 || pid != GetCurrentProcessId()) { g_padWas = now ? (g_padWas < 0 && pid == GetCurrentProcessId() ? -1 : now) : 0; return; }
    int press = now & ~g_padWas, held = now & 15;
    ULONGLONG t = GetTickCount64();
    if (press) g_padAgain = t + 400;
    else if (held && t >= g_padAgain) { press = held; g_padAgain = t + 110; }
    g_padWas = now;
    busy = true;    // a press may open a window with its own message loop: the poll goes on there
    for (int k = 1; k <= PAD_B; k <<= 1) if (press & k) { busy = false; PadPress(h, k); break; }
    busy = false;
}

static void Relabel();
static bool LauncherCommand(HWND h, int id, int code) {
    if (id >= ID_KEY0 && id < ID_KEY0 + 18) {
        if (code == BN_CLICKED) { g_capture = id - ID_KEY0; RefreshMaps(); }
        return true;
    }
    if (id >= ID_PADM0 && id < ID_PADM0 + 14) {
        int sel = (int)SendDlgItemMessageW(h, id, CB_GETCURSEL, 0, 0);
        if (code == CBN_SELCHANGE && sel >= 0 && sel < kNumSrc) { g_padm[g_mapPlayer][id - ID_PADM0] = kSrc[sel].v; SaveMaps(); }
        return true;
    }
    if (id == ID_PADPLAYER) {
        int sel = (int)SendDlgItemMessageW(h, id, CB_GETCURSEL, 0, 0);
        if (code == CBN_SELCHANGE && sel >= 0 && sel < 4) { g_mapPlayer = sel; RefreshMaps(); }
        return true;
    }
    if (id == ID_BACK0 + (int)PG_ONLINE) { ShowPage(PG_MAIN); return true; }
    if (id >= ID_BACK0 && id < ID_BACK0 + (int)PG_COUNT) { ShowPage(PG_HUB); return true; }
    switch (id) {
    case ID_SETTINGS: ShowPage(PG_HUB); return true;
    case ID_UILANG:   // English, French, German, English ... : saved at once, the game's RECOMP SETTINGS page follows
        g_ui = (g_ui + 1) % kNumUi;
        IniSet(g_instDir, L"settings", L"GT_UILANG", kUiCodes[g_ui]);
        Relabel();
        return true;
    case ID_HUB_BACK: ShowPage(PG_MAIN); return true;
    case ID_PG_DISPLAY: ShowPage(PG_DISPLAY); return true;
    case ID_PG_GRAPHICS: ShowPage(PG_GRAPHICS); return true;
    case ID_PG_EFFECTS: ShowPage(PG_EFFECTS); return true;
    case ID_PG_GAMEPLAY: UpdateLangStatus(); ShowPage(PG_GAMEPLAY); return true;
    case ID_PG_HD: ShowPage(PG_HD); return true;
    case ID_PG_TOOLS: ShowPage(PG_TOOLS); return true;
    case ID_EXIT: PostMessageW(h, WM_CLOSE, 0, 0); return true;
    case IDCANCEL:   // Esc on a page with controls: back to Recomp Settings
        if (!Painted(g_page)) ShowPage(PG_HUB);
        return true;
    case ID_CONTROLS: ShowPage(PG_CONTROLS); return true;
    case ID_CTL_BACK: case ID_CH_BACK: ShowPage(PG_HUB); return true;
    case ID_CHEATS: ShowPage(PG_CHEATS); return true;
    case ID_LOGS: {   // the game log (out\gauntlet.log), selected in Explorer; the folder if there is no log yet
        std::wstring log = g_instDir + L"\\out\\gauntlet.log";
        if (Exists(log)) ShellExecuteW(h, nullptr, L"explorer.exe", (L"/select,\"" + log + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        else ShellExecuteW(h, L"open", g_instDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }
    case ID_BUGS: {   // the F12 bug reports (bug_<date>_<time>.zip): the game saves them on the Desktop, or in
                      // out\bugreports when it could not write there. The newest one, selected in Explorer.
        std::wstring dirs[2] = {KnownDir(FOLDERID_Desktop), g_instDir + L"\\out\\bugreports"}, best, bestDir;
        for (auto& dir : dirs) {
            WIN32_FIND_DATAW fd;
            HANDLE f = dir.empty() ? INVALID_HANDLE_VALUE : FindFirstFileW((dir + L"\\bug_*.zip").c_str(), &fd);
            if (f == INVALID_HANDLE_VALUE) continue;
            do { if (best.empty() || wcscmp(fd.cFileName, best.c_str()) > 0) { best = fd.cFileName; bestDir = dir; } } while (FindNextFileW(f, &fd));   // the names sort by date and time
            FindClose(f);
        }
        if (!best.empty()) ShellExecuteW(h, nullptr, L"explorer.exe", (L"/select,\"" + bestDir + L"\\" + best + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        else Say(g_status, L"No bug report yet: press F12 in the game when you see a problem. It saves a zip on your Desktop.");
        return true;
    }
    case ID_STEAM: AddToSteam(h); return true;
    case ID_CTL_DEFAULTS:
        if (g_mapPlayer == 0) std::copy(kKeyDef, kKeyDef + 18, g_keys);   // the keyboard is player 1's
        std::copy(kPadDef, kPadDef + 14, g_padm[g_mapPlayer]);            // the other players keep their buttons
        g_capture = -1;
        SaveMaps();
        RefreshMaps();
        return true;
    case ID_PG_ONLINE: ShowPage(PG_ONLINE); return true;
    case ID_NET_HOST: case ID_NET_JOIN: {
        std::wstring target;
        if (id == ID_NET_JOIN) {
            wchar_t a[200] = L"";
            GetDlgItemTextW(h, ID_NET_ADDR, a, 200);
            target = a;
            while (!target.empty() && iswspace(target.back())) target.pop_back();
            while (!target.empty() && iswspace(target[0])) target.erase(0, 1);
            if (target.empty()) { Say(GetDlgItem(h, ID_NET_STATUS), L"Type the host's join code or address first."); return true; }
        }
        SaveSettings();
        if (!StartNetGame(id == ID_NET_HOST, target))
            MessageBoxW(h, Tf(L"Could not start {0}.", {g_instDir + L"\\gauntlet.exe"}).c_str(), kAppName, MB_OK | MB_ICONERROR);
        return true;
    }
    case ID_NET_LETIN: {   // runtime net.c reads out\netpeers.txt every half second while it waits for players
        wchar_t a[200] = L"";
        GetDlgItemTextW(h, ID_NET_PEER, a, 200);
        std::string line;
        for (wchar_t* q = a; *q; q++) if (*q > 32 && *q < 127) line += (char)*q;
        if (line.empty()) return true;
        line += "\r\n";
        HANDLE f = CreateFileW((g_instDir + L"\\out\\netpeers.txt").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                               OPEN_ALWAYS, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(f, line.data(), (DWORD)line.size(), &w, nullptr);
            CloseHandle(f);
        }
        SetDlgItemTextW(h, ID_NET_PEER, L"");
        return true;
    }
    case ID_NET_STOP:   // the game waits for players with no window of its own: this ends it
        if (g_netProc) TerminateProcess(g_netProc, 1);
        return true;
    case ID_NET_COPY: {
        wchar_t c[64] = L"";
        GetDlgItemTextW(h, ID_NET_CODE, c, 64);
        std::wstring code = c;
        size_t k = code.find(L": ");
        if (k != std::wstring::npos) code = code.substr(k + 2);
        if (code.empty() || !OpenClipboard(h)) return true;
        EmptyClipboard();
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (code.size() + 1) * sizeof(wchar_t));
        if (g) {
            memcpy(GlobalLock(g), code.c_str(), (code.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(g);
            if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
        }
        CloseClipboard();
        return true;
    }
    case ID_PLAY:
        SaveSettings();
        if (PlayGame()) DestroyWindow(h);
        else MessageBoxW(h, Tf(L"Could not start {0}.", {g_instDir + L"\\gauntlet.exe"}).c_str(), kAppName, MB_OK | MB_ICONERROR);
        return true;
    case ID_UPDATE:
        if (g_worker.joinable() || !g_updAvail || g_updBusy) return true;
        g_updBusy = true;
        InvalidateRect(h, nullptr, FALSE);
        Say(g_status, L"Downloading version {0}...", {Widen(g_upd.tag)});
        g_worker = std::thread(DownloadUpdate);
        return true;
    case ID_UNINSTALL:
        PadStop();   // SDL3.dll must be free to go
        if (Uninstall(g_instDir) == 0) DestroyWindow(h);
        else PadStart();
        return true;
    case ID_ANDROID:
        if (g_worker.joinable()) return true;
        if (MessageBoxW(h, T(L"Build Project Gauntlet for Android phones (arm64, Android 13 or newer, Vulkan)?\n\n"
                           L"Your installed game is compiled for Android on this PC and packed with your game files into "
                           L"one APK (about 1 GB). The first build downloads Google's Android NDK (about 700 MB; "
                           L"Android SDK license: developer.android.com/studio/terms) and takes 10-20 minutes.\n\n"
                           L"Then copy the APK to your phone and open it there to install it."),
                        kAppName, MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
            return true;
        EnableWindow(g_androidBtn, FALSE);
        Say(g_status, L"Android: starting...");
        g_worker = std::thread(BuildAndroid);
        return true;
    case ID_HD_GET: {
        if (g_worker.joinable()) { HdWork(L"Please wait: the launcher is still busy."); return true; }
        UpdateHdAll();   // what is there now
        auto list = [](int packs) {
            std::wstring t;
            double gb = 0;
            for (auto& p : kPacks)
                if (packs & p.bit) { t += (t.empty() ? L"" : L", ") + std::wstring(T(p.name)); gb += p.gb; }
            wchar_t b[32];
            swprintf(b, 32, gb < 1 ? L" (%.0f MB)" : L" (%.1f GB)", gb < 1 ? gb * 1000 : gb);
            return t + b;
        };
        int missing = kPackAll & ~g_hdHave, yes = missing && g_hdHave ? missing : kPackAll, no = missing && g_hdHave ? kPackAll : kPackTex;
        std::wstring q = Tf(L"Download the HD pack for Project Gauntlet?\n\nYes: {0}.\nNo: {1}.\n\n"
                            L"The files come from the project's Google Drive folder and go into the textures, movies, models "
                            L"and Items folders and hdaudio.pak next to the game. A download that breaks off goes on when you press the button again.",
                            {Tf(yes == kPackAll ? L"everything: {0}" : L"only what is missing: {0}", {list(yes)}),
                             Tf(no == kPackAll ? L"everything again: {0}" : L"only the {0}", {list(no)})});
        int r = MessageBoxW(h, q.c_str(), kAppName, MB_YESNOCANCEL | MB_ICONQUESTION);
        if (r != IDYES && r != IDNO) return true;
        EnableWindow(g_hdGetBtn, FALSE);
        HdWork(L"HD pack: starting...");
        g_worker = std::thread(GetHdPack, r == IDYES ? yes : no);
        return true;
    }
    case ID_LANG: if (code == CBN_SELCHANGE) { SaveSettings(); UpdateLangStatus(); } return true;
    case ID_LANG_ADD: PickLangIso(); return true;
    case ID_HD_BROWSE: BrowseHd(); return true;
    case ID_ITEMS_GET:   // this small pack alone
        if (g_worker.joinable()) { HdWork(L"Please wait: the launcher is still busy."); return true; }
        EnableWindow(g_hdGetBtn, FALSE);
        EnableWindow(g_itemsGet, FALSE);
        HdWork(L"HD pack: starting...");
        g_worker = std::thread(GetHdPack, (int)kPackItm);
        return true;
    case ID_ITEMS_ZIP: PickHdZip(kPackItm); return true;
    case ID_HD_ZIP: PickHdZip(kPackTex); return true;
    case ID_HDM_BROWSE: BrowseHdMov(); return true;
    case ID_HDC_BROWSE: BrowseHdChr(); return true;
    case ID_HDC_ZIP: PickHdZip(kPackChr); return true;
    case ID_HDC_EDIT:
        if (code == EN_KILLFOCUS) { UpdateHdChrStatus(); SaveSettings(); }
        return true;
    case ID_HDA_BROWSE: BrowseHdAud(); return true;
    case ID_HDA_EDIT:
        if (code == EN_KILLFOCUS) { UpdateHdAudStatus(); SaveSettings(); }
        return true;
    case ID_HD_USE: case ID_HD_MOVIES: case ID_HDA_USE: case ID_HDC_USE: case ID_ITEMS:
        if (code == BN_CLICKED) { SaveSettings(); UpdateHdAll(); }
        return true;
    case ID_HDM_ZIP: PickHdZip(kPackMov); return true;
    case ID_HD_EDIT:
        if (code == EN_KILLFOCUS) { UpdateHdStatus(); SaveSettings(); }
        return true;
    case ID_HDM_EDIT:
        if (code == EN_KILLFOCUS) { UpdateHdMovStatus(); SaveSettings(); }
        return true;
    case ID_FULLSCREEN: case ID_WIDESCREEN: case ID_FXAA: case ID_CRT: case ID_FPS60: case ID_CLASSICINV: case ID_GORE: case ID_RADAR: case ID_LETTERBOX:
    case ID_CH0: case ID_CH0 + 1: case ID_CH0 + 2: case ID_CH0 + 3: case ID_CH0 + 4:
        if (code == BN_CLICKED) SaveSettings();
        return true;
    case ID_FSR: case ID_REFLEX: case ID_FRAMEGEN:   // a DLSS or Reflex choice needs NVIDIA's files: asked for once, fetched by a worker (WM_APP_NVGET)
        if (code == CBN_SELCHANGE) {
            if (SendDlgItemMessageW(h, id, CB_GETCURSEL, 0, 0) >= (id == ID_FSR ? 11 : id == ID_FRAMEGEN ? 3 : 1) && !HaveNvidiaFiles()) {
                bool go = !g_worker.joinable() &&
                    MessageBoxW(h, T(L"DLSS and Reflex need NVIDIA's own files (NVIDIA Streamline and the DLSS model).\n\n"
                                   L"They are not part of Project Gauntlet: they are downloaded now from NVIDIA's GitHub "
                                   L"(about 36 MB) into the nvidia folder next to the game, and NVIDIA's licence applies to "
                                   L"them (its text is put in that folder).\n\nDownload them?"),
                                kAppName, MB_YESNO | MB_ICONQUESTION) == IDYES;
                if (go) {
                    Say(g_status, L"NVIDIA files: starting...");
                    g_worker = std::thread(GetNvidiaFiles);
                } else SendDlgItemMessageW(h, id, CB_SETCURSEL, 0, 0);   // back to Off
            }
            ShowQuality(); SaveSettings();
        }
        return true;
    case ID_SCALE: case ID_MSAA: case ID_ANISO: case ID_PADS: case ID_SHARPEN: case ID_HUDSTYLE: case ID_HITFLASH: case ID_LIGHTING: case ID_MONITOR: case ID_DRAWDIST:
    case ID_ZOOM: case ID_FOG: case ID_WEATHER: case ID_BLUR: case ID_MOOD: case ID_BRIGHT: case ID_CONTRAST: case ID_COLOR: case ID_HDR: case ID_HDRWHITE: case ID_HDRHL: case ID_HDRPEAK: case ID_PBR: case ID_SMOOTH: case ID_REFLECT:
        if (code == CBN_SELCHANGE) { ShowQuality(); SaveSettings(); }
        return true;
    case ID_QUALITY:
        if (code == CBN_SELCHANGE) {
            int q = (int)SendDlgItemMessageW(h, ID_QUALITY, CB_GETCURSEL, 0, 0);
            SetQuality(q == 5 ? DetectQuality() : q);
            SaveSettings();
        }
        return true;
    }
    return false;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_PAINT: {   // the art, the painted menu (launcher main / Recomp Settings) and the embers, double-buffered
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, r.right, r.bottom);
        HGDIOBJ ob = SelectObject(mem, bm);
        FillRect(mem, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));   // maximized: the client is wider or taller than the art
        BitBlt(mem, 0, 0, S(kArtW), S(kArtH), g_artDC, 0, 0, SRCCOPY);
        {
            Gdiplus::Graphics g(mem);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
            if (g_launcher && Painted(g_page)) DrawMenu(g);
            DrawEmbers(g);
            if (g_launcher && g_page == PG_MAIN) DrawNotes(g);
        }
        BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
               mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        SelectObject(mem, ob);
        DeleteObject(bm);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER: {   // embers: only the area right of the menu / panel is repainted
        if (wp == 2) { NetPoll(); return 0; }   // Play Online status
        if (wp == 3) { PadPoll(h); return 0; }
        g_tick++;
        RECT r = {S(740), S(180), S(kArtW), S(kArtH)};
        InvalidateRect(h, &r, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g_launcher && Painted(g_page)) {
            int i = MenuHit((short)LOWORD(lp), (short)HIWORD(lp));
            if (i >= 0 && i != g_menuSel) { g_menuSel = i; InvalidateRect(h, nullptr, FALSE); }
        }
        return 0;
    case WM_SETCURSOR:
        if (g_launcher && Painted(g_page) && (HWND)wp == h && LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            if (MenuHit(pt.x, pt.y) >= 0) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_LBUTTONUP:
        if (g_launcher && Painted(g_page)) {
            int i = MenuHit((short)LOWORD(lp), (short)HIWORD(lp));
            if (i >= 0) LauncherCommand(h, MenuItems()[i].id, BN_CLICKED);
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (g_launcher && g_page == PG_MAIN && ScrollNotes(-GET_WHEEL_DELTA_WPARAM(wp) * 0.6f)) InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_KEYDOWN:   // painted menus (the message loop sends these keys here, not through IsDialogMessage)
        if (g_launcher && Painted(g_page)) {
            int n = (int)MenuItems().size();
            if (wp == VK_UP) g_menuSel = (g_menuSel + n - 1) % n;
            else if (wp == VK_DOWN || wp == VK_TAB) g_menuSel = (g_menuSel + 1) % n;
            else if (wp == VK_RETURN || wp == VK_SPACE) LauncherCommand(h, MenuItems()[g_menuSel].id, BN_CLICKED);
            else if (g_page == PG_MAIN && (wp == VK_RIGHT || wp == VK_NEXT)) ScrollNotes(90);   // the patch notes
            else if (g_page == PG_MAIN && (wp == VK_LEFT || wp == VK_PRIOR)) ScrollNotes(-90);
            else if (wp == VK_ESCAPE) { if (g_page == PG_HUB) ShowPage(PG_MAIN); else PostMessageW(h, WM_CLOSE, 0, 0); }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_ERASEBKGND: return 1;
    case WM_SIZING: {   // keep the art's shape: the height follows the width (from the top / bottom edges: the other way)
        RECT* rc = (RECT*)lp;
        RECT fr = {0, 0, 0, 0};
        AdjustWindowRect(&fr, (DWORD)GetWindowLongW(h, GWL_STYLE), FALSE);
        int fw = fr.right - fr.left, fh = fr.bottom - fr.top;
        if (wp == WMSZ_TOP || wp == WMSZ_BOTTOM)
            rc->right = rc->left + fw + (int)lround((rc->bottom - rc->top - fh) * (double)kArtW / kArtH);
        else if (wp == WMSZ_TOPLEFT || wp == WMSZ_TOPRIGHT)
            rc->top = rc->bottom - fh - (int)lround((rc->right - rc->left - fw) * (double)kArtH / kArtW);
        else
            rc->bottom = rc->top + fh + (int)lround((rc->right - rc->left - fw) * (double)kArtH / kArtW);
        return TRUE;
    }
    case WM_GETMINMAXINFO: {   // not smaller than 760 x 424 (at 96 dpi): the smallest size the text stays readable at
        double k = GetDpiForWindow(h) / 96.0;
        RECT fr = {0, 0, (int)(760 * k), (int)(760 * k * kArtH / kArtW)};
        AdjustWindowRect(&fr, (DWORD)GetWindowLongW(h, GWL_STYLE), FALSE);
        ((MINMAXINFO*)lp)->ptMinTrackSize = {fr.right - fr.left, fr.bottom - fr.top};
        return 0;
    }
    case WM_DPICHANGED: {
        RECT* rc = (RECT*)lp;
        SetWindowPos(h, nullptr, rc->left, rc->top, rc->right - rc->left, rc->bottom - rc->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED && LOWORD(lp) > 0 && g_artDC) {
            double k = std::min(LOWORD(lp) / (double)kArtW, HIWORD(lp) / (double)kArtH);
            if (std::fabs(k - g_scale) > 1e-4) {
                g_scale = k;
                MakeFonts();
                HDWP dw = BeginDeferWindowPos((int)g_placed.size());
                for (auto& pc : g_placed) {
                    SendMessageW(pc.c, WM_SETFONT, (WPARAM)FontOf(pc.font), FALSE);
                    if (dw) dw = DeferWindowPos(dw, pc.c, nullptr, S(pc.x), S(pc.y), S(pc.w), S(pc.h), SWP_NOZORDER | SWP_NOACTIVATE);
                }
                if (dw) EndDeferWindowPos(dw);
                RebuildArt();
            }
        }
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        SetTextColor((HDC)wp, kText);
        SetBkColor((HDC)wp, RGB(26, 16, 22));
        return (LRESULT)g_fieldBrush;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        {
            HWND w = (HWND)lp;
            int hd = w == g_hdStatus ? g_hdState[0] : w == g_hdMovStatus ? g_hdState[1] : w == g_hdAudStatus ? g_hdState[2] : w == g_hdChrStatus ? g_hdState[3] : w == g_itemsStatus ? g_hdState[4] : -1;
            if (w == g_hdSum) hd = std::max({g_hdState[0], g_hdState[1], g_hdState[2], g_hdState[3]});
            SetTextColor((HDC)wp, hd == 1 ? RGB(132, 214, 112) : hd == 2 ? RGB(255, 120, 96) : hd == 0 || w == g_status || w == g_hdLast ? kDim : kText);
        }
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)ArtBrushFor((HDC)wp, (HWND)lp);
    case WM_DRAWITEM: DrawButton((const DRAWITEMSTRUCT*)lp); return TRUE;
    case WM_COMMAND:
        if ((HIWORD(wp) == BN_CLICKED || HIWORD(wp) == BN_DOUBLECLICKED) && lp &&
            (GetWindowLongPtrW((HWND)lp, GWLP_USERDATA) & 2)) {
            SetOn(LOWORD(wp), !IsOn(LOWORD(wp)));
            wp = MAKEWPARAM(LOWORD(wp), BN_CLICKED);
        }
        if (g_launcher && LauncherCommand(h, LOWORD(wp), HIWORD(wp))) return 0;
        switch (LOWORD(wp)) {
        case ID_ISO_BROWSE: BrowseIso(); break;
        case ID_DIR_BROWSE: BrowseDir(); break;
        case ID_HD_BROWSE: BrowseHd(); break;
        case ID_HD_EDIT: if (HIWORD(wp) == EN_KILLFOCUS) UpdateHdStatus(); break;
        case ID_INSTALL:
            if (!g_running && !g_doneDir.empty()) { Launch(g_doneDir); DestroyWindow(h); }
            else if (!g_running) Start();
            break;
        }
        return 0;
    case WM_APP_STATUS: {
        auto* s = (std::wstring*)lp;
        if (!s->compare(0, 7, L"HD pack")) HdWork(*s);
        else Say(g_status, *s);
        delete s;
        return 0;
    }
    case WM_APP_PROGRESS: SendMessageW(g_progress, PBM_SETPOS, wp, 0); return 0;
    case WM_APP_UPDATE:
        if (g_worker.joinable()) g_worker.join();
        if (wp) {
            Say(g_status, L"Version {0} is available (you have {1}). Update rebuilds the game in a few minutes; saves are kept.",
                {Widen(g_upd.tag), kVersion});
            g_updAvail = true;
            LoadNotes();
            InvalidateRect(h, nullptr, FALSE);
        } else {
            Say(g_status, lp ? L"Up to date (version {0})." : L"Could not check for updates (offline?).", {kVersion});
        }
        return 0;
    case WM_APP_NVGET:
        if (g_worker.joinable()) g_worker.join();
        if (wp) Say(g_status, L"NVIDIA DLSS and Reflex ready.");
        else {
            if (SendDlgItemMessageW(h, ID_FSR, CB_GETCURSEL, 0, 0) >= 11) SendDlgItemMessageW(h, ID_FSR, CB_SETCURSEL, 0, 0);   // no files: back to Off
            SendDlgItemMessageW(h, ID_REFLEX, CB_SETCURSEL, 0, 0);
            if (SendDlgItemMessageW(h, ID_FRAMEGEN, CB_GETCURSEL, 0, 0) == 3) SendDlgItemMessageW(h, ID_FRAMEGEN, CB_SETCURSEL, 0, 0);
            ShowQuality(); SaveSettings();
            Say(g_status, L"NVIDIA's files could not be set up.");
            MessageBoxW(h, T(g_error.c_str()), kAppName, MB_OK | MB_ICONERROR);
        }
        return 0;
    case WM_DROPFILES: {   // the European disc's image dropped anywhere on the launcher: its languages
        wchar_t file[MAX_PATH] = L"";
        UINT n = DragQueryFileW((HDROP)wp, 0, file, MAX_PATH);
        DragFinish((HDROP)wp);
        if (!g_launcher || !n || n >= MAX_PATH) return 0;
        UpdateLangStatus();
        ShowPage(PG_GAMEPLAY);
        const wchar_t* ext = wcsrchr(file, L'.');
        if (ext && (!_wcsicmp(ext, L".iso") || !_wcsicmp(ext, L".xiso"))) StartLangIso(file);
        else Say(g_langStatus, L"That is not an .iso file. Unpack a .7z or .zip first, then drop the .iso here.");
        return 0;
    }
    case WM_APP_LANG:
        if (g_worker.joinable()) g_worker.join();
        EnableWindow(g_langBtn, TRUE);
        UpdateLangStatus();
        if (!wp) MessageBoxW(h, T(g_error.c_str()), kAppName, MB_OK | MB_ICONERROR);
        return 0;
    case WM_APP_HDGET:
        if (g_worker.joinable()) g_worker.join();
        EnableWindow(g_hdGetBtn, TRUE);
        EnableWindow(g_itemsGet, TRUE);
        if (lp) {   // the packs that came are the ones in use, also when a later one failed
            if (lp & kPackTex) { SetWindowTextW(g_hd, (g_instDir + L"\\textures").c_str()); SetOn(ID_HD_USE, true); }
            if (lp & kPackMov) { SetWindowTextW(g_hdMov, (g_instDir + L"\\movies").c_str()); SetOn(ID_HD_MOVIES, true); }
            if (lp & kPackAud) { SetWindowTextW(g_hdAud, L""); SetOn(ID_HDA_USE, true); }   // hdaudio.pak next to the game
            if (lp & kPackChr) { SetWindowTextW(g_hdChr, (g_instDir + L"\\models").c_str()); SetOn(ID_HDC_USE, true); }
            if (lp & kPackItm) SetOn(ID_ITEMS, true);
            SaveSettings();
            UpdateHdAll();
        }
        if (wp) {
            const wchar_t* one = nullptr;
            for (auto& p : kPacks) if (lp == p.bit) one = p.name;
            if (one) HdWork(L"{0} ready.", {one});
            else HdWork(L"HD pack ready.");
        } else {
            HdWork(L"The HD pack could not be set up.");
            MessageBoxW(h, T(g_error.c_str()), kAppName, MB_OK | MB_ICONERROR);
        }
        return 0;
    case WM_APP_ANDROID:
        if (g_worker.joinable()) g_worker.join();
        EnableWindow(g_androidBtn, TRUE);
        if (wp) {
            Say(g_status, L"Android APK ready: {0}", {g_apk});
            ShellExecuteW(h, nullptr, L"explorer.exe", (L"/select,\"" + g_apk + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        } else {
            Say(g_status, L"The Android build failed.");
            MessageBoxW(h, T(g_error.c_str()), kAppName, MB_OK | MB_ICONERROR);
        }
        return 0;
    case WM_APP_UPDATING:
        if (g_worker.joinable()) g_worker.join();
        if (wp) { PadStop(); DestroyWindow(h); return 0; }
        Say(g_status, L"The update could not be downloaded. Try again later.");
        g_updBusy = false;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_APP_DONE:
        if (g_worker.joinable()) g_worker.join();
        g_running = false;
        if (wp) {
            SetWindowTextW(g_status, (std::wstring(g_updating ? L"Updated to version " : L"Installed version ") + kVersion +
                                      L" in " + g_doneDir + L". Play opens the launcher (settings, HD textures).").c_str());
            Say(g_install, L"Play");
            EnableWindow(g_install, TRUE);
        } else {
            g_doneDir.clear();
            Say(g_status, L"Failed. See the message.");
            MessageBoxW(h, T(g_error.c_str()), kAppName, MB_OK | MB_ICONERROR);
            EnableWindow(g_install, TRUE);
        }
        return 0;
    case WM_CLOSE:
        if (g_running && MessageBoxW(h, L"The build is still running. Quit anyway?", kAppName, MB_YESNO) != IDYES) return 0;
        DestroyWindow(h);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static std::wstring DefaultDir() {
    std::wstring rec = GetReg(L"InstallLocation");
    if (!rec.empty()) return rec;
    return KnownDir(FOLDERID_LocalAppData) + L"\\Project Gauntlet";
}

static void RebuildArt() {
    DeleteDC(g_artDC);
    DeleteObject(g_artBmp);
    BuildArt(S(kArtW), S(kArtH));
    DeleteObject(g_artBrush);
    g_artBrush = CreatePatternBrush(g_artBmp);
    RedrawWindow(g_wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

static std::map<HWND, std::vector<std::wstring>> g_lists;   // every list's lines in English (Relabel)
static void MakeCombo(int id, const Choice* c, int n, int x, int y, int w, HFONT font = nullptr) {
    HWND cb = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, id, x, y, w, 300, font);
    SetWindowTheme(cb, L"", L"");
    for (int i = 0; i < n; i++) { g_lists[cb].push_back(c[i].label); SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)T(c[i].label)); }
}
static void SetCue() { SendDlgItemMessageW(g_wnd, ID_NET_PEER, EM_SETCUEBANNER, TRUE, (LPARAM)T(L"A player's code, if they can't get in")); }
static void Relabel() {   // the language button: every text in place, nothing chosen or typed is lost
    for (auto& [w, s] : g_said) SetWindowTextW(w, Tf(s.en, s.args).c_str());
    for (auto& [w, l] : g_lists) {
        LRESULT sel = SendMessageW(w, CB_GETCURSEL, 0, 0);
        SendMessageW(w, CB_RESETCONTENT, 0, 0);
        for (auto& t : l) SendMessageW(w, CB_ADDSTRING, 0, (LPARAM)T(t.c_str()));
        SendMessageW(w, CB_SETCURSEL, sel, 0);
    }
    SetCue();
    RefreshMaps();
    UpdateHdAll();
    LoadNotes();
    RebuildArt();
}

static void CreateLauncherControls() {
    InitMonitors();
    int x = kPanel.left + 30, t = kPanel.top, fw = kPanel.right - kPanel.left - 60, cx = x + 280, cw = fw - 280;
    std::vector<HWND> seen;
    auto page = [&](int p) {   // the controls made since the last call belong to page p (hidden unless it is the main page)
        std::vector<HWND> v;
        EnumChildWindows(g_wnd, [](HWND c, LPARAM l) { ((std::vector<HWND>*)l)->push_back(c); return TRUE; }, (LPARAM)&v);
        for (HWND c : v)
            if (std::find(seen.begin(), seen.end(), c) == seen.end()) {
                seen.push_back(c);
                g_pageCtl[p].push_back(c);
                if (p != PG_MAIN) ShowWindow(c, SW_HIDE);
            }
    };
    auto back = [&](int p) {
        Make(L"BUTTON", L"Back", BS_PUSHBUTTON | WS_TABSTOP, ID_BACK0 + p, x + fw - 190, t + 736, 190, 50, g_smallFont);
        page(p);
    };
    // main page: the painted menu (PLAY GAME, RECOMP SETTINGS, UPDATE when there is one, EXIT) and the status line
    g_status = Make(L"STATIC", L"Checking for updates...", SS_CENTER, ID_STATUS, (int)kMenuCX - 320, 704, 640, 60, g_smallFont);
    g_hdSum = Make(L"STATIC", L"", SS_CENTER, ID_HD_SUM, (int)kMenuCX - 320, 760, 640, 56, g_smallFont);
    page(PG_MAIN);
    LoadNotes();
    // Display
    MakeCheck(L"Fullscreen", ID_FULLSCREEN, x, t + 130, 200);   // F11 toggles it in game
    MakeCheck(L"Widescreen", ID_WIDESCREEN, x + 220, t + 130, 200);
    MakeCheck(L"60 fps", ID_FPS60, x + 440, t + 130, 160);
    MakeCombo(ID_MONITOR, kMonitor, g_nMonitors, cx, t + 195, cw);
    MakeCombo(ID_SCALE, kScale, 6, cx, t + 245, cw);
    MakeCombo(ID_DRAWDIST, kDrawDist, 4, cx, t + 295, cw);
    MakeCombo(ID_MSAA, kMsaa, 4, cx, t + 345, cw);
    MakeCombo(ID_ANISO, kAniso, 5, cx, t + 395, cw);
    MakeCombo(ID_FSR, kFsr, g_nFsr, cx, t + 445, cw);
    MakeCombo(ID_QUALITY, kQuality, 6, cx, t + 495, cw);   // sets the lists above and two of Effects
    MakeCombo(ID_ZOOM, kZoom.c.data(), kZoom.n(), cx, t + 545, cw);   // GT_ZOOM: wider view in levels
    back(PG_DISPLAY);
    // Graphics (the same options as the game's own RECOMP SETTINGS page, runtime invui.c)
    MakeCheck(L"FXAA", ID_FXAA, x, t + 130, 310);
    MakeCheck(L"CRT scanlines", ID_CRT, x + 330, t + 130, 310);
    MakeCheck(L"Gore", ID_GORE, x, t + 180, 310);           // GT_GORE=3: more blood on kills, stains on the floor
    MakeCheck(L"Radar", ID_RADAR, x + 330, t + 180, 310);   // GT_RADAR=1: radar in the HUD bar's centre section
    MakeCombo(ID_HUDSTYLE, kHudStyle, 3, cx, t + 245, cw);   // GT_HUDSTYLE: the player panels during play
    MakeCombo(ID_SHARPEN, kSharpen.c.data(), kSharpen.n(), cx, t + 300, cw);
    MakeCombo(ID_HITFLASH, kHitFlash, 3, cx, t + 350, cw);
    MakeCombo(ID_FRAMEGEN, kFrameGen, g_nFsr == 16 ? 4 : 3, cx, t + 400, cw);
    MakeCombo(ID_HDR, kHdr, 2, cx, t + 450, cw);
    MakeCombo(ID_HDRWHITE, kHdrWhite.c.data(), kHdrWhite.n(), cx, t + 500, cw);
    MakeCombo(ID_HDRHL, kHdrHl, 3, cx, t + 550, cw);
    MakeCombo(ID_HDRPEAK, kHdrPeak, 9, cx, t + 600, cw);     // GT_HDRPEAK: a TV can report more than it shows
    if (g_nvidia) MakeCombo(ID_REFLEX, kReflex, 3, cx, t + 650, cw);   // GT_REFLEX: less input delay when the card is the limit
    back(PG_GRAPHICS);
    // Effects
    MakeCombo(ID_LIGHTING, kLighting, 4, cx, t + 145, cw);
    MakeCombo(ID_FOG, kFogs, 4, cx, t + 195, cw);
    MakeCombo(ID_BLUR, kFog, 3, cx, t + 245, cw);
    MakeCombo(ID_MOOD, kMood, 5, cx, t + 295, cw);
    MakeCombo(ID_BRIGHT, kPercent.c.data(), kPercent.n(), cx, t + 345, cw);
    MakeCombo(ID_CONTRAST, kPercent.c.data(), kPercent.n(), cx, t + 395, cw);
    MakeCombo(ID_COLOR, kPercent.c.data(), kPercent.n(), cx, t + 445, cw);
    MakeCombo(ID_PBR, kPbr, 2, cx, t + 495, cw);
    MakeCombo(ID_SMOOTH, kPbr, 2, cx, t + 545, cw);
    MakeCombo(ID_REFLECT, kPbr, 2, cx, t + 595, cw);
    MakeCombo(ID_WEATHER, kWeather, 3, cx, t + 645, cw);
    back(PG_EFFECTS);
    // Gameplay
    MakeCheck(L"Classic inventory", ID_CLASSICINV, x, t + 130, fw);   // off: the HD item wheel
    MakeCombo(ID_LANG, kLang, 3, cx, t + 265, cw);   // GT_LANG: runtime fs.c
    g_langBtn = Make(L"BUTTON", L"Add from a European disc...", BS_PUSHBUTTON | WS_TABSTOP, ID_LANG_ADD, x, t + 325, 320, 52, g_smallFont);
    DragAcceptFiles(g_wnd, TRUE);   // WM_DROPFILES
    g_langStatus = Make(L"STATIC", L"", SS_LEFT, ID_LANG_STATUS, x, t + 392, fw, 34, g_smallFont);
    back(PG_GAMEPLAY);
    // HD textures
    // One row per pack: its folder (used in place), or its zip (unpacked into the game's folder). Each row refuses the
    // other packs, so they do not get mixed up.
    auto row = [&](int y, const wchar_t* use, int idUse, int idEdit, int idBrowse, int idZip, int idStatus, HWND& edit, HWND& status) {
        HWND c = MakeCheck(use, idUse, x, y, 400);
        int b = idZip ? 270 : 135;
        edit = Make(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, idEdit, x, y + 34, fw - b, 32);
        Make(L"BUTTON", idZip ? L"Pick folder" : L"Pick file", BS_PUSHBUTTON | WS_TABSTOP, idBrowse, x + fw - b + 10, y + 31, 125, 38, g_smallFont);
        if (idZip) Make(L"BUTTON", L"Pick zip", BS_PUSHBUTTON | WS_TABSTOP, idZip, x + fw - 125, y + 31, 125, 38, g_smallFont);
        status = Make(L"STATIC", L"", SS_LEFT, idStatus, x, y + 70, fw, 26, g_smallFont);
        return c;
    };
    g_hdUse = row(t + 118, L"Use the HD textures", ID_HD_USE, ID_HD_EDIT, ID_HD_BROWSE, ID_HD_ZIP, ID_HD_STATUS, g_hd, g_hdStatus);
    row(t + 215, L"Use the HD characters", ID_HDC_USE, ID_HDC_EDIT, ID_HDC_BROWSE, ID_HDC_ZIP, ID_HDC_STATUS, g_hdChr, g_hdChrStatus);
    row(t + 312, L"Use the HD movies", ID_HD_MOVIES, ID_HDM_EDIT, ID_HDM_BROWSE, ID_HDM_ZIP, ID_HDM_STATUS, g_hdMov, g_hdMovStatus);
    row(t + 409, L"Use the HD audio", ID_HDA_USE, ID_HDA_EDIT, ID_HDA_BROWSE, 0, ID_HDA_STATUS, g_hdAud, g_hdAudStatus);
    // the world items have a fixed folder (GT_ITEMS): no path, and their own Download, as this pack is small and changes more often
    MakeCheck(L"Use the HD world items", ID_ITEMS, x, t + 506, fw - 280);
    g_itemsGet = Make(L"BUTTON", L"Download", BS_PUSHBUTTON | WS_TABSTOP, ID_ITEMS_GET, x + fw - 260, t + 503, 125, 38, g_smallFont);
    Make(L"BUTTON", L"Pick zip", BS_PUSHBUTTON | WS_TABSTOP, ID_ITEMS_ZIP, x + fw - 125, t + 503, 125, 38, g_smallFont);
    g_itemsStatus = Make(L"STATIC", L"", SS_LEFT, ID_ITEMS_STATUS, x, t + 542, fw, 26, g_smallFont);
    g_hdLast = Make(L"STATIC", L"", SS_LEFT, ID_HD_LAST, x, t + 574, fw, 98, g_smallFont);   // runtime hdstatus.c
    g_hdGetBtn = Make(L"BUTTON", L"No pack yet? Download it...", BS_PUSHBUTTON | WS_TABSTOP, ID_HD_GET, x, t + 676, 270, 50, g_smallFont);
    g_hdWork = Make(L"STATIC", L"", SS_LEFT, ID_HD_WORK, x + 290, t + 676, fw - 290, 56, g_smallFont);
    back(PG_HD);
    // Play Online (runtime net.c: GT_NET=host / join:<code or address>)
    {
        static const Choice kPlayers[] = {{L"2 players", L"2"}, {L"3 players", L"3"}, {L"4 players", L"4"}};
        MakeCombo(ID_NET_PLAYERS, kPlayers, 3, cx, t + 186, cw);
        SendDlgItemMessageW(g_wnd, ID_NET_PLAYERS, CB_SETCURSEL, 0, 0);
        Make(L"BUTTON", L"Host", BS_PUSHBUTTON | WS_TABSTOP, ID_NET_HOST, x, t + 240, 160, 48, g_smallFont);
        // a guest's own code, for routers that only let packets in after this PC sent to them (runtime net.c punch_poll)
        Make(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, ID_NET_PEER, x + 180, t + 244, fw - 330, 40);
        SetCue();
        Make(L"BUTTON", L"Let in", BS_PUSHBUTTON | WS_TABSTOP, ID_NET_LETIN, x + fw - 140, t + 240, 140, 48, g_smallFont);
        Make(L"STATIC", L"", SS_LEFT, ID_NET_CODE, x, t + 310, fw - 140, 44, g_titleFont);
        Make(L"BUTTON", L"Copy", BS_PUSHBUTTON | WS_TABSTOP, ID_NET_COPY, x + fw - 120, t + 310, 120, 44, g_smallFont);
        Make(L"STATIC", L"", SS_LEFT, ID_NET_STATUS, x, t + 362, fw - 140, 96, g_smallFont);
        Make(L"BUTTON", L"Stop", BS_PUSHBUTTON | WS_TABSTOP, ID_NET_STOP, x + fw - 120, t + 362, 120, 44, g_smallFont);
        Make(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, ID_NET_ADDR, x, t + 556, fw - 220, 40);
        Make(L"BUTTON", L"Join", BS_PUSHBUTTON | WS_TABSTOP, ID_NET_JOIN, x + fw - 200, t + 552, 200, 48, g_smallFont);
        back(PG_ONLINE);
    }
    // Tools
    g_androidBtn = Make(L"BUTTON", L"Build for Android...", BS_PUSHBUTTON | WS_TABSTOP, ID_ANDROID, x, t + 150, 320, 52,
                        g_smallFont);
    Make(L"BUTTON", L"Uninstall", BS_PUSHBUTTON | WS_TABSTOP, ID_UNINSTALL, x, t + 220, 320, 52, g_smallFont);
    back(PG_TOOLS);
    // Controls (settings.ini GT_KEYS / GT_PADMAP)
    for (int i = 0; i < 18; i++)
        Make(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, ID_KEY0 + i, x + 250, t + 164 + i * 32, 180, 30, g_smallFont);
    std::vector<Choice> src;
    for (auto& s : kSrc) src.push_back({s.label, nullptr});
    static const Choice players[4] = {{L"Gamepad: player 1", nullptr}, {L"Gamepad: player 2", nullptr},
                                      {L"Gamepad: player 3", nullptr}, {L"Gamepad: player 4", nullptr}};
    MakeCombo(ID_PADPLAYER, players, 4, x + 450, t + 122, fw - 450, g_smallFont);
    SendDlgItemMessageW(g_wnd, ID_PADPLAYER, CB_SETCURSEL, 0, 0);
    for (int i = 0; i < 14; i++) MakeCombo(ID_PADM0 + i, src.data(), kNumSrc, x + 450, t + 164 + i * 32, fw - 450, g_smallFont);
    Make(L"BUTTON", L"Defaults", BS_PUSHBUTTON | WS_TABSTOP, ID_CTL_DEFAULTS, x, t + 745, 170, 44, g_smallFont);
    Make(L"BUTTON", L"Back", BS_PUSHBUTTON | WS_TABSTOP, ID_CTL_BACK, x + fw - 170, t + 745, 170, 44, g_smallFont);
    page(PG_CONTROLS);
    // Cheats
    for (int i = 0; i < kNumCheats; i++) MakeCheck(kCheats[i].label, ID_CH0 + i, x, t + 150 + i * 50, fw);
    Make(L"BUTTON", L"Back", BS_PUSHBUTTON | WS_TABSTOP, ID_CH_BACK, x + fw - 170, t + 745, 170, 44, g_smallFont);
    page(PG_CHEATS);
    LoadSettings();
    for (int i = 0; i < kNumCheats; i++) SetOn(ID_CH0 + i, !IniGet(g_instDir, L"settings", kCheats[i].key1).empty());
    LoadMaps();
    RefreshMaps();
    SetFocus(g_wnd);
}

// --prepare: the setup step of RecompLauncher, without a window ("progress 0.4 Text" lines on stdout; tools\gt_build.py).
static void Out(const std::string& s) {
    DWORD w;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s.data(), (DWORD)s.size(), &w, nullptr);
}
static int Prepare(const std::wstring& game, const std::wstring& dir) {
    if (dir.empty()) { Out("--prepare needs --data <folder>\n"); return 2; }
    std::string ver;   // nothing to do: the same version is already built (its build\version.txt is written last)
    if (FILE* f = _wfopen((dir + L"\\build\\version.txt").c_str(), L"r")) {
        char b[64] = "";
        if (fgets(b, sizeof b, f)) ver = b;
        fclose(f);
        while (!ver.empty() && (ver.back() == '\n' || ver.back() == '\r')) ver.pop_back();
    }
    if (ver == GT_SETUP_VERSION && Exists(dir + L"\\gauntlet.exe") && Exists(dir + L"\\build\\disc.txt") &&
        Exists(dir + L"\\game\\Default.xbe")) {
        Out("progress 1 Already built\n");
        return 0;
    }
    if (!CloseGames(dir, false)) { Out("Project Gauntlet is running. Close the game, then try again.\n"); return 1; }
    Out("progress 0.01 Copying files\n");
    if (!Unpack(dir)) {
        std::wstring e = g_error;
        for (auto& c : e) if (c == L'\n') c = L' ';
        int n = WideCharToMultiByte(CP_UTF8, 0, e.c_str(), (int)e.size(), nullptr, 0, nullptr, nullptr);
        std::string s(n, 0);
        WideCharToMultiByte(CP_UTF8, 0, e.c_str(), (int)e.size(), s.data(), n, nullptr, nullptr);
        Out(s + "\n");
        return 1;
    }
    std::wstring cmd = L"\"" + dir + L"\\python\\python.exe\" -I -B \"" + dir + L"\\tools\\gt_build.py\" --progress --root \"" + dir +
                       L"\" --version " + kVersion;
    if (!game.empty()) cmd += L" --game \"" + game + L"\"";
    STARTUPINFOW si = {sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    for (HANDLE h : {si.hStdOutput, si.hStdError}) SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        Out("Could not start the build.\n");
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (code != 0) DeleteFileW((dir + L"\\VERSION").c_str());   // or the next run would say "Already built"
    return (int)code;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartupInput gdipIn;
    Gdiplus::GdiplusStartup(&gdipToken, &gdipIn, nullptr);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring dirArg, isoArg, hdArg, gameArg, dataArg;
    bool update = false, uninstall = false, launcher = false, prepare = false, play = false;
    auto value = [&](int& i, const wchar_t* name, std::wstring& to) {   // --name value, or --name=value
        size_t n = wcslen(name);
        if (wcsncmp(argv[i], name, n)) return false;
        if (argv[i][n] == L'=') { to = argv[i] + n + 1; return true; }
        if (argv[i][n] || i + 1 >= argc) return false;
        to = argv[++i];
        return true;
    };
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--update")) update = true;
        else if (!wcscmp(argv[i], L"--uninstall")) uninstall = true;
        else if (!wcscmp(argv[i], L"--launcher")) launcher = true;
        else if (!wcscmp(argv[i], L"--portable")) g_portable = true;   // from the Steam entry of a RecompLauncher copy
        else if (!wcscmp(argv[i], L"--dir") && i + 1 < argc) dirArg = argv[++i];
        else if (!wcscmp(argv[i], L"--iso") && i + 1 < argc) isoArg = argv[++i];
        else if (!wcscmp(argv[i], L"--hd") && i + 1 < argc) hdArg = argv[++i];
        else if (!wcscmp(argv[i], L"--prepare")) prepare = true;
        else if (!wcscmp(argv[i], L"--play")) play = true;
        else if (value(i, L"--game", gameArg) || value(i, L"--data", dataArg)) continue;
    }
    wchar_t rl[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", rl, MAX_PATH);
    if (dataArg.empty()) dataArg = rl;
    if (prepare) return Prepare(gameArg, dataArg);
    if (play) return dataArg.empty() || !Exists(dataArg + L"\\gauntlet.exe") ? 2 : RunGame(dataArg);
    if (*rl && dirArg.empty()) {   // RecompLauncher without Easy Setup: our own window, in its data folder
        g_portable = true;
        dirArg = rl;
        if (!update && !uninstall && Exists(dirArg + L"\\gauntlet.exe")) launcher = true;
    }
    // launcher.exe opened from its folder without --launcher (Explorer, or a folder the player moved): it is the launcher
    if (!launcher && !update && !uninstall && dirArg.empty() && isoArg.empty() && !*rl) {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        const wchar_t* name = wcsrchr(self, L'\\');
        if (name && !_wcsicmp(name + 1, L"launcher.exe") && Exists(ExeDir() + L"\\gauntlet.exe")) launcher = true;
    }
    if (launcher) {   // the installed copy: its own folder is the install
        g_instDir = dirArg.empty() ? ExeDir() : dirArg;
        if (!Exists(g_instDir + L"\\gauntlet.exe")) {
            MessageBoxW(nullptr, (L"The game is not built in " + g_instDir + L". Run the Project Gauntlet setup.").c_str(),
                        kAppName, MB_OK | MB_ICONERROR);
            return 1;
        }
        g_launcher = true;
        for (int i = 1; i < kNumUi; i++) if (IniGet(g_instDir, L"settings", L"GT_UILANG") == kUiCodes[i]) g_ui = i;
        // the folder was moved (the recorded install is gone): shortcuts, record and uninstall entry follow it
        std::wstring reg = GetReg(L"InstallLocation");
        if (!g_portable && (reg.empty() || !Exists(reg + L"\\gauntlet.exe"))) Register(g_instDir, false, false);
        kPanel = {60, 50, 800, 850};
    }
    std::wstring dir = dirArg.empty() ? DefaultDir() : dirArg;
    if (uninstall) return Uninstall(dir);
    bool installed = Exists(dir + L"\\game\\Default.xbe") && Exists(dir + L"\\gauntlet.exe");
    if (!launcher && !update && installed) {
        std::wstring q = std::wstring(kAppName) + L" is installed in " + dir + L" (version " + GetReg(L"Version") +
                         L"; this installer " + kVersion + L").\n\nYes: update it (keeps game data, settings and saves; "
                         L"no disc image needed).\nNo: full reinstall from a disc image.";
        int r = MessageBoxW(nullptr, q.c_str(), kAppName, MB_YESNOCANCEL | MB_ICONQUESTION);
        if (r == IDCANCEL) return 0;
        update = r == IDYES;
    }
    if (!launcher && update && !installed) {
        MessageBoxW(nullptr, (L"No installed game data in " + dir + L". Run a full install.").c_str(), kAppName, MB_OK);
        update = false;
    }
    g_updating = update;

    // window sized to the art: 1100 px wide at 96 dpi (scaled with the display's dpi), at most 75% of the work area;
    // the player can resize it (the shape stays) or maximize it
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    g_scale = std::min({1100.0 * GetDpiForSystem() / 96.0 / kArtW, (wa.right - wa.left) * 0.75 / kArtW,
                        (wa.bottom - wa.top) * 0.75 / kArtH});
    int w = S(kArtW), h = S(kArtH);
    MakeFonts();
    g_fieldBrush = CreateSolidBrush(RGB(26, 16, 22));
    g_panelBrush = CreateSolidBrush(RGB(12, 6, 10));
    BuildArt(w, h);
    g_artBrush = CreatePatternBrush(g_artBmp);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"ProjectGauntletSetup";
    RegisterClassW(&wc);
    DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    RECT r = {0, 0, w, h};
    AdjustWindowRect(&r, style, FALSE);
    g_wnd = CreateWindowW(wc.lpszClassName, launcher ? L"Project Gauntlet" : L"Project Gauntlet Setup", style,
                          CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    SetTimer(g_wnd, 1, 40, nullptr);   // embers
    if (launcher) {
        CreateLauncherControls();
        PadStart();
        SetTimer(g_wnd, 3, 30, nullptr);
        // tests: GT_LAUNCHER_AT=x,y places the window (a second monitor), GT_LAUNCHER_PAGE=n opens page n (PG_*)
        wchar_t tv[64];
        int tx = 0, ty = 0;
        if (GetEnvironmentVariableW(L"GT_LAUNCHER_AT", tv, 64) && swscanf(tv, L"%d,%d", &tx, &ty) == 2)
            SetWindowPos(g_wnd, nullptr, tx, ty, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (GetEnvironmentVariableW(L"GT_LAUNCHER_PAGE", tv, 64) && _wtoi(tv) > 0 && _wtoi(tv) < (int)PG_COUNT) ShowPage(_wtoi(tv));
        ShowWindow(g_wnd, tx || ty ? SW_SHOWNOACTIVATE : SW_SHOW);
        if (g_portable) {
            EnableWindow(GetDlgItem(g_wnd, ID_UNINSTALL), FALSE);
            Say(g_status, L"Version {0}. RecompLauncher brings the updates.", {kVersion});
        } else g_worker = std::thread(CheckUpdates);
    } else {
        int x = kPanel.left + 30, t = kPanel.top, fw = kPanel.right - kPanel.left - 60;
        if (!update) {
            g_iso = Make(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, ID_ISO_EDIT, x, t + 165, fw - 130, 38);
            Make(L"BUTTON", L"Browse...", BS_PUSHBUTTON, ID_ISO_BROWSE, x + fw - 120, t + 165, 120, 38);
        }
        g_dir = Make(L"EDIT", dir.c_str(), ES_AUTOHSCROLL | WS_BORDER | (update ? ES_READONLY : 0), ID_DIR_EDIT, x,
                     t + 265, fw - 130, 38);
        if (!update) {
            Make(L"BUTTON", L"Browse...", BS_PUSHBUTTON, ID_DIR_BROWSE, x + fw - 120, t + 265, 120, 38);
            g_hd = Make(L"EDIT", hdArg.c_str(), ES_AUTOHSCROLL | WS_BORDER, ID_HD_EDIT, x, t + 365, fw - 130, 38);
            Make(L"BUTTON", L"Browse...", BS_PUSHBUTTON, ID_HD_BROWSE, x + fw - 120, t + 365, 120, 38);
            g_hdStatus = Make(L"STATIC", L"", SS_LEFT, ID_HD_STATUS, x, t + 410, fw, 30, g_smallFont);
            UpdateHdStatus();
        }
        HWND d = MakeCheck(L"Desktop shortcut", ID_DESKTOP, x, t + 455, 260);
        HWND s = MakeCheck(L"Start menu shortcut", ID_STARTMENU, x + 280, t + 455, 280);
        (void)d; (void)s;
        SetOn(ID_DESKTOP, !update && !g_portable);
        SetOn(ID_STARTMENU, !update && !g_portable);
        if (g_portable) for (int id : {ID_DIR_EDIT, ID_DIR_BROWSE, ID_DESKTOP, ID_STARTMENU}) EnableWindow(GetDlgItem(g_wnd, id), FALSE);
        g_install = Make(L"BUTTON", update ? L"Update" : L"Install", BS_DEFPUSHBUTTON, ID_INSTALL, x, t + 505, 200, 52);
        g_progress = Make(PROGRESS_CLASSW, L"", PBS_SMOOTH, ID_PROGRESS, x, t + 580, fw, 20);
        SendMessageW(g_progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
        SendMessageW(g_progress, PBM_SETBARCOLOR, 0, RGB(230, 150, 50));
        SendMessageW(g_progress, PBM_SETBKCOLOR, 0, RGB(26, 16, 22));
        g_status = Make(L"STATIC", update ? L"Ready to update. Your game data, settings and saves are kept."
                                           : L"First install: the compiler (190 MB) is downloaded, then the game is built "
                                             L"(a few minutes).",
                        SS_LEFT, ID_STATUS, x, t + 615, fw, 80);
        ShowWindow(g_wnd, SW_SHOW);
        if (g_iso && !isoArg.empty()) SetWindowTextW(g_iso, isoArg.c_str());
        // started by the game's updater (--update --dir) or with --iso: go straight away
        if ((update && !dirArg.empty()) || (!update && !isoArg.empty())) Start();
    }
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (g_capture >= 0 && (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN)) {
            CaptureKey((int)msg.wParam);
            continue;
        }
        // painted menus: no control has the focus, IsDialogMessage would take the arrow / Enter / Esc keys
        if (g_launcher && Painted(g_page) && msg.hwnd == g_wnd && msg.message == WM_KEYDOWN) { DispatchMessageW(&msg); continue; }
        if (!IsDialogMessageW(g_wnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
    // launcher: an update check still waiting on the network must not keep the process alive
    if (g_worker.joinable()) { if (g_launcher) g_worker.detach(); else g_worker.join(); }
    Gdiplus::GdiplusShutdown(gdipToken);
    return 0;
}
