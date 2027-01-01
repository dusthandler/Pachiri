#pragma once

// Windows opens HEIC, AVIF and WebP photos through extensions of the Microsoft Store, and not every PC has them. When
// one of those photos does not open, this says which one is missing and takes the user to it.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "../shared/raw_files.h"

namespace pachiri_codecs {

struct Extension {
    const wchar_t* name;
    const wchar_t* cost;
    const wchar_t* product;      // in the Store
    const wchar_t* families[2];  // any of these packages is good
};

inline constexpr Extension kHeif{ L"HEIF", L"gratis", L"9PMMSR1CGPWG", { L"Microsoft.HEIFImageExtension_8wekyb3d8bbwe", nullptr } };
// The second one is the same, already paid for by the maker of the PC
inline constexpr Extension kHevc{ L"HEVC", L"de pago, alrededor de 1 €", L"9NMZLZ57R3T7",
                                  { L"Microsoft.HEVCVideoExtensions_8wekyb3d8bbwe", L"Microsoft.HEVCVideoExtension_8wekyb3d8bbwe" } };
inline constexpr Extension kAv1{ L"AV1", L"gratis", L"9MVZQVXJBQ9V", { L"Microsoft.AV1VideoExtension_8wekyb3d8bbwe", nullptr } };
inline constexpr Extension kWebp{ L"WebP", L"gratis", L"9PG2DK419DRG", { L"Microsoft.WebpImageExtension_8wekyb3d8bbwe", nullptr } };

inline bool Installed(const Extension& e) {
    using PackagesFn = LONG(WINAPI*)(PCWSTR, UINT32*, PWSTR*, UINT32*, WCHAR*);
    static const auto packages = reinterpret_cast<PackagesFn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetPackagesByPackageFamily")));
    if (!packages) return false;
    return std::any_of(std::begin(e.families), std::end(e.families), [](const wchar_t* family) {
        UINT32 count = 0, chars = 0;
        if (!family) return false;
        const LONG r = packages(family, &count, nullptr, &chars, nullptr);
        return (r == ERROR_SUCCESS || r == ERROR_INSUFFICIENT_BUFFER) && count > 0;
    });
}

// HEIC and AVIF are the same container, with the picture compressed as HEVC or as AV1. It is said near the beginning
inline const Extension& HeifCodec(const std::wstring& path) {
    const bool avif = pachiri_raw::LowerExtension(path) == ".avif";
    std::vector<char> head(64 * 1024);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD got = 0;
    if (h != INVALID_HANDLE_VALUE) {
        if (!ReadFile(h, head.data(), (DWORD)head.size(), &got, nullptr)) got = 0;
        CloseHandle(h);
    }
    auto has = [&](const char* tag) { return std::search(head.begin(), head.begin() + got, tag, tag + 4) != head.begin() + got; };
    if (has("av1C") || has("av01")) return kAv1;
    if (has("hvcC") || has("hvc1")) return kHevc;
    return avif ? kAv1 : kHevc;
}

// What this photo needs and is not installed
inline std::vector<const Extension*> Missing(const std::wstring& path) {
    std::vector<const Extension*> needed;
    const std::string ext = pachiri_raw::LowerExtension(path);
    if (ext == ".webp") needed = { &kWebp };
    else if (ext == ".heic" || ext == ".heif" || ext == ".avif") needed = { &kHeif, &HeifCodec(path) };
    needed.erase(std::remove_if(needed.begin(), needed.end(), [](const Extension* e) { return Installed(*e); }), needed.end());
    return needed;
}

inline std::wstring Explain(const std::vector<const Extension*>& missing) {
    auto one = [](const Extension& e) { return std::wstring(L"«") + e.name + L"» (" + e.cost + L")"; };
    if (missing.size() == 1) return L"A Windows le falta la extensión " + one(*missing[0]) + L" para abrir este tipo de foto.";
    return L"A Windows le faltan dos extensiones para abrir este tipo de foto: " + one(*missing[0]) + L" y " + one(*missing[1]) + L".";
}

inline void OpenStore(HWND parent, const std::wstring& product) {
    const std::wstring app = L"ms-windows-store://pdp/?ProductId=" + product;
    if ((INT_PTR)ShellExecuteW(parent, L"open", app.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32) return;
    const std::wstring web = L"https://apps.microsoft.com/detail/" + product; // a Windows without the Store
    ShellExecuteW(parent, L"open", web.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace pachiri_codecs
