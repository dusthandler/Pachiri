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

#include "image_loader.h"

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

// "5,6": without zeros at the end, and with the comma of Spanish
inline std::wstring FormatNumber(double v, int decimals) {
    wchar_t buf[64]{};
    swprintf_s(buf, L"%.*f", decimals, v);
    std::wstring s = buf;
    if (decimals > 0) {
        while (!s.empty() && s.back() == L'0') s.pop_back();
        if (!s.empty() && s.back() == L'.') s.pop_back();
    }
    std::replace(s.begin(), s.end(), L'.', L',');
    return s;
}

// What the camera wrote in a RAW. Windows does not know how to read every brand; LibRaw does
inline void AddShotDetails(const pachiri_raw::Info& d, std::vector<PropSection>& sections) {
    auto text = [](const std::string& s) {
        std::wstring w((size_t)MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
        return w;
    };
    auto add = [](PropSection& sec, const wchar_t* label, const std::wstring& value) { if (!value.empty()) sec.rows.push_back({ label, value }); };

    PropSection camera{ L"CÁMARA", {} };
    add(camera, L"Fabricante", text(d.make));
    add(camera, L"Modelo", text(d.model));
    add(camera, L"Objetivo", text(d.lens));
    if (d.aperture > 0) add(camera, L"Punto F", L"f/" + FormatNumber(d.aperture, 1));
    if (d.shutter > 0) add(camera, L"Exposición", d.shutter < 0.5 ? L"1/" + FormatNumber(std::round(1.0 / d.shutter), 0) + L" s" : FormatNumber(d.shutter, 1) + L" s");
    if (d.iso > 0) add(camera, L"Velocidad ISO", L"ISO " + FormatNumber(d.iso, 0));
    if (d.focal > 0) add(camera, L"Distancia focal", FormatNumber(d.focal, 1) + L" mm");
    if (d.focal35 > 0) add(camera, L"Focal 35 mm", std::to_wstring(d.focal35) + L" mm");

    PropSection origin{ L"ORIGEN Y DESCRIPCIÓN", {} };
    add(origin, L"Título", text(d.description));
    add(origin, L"Autores", text(d.artist));
    std::tm t{};
    wchar_t date[64]{};
    if (d.taken > 0 && localtime_s(&t, &d.taken) == 0 && wcsftime(date, 64, L"%d/%m/%Y %H:%M", &t)) add(origin, L"Fecha captura", date);
    add(origin, L"Programa", text(d.software));

    PropSection place{ L"GPS", {} };
    if (d.hasGps) {
        add(place, L"Latitud", FormatNumber(std::fabs(d.latitude), 6) + (d.latitude < 0 ? L"° S" : L"° N"));
        add(place, L"Longitud", FormatNumber(std::fabs(d.longitude), 6) + (d.longitude < 0 ? L"° W" : L"° E"));
        if (d.hasAltitude) add(place, L"Altitud", FormatNumber(d.altitude, 0) + L" m");
    }
    for (PropSection* s : { &camera, &origin, &place }) if (!s->rows.empty()) sections.push_back(std::move(*s));
}

inline std::vector<PropSection> LoadImageDetails(const LoadedImage& img, UINT dispW, UINT dispH) {
    const std::wstring& filePath = img.path;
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
        if (img.isAnimated && img.frames.size() > 1) {
            sec.rows.push_back({ L"Animación", std::to_wstring(img.frames.size()) + L" fotogramas" });
        }
        if (img.raw) sec.rows.push_back({ L"Mostrando", img.developed ? L"El RAW revelado" : L"El JPG de la cámara" });
        else {
            addIfPresent(sec, L"Resolución horizontal", PKEY_Image_HorizontalResolution);
            addIfPresent(sec, L"Resolución vertical",   PKEY_Image_VerticalResolution);
            addIfPresent(sec, L"Profundidad en bits",   PKEY_Image_BitDepth);
            addWithFallback(sec, L"Compresión",         PKEY_Image_CompressionText, PKEY_Image_Compression);
            addIfPresent(sec, L"Espacio de color",      PKEY_Image_ColorSpace);
            addWithFallback(sec, L"Orientación",        PKEY_Photo_OrientationText, PKEY_Photo_Orientation);
            addIfPresent(sec, L"Unidad resolución",     PKEY_Image_ResolutionUnit);
        }
        if (!sec.rows.empty()) sections.push_back(std::move(sec));
    }

    if (img.raw) AddShotDetails(*img.raw, sections);
    else {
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
    }

    // 5. ARCHIVO
    {
        PropSection sec{ L"ARCHIVO", {} };
        std::filesystem::path p(filePath);
        sec.rows.push_back({ L"Nombre", p.filename().wstring() });
        if (img.raw) {
            std::wstring ext = p.extension().wstring().substr(1);
            for (wchar_t& c : ext) c = (wchar_t)towupper(c);
            sec.rows.push_back({ L"Tipo", L"Foto RAW (" + ext + L")" });
        } else addIfPresent(sec, L"Tipo", PKEY_ItemTypeText);
        sec.rows.push_back({ L"Tamaño", FormatBytesHuman(img.fileSize) });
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
