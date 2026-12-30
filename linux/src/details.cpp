#include "details.h"

#include <libexif/exif-data.h>
#include <libheif/heif.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

std::string Num(double v, int decimals) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    std::string s = buf;
    if (decimals > 0) { // trim zeros, Spanish decimal comma
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    for (auto& c : s) if (c == '.') c = ',';
    return s;
}

struct Exif {
    ExifData* d = nullptr;
    ExifByteOrder order = EXIF_BYTE_ORDER_INTEL;
    ExifEntry* Get(ExifTag t, ExifIfd ifd = EXIF_IFD_COUNT) const {
        if (!d) return nullptr;
        if (ifd != EXIF_IFD_COUNT) return exif_content_get_entry(d->ifd[ifd], t);
        return exif_data_get_entry(d, t);
    }
    bool Rational(ExifTag t, double& v, int i = 0, ExifIfd ifd = EXIF_IFD_COUNT) const {
        ExifEntry* e = Get(t, ifd);
        if (!e || (int)e->components <= i) return false;
        if (e->format == EXIF_FORMAT_RATIONAL) {
            ExifRational r = exif_get_rational(e->data + i * 8, order);
            if (!r.denominator) return false;
            v = (double)r.numerator / r.denominator;
            return true;
        }
        if (e->format == EXIF_FORMAT_SRATIONAL) {
            ExifSRational r = exif_get_srational(e->data + i * 8, order);
            if (!r.denominator) return false;
            v = (double)r.numerator / r.denominator;
            return true;
        }
        return false;
    }
    bool Int(ExifTag t, long& v, ExifIfd ifd = EXIF_IFD_COUNT) const {
        ExifEntry* e = Get(t, ifd);
        if (!e || !e->components) return false;
        switch (e->format) {
        case EXIF_FORMAT_SHORT: v = exif_get_short(e->data, order); return true;
        case EXIF_FORMAT_SSHORT: v = exif_get_sshort(e->data, order); return true;
        case EXIF_FORMAT_LONG: v = (long)exif_get_long(e->data, order); return true;
        case EXIF_FORMAT_SLONG: v = exif_get_slong(e->data, order); return true;
        case EXIF_FORMAT_BYTE: v = e->data[0]; return true;
        default: return false;
        }
    }
    std::string Str(ExifTag t, ExifIfd ifd = EXIF_IFD_COUNT) const {
        ExifEntry* e = Get(t, ifd);
        if (!e || e->format != EXIF_FORMAT_ASCII || !e->size) return "";
        std::string s((const char*)e->data, strnlen((const char*)e->data, e->size));
        while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
        return s;
    }
};

std::string ExifDate(const std::string& s) { // "2024:05:01 12:30:00" -> "01/05/2024 12:30"
    int Y, M, D, h, m, sec;
    if (sscanf(s.c_str(), "%d:%d:%d %d:%d:%d", &Y, &M, &D, &h, &m, &sec) == 6 && Y > 0) {
        char buf[64];
        snprintf(buf, sizeof(buf), "%02d/%02d/%04d %02d:%02d", D, M, Y, h, m);
        return buf;
    }
    return s;
}

std::string FileDate(time_t t) {
    struct tm lt{};
    localtime_r(&t, &lt);
    char buf[64];
    strftime(buf, sizeof(buf), "%d/%m/%Y %H:%M", &lt);
    return buf;
}

ExifData* LoadHeifExif(const std::string& path) {
    heif_context* ctx = heif_context_alloc();
    ExifData* ed = nullptr;
    if (heif_context_read_from_file(ctx, path.c_str(), nullptr).code == heif_error_Ok) {
        heif_image_handle* h = nullptr;
        heif_context_get_primary_image_handle(ctx, &h);
        if (h) {
            heif_item_id id;
            if (heif_image_handle_get_list_of_metadata_block_IDs(h, "Exif", &id, 1) == 1) {
                size_t n = heif_image_handle_get_metadata_size(h, id);
                std::vector<uint8_t> buf(n);
                if (n > 4 && heif_image_handle_get_metadata(h, id, buf.data()).code == heif_error_Ok) {
                    uint32_t skip = ((uint32_t)buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3];
                    if (4 + (size_t)skip < n) {
                        std::vector<uint8_t> ex = { 'E', 'x', 'i', 'f', 0, 0 };
                        ex.insert(ex.end(), buf.begin() + 4 + skip, buf.end());
                        ed = exif_data_new_from_data(ex.data(), (unsigned)ex.size());
                    }
                }
            }
            heif_image_handle_release(h);
        }
    }
    heif_context_free(ctx);
    return ed;
}

const char* TypeName(const std::string& fmt) {
    if (fmt == "JPEG") return "Imagen JPEG";
    if (fmt == "PNG") return "Imagen PNG";
    if (fmt == "WebP") return "Imagen WebP";
    if (fmt == "GIF") return "Imagen GIF";
    if (fmt == "TIFF") return "Imagen TIFF";
    if (fmt == "HEIC") return "Imagen HEIC";
    if (fmt == "AVIF") return "Imagen AVIF";
    if (fmt == "BMP") return "Mapa de bits (BMP)";
    if (fmt == "ICO") return "Icono (ICO)";
    return "Imagen";
}

} // namespace

std::string FormatBytes(unsigned long long n) {
    if (n < 1024) return std::to_string(n) + " bytes";
    double v = (double)n;
    const char* units[] = { "KB", "MB", "GB", "TB" };
    int u = -1;
    while (v >= 1024.0 && u < 3) { v /= 1024.0; ++u; }
    return Num(v, v < 10 ? 2 : (v < 100 ? 1 : 0)) + " " + units[u] + " (" + Num((double)n, 0) + " bytes)";
}

std::vector<PropSection> LoadImageDetails(const std::string& path, const DecodedImage& img, int dispW, int dispH) {
    const std::string& format = img.format;
    const int frameCount = (int)img.frames.size(), pageCount = img.pageCount;
    std::vector<PropSection> sections;
    Exif ex;
    if (img.raw) {
        // LibRaw has already read the data of the shot, each brand's in its way: here they come as in any other photo
        const std::vector<uint8_t> block = pachiri_raw::ExifBlock(*img.raw, dispW, dispH, 1);
        ex.d = exif_data_new_from_data(block.data(), (unsigned)block.size());
    } else if (format == "JPEG" || format == "TIFF") ex.d = exif_data_new_from_file(path.c_str());
    else if (format == "HEIC" || format == "AVIF") ex.d = LoadHeifExif(path);
    if (ex.d) ex.order = exif_data_get_byte_order(ex.d);
    double r = 0;
    long l = 0;

    // 1. IMAGEN
    {
        PropSection s{ "IMAGEN", {} };
        s.rows.push_back({ "Dimensiones", std::to_string(dispW) + " × " + std::to_string(dispH) + " px" });
        double mp = (double)dispW * dispH / 1e6;
        if (mp >= 0.1) s.rows.push_back({ "Megapíxeles", Num(mp, 1) + " MP" });
        if (img.raw) s.rows.push_back({ "Mostrando", img.developed ? "El RAW revelado" : "El JPG de la cámara" });
        if (img.animated && frameCount > 1) s.rows.push_back({ "Animación", std::to_string(frameCount) + " fotogramas" });
        if (pageCount > 1) s.rows.push_back({ format == "ICO" ? "Tamaños" : "Páginas", std::to_string(pageCount) });
        double xr = 0, yr = 0;
        bool hx = !img.raw && ex.Rational(EXIF_TAG_X_RESOLUTION, xr, 0, EXIF_IFD_0), hy = !img.raw && ex.Rational(EXIF_TAG_Y_RESOLUTION, yr, 0, EXIF_IFD_0);
        long unit = 2;
        ex.Int(EXIF_TAG_RESOLUTION_UNIT, unit, EXIF_IFD_0);
        const char* u = unit == 3 ? " ppcm" : " ppp";
        if (hx) s.rows.push_back({ "Resolución horizontal", Num(xr, 0) + u });
        if (hy) s.rows.push_back({ "Resolución vertical", Num(yr, 0) + u });
        const char* comp = format == "JPEG" ? "JPEG (con pérdida)" : format == "PNG" ? "PNG (sin pérdida)"
                         : format == "GIF" ? "LZW (sin pérdida)" : format == "HEIC" ? "HEVC" : format == "AVIF" ? "AV1" : nullptr;
        if (comp) s.rows.push_back({ "Compresión", comp });
        if (!img.raw && ex.Int(EXIF_TAG_COLOR_SPACE, l)) s.rows.push_back({ "Espacio de color", l == 1 ? "sRGB" : l == 2 ? "Adobe RGB" : "Sin calibrar" });
        if (!img.raw && ex.Int(EXIF_TAG_ORIENTATION, l, EXIF_IFD_0)) {
            const char* o[] = { "", "Normal", "Volteada horizontalmente", "Girada 180°", "Volteada verticalmente",
                                "Traspuesta", "Girada 90° a la derecha", "Transversa", "Girada 90° a la izquierda" };
            if (l >= 1 && l <= 8) s.rows.push_back({ "Orientación", o[l] });
        }
        sections.push_back(std::move(s));
    }

    // 2. CÁMARA
    if (ex.d) {
        PropSection s{ "CÁMARA", {} };
        std::string make = ex.Str(EXIF_TAG_MAKE), model = ex.Str(EXIF_TAG_MODEL);
        if (!make.empty()) s.rows.push_back({ "Fabricante", make });
        if (!model.empty()) s.rows.push_back({ "Modelo", model });
        std::string lens = ex.Str(EXIF_TAG_LENS_MODEL);
        if (!lens.empty()) s.rows.push_back({ "Objetivo", lens });
        if (ex.Rational(EXIF_TAG_FNUMBER, r) && r > 0) s.rows.push_back({ "Punto F", "f/" + Num(r, 1) });
        if (ex.Rational(EXIF_TAG_EXPOSURE_TIME, r) && r > 0)
            s.rows.push_back({ "Exposición", r < 0.5 ? "1/" + Num(std::round(1.0 / r), 0) + " s" : Num(r, 1) + " s" });
        if (ex.Int(EXIF_TAG_ISO_SPEED_RATINGS, l) && l > 0) s.rows.push_back({ "Velocidad ISO", "ISO " + std::to_string(l) });
        if (ex.Rational(EXIF_TAG_EXPOSURE_BIAS_VALUE, r))
            s.rows.push_back({ "Comp. exposición", (r > 0 ? "+" : "") + Num(r, 1) + " EV" });
        if (ex.Rational(EXIF_TAG_FOCAL_LENGTH, r) && r > 0) s.rows.push_back({ "Distancia focal", Num(r, 1) + " mm" });
        if (ex.Int(EXIF_TAG_FOCAL_LENGTH_IN_35MM_FILM, l) && l > 0) s.rows.push_back({ "Focal 35 mm", std::to_string(l) + " mm" });
        if (ex.Rational(EXIF_TAG_MAX_APERTURE_VALUE, r) && r > 0) s.rows.push_back({ "Apertura máx.", "f/" + Num(std::pow(2.0, r / 2.0), 1) });
        if (ex.Int(EXIF_TAG_METERING_MODE, l)) {
            const char* m = l == 1 ? "Promedio" : l == 2 ? "Ponderada al centro" : l == 3 ? "Puntual" : l == 4 ? "Multipunto"
                          : l == 5 ? "Patrón" : l == 6 ? "Parcial" : nullptr;
            if (m) s.rows.push_back({ "Modo medición", m });
        }
        if (ex.Int(EXIF_TAG_FLASH, l)) s.rows.push_back({ "Flash", (l & 1) ? "Disparado" : "No disparado" });
        if (ex.Int(EXIF_TAG_WHITE_BALANCE, l)) s.rows.push_back({ "Balance de blancos", l == 1 ? "Manual" : "Automático" });
        if (ex.Int(EXIF_TAG_LIGHT_SOURCE, l) && l > 0) {
            const char* m = l == 1 ? "Luz de día" : l == 2 ? "Fluorescente" : l == 3 ? "Tungsteno" : l == 4 ? "Flash"
                          : l == 9 ? "Buen tiempo" : l == 10 ? "Nublado" : l == 11 ? "Sombra" : "Otra";
            s.rows.push_back({ "Fuente de luz", m });
        }
        if (ex.Rational(EXIF_TAG_DIGITAL_ZOOM_RATIO, r) && r > 1.0) s.rows.push_back({ "Zoom digital", Num(r, 1) + "×" });
        ExifEntry* ev = ex.Get(EXIF_TAG_EXIF_VERSION);
        if (!img.raw && ev && ev->size >= 4) {
            std::string v((const char*)ev->data, 4); // "0232"
            s.rows.push_back({ "Versión EXIF", std::to_string(atoi(v.substr(0, 2).c_str())) + "." + v.substr(2) });
        }
        if (!s.rows.empty()) sections.push_back(std::move(s));
    }

    // 3. ORIGEN Y DESCRIPCIÓN
    if (ex.d) {
        PropSection s{ "ORIGEN Y DESCRIPCIÓN", {} };
        std::string v;
        if (!(v = ex.Str(EXIF_TAG_IMAGE_DESCRIPTION)).empty()) s.rows.push_back({ "Título", v });
        if (!(v = ex.Str(EXIF_TAG_ARTIST)).empty()) s.rows.push_back({ "Autores", v });
        if (!(v = ex.Str(EXIF_TAG_DATE_TIME_ORIGINAL)).empty()) s.rows.push_back({ "Fecha captura", ExifDate(v) });
        if (!(v = ex.Str(EXIF_TAG_SOFTWARE)).empty()) s.rows.push_back({ "Programa", v });
        if (!(v = ex.Str(EXIF_TAG_COPYRIGHT)).empty()) s.rows.push_back({ "Copyright", v });
        if (!s.rows.empty()) sections.push_back(std::move(s));
    }

    // 4. GPS
    if (ex.d && ex.d->ifd[EXIF_IFD_GPS] && ex.d->ifd[EXIF_IFD_GPS]->count) {
        PropSection s{ "GPS", {} };
        auto coord = [&](ExifTag tag, ExifTag refTag, const char* pos, const char* neg, const char* label) {
            double d = 0, m = 0, sec = 0;
            if (!ex.Rational(tag, d, 0, EXIF_IFD_GPS)) return;
            ex.Rational(tag, m, 1, EXIF_IFD_GPS);
            ex.Rational(tag, sec, 2, EXIF_IFD_GPS);
            double v = d + m / 60.0 + sec / 3600.0;
            ExifEntry* re = ex.Get(refTag, EXIF_IFD_GPS);
            char ref = (re && re->size) ? (char)re->data[0] : pos[0];
            s.rows.push_back({ label, Num(v, 6) + "° " + std::string(1, ref == neg[0] ? neg[0] : pos[0]) });
        };
        coord((ExifTag)EXIF_TAG_GPS_LATITUDE, (ExifTag)EXIF_TAG_GPS_LATITUDE_REF, "N", "S", "Latitud");
        coord((ExifTag)EXIF_TAG_GPS_LONGITUDE, (ExifTag)EXIF_TAG_GPS_LONGITUDE_REF, "E", "W", "Longitud");
        if (ex.Rational((ExifTag)EXIF_TAG_GPS_ALTITUDE, r, 0, EXIF_IFD_GPS)) s.rows.push_back({ "Altitud", Num(r, 0) + " m" });
        if (!s.rows.empty()) sections.push_back(std::move(s));
    }

    // 5. ARCHIVO
    {
        PropSection s{ "ARCHIVO", {} };
        std::filesystem::path p(path);
        s.rows.push_back({ "Nombre", p.filename().string() });
        std::string type = TypeName(format);
        if (img.raw) {
            type = LowerExt(path).substr(1);
            for (char& c : type) c = (char)toupper((unsigned char)c);
            type = "Foto RAW (" + type + ")";
        }
        s.rows.push_back({ "Tipo", type });
        struct stat st{};
        if (stat(path.c_str(), &st) == 0) {
            s.rows.push_back({ "Tamaño", FormatBytes((unsigned long long)st.st_size) });
            s.rows.push_back({ "Fecha modificación", FileDate(st.st_mtime) });
            s.rows.push_back({ "Último acceso", FileDate(st.st_atime) });
            if (struct passwd* pw = getpwuid(st.st_uid)) s.rows.push_back({ "Propietario", pw->pw_name });
            s.rows.push_back({ "Permisos", access(path.c_str(), W_OK) == 0 ? "Lectura y escritura" : "Solo lectura" });
        }
        s.rows.push_back({ "Carpeta", p.parent_path().string() });
        sections.push_back(std::move(s));
    }

    if (ex.d) exif_data_unref(ex.d);
    return sections;
}

std::string SerializeDetails(const std::vector<PropSection>& sections) {
    std::string out;
    for (size_t i = 0; i < sections.size(); ++i) {
        if (i) out += "\n";
        out += "[" + sections[i].title + "]\n";
        for (auto& r : sections[i].rows) out += r.first + ": " + r.second + "\n";
    }
    return out;
}
