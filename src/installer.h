#pragma once

// Installing, updating and uninstalling Pachiri from its own exe. There is no script to run: many PCs refuse them.
// Everything is for the current user only, so it never needs administrator rights:
//   %LOCALAPPDATA%\Pachiri                           the program, next to its settings.ini
//   HKCU\Software\Classes and HKCU\Software\Pachiri  file types: "Abrir con" and Aplicaciones predeterminadas
//   HKCU\...\CurrentVersion\Uninstall\Pachiri        its entry in Configuracion > Aplicaciones
//   Pachiri.lnk                                      in the Start menu
// None of this runs when a photo or a video is opened: see wWinMain.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winver.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "../shared/audio_files.h"
#include "../shared/raw_files.h"
#include "app_id.h"
#include "settings.h"
#include "version.h"

#pragma comment(lib, "advapi32.lib")

namespace pachiri_setup {

using Microsoft::WRL::ComPtr;

// The test build writes down how long each step takes, in %LOCALAPPDATA%\Temp\PachiriPrueba.log
#ifdef PACHIRI_TEST_BUILD
inline void Trace(const char* step) {
    wchar_t dir[MAX_PATH]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    FILETIME born{}, x{}, now{};
    GetProcessTimes(GetCurrentProcess(), &born, &x, &x, &x);
    GetSystemTimeAsFileTime(&now);
    auto ms = [](const FILETIME& t) { return (((ULONGLONG)t.dwHighDateTime << 32) | t.dwLowDateTime) / 10000; };
    if (FILE* f = _wfopen((std::wstring(dir) + L"\\Temp\\" PACHIRI_APP_ID L".log").c_str(), L"a")) {
        fprintf(f, "%6llu ms  %s\n", ms(now) - ms(born), step);
        fclose(f);
    }
}
#else
inline void Trace(const char*) {}
#endif

#define PACHIRI_WIDE_(s) L##s
#define PACHIRI_WIDE(s) PACHIRI_WIDE_(s)

inline constexpr const wchar_t* kImageTypes[] = { // and the RAW ones: pachiri_raw::kExtensions
    L".jpg", L".jpeg", L".jfif", L".png", L".webp", L".gif", L".bmp", L".dib",
    L".tif", L".tiff", L".ico", L".heic", L".heif", L".avif"
};
inline constexpr const wchar_t* kVideoTypes[] = {
    L".mp4", L".m4v", L".mov", L".mkv", L".webm", L".avi", L".wmv", L".asf", L".flv", L".f4v",
    L".mpg", L".mpeg", L".m2v", L".ts", L".m2ts", L".mts", L".3gp", L".3g2", L".ogv", L".vob", L".divx"
};

// What travels next to the exe: what plays videos and audio, what opens HEIC, AVIF and RAW photos, and licenses.
struct Companion { const wchar_t* name; bool required; };
inline constexpr Companion kCompanions[] = {
    { L"libmpv-2.dll", true },
    { L"heif\\libheif.dll", true },
    { L"raw\\libraw.dll", true },
    { L"raw\\vcomp140.dll", true },
    { L"raw\\LibRaw-License.txt", false },
    { L"LICENSE.txt", false },
    { L"THIRD_PARTY_NOTICES.md", false },
    { L"THIRD_PARTY_LICENSES.txt", false },
};
inline constexpr const wchar_t* kCompanionFolders[] = { L"heif", L"raw" };

// What earlier versions brought and is no longer needed: until 1.1.0, the video engine asked for Vulkan
inline constexpr const wchar_t* kRetired[] = { L"vulkan\\vulkan-1.dll", L"vulkan\\VulkanRT-License.txt" };
inline constexpr const wchar_t* kRetiredFolders[] = { L"vulkan" };

inline constexpr const wchar_t* kImageProgId = PACHIRI_APP_ID L".Image";
inline constexpr const wchar_t* kVideoProgId = PACHIRI_APP_ID L".Video";
inline constexpr const wchar_t* kAudioProgId = PACHIRI_APP_ID L".Audio";
inline constexpr struct { const wchar_t* id; const wchar_t* name; } kProgIds[] = {
    { kImageProgId, L"Imagen" }, { kVideoProgId, L"Vídeo" }, { kAudioProgId, L"Audio" }
};

// Every type that Pachiri opens: f(L".jpg", kImageProgId)
template <typename F>
inline void ForEachType(F&& f) {
    for (const wchar_t* ext : kImageTypes) f(ext, kImageProgId);
    for (const char* ext : pachiri_raw::kExtensions) f(std::wstring(ext, ext + std::strlen(ext)).c_str(), kImageProgId);
    for (const wchar_t* ext : kVideoTypes) f(ext, kVideoProgId);
    for (const char* ext : pachiri_audio::kExtensions) f(std::wstring(ext, ext + std::strlen(ext)).c_str(), kAudioProgId);
}

inline constexpr const wchar_t* kAppKey = L"Software\\" PACHIRI_APP_ID;
inline constexpr const wchar_t* kOpenWithKey = L"Software\\Classes\\Applications\\" PACHIRI_APP_ID L".exe";
inline constexpr const wchar_t* kUninstallKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\" PACHIRI_APP_ID;

// ---------------------------------------------------------------------------------------------
// Paths and versions
// ---------------------------------------------------------------------------------------------
inline std::wstring SelfExe() {
    std::vector<wchar_t> buf(32768);
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
    return (n > 0 && n < buf.size()) ? std::wstring(buf.data(), n) : std::wstring();
}

inline std::wstring FolderOf(const std::wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring(L".") : path.substr(0, slash);
}

inline std::wstring InstallDir() { return AppSettings::DataDir(); }
inline std::wstring InstalledExe() { return InstallDir() + L"\\" PACHIRI_APP_ID L".exe"; }

inline std::wstring StartMenuLink() {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, KF_FLAG_CREATE, nullptr, &p)) && p) {
        s = std::wstring(p) + L"\\" PACHIRI_APP_ID L".lnk";
    }
    CoTaskMemFree(p);
    return s;
}

inline bool FileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// The same file on disk, however each path is written
inline bool SameFile(const std::wstring& a, const std::wstring& b) {
    auto identify = [](const std::wstring& p, BY_HANDLE_FILE_INFORMATION& info) {
        HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        bool ok = GetFileInformationByHandle(h, &info) != FALSE;
        CloseHandle(h);
        return ok;
    };
    BY_HANDLE_FILE_INFORMATION x{}, y{};
    return identify(a, x) && identify(b, y) && x.dwVolumeSerialNumber == y.dwVolumeSerialNumber &&
           x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
}

inline bool RunningInstalledCopy() { return SameFile(SelfExe(), InstalledExe()); }

// Version of an exe as one comparable number; 0 if it has none. Reads the resource directly so that
// version.dll does not become one more library to load every time Pachiri starts.
inline ULONGLONG FileVersion(const std::wstring& path) {
    HMODULE m = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!m) return 0;
    ULONGLONG version = 0;
    HRSRC res = FindResourceW(m, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16)); // 16 = RT_VERSION
    HGLOBAL mem = res ? LoadResource(m, res) : nullptr;
    const BYTE* data = mem ? static_cast<const BYTE*>(LockResource(mem)) : nullptr;
    const DWORD size = res ? SizeofResource(m, res) : 0;
    for (DWORD i = 0; data && i + sizeof(VS_FIXEDFILEINFO) <= size; i += 4) {
        VS_FIXEDFILEINFO info;
        std::memcpy(&info, data + i, sizeof(info));
        if (info.dwSignature == 0xFEEF04BD) {
            version = ((ULONGLONG)info.dwFileVersionMS << 32) | info.dwFileVersionLS;
            break;
        }
    }
    FreeLibrary(m);
    return version;
}

inline std::wstring VersionText(ULONGLONG v) {
    std::wstring s = std::to_wstring((v >> 48) & 0xFFFF) + L"." + std::to_wstring((v >> 32) & 0xFFFF) + L"." +
                     std::to_wstring((v >> 16) & 0xFFFF);
    if (v & 0xFFFF) s += L"." + std::to_wstring(v & 0xFFFF);
    return s;
}

inline std::wstring WindowsError(DWORD code) {
    wchar_t* text = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring s = (n && text) ? std::wstring(text, n) : L"error " + std::to_wstring(code);
    if (text) LocalFree(text);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.')) s.pop_back();
    return s;
}

// ---------------------------------------------------------------------------------------------
// What this copy of Pachiri can offer
// ---------------------------------------------------------------------------------------------
enum class Status {
    Nothing,    // this is the installed copy, or the one installed is not older than this one
    CanInstall,
    CanUpdate,
    Incomplete, // the exe is on its own, usually because it was opened from inside the zip
};

struct State {
    Status status = Status::Nothing;
    std::wstring installedVersion;
};

inline State Check() {
    State s;
    if (InstallDir() == L"." || RunningInstalledCopy()) return s;
    const bool installed = FileExists(InstalledExe());
    if (installed) {
        const ULONGLONG theirs = FileVersion(InstalledExe());
        if (theirs >= FileVersion(SelfExe())) return s;
        s.installedVersion = VersionText(theirs);
    }
    s.status = installed ? Status::CanUpdate : Status::CanInstall;
    const std::wstring here = FolderOf(SelfExe());
    for (const Companion& c : kCompanions) {
        if (c.required && !FileExists(here + L"\\" + c.name)) s.status = Status::Incomplete;
    }
    return s;
}

// ---------------------------------------------------------------------------------------------
// Dialogs (native ones: installing from the command line and uninstalling have no Pachiri window)
// ---------------------------------------------------------------------------------------------
struct Button { int id; const wchar_t* text; };

inline int Ask(HWND parent, const std::wstring& title, const std::wstring& text, const std::vector<Button>& buttons,
               int defaultId) {
    using PFN_TaskDialogIndirect = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
    HMODULE comctl = LoadLibraryW(L"comctl32.dll");
    auto taskDialog = comctl ? reinterpret_cast<PFN_TaskDialogIndirect>(
                                   reinterpret_cast<void*>(GetProcAddress(comctl, "TaskDialogIndirect"))) : nullptr;
    int pressed = IDCANCEL;
    bool shown = false;
    if (taskDialog) {
        std::vector<TASKDIALOG_BUTTON> native;
        for (const Button& b : buttons) native.push_back({ b.id, b.text });
        TASKDIALOGCONFIG cfg{};
        cfg.cbSize = sizeof(cfg);
        cfg.hwndParent = parent;
        cfg.hInstance = GetModuleHandleW(nullptr);
        cfg.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_HICON_MAIN | TDF_SIZE_TO_CONTENT |
                      (parent ? TDF_POSITION_RELATIVE_TO_WINDOW : 0);
        cfg.pszWindowTitle = L"Pachiri";
        cfg.hMainIcon = LoadIconW(cfg.hInstance, MAKEINTRESOURCEW(101));
        cfg.pszMainInstruction = title.c_str();
        cfg.pszContent = text.c_str();
        cfg.pButtons = native.data();
        cfg.cButtons = (UINT)native.size();
        cfg.nDefaultButton = defaultId;
        shown = SUCCEEDED(taskDialog(&cfg, &pressed, nullptr, nullptr));
    }
    if (!shown) {
        const bool question = buttons.size() > 1;
        int r = MessageBoxW(parent, (title + L"\n\n" + text).c_str(), L"Pachiri", question ? MB_OKCANCEL : MB_OK);
        pressed = (r == IDOK && !buttons.empty()) ? buttons.front().id : IDCANCEL;
    }
    if (comctl) FreeLibrary(comctl);
    return pressed;
}

inline void Tell(HWND parent, const std::wstring& title, const std::wstring& text) {
    Ask(parent, title, text, { { IDOK, L"Cerrar" } }, IDOK);
}

// ---------------------------------------------------------------------------------------------
// Windows cannot replace or delete an exe while it is open
// ---------------------------------------------------------------------------------------------
inline std::vector<DWORD> OpenCopies() {
    std::vector<DWORD> pids;
    const std::wstring exe = InstalledExe();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
        if (pe.th32ProcessID == GetCurrentProcessId() || _wcsicmp(pe.szExeFile, PACHIRI_APP_ID L".exe") != 0) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (!p) continue;
        std::vector<wchar_t> path(32768);
        DWORD n = (DWORD)path.size();
        if (QueryFullProcessImageNameW(p, 0, path.data(), &n) && SameFile(std::wstring(path.data(), n), exe)) {
            pids.push_back(pe.th32ProcessID);
        }
        CloseHandle(p);
    }
    CloseHandle(snap);
    return pids;
}

// Asks before closing anything. Returns false if a copy stays open.
inline bool CloseOpenCopies(HWND parent, bool silent, const std::wstring& reason) {
    std::vector<DWORD> pids = OpenCopies();
    if (pids.empty()) return true;
    if (silent) return false;
    if (Ask(parent, L"Pachiri está abierto", reason, { { 100, L"Cerrarlo y seguir" }, { IDCANCEL, L"Cancelar" } }, 100) != 100) {
        return false;
    }
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        const auto& list = *reinterpret_cast<const std::vector<DWORD>*>(lp);
        DWORD pid = 0;
        wchar_t cls[32]{};
        GetWindowThreadProcessId(h, &pid);
        if (std::find(list.begin(), list.end(), pid) != list.end() && GetClassNameW(h, cls, 32) &&
            wcscmp(cls, L"PachiriWindow") == 0) {
            PostMessageW(h, WM_CLOSE, 0, 0); // the same as pressing its X: it saves its settings
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&pids));
    for (int i = 0; i < 80 && !OpenCopies().empty(); ++i) Sleep(100);
    if (OpenCopies().empty()) return true;
    Tell(parent, L"Pachiri sigue abierto", L"Ciérralo y vuelve a intentarlo.");
    return false;
}

// ---------------------------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------------------------

// Copies the contents and the date. CopyFile would also copy the mark Windows puts on downloads, and the installed
// copy would go on being treated as one.
inline DWORD CopyContents(const std::wstring& src, const std::wstring& dst) {
    HANDLE in = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (in == INVALID_HANDLE_VALUE) return GetLastError();
    HANDLE out = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        CloseHandle(in);
        return e;
    }
    DWORD err = ERROR_SUCCESS;
    std::vector<BYTE> buf(1 << 20);
    for (;;) {
        DWORD got = 0, put = 0;
        if (!ReadFile(in, buf.data(), (DWORD)buf.size(), &got, nullptr)) { err = GetLastError(); break; }
        if (got == 0) break;
        if (!WriteFile(out, buf.data(), got, &put, nullptr) || put != got) {
            err = GetLastError();
            if (err == ERROR_SUCCESS) err = ERROR_DISK_FULL;
            break;
        }
    }
    FILETIME written{};
    if (err == ERROR_SUCCESS && GetFileTime(in, nullptr, nullptr, &written)) SetFileTime(out, nullptr, nullptr, &written);
    CloseHandle(in);
    if (!CloseHandle(out) && err == ERROR_SUCCESS) err = GetLastError();
    if (err != ERROR_SUCCESS) DeleteFileW(dst.c_str());
    return err;
}

inline bool SizeAndDate(const std::wstring& path, ULONGLONG& size, ULONGLONG& date) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return false;
    size = ((ULONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    date = ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return true;
}

// An antivirus or the search indexer may hold a file for a moment right after it is written
template <typename F>
inline DWORD Patiently(F&& attempt) {
    DWORD err = ERROR_SUCCESS;
    for (int i = 0; i < 15; ++i) {
        if (attempt()) return ERROR_SUCCESS;
        err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION) break;
        Sleep(200);
    }
    return err;
}

inline void DeleteRetired(const std::wstring& dir) {
    for (const wchar_t* name : kRetired) {
        const std::wstring f = dir + L"\\" + name;
        if (!FileExists(f)) continue;
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(f.c_str());
    }
    for (const wchar_t* folder : kRetiredFolders) RemoveDirectoryW((dir + L"\\" + folder).c_str());
}

inline bool CopyProgram(std::wstring& error) {
    const std::wstring self = SelfExe(), from = FolderOf(self), to = InstallDir();
    struct Job { std::wstring src, dst; bool copied; };
    std::vector<Job> jobs{ { self, InstalledExe(), false } };
    for (const Companion& c : kCompanions) {
        const std::wstring src = from + L"\\" + c.name;
        if (FileExists(src)) jobs.push_back({ src, to + L"\\" + c.name, false });
        else if (c.required) {
            error = std::wstring(L"Falta ") + c.name + L" junto a Pachiri.exe. Descomprime todo el zip y ábrelo desde ahí.";
            return false;
        }
    }
    CreateDirectoryW(to.c_str(), nullptr);
    for (const wchar_t* folder : kCompanionFolders) CreateDirectoryW((to + L"\\" + folder).c_str(), nullptr);

    // First everything is copied under another name and then swapped, so a full disk never leaves half an update.
    // The video engine weighs over 40 MB: it is copied only when it is a different one.
    DWORD err = ERROR_SUCCESS;
    std::wstring failed;
    for (size_t i = 0; i < jobs.size() && err == ERROR_SUCCESS; ++i) {
        Job& j = jobs[i];
        ULONGLONG s1 = 0, d1 = 0, s2 = 0, d2 = 0;
        if (SameFile(j.src, j.dst)) continue; // repairing from the installed copy
        if (i > 0 && SizeAndDate(j.src, s1, d1) && SizeAndDate(j.dst, s2, d2) && s1 == s2 && d1 == d2) continue;
        err = CopyContents(j.src, j.dst + L".nuevo");
        Trace("copiado un archivo");
        j.copied = err == ERROR_SUCCESS;
        if (err != ERROR_SUCCESS) failed = j.dst;
    }
    for (size_t i = 0; i < jobs.size() && err == ERROR_SUCCESS; ++i) {
        Job& j = jobs[i];
        if (!j.copied) continue;
        if (FileExists(j.dst)) SetFileAttributesW(j.dst.c_str(), FILE_ATTRIBUTE_NORMAL);
        err = Patiently([&] { return MoveFileExW((j.dst + L".nuevo").c_str(), j.dst.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE; });
        if (err != ERROR_SUCCESS) failed = j.dst;
        Trace("puesto en su sitio");
    }
    if (err == ERROR_SUCCESS) { DeleteRetired(to); return true; }
    for (const Job& j : jobs) DeleteFileW((j.dst + L".nuevo").c_str());
    error = L"No se pudo copiar " + failed.substr(failed.find_last_of(L'\\') + 1) + L": " + WindowsError(err) + L".";
    return false;
}

// ---------------------------------------------------------------------------------------------
// Registry and Start menu
// ---------------------------------------------------------------------------------------------
inline LSTATUS SetText(const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, value.c_str(),
                           (DWORD)((value.size() + 1) * sizeof(wchar_t)));
}

inline LSTATUS SetNumber(const std::wstring& key, const wchar_t* name, DWORD value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_DWORD, &value, sizeof(value));
}

// Never removes a key that somebody else is using
inline void DeleteKeyIfEmpty(const std::wstring& key) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    DWORD keys = 1, values = 1;
    LSTATUS r = RegQueryInfoKeyW(h, nullptr, nullptr, nullptr, &keys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(h);
    if (r == ERROR_SUCCESS && keys == 0 && values == 0) RegDeleteKeyW(HKEY_CURRENT_USER, key.c_str());
}

inline bool Register(std::wstring& error) {
    const std::wstring exe = InstalledExe(), icon = L"\"" + exe + L"\",0", open = L"\"" + exe + L"\" \"%1\"";
    LSTATUS r = ERROR_SUCCESS;
    auto text = [&](const std::wstring& key, const wchar_t* name, const std::wstring& value) {
        if (r == ERROR_SUCCESS) r = SetText(key, name, value);
    };
    auto number = [&](const std::wstring& key, const wchar_t* name, DWORD value) {
        if (r == ERROR_SUCCESS) r = SetNumber(key, name, value);
    };

    // The kinds of file: photos, videos and audio
    const std::wstring classes = L"Software\\Classes\\";
    for (const auto& kind : kProgIds) {
        const std::wstring key = classes + kind.id;
        text(key, nullptr, std::wstring(kind.name) + L" (" PACHIRI_APP_ID L")");
        text(key + L"\\DefaultIcon", nullptr, icon);
        text(key + L"\\shell\\open\\command", nullptr, open);
    }

    // "Abrir con" and Configuracion > Aplicaciones predeterminadas
    const std::wstring openWith = kOpenWithKey, caps = std::wstring(kAppKey) + L"\\Capabilities";
    text(openWith, L"FriendlyAppName", PACHIRI_APP_ID);
    text(openWith + L"\\shell\\open\\command", nullptr, open);
    text(caps, L"ApplicationName", PACHIRI_APP_ID);
    text(caps, L"ApplicationDescription", L"Visor de fotos y vídeos ligero y rápido.");
    text(caps, L"ApplicationIcon", exe + L",0");
    auto associate = [&](const wchar_t* ext, const wchar_t* progId) {
        text(openWith + L"\\SupportedTypes", ext, L"");
        text(caps + L"\\FileAssociations", ext, progId);
        text(classes + ext + L"\\OpenWithProgids", progId, L"");
    };
    ForEachType(associate);
    text(L"Software\\RegisteredApplications", PACHIRI_APP_ID, caps);

    // Configuracion > Aplicaciones > Aplicaciones instaladas
    ULONGLONG total = 0, size = 0, date = 0;
    if (SizeAndDate(exe, size, date)) total += size;
    for (const Companion& c : kCompanions) if (SizeAndDate(InstallDir() + L"\\" + c.name, size, date)) total += size;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t today[16]{};
    swprintf_s(today, L"%04u%02u%02u", now.wYear, now.wMonth, now.wDay);
    text(kUninstallKey, L"DisplayName", PACHIRI_APP_ID);
    text(kUninstallKey, L"DisplayVersion", PACHIRI_WIDE(PACHIRI_VERSION));
    text(kUninstallKey, L"DisplayIcon", exe + L",0");
    text(kUninstallKey, L"Publisher", L"DustHandler");
    text(kUninstallKey, L"URLInfoAbout", L"https://dusthandler.itch.io/pachiri");
    text(kUninstallKey, L"HelpLink", L"https://github.com/dusthandler/Pachiri");
    text(kUninstallKey, L"InstallLocation", InstallDir());
    text(kUninstallKey, L"InstallDate", today);
    text(kUninstallKey, L"UninstallString", L"\"" + exe + L"\" --desinstalar");
    text(kUninstallKey, L"QuietUninstallString", L"\"" + exe + L"\" --desinstalar --silencioso");
    number(kUninstallKey, L"EstimatedSize", (DWORD)(total / 1024));
    number(kUninstallKey, L"NoModify", 1);
    number(kUninstallKey, L"NoRepair", 1);

    if (r != ERROR_SUCCESS) error = L"No se pudo registrar Pachiri en Windows: " + WindowsError((DWORD)r) + L".";
    return r == ERROR_SUCCESS;
}

inline void Unregister() {
    const std::wstring classes = L"Software\\Classes\\";
    ForEachType([&](const wchar_t* ext, const wchar_t*) {
        const std::wstring key = classes + ext, list = key + L"\\OpenWithProgids";
        for (const auto& kind : kProgIds) RegDeleteKeyValueW(HKEY_CURRENT_USER, list.c_str(), kind.id);
        DeleteKeyIfEmpty(list);
        DeleteKeyIfEmpty(key);
    });
    for (const auto& kind : kProgIds) RegDeleteTreeW(HKEY_CURRENT_USER, (classes + kind.id).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, kOpenWithKey);
    RegDeleteTreeW(HKEY_CURRENT_USER, kAppKey);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", PACHIRI_APP_ID);
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey);
}

inline HRESULT CreateStartMenuLink() {
    const std::wstring link = StartMenuLink(), exe = InstalledExe();
    if (link.empty()) return E_FAIL;
    ComPtr<IShellLinkW> sl;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl));
    if (FAILED(hr)) return hr;
    sl->SetPath(exe.c_str());
    sl->SetWorkingDirectory(InstallDir().c_str());
    sl->SetIconLocation(exe.c_str(), 0);
    sl->SetDescription(L"Visor de fotos y vídeos ligero y rápido");
    ComPtr<IPersistFile> file;
    hr = sl.As(&file);
    return SUCCEEDED(hr) ? file->Save(link.c_str(), TRUE) : hr;
}

inline void TellExplorer() { SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr); }

// ---------------------------------------------------------------------------------------------
// Install and uninstall. Both expect COM to be initialized and no other installed copy open.
// ---------------------------------------------------------------------------------------------

// Where the exe ends up when it uninstalls itself (see Uninstall)
inline std::wstring TempFolder() { return FolderOf(InstallDir()) + L"\\Temp"; }

inline void DeleteOldLeftovers() {
    WIN32_FIND_DATAW f{};
    HANDLE h = FindFirstFileW((TempFolder() + L"\\" PACHIRI_APP_ID L"-*.tmp").c_str(), &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do DeleteFileW((TempFolder() + L"\\" + f.cFileName).c_str()); while (FindNextFileW(h, &f));
    FindClose(h);
}

inline bool Install(std::wstring& error) {
    if (InstallDir() == L".") { error = L"Windows no dice dónde está la carpeta de tu usuario (LOCALAPPDATA)."; return false; }
    Trace("empieza a instalar");
    if (!CopyProgram(error)) return false;
    Trace("archivos listos");
    if (!Register(error)) return false;
    Trace("registro listo");
    HRESULT hr = CreateStartMenuLink();
    Trace("menu Inicio listo");
    TellExplorer();
    DeleteOldLeftovers();
    Trace("Explorador avisado");
    if (FAILED(hr)) { error = L"No se pudo crear el acceso del menú Inicio: " + WindowsError((DWORD)hr) + L"."; return false; }
    return true;
}

inline bool Uninstall(std::wstring& error) {
    const std::wstring dir = InstallDir(), exe = InstalledExe();
    if (dir == L".") { error = L"Windows no dice dónde está la carpeta de tu usuario (LOCALAPPDATA)."; return false; }

    // The program goes first: if something keeps it from going, its entry in Configuracion stays to try again.
    if (FileExists(exe)) {
        SetFileAttributesW(exe.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (SameFile(SelfExe(), exe)) {
            // It is this very program. Windows does not delete an exe that is running, but it lets it be moved: it
            // ends up in the temporary folder, which Windows cleans on its own.
            CreateDirectoryW(TempFolder().c_str(), nullptr);
            const std::wstring to = TempFolder() + L"\\" PACHIRI_APP_ID L"-" + std::to_wstring(GetTickCount64()) + L".tmp";
            DWORD e = Patiently([&] { return MoveFileExW(exe.c_str(), to.c_str(), 0) != FALSE; });
            if (e != ERROR_SUCCESS) { error = L"No se pudo quitar Pachiri.exe: " + WindowsError(e) + L"."; return false; }
        } else {
            DWORD e = Patiently([&] { return DeleteFileW(exe.c_str()) != FALSE; });
            if (e != ERROR_SUCCESS) { error = L"No se pudo quitar Pachiri.exe: " + WindowsError(e) + L"."; return false; }
        }
    }

    // Only the files Pachiri put there, one by one. The folder goes only if nothing else is left in it.
    std::wstring wd(32768, L'\0');
    UINT n = GetSystemDirectoryW(wd.data(), (UINT)wd.size());
    if (n > 0 && n < wd.size()) SetCurrentDirectoryW(wd.c_str()); // a folder in use cannot be removed
    for (const Companion& c : kCompanions) {
        const std::wstring f = dir + L"\\" + c.name;
        if (!FileExists(f)) continue;
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        Patiently([&] { return DeleteFileW(f.c_str()) != FALSE; });
    }
    DeleteRetired(dir);
    DeleteFileW((dir + L"\\settings.ini").c_str());
    for (const wchar_t* folder : kCompanionFolders) RemoveDirectoryW((dir + L"\\" + folder).c_str());
    RemoveDirectoryW(dir.c_str());

    const std::wstring link = StartMenuLink();
    if (!link.empty()) DeleteFileW(link.c_str());
    Unregister();
    TellExplorer();
    return true;
}

inline bool LaunchInstalled(const std::wstring& args) {
    const std::wstring exe = InstalledExe(), dir = InstallDir();
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// ---------------------------------------------------------------------------------------------
// Default app: Windows only lets the user choose it, in Configuracion
// ---------------------------------------------------------------------------------------------
inline bool IsDefaultApp() {
    ComPtr<IApplicationAssociationRegistration> reg;
    if (FAILED(CoCreateInstance(CLSID_ApplicationAssociationRegistration, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&reg)))) return false;
    auto opens = [&](const wchar_t* ext, const wchar_t* progId) {
        PWSTR now = nullptr;
        bool mine = SUCCEEDED(reg->QueryCurrentDefault(ext, AT_FILEEXTENSION, AL_EFFECTIVE, &now)) && now &&
                    (_wcsicmp(now, progId) == 0 || _wcsicmp(now, L"Applications\\" PACHIRI_APP_ID L".exe") == 0);
        CoTaskMemFree(now);
        return mine;
    };
    return opens(L".jpg", kImageProgId) && opens(L".mp4", kVideoProgId);
}

inline void OpenDefaultAppsSettings(HWND parent) {
    // Windows 11 goes straight to Pachiri's page; Windows 10 ignores the name and opens the general one
    ShellExecuteW(parent, L"open", L"ms-settings:defaultapps?registeredAppUser=" PACHIRI_APP_ID, nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------------------------------------
// Command line: --instalar / --install and --desinstalar / --uninstall, optionally with --silencioso / --silent.
// Returns true if it was one of these; exitCode: 0 done, 1 failed, 2 cancelled or Pachiri was open.
// ---------------------------------------------------------------------------------------------
inline bool RunCommand(int argc, wchar_t** argv, int& exitCode) {
    auto is = [&](int i, const wchar_t* es, const wchar_t* en) {
        return _wcsicmp(argv[i], es) == 0 || _wcsicmp(argv[i], en) == 0;
    };
    if (argc < 2) return false;
    const bool install = is(1, L"--instalar", L"--install"), uninstall = is(1, L"--desinstalar", L"--uninstall");
    if (!install && !uninstall) return false;
    const bool silent = argc > 2 && is(2, L"--silencioso", L"--silent");

    Trace(install ? "--- instalar" : "--- desinstalar");
    exitCode = 2;
    std::wstring error;
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (install) {
        if (CloseOpenCopies(nullptr, silent, L"Para instalar esta versión hay que cerrar las ventanas que tenga abiertas.")) {
            exitCode = Install(error) ? 0 : 1;
            if (!silent) {
                if (exitCode == 0) Tell(nullptr, L"Pachiri " PACHIRI_WIDE(PACHIRI_VERSION) L" está instalado", L"Lo tienes en el menú Inicio.");
                else Tell(nullptr, L"No se ha podido instalar Pachiri", error);
            }
        }
    } else {
        const bool sure = silent || Ask(nullptr, L"¿Desinstalar Pachiri?",
            L"Se quitan el programa y sus ajustes. Tus fotos y vídeos no se tocan.",
            { { 100, L"Desinstalar" }, { IDCANCEL, L"Cancelar" } }, 100) == 100;
        if (sure && CloseOpenCopies(nullptr, silent, L"Para desinstalarlo hay que cerrar las ventanas que tenga abiertas.")) {
            exitCode = Uninstall(error) ? 0 : 1;
            if (!silent) {
                if (exitCode == 0) Tell(nullptr, L"Pachiri se ha desinstalado",
                    L"Si lo usabas para abrir tus fotos y vídeos, Windows te preguntará con qué programa abrirlos.");
                else Tell(nullptr, L"No se ha podido desinstalar Pachiri", error);
            }
        }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    Trace("fin");
    return true;
}

} // namespace pachiri_setup
