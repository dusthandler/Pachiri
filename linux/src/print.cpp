#include "print.h"
#include "render.h"

#include <dbus/dbus.h>
#include <turbojpeg.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <mutex>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <utility>

// libdbus, which every desktop has, is loaded with the first photo that is printed
#define PACHIRI_DBUS_FUNCS(X) \
    X(dbus_threads_init_default) X(dbus_error_init) X(dbus_error_free) X(dbus_error_is_set) \
    X(dbus_bus_get_private) X(dbus_bus_add_match) X(dbus_connection_set_exit_on_disconnect) X(dbus_connection_close) \
    X(dbus_connection_unref) X(dbus_connection_send_with_reply_and_block) X(dbus_connection_read_write) X(dbus_connection_pop_message) \
    X(dbus_message_new_method_call) X(dbus_message_unref) X(dbus_message_is_signal) X(dbus_message_get_path) \
    X(dbus_message_iter_init) X(dbus_message_iter_init_append) X(dbus_message_iter_append_basic) \
    X(dbus_message_iter_open_container) X(dbus_message_iter_close_container) \
    X(dbus_message_iter_get_arg_type) X(dbus_message_iter_recurse) X(dbus_message_iter_next) X(dbus_message_iter_get_basic)

namespace dbusf {
#define X(fn) static decltype(&::fn) fn = nullptr;
PACHIRI_DBUS_FUNCS(X)
#undef X

static bool Load() {
    static const bool ok = [] {
        void* h = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
        if (!h) return false;
#define X(fn) fn = reinterpret_cast<decltype(fn)>(dlsym(h, #fn)); if (!fn) return false;
        PACHIRI_DBUS_FUNCS(X)
#undef X
        return dbus_threads_init_default() != 0;
    }();
    return ok;
}
} // namespace dbusf

namespace Print {
namespace {

std::thread g_thread;
std::atomic<bool> g_busy{ false }, g_closing{ false };
std::mutex g_mu;
std::string g_message;

const char* const kNoDialog = "Tu escritorio no tiene ventana de imprimir: instala «xdg-desktop-portal-gtk»";

// ------------------------------------------------------------------------------------------------ paper
struct Paper { // millimeters, standing up
    double w = 210.0, h = 297.0;
    double top = 5.0, bottom = 5.0, left = 5.0, right = 5.0;
    std::string orientation = "portrait";
    double scale = 1.0; // of the biggest size that fits
};

// ------------------------------------------------------------------------------------------------ portal
class Portal {
public:
    ~Portal() {
        if (!bus_) return;
        dbusf::dbus_connection_close(bus_); // and with it, the dialog if it is still open
        dbusf::dbus_connection_unref(bus_);
    }

    enum Answer { Yes, No, Failed, Missing };

    // Shows the dialog, and waits for what the user does. `token` stands afterwards for what was chosen
    Answer Ask(const std::string& parent, const std::string& title, bool lying, Paper& paper, dbus_uint32_t& token) {
        if (!Connect()) return Missing;
        DBusMessage* call = NewCall("PreparePrint");
        if (!call) return Failed;
        DBusMessageIter args;
        dbusf::dbus_message_iter_init_append(call, &args);
        AppendText(args, parent);
        AppendText(args, title);
        const char* orientation = lying ? "landscape" : "portrait";
        {
            Dict settings(args);
            settings.Put("orientation", DBUS_TYPE_STRING, "s", &orientation);
        }
        {
            Dict page(args);
            page.Put("Orientation", DBUS_TYPE_STRING, "s", &orientation);
        }
        {
            Dict options(args);
            options.PutList("supported_output_file_formats", "pdf"); // for «Print to file»
        }
        const Answer answer = Wait(call, false, [&](const std::string& key, DBusMessageIter& value) {
            if (key == "token" && dbusf::dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_UINT32) {
                dbusf::dbus_message_iter_get_basic(&value, &token);
            } else if (key == "settings") {
                EachIn(value, [&](const std::string& k, DBusMessageIter& v) {
                    if (k != "scale" || dbusf::dbus_message_iter_get_arg_type(&v) != DBUS_TYPE_STRING) return;
                    const char* s = nullptr;
                    dbusf::dbus_message_iter_get_basic(&v, &s);
                    const int percent = s ? atoi(s) : 0;
                    if (percent >= 1 && percent < 100) paper.scale = percent / 100.0;
                });
            } else if (key == "page-setup") {
                EachIn(value, [&](const std::string& k, DBusMessageIter& v) {
                    const int type = dbusf::dbus_message_iter_get_arg_type(&v);
                    if (type == DBUS_TYPE_STRING && k == "Orientation") {
                        const char* s = nullptr;
                        dbusf::dbus_message_iter_get_basic(&v, &s);
                        if (s) paper.orientation = s;
                    } else if (type == DBUS_TYPE_DOUBLE) {
                        double d = 0.0;
                        dbusf::dbus_message_iter_get_basic(&v, &d);
                        if (k == "Width" && d > 1.0) paper.w = d;
                        else if (k == "Height" && d > 1.0) paper.h = d;
                        else if (k == "MarginTop") paper.top = d;
                        else if (k == "MarginBottom") paper.bottom = d;
                        else if (k == "MarginLeft") paper.left = d;
                        else if (k == "MarginRight") paper.right = d;
                    }
                });
            }
        });
        answered_ = std::chrono::steady_clock::now();
        return answer;
    }

    // Sends the PDF with what was chosen in the dialog
    Answer Send(const std::string& parent, const std::string& title, int pdf, dbus_uint32_t token) {
        // The portal of GTK (1.15 at least), just after answering, closes by mistake a file that is not its own: whichever
        // has the number 0. If the PDF gets there at that moment, it is the one that is lost, and nobody says anything
        std::this_thread::sleep_until(answered_ + std::chrono::milliseconds(800));
        DBusMessage* call = NewCall("Print");
        if (!call) return Failed;
        DBusMessageIter args;
        dbusf::dbus_message_iter_init_append(call, &args);
        AppendText(args, parent);
        AppendText(args, title);
        dbusf::dbus_message_iter_append_basic(&args, DBUS_TYPE_UNIX_FD, &pdf);
        {
            Dict options(args);
            options.Put("token", DBUS_TYPE_UINT32, "u", &token);
        }
        return Wait(call, true, [](const std::string&, DBusMessageIter&) {});
    }

private:
    // A dictionary of names and values of any kind, which is how the portals take almost everything
    struct Dict {
        explicit Dict(DBusMessageIter& args) : args_(args) { dbusf::dbus_message_iter_open_container(&args_, DBUS_TYPE_ARRAY, "{sv}", &it_); }
        ~Dict() { dbusf::dbus_message_iter_close_container(&args_, &it_); }
        void Put(const char* key, int type, const char* signature, const void* value) {
            DBusMessageIter entry, box;
            dbusf::dbus_message_iter_open_container(&it_, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
            dbusf::dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
            dbusf::dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, signature, &box);
            dbusf::dbus_message_iter_append_basic(&box, type, value);
            dbusf::dbus_message_iter_close_container(&entry, &box);
            dbusf::dbus_message_iter_close_container(&it_, &entry);
        }
        void PutList(const char* key, const char* only) { // a list of texts, with one
            DBusMessageIter entry, box, list;
            dbusf::dbus_message_iter_open_container(&it_, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
            dbusf::dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
            dbusf::dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "as", &box);
            dbusf::dbus_message_iter_open_container(&box, DBUS_TYPE_ARRAY, "s", &list);
            dbusf::dbus_message_iter_append_basic(&list, DBUS_TYPE_STRING, &only);
            dbusf::dbus_message_iter_close_container(&box, &list);
            dbusf::dbus_message_iter_close_container(&entry, &box);
            dbusf::dbus_message_iter_close_container(&it_, &entry);
        }
        DBusMessageIter& args_;
        DBusMessageIter it_;
    };

    template <typename F>
    static void EachIn(DBusMessageIter& dict, F&& f) {
        if (dbusf::dbus_message_iter_get_arg_type(&dict) != DBUS_TYPE_ARRAY) return;
        DBusMessageIter it;
        dbusf::dbus_message_iter_recurse(&dict, &it);
        for (; dbusf::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_DICT_ENTRY; dbusf::dbus_message_iter_next(&it)) {
            DBusMessageIter entry, value;
            const char* key = nullptr;
            dbusf::dbus_message_iter_recurse(&it, &entry);
            if (dbusf::dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) continue;
            dbusf::dbus_message_iter_get_basic(&entry, &key);
            if (!dbusf::dbus_message_iter_next(&entry) || dbusf::dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) continue;
            dbusf::dbus_message_iter_recurse(&entry, &value);
            f(std::string(key ? key : ""), value);
        }
    }

    static void AppendText(DBusMessageIter& args, const std::string& text) {
        const char* s = text.c_str();
        dbusf::dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &s);
    }

    static DBusMessage* NewCall(const char* method) {
        return dbusf::dbus_message_new_method_call("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                                   "org.freedesktop.portal.Print", method);
    }

    bool Connect() {
        if (!dbusf::Load()) return false;
        bus_ = dbusf::dbus_bus_get_private(DBUS_BUS_SESSION, nullptr);
        if (!bus_) return false;
        dbusf::dbus_connection_set_exit_on_disconnect(bus_, FALSE);
        dbusf::dbus_bus_add_match(bus_, "type='signal',interface='org.freedesktop.portal.Request',member='Response'", nullptr);
        return true;
    }

    // Makes the call, which answers at once with the name of the request, and waits for the signal with its result
    template <typename F>
    Answer Wait(DBusMessage* call, bool sending, F&& each) {
        DBusError error;
        dbusf::dbus_error_init(&error);
        DBusMessage* reply = dbusf::dbus_connection_send_with_reply_and_block(bus_, call, 30000, &error);
        dbusf::dbus_message_unref(call);
        if (!reply) {
            const std::string name = error.name ? error.name : "";
            fprintf(stderr, "Pachiri: %s: %s\n", name.c_str(), error.message ? error.message : "");
            dbusf::dbus_error_free(&error);
            const bool missing = name == DBUS_ERROR_SERVICE_UNKNOWN || name == DBUS_ERROR_UNKNOWN_METHOD || name == DBUS_ERROR_UNKNOWN_INTERFACE ||
                                 name == DBUS_ERROR_UNKNOWN_OBJECT || name == DBUS_ERROR_NAME_HAS_NO_OWNER || name.rfind(DBUS_ERROR_SPAWN_FAILED, 0) == 0;
            return missing ? Missing : Failed;
        }
        std::string request;
        DBusMessageIter it;
        if (dbusf::dbus_message_iter_init(reply, &it) && dbusf::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH) {
            const char* p = nullptr;
            dbusf::dbus_message_iter_get_basic(&it, &p);
            if (p) request = p;
        }
        dbusf::dbus_message_unref(reply);

        for (int late = 0; !g_closing || (sending && late < 75);) { // closing, what is being sent still has 15 s
            if (g_closing) ++late;
            if (!dbusf::dbus_connection_read_write(bus_, 200)) return Failed;
            while (DBusMessage* m = dbusf::dbus_connection_pop_message(bus_)) {
                const char* path = dbusf::dbus_message_get_path(m);
                const bool mine = dbusf::dbus_message_is_signal(m, "org.freedesktop.portal.Request", "Response") && path && request == path;
                dbus_uint32_t code = 2;
                if (mine && dbusf::dbus_message_iter_init(m, &it) && dbusf::dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32) {
                    dbusf::dbus_message_iter_get_basic(&it, &code);
                    if (code == 0 && dbusf::dbus_message_iter_next(&it)) EachIn(it, each);
                }
                dbusf::dbus_message_unref(m);
                if (mine) return code == 0 ? Yes : code == 1 ? No : Failed;
            }
        }
        return No;
    }

    DBusConnection* bus_ = nullptr;
    std::chrono::steady_clock::time_point answered_;
};

// ------------------------------------------------------------------------------------------------ PDF
// Not with printf: the decimal sign would be the one of the language
std::string Num(double v) {
    const long long m = std::llround(std::fabs(v) * 1000.0);
    char b[48];
    snprintf(b, sizeof(b), "%s%lld.%03lld", v < 0.0 && m ? "-" : "", m / 1000, m % 1000);
    return b;
}

// Text for a PDF: UTF-16 in hexadecimal
std::string PdfText(const std::string& utf8) {
    std::string out = "<FEFF";
    char b[16];
    for (size_t i = 0; i < utf8.size();) {
        const unsigned char c = (unsigned char)utf8[i];
        const int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        uint32_t cp = n == 1 ? c : c & (0xFF >> (n + 1));
        for (int k = 1; k < n && i + k < utf8.size(); ++k) cp = (cp << 6) | ((unsigned char)utf8[i + k] & 0x3F);
        i += n;
        if (cp >= 0x10000) snprintf(b, sizeof(b), "%04X%04X", 0xD800 + ((cp - 0x10000) >> 10), 0xDC00 + ((cp - 0x10000) & 0x3FF));
        else snprintf(b, sizeof(b), "%04X", cp);
        out += b;
    }
    return out + ">";
}

// The photo on the white of the paper, as a JPEG with hardly any loss
bool MakeJpeg(const Job& job, std::vector<uint8_t>& jpeg, int& w, int& h, std::string& error) {
    std::shared_ptr<const DecodedImage> img = job.pixels;
    if (!img) img = std::make_shared<DecodedImage>(DecodeImage(job.path, 0, 0, true));
    if (img->frames.empty()) { error = img->error.empty() ? "No se pudo leer la foto para imprimirla" : img->error; return false; }
    const ImageFrame& f = img->frames[std::min<size_t>((size_t)std::max(0, job.frame), img->frames.size() - 1)];
    const std::vector<uint8_t>* px = &f.rgba;
    w = img->width;
    h = img->height;
    std::vector<uint8_t> smaller;
    constexpr int kMost = 9000; // a whole A4 at 750 dots per inch
    if (std::max(w, h) > kMost) {
        const int fw = w, fh = h;
        Downscale(f.rgba, fw, fh, kMost, kMost, smaller, w, h);
        px = &smaller;
    }
    std::vector<uint8_t> rgb((size_t)w * h * 3);
    for (size_t i = 0, n = (size_t)w * h; i < n; ++i) {
        const uint8_t* s = &(*px)[i * 4];
        const unsigned clear = 255u - s[3]; // they are already multiplied by their alpha
        for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = (uint8_t)std::min(255u, s[c] + clear);
    }
    smaller = {};
    tjhandle tj = tjInitCompress();
    unsigned char* buf = nullptr;
    unsigned long size = 0;
    const bool ok = tj && tjCompress2(tj, rgb.data(), w, 0, h, TJPF_RGB, &buf, &size, TJSAMP_444, 97, TJFLAG_ACCURATEDCT) == 0;
    if (ok) jpeg.assign(buf, buf + size);
    tjFree(buf);
    if (tj) tjDestroy(tj);
    if (!ok) error = "No se pudo preparar la foto para imprimirla";
    return ok;
}

// One page of that paper, with the photo as big as it fits between its margins, in the middle
std::string MakePdf(const Job& job, const Paper& paper, const std::vector<uint8_t>& jpeg, int w, int h) {
    constexpr double kPoints = 72.0 / 25.4;
    const double W = paper.w * kPoints, H = paper.h * kPoints;
    double ml = paper.left * kPoints, mr = paper.right * kPoints, mt = paper.top * kPoints, mb = paper.bottom * kPoints;
    if (ml + mr > W * 0.9 || mt + mb > H * 0.9 || std::min({ ml, mr, mt, mb }) < 0.0) ml = mr = mt = mb = 0.0;

    // From the page as it is read (y goes down) to the sheet standing up (y goes up)
    const bool lying = paper.orientation.find("landscape") != std::string::npos, upsideDown = paper.orientation.rfind("reverse", 0) == 0;
    auto toSheet = [&](double x, double y) {
        double X = lying ? y : x, Y = lying ? x : H - y;
        if (upsideDown) { X = W - X; Y = H - Y; }
        return std::pair<double, double>(X, Y);
    };
    auto fromSheet = [&](double X, double Y) {
        if (upsideDown) { X = W - X; Y = H - Y; }
        return lying ? std::pair<double, double>(Y, X) : std::pair<double, double>(X, H - Y);
    };
    const auto a = fromSheet(ml, mb), b = fromSheet(W - mr, H - mt);
    const double l = std::min(a.first, b.first), r = std::max(a.first, b.first), t = std::min(a.second, b.second), bt = std::max(a.second, b.second);
    const bool turned = job.rotationSteps % 2 != 0;
    const double pw = turned ? h : w, ph = turned ? w : h, k = std::min((r - l) / pw, (bt - t) / ph) * paper.scale;
    const double cx = (l + r) * 0.5, cy = (t + bt) * 0.5;
    PointF corners[4];
    PlaceCorners(RectF((float)(cx - pw * k * 0.5), (float)(cy - ph * k * 0.5), (float)(cx + pw * k * 0.5), (float)(cy + ph * k * 0.5)),
                 ((job.rotationSteps % 4) + 4) % 4, job.flipH, corners);
    const auto topLeft = toSheet(corners[0].x, corners[0].y), bottomRight = toSheet(corners[2].x, corners[2].y), bottomLeft = toSheet(corners[3].x, corners[3].y);
    // A picture in a PDF is a square of side 1 that starts at its bottom left corner
    const std::string draw = "q " + Num(bottomRight.first - bottomLeft.first) + " " + Num(bottomRight.second - bottomLeft.second) + " " +
                             Num(topLeft.first - bottomLeft.first) + " " + Num(topLeft.second - bottomLeft.second) + " " +
                             Num(bottomLeft.first) + " " + Num(bottomLeft.second) + " cm /Foto Do Q\n";

    std::string pdf = "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n";
    std::vector<size_t> at;
    auto object = [&](const std::string& body) {
        at.push_back(pdf.size());
        pdf += std::to_string(at.size()) + " 0 obj\n" + body;
    };
    object("<< /Type /Catalog /Pages 2 0 R /ViewerPreferences << /PrintScaling /None >> >>\nendobj\n");
    object("<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n");
    object("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + Num(W) + " " + Num(H) + "] /Contents 4 0 R "
           "/Resources << /ProcSet [/PDF /ImageC] /XObject << /Foto 5 0 R >> >> >>\nendobj\n");
    object("<< /Length " + std::to_string(draw.size()) + " >>\nstream\n" + draw + "endstream\nendobj\n");
    object("<< /Type /XObject /Subtype /Image /Width " + std::to_string(w) + " /Height " + std::to_string(h) +
           " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Interpolate true /Filter /DCTDecode /Length " + std::to_string(jpeg.size()) + " >>\nstream\n");
    pdf.append(reinterpret_cast<const char*>(jpeg.data()), jpeg.size());
    pdf += "\nendstream\nendobj\n";
    object("<< /Title " + PdfText(std::filesystem::path(job.path).stem().string()) + " /Producer (Pachiri) >>\nendobj\n");
    const size_t xref = pdf.size();
    pdf += "xref\n0 " + std::to_string(at.size() + 1) + "\n0000000000 65535 f \n";
    for (size_t offset : at) {
        char line[32];
        snprintf(line, sizeof(line), "%010zu 00000 n \n", offset);
        pdf += line;
    }
    return pdf + "trailer\n<< /Size " + std::to_string(at.size() + 1) + " /Root 1 0 R /Info 6 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
}

// A file in memory, which disappears by itself
int FileWith(const std::string& data) {
    const int fd = memfd_create("pachiri-imprimir", MFD_CLOEXEC);
    if (fd < 0) return -1;
    for (size_t done = 0; done < data.size();) {
        const ssize_t n = write(fd, data.data() + done, data.size() - done);
        if (n <= 0) { close(fd); return -1; }
        done += (size_t)n;
    }
    lseek(fd, 0, SEEK_SET);
    return fd;
}

// ------------------------------------------------------------------------------------------------ all of it
std::string Work(const Job& job, const std::string& parent) {
    const std::string title = "Imprimir " + std::filesystem::path(job.path).filename().string();
    Portal portal;
    Paper paper;
    dbus_uint32_t token = 0;
    switch (portal.Ask(parent, title, job.width > job.height, paper, token)) {
        case Portal::Yes: break;
        case Portal::No: return "";
        case Portal::Missing: return kNoDialog;
        case Portal::Failed: return "No se pudo abrir la ventana de imprimir";
    }
    std::vector<uint8_t> jpeg;
    int w = 0, h = 0;
    std::string error;
    if (!MakeJpeg(job, jpeg, w, h, error)) return error;
    const int pdf = FileWith(MakePdf(job, paper, jpeg, w, h));
    if (pdf < 0) return "No se pudo preparar la foto para imprimirla";
    const Portal::Answer sent = portal.Send(parent, title, pdf, token);
    close(pdf);
    return sent == Portal::Yes ? "Foto enviada a imprimir" : sent == Portal::No ? "" : "No se pudo imprimir la foto";
}

// How the portal knows which window the dialog goes over
std::string ParentHandle(SDL_Window* window) {
    const SDL_PropertiesID props = SDL_GetWindowProperties(window);
    if (const char* wayland = SDL_GetStringProperty(props, SDL_PROP_WINDOW_WAYLAND_XDG_TOPLEVEL_EXPORT_HANDLE_STRING, nullptr)) return std::string("wayland:") + wayland;
    const Sint64 x11 = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    if (!x11) return "";
    char b[40];
    snprintf(b, sizeof(b), "x11:%llx", (unsigned long long)x11);
    return b;
}

} // namespace

bool Start(const Job& job) {
    if (g_busy) return false;
    if (g_thread.joinable()) g_thread.join();
    g_busy = true;
    g_thread = std::thread([job, parent = ParentHandle(job.window)] {
        std::string message;
        try { message = Work(job, parent); }
        catch (const std::bad_alloc&) { message = "No hay memoria libre suficiente para imprimir esta foto"; }
        {
            std::lock_guard<std::mutex> lk(g_mu);
            g_message = message;
        }
        g_busy = false;
        if (job.wake) job.wake();
    });
    return true;
}

bool Busy() { return g_busy; }

std::string TakeMessage() {
    std::lock_guard<std::mutex> lk(g_mu);
    return std::exchange(g_message, std::string());
}

void Finish() {
    g_closing = true;
    if (g_thread.joinable()) g_thread.join();
}

} // namespace Print
