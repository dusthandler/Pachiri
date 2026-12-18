#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shobjidl.h>
#include <propsys.h>
#include <propkey.h>
#include <wrl/client.h>

#include <string>
#include <vector>
#include <sstream>
#include <iomanip>
#include <filesystem>

#pragma comment(lib, "propsys.lib")

using Microsoft::WRL::ComPtr;

struct PropRow {
    std::wstring label;
    std::wstring value;
};

struct PropSection {
    std::wstring title;
    std::vector<PropRow> rows;
};

inline std::wstring FormatPropValue(IPropertyStore* store, const PROPERTYKEY& key) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (FAILED(store->GetValue(key, &pv)) || pv.vt == VT_EMPTY || pv.vt == VT_NULL) {
        PropVariantClear(&pv);
        return L"";
    }
    PWSTR formatted = nullptr;
    std::wstring out;
    if (SUCCEEDED(PSFormatForDisplayAlloc(key, pv, PDFF_DEFAULT, &formatted)) && formatted) {
        out = formatted;
        CoTaskMemFree(formatted);
    }
    PropVariantClear(&pv);
    // Trim leading/trailing whitespace and invisible directional markers (LRM/RLM) that Windows adds to dimensions
    std::wstring cleaned;
    cleaned.reserve(out.size());
    for (wchar_t c : out) {
        if (c == 0x200E || c == 0x200F || c == 0x202A || c == 0x202B || c == 0x202C) continue;
        cleaned.push_back(c);
    }
    while (!cleaned.empty() && iswspace(cleaned.front())) cleaned.erase(cleaned.begin());
    while (!cleaned.empty() && iswspace(cleaned.back())) cleaned.pop_back();
    return cleaned;
}

inline std::wstring FormatBytesHuman(uint64_t bytes) {
    std::wstringstream ss;
    if (bytes >= 1024ULL * 1024ULL) {
        ss << std::fixed << std::setprecision(2) << (bytes / (1024.0 * 1024.0)) << L" MB (" << bytes << L" bytes)";
    } else if (bytes >= 1024ULL) {
        ss << std::fixed << std::setprecision(1) << (bytes / 1024.0) << L" KB (" << bytes << L" bytes)";
    } else {
        ss << bytes << L" bytes";
    }
    return ss.str();
}

inline std::vector<PropSection> LoadImageDetails(
    const std::wstring& filePath,
    UINT dispW, UINT dispH,
    uint64_t fileSize,
    bool isAnimated,
    size_t frameCount
) {
    std::vector<PropSection> sections;
    if (filePath.empty()) return sections;

    ComPtr<IPropertyStore> store;
    SHGetPropertyStoreFromParsingName(
        filePath.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(&store));

    auto addIfPresent = [&](PropSection& sec, const wchar_t* label, const PROPERTYKEY& key) {
        if (!store) return;
        std::wstring val = FormatPropValue(store.Get(), key);
        if (!val.empty()) {
            sec.rows.push_back({ label, val });
        }
    };

    auto addWithFallback = [&](PropSection& sec, const wchar_t* label, const PROPERTYKEY& primary, const PROPERTYKEY& fallback) {
        if (!store) return;
        std::wstring val = FormatPropValue(store.Get(), primary);
        if (val.empty()) val = FormatPropValue(store.Get(), fallback);
        if (!val.empty()) {
            sec.rows.push_back({ label, val });
        }
    };

    // 1. IMAGEN
    {
        PropSection sec{ L"IMAGEN", {} };
        sec.rows.push_back({ L"Dimensiones", std::to_wstring(dispW) + L" × " + std::to_wstring(dispH) + L" px" });
        if (isAnimated && frameCount > 1) {
            sec.rows.push_back({ L"Animación", std::to_wstring(frameCount) + L" fotogramas" });
        }
        addIfPresent(sec, L"Resolución horizontal", PKEY_Image_HorizontalResolution);
        addIfPresent(sec, L"Resolución vertical",   PKEY_Image_VerticalResolution);
        addIfPresent(sec, L"Profundidad en bits",   PKEY_Image_BitDepth);
        addWithFallback(sec, L"Compresión",         PKEY_Image_CompressionText, PKEY_Image_Compression);
        addIfPresent(sec, L"Espacio de color",      PKEY_Image_ColorSpace);
        addWithFallback(sec, L"Orientación",        PKEY_Photo_OrientationText, PKEY_Photo_Orientation);
        addIfPresent(sec, L"Unidad resolución",     PKEY_Image_ResolutionUnit);
        if (!sec.rows.empty()) sections.push_back(std::move(sec));
    }

    // 2. CÁMARA (EXIF)
    {
        PropSection sec{ L"CÁMARA", {} };
        addIfPresent(sec, L"Fabricante",            PKEY_Photo_CameraManufacturer);
        addIfPresent(sec, L"Modelo",                PKEY_Photo_CameraModel);
        addIfPresent(sec, L"Punto F",               PKEY_Photo_FNumber);
        addIfPresent(sec, L"Exposición",            PKEY_Photo_ExposureTime);
        addIfPresent(sec, L"Velocidad ISO",         PKEY_Photo_ISOSpeed);
        addIfPresent(sec, L"Comp. exposición",      PKEY_Photo_ExposureBias);
        addIfPresent(sec, L"Distancia focal",       PKEY_Photo_FocalLength);
        addIfPresent(sec, L"Focal 35 mm",           PKEY_Photo_FocalLengthInFilm);
        addIfPresent(sec, L"Apertura máx.",         PKEY_Photo_MaxAperture);
        addIfPresent(sec, L"Modo medición",         PKEY_Photo_MeteringMode);
        addWithFallback(sec, L"Modo de flash",      PKEY_Photo_FlashText, PKEY_Photo_Flash);
        addWithFallback(sec, L"Balance blancos",    PKEY_Photo_WhiteBalanceText, PKEY_Photo_WhiteBalance);
        addIfPresent(sec, L"Fuente de luz",         PKEY_Photo_LightSource);
        addWithFallback(sec, L"Programa exp.",      PKEY_Photo_ExposureProgramText, PKEY_Photo_ExposureProgram);
        addWithFallback(sec, L"Contraste",          PKEY_Photo_ContrastText, PKEY_Photo_Contrast);
        addWithFallback(sec, L"Saturación",         PKEY_Photo_SaturationText, PKEY_Photo_Saturation);
        addWithFallback(sec, L"Nitidez",            PKEY_Photo_SharpnessText, PKEY_Photo_Sharpness);
        addIfPresent(sec, L"Zoom digital",          PKEY_Photo_DigitalZoom);
        addIfPresent(sec, L"Versión EXIF",          PKEY_Photo_EXIFVersion);
        if (!sec.rows.empty()) sections.push_back(std::move(sec));
    }

    // 3. ORIGEN Y DESCRIPCIÓN
    {
        PropSection sec{ L"ORIGEN Y DESCRIPCIÓN", {} };
        addIfPresent(sec, L"Título",          PKEY_Title);
        addIfPresent(sec, L"Asunto",          PKEY_Subject);
        addIfPresent(sec, L"Clasificación",   PKEY_Rating);
        addIfPresent(sec, L"Etiquetas",       PKEY_Keywords);
        addIfPresent(sec, L"Comentarios",     PKEY_Comment);
        addIfPresent(sec, L"Autores",         PKEY_Author);
        addIfPresent(sec, L"Fecha captura",   PKEY_Photo_DateTaken);
        addIfPresent(sec, L"Programa",        PKEY_ApplicationName);
        addIfPresent(sec, L"Copyright",       PKEY_Copyright);
        if (!sec.rows.empty()) sections.push_back(std::move(sec));
    }

    // 4. GPS
    {
        PropSection sec{ L"GPS", {} };
        addIfPresent(sec, L"Latitud",  PKEY_GPS_LatitudeDecimal);
        addIfPresent(sec, L"Longitud", PKEY_GPS_LongitudeDecimal);
        addIfPresent(sec, L"Altitud",  PKEY_GPS_Altitude);
        if (!sec.rows.empty()) sections.push_back(std::move(sec));
    }

    // 5. ARCHIVO
    {
        PropSection sec{ L"ARCHIVO", {} };
        std::filesystem::path p(filePath);
        sec.rows.push_back({ L"Nombre", p.filename().wstring() });
        addIfPresent(sec, L"Tipo", PKEY_ItemTypeText);
        sec.rows.push_back({ L"Tamaño", FormatBytesHuman(fileSize) });
        addIfPresent(sec, L"Fecha creación",     PKEY_DateCreated);
        addIfPresent(sec, L"Fecha modificación", PKEY_DateModified);
        addIfPresent(sec, L"Último acceso",      PKEY_DateAccessed);
        addIfPresent(sec, L"Atributos",          PKEY_FileAttributes);
        addIfPresent(sec, L"Propietario",        PKEY_FileOwner);
        sec.rows.push_back({ L"Carpeta", p.parent_path().wstring() });
        sections.push_back(std::move(sec));
    }

    return sections;
}

inline std::wstring SerializeDetailsToText(const std::vector<PropSection>& sections) {
    std::wstringstream ss;
    for (size_t s = 0; s < sections.size(); ++s) {
        if (s > 0) ss << L"\r\n";
        ss << L"[" << sections[s].title << L"]\r\n";
        for (const auto& r : sections[s].rows) {
            ss << r.label << L": " << r.value << L"\r\n";
        }
    }
    return ss.str();
}
