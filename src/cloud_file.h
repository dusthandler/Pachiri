#pragma once

// Files that Windows shows in a folder but that are not in this PC: the ones of OneDrive, iCloud, Dropbox... that are
// only in the cloud, and the ones of the phone that the Explorer shows with «Enlace Móvil» (C:\Users\...\CrossDevice).
// Windows brings them when somebody reads them, and that can take a while, or fail.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlwapi.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

namespace pachiri_cloud {

inline bool IsAway(DWORD attributes) {
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS)) != 0;
}
inline bool IsAway(const std::wstring& path) { return IsAway(GetFileAttributesW(path.c_str())); }

inline constexpr const wchar_t* kPhone = L"tu móvil";

// Where that file is, to be said after "de": "tu móvil", "OneDrive", "la nube"
inline std::wstring Place(const std::wstring& path) {
    if (StrStrIW(path.c_str(), L"\\CrossDevice\\")) return kPhone;
    // Windows knows which program keeps that folder up to date
    std::wstring name;
    if (HMODULE dll = LoadLibraryExW(L"cldapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        struct { DWORD status; WCHAR name[256], version[256]; } provider{}; // CF_SYNC_ROOT_PROVIDER_INFO
        constexpr int kProviderInfo = 2;                                    // CF_SYNC_ROOT_INFO_PROVIDER
        using InfoFn = HRESULT(WINAPI*)(LPCWSTR, int, PVOID, DWORD, DWORD*);
        const auto info = reinterpret_cast<InfoFn>(reinterpret_cast<void*>(GetProcAddress(dll, "CfGetSyncRootInfoByPath")));
        DWORD size = 0;
        if (info && SUCCEEDED(info(path.c_str(), kProviderInfo, &provider, sizeof(provider), &size))) name = provider.name;
        FreeLibrary(dll);
    }
    static constexpr struct { const wchar_t* part; const wchar_t* shown; } known[] = {
        { L"OneDrive", L"OneDrive" }, { L"iCloud", L"iCloud" }, { L"Dropbox", L"Dropbox" }, { L"Google", L"Google Drive" },
        { L"CrossDevice", kPhone }, { L"Phone", kPhone },
    };
    for (const auto& k : known) if (StrStrIW(name.c_str(), k.part)) return k.shown;
    const bool readable = !name.empty() && name.size() <= 24 && name.find_first_of(L"{}_!|\\/") == std::wstring::npos;
    return readable ? name : L"la nube";
}

// What to check when it does not arrive
inline std::wstring Advice(const std::wstring& place) {
    return place == kPhone ? L"Comprueba que el móvil esté encendido, desbloqueado y conectado al PC."
                           : L"Comprueba que tengas internet.";
}

inline std::wstring WhyNot(DWORD error, const std::wstring& place) {
    const std::wstring cannot = L"No se ha podido traer de " + place + L". ";
    switch (error) {
        case ERROR_CLOUD_FILE_PROVIDER_NOT_RUNNING:
        case ERROR_CLOUD_FILE_PROVIDER_TERMINATED:
            if (place == kPhone) return cannot + Advice(place);
            return cannot + (place == L"la nube" ? L"El programa que sincroniza esta carpeta" : place) + L" no está abierto en este PC.";
        case ERROR_CLOUD_FILE_AUTHENTICATION_FAILED:
            return cannot + L"Hay que volver a iniciar sesión en " + (place == L"la nube" ? L"el programa que la sincroniza" : place) + L".";
        case ERROR_CLOUD_FILE_INSUFFICIENT_RESOURCES:
        case ERROR_DISK_FULL:
            return cannot + L"Puede que no quede sitio en el disco.";
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
            return L"Este archivo ya no está.";
        default:
            return cannot + Advice(place);
    }
}

// How much of the file is already in this PC, in %. While Windows brings it, this grows little by little; reading it
// does not say anything until a whole piece, which can be all of it, has arrived
inline int OnDisk(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    DWORD high = 0;
    SetLastError(NO_ERROR);
    const DWORD low = GetCompressedFileSizeW(path.c_str(), &high);
    if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return 0;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return 0;
    const ULONGLONG size = ((ULONGLONG)d.nFileSizeHigh << 32) | d.nFileSizeLow, here = ((ULONGLONG)high << 32) | low;
    return size ? (int)((std::min)(size, here) * 100 / size) : 0;
}

// Reads the whole file, which is what makes Windows bring it. Returns 0, or the error
inline DWORD Bring(const std::wstring& path, const std::atomic<bool>& cancel, std::atomic<int>& percent) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError();
    LARGE_INTEGER size{};
    DWORD error = GetFileSizeEx(h, &size) ? ERROR_SUCCESS : GetLastError();
    std::vector<BYTE> buf(512 * 1024);
    LONGLONG done = 0;
    while (error == ERROR_SUCCESS && done < size.QuadPart) {
        DWORD got = 0;
        if (cancel) error = ERROR_CANCELLED;
        else if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr)) error = GetLastError();
        else if (got == 0) break;
        done += got;
        if (size.QuadPart > 0) percent = (int)(done * 100 / size.QuadPart);
    }
    CloseHandle(h);
    return error;
}

} // namespace pachiri_cloud
