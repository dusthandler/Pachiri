#include "platform.h"
#include "settings.h"

#include <SDL3/SDL.h>
#include <png.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace fs = std::filesystem;

namespace Platform {

namespace {

bool g_ownHeifPlugins = false; // LIBHEIF_PLUGIN_PATH was set here, not by the user

std::string Home() { const char* h = getenv("HOME"); return h ? h : "/tmp"; }

std::string DataHome() {
    const char* x = getenv("XDG_DATA_HOME");
    return (x && *x) ? x : Home() + "/.local/share";
}

std::string UrlEncodePath(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
        else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
    }
    return o;
}

// Runs a program and waits for it; returns its exit code (-1 if it could not start)
int Run(const std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return -1;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Mount point (top directory) of a path: walk up while the device stays the same
std::string TopDir(const std::string& path, dev_t dev) {
    fs::path p = fs::path(path).parent_path();
    while (p.has_parent_path() && p != p.root_path()) {
        struct stat st{};
        if (stat(p.parent_path().c_str(), &st) != 0 || st.st_dev != dev) break;
        p = p.parent_path();
    }
    return p.string();
}

bool EnsureTrashDir(const std::string& trash) {
    std::error_code ec;
    fs::create_directories(trash + "/files", ec);
    fs::create_directories(trash + "/info", ec);
    chmod(trash.c_str(), 0700);
    return fs::is_directory(trash + "/files") && fs::is_directory(trash + "/info");
}

} // namespace

std::string FileUri(const std::string& absPath) { return "file://" + UrlEncodePath(absPath); }

bool MoveToTrash(const std::string& pathIn, std::string& error) {
    std::error_code ec;
    std::string path = fs::absolute(pathIn, ec).lexically_normal().string();
    struct stat st{};
    if (lstat(path.c_str(), &st) != 0) { error = "El archivo ya no existe"; return false; }

    // Home trash if the file is on the same disk as ~/.local/share, else the disk's own trash
    std::string home = DataHome();
    fs::create_directories(home, ec);
    struct stat hs{};
    std::string trash;
    std::string infoPath = path; // absolute path for the home trash, relative to the top dir otherwise
    if (stat(home.c_str(), &hs) == 0 && hs.st_dev == st.st_dev) {
        trash = home + "/Trash";
    } else {
        std::string top = TopDir(path, st.st_dev);
        uid_t uid = getuid();
        std::string shared = top + "/.Trash";
        struct stat ts{};
        if (lstat(shared.c_str(), &ts) == 0 && S_ISDIR(ts.st_mode) && !S_ISLNK(ts.st_mode) && (ts.st_mode & S_ISVTX))
            trash = shared + "/" + std::to_string(uid);
        else
            trash = top + "/.Trash-" + std::to_string(uid);
        infoPath = fs::path(path).lexically_relative(top).string();
    }
    if (!EnsureTrashDir(trash)) { error = "No se pudo usar la Papelera de este disco"; return false; }

    std::string base = fs::path(path).filename().string();
    char date[32];
    time_t now = time(nullptr);
    struct tm lt{};
    localtime_r(&now, &lt);
    strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &lt);
    for (int n = 1; n < 10000; ++n) {
        std::string name = n == 1 ? base : (fs::path(base).stem().string() + "." + std::to_string(n) + fs::path(base).extension().string());
        std::string info = trash + "/info/" + name + ".trashinfo";
        int fd = open(info.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600); // claims the name atomically
        if (fd < 0) { if (errno == EEXIST) continue; error = "No se pudo escribir en la Papelera"; return false; }
        std::string body = "[Trash Info]\nPath=" + UrlEncodePath(infoPath) + "\nDeletionDate=" + date + "\n";
        bool wrote = write(fd, body.data(), body.size()) == (ssize_t)body.size();
        close(fd);
        if (!wrote) { unlink(info.c_str()); error = "No se pudo escribir en la Papelera"; return false; }
        if (rename(path.c_str(), (trash + "/files/" + name).c_str()) != 0) {
            int e = errno;
            unlink(info.c_str());
            error = (e == EACCES || e == EPERM) ? "No tienes permiso para borrar este archivo" : "No se pudo enviar a la Papelera";
            return false;
        }
        return true;
    }
    error = "La Papelera está llena de archivos con este nombre";
    return false;
}

void RevealInFileManager(const std::string& path) {
    std::string uri = FileUri(fs::absolute(path).lexically_normal().string());
    std::string dir = fs::path(path).parent_path().string();
    std::thread([uri, dir]() {
        int rc = Run({ "dbus-send", "--session", "--print-reply", "--dest=org.freedesktop.FileManager1",
                       "--type=method_call", "/org/freedesktop/FileManager1", "org.freedesktop.FileManager1.ShowItems",
                       "array:string:" + uri, "string:" });
        if (rc != 0) Run({ "xdg-open", dir.empty() ? "." : dir });
    }).detach();
}

namespace {
struct ClipPng { std::vector<uint8_t> data; };

const void* SDLCALL ClipData(void* user, const char* mime, size_t* size) {
    auto* c = static_cast<ClipPng*>(user);
    if (!mime || strcmp(mime, "image/png") != 0) { *size = 0; return nullptr; }
    *size = c->data.size();
    return c->data.data();
}
void SDLCALL ClipCleanup(void* user) { delete static_cast<ClipPng*>(user); }

void PngWrite(png_structp png, png_bytep data, png_size_t len) {
    auto* v = static_cast<std::vector<uint8_t>*>(png_get_io_ptr(png));
    v->insert(v->end(), data, data + len);
}
void PngFlush(png_structp) {}
}

bool CopyImageToClipboard(const std::vector<uint8_t>& px, int w, int h) {
    if (w <= 0 || h <= 0 || px.size() < (size_t)w * h * 4) return false;
    auto* clip = new ClipPng;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    if (!png || !info || setjmp(png_jmpbuf(png))) {
        if (png) png_destroy_write_struct(&png, info ? &info : nullptr);
        delete clip;
        return false;
    }
    png_set_write_fn(png, &clip->data, PngWrite, PngFlush);
    png_set_compression_level(png, 3);
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    std::vector<uint8_t> row((size_t)w * 4);
    for (int y = 0; y < h; ++y) {
        const uint8_t* s = &px[(size_t)y * w * 4];
        for (int x = 0; x < w; ++x) {
            unsigned a = s[x * 4 + 3];
            for (int k = 0; k < 3; ++k) row[x * 4 + k] = a ? (uint8_t)std::min(255u, (s[x * 4 + k] * 255u + a / 2) / a) : 0;
            row[x * 4 + 3] = (uint8_t)a;
        }
        png_write_row(png, row.data());
    }
    png_write_end(png, info);
    png_destroy_write_struct(&png, &info);
    const char* mimes[] = { "image/png" };
    return SDL_SetClipboardData(ClipData, ClipCleanup, clip, mimes, 1);
}

void CopyTextToClipboard(const std::string& text) { SDL_SetClipboardText(text.c_str()); }

std::string ExecutablePath() {
    // Inside an AppImage the stable path is the .AppImage file itself
    if (const char* ai = getenv("APPIMAGE")) return ai;
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec).string();
}

void UseBundledPlugins() {
    std::error_code ec;
    fs::path dir = fs::read_symlink("/proc/self/exe", ec).parent_path();
    fs::path heif = dir / "lib/heif-plugins";
    if (!getenv("LIBHEIF_PLUGIN_PATH") && fs::exists(heif, ec)) {
        setenv("LIBHEIF_PLUGIN_PATH", heif.c_str(), 1);
        g_ownHeifPlugins = true;
    }
}

std::string DataDir() {
    std::error_code ec;
    fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    fs::path dir = exe.parent_path();
    for (const fs::path& cand : { dir / "fonts", dir / "../share/pachiri/fonts", dir.parent_path().parent_path() / "fonts" }) {
        if (fs::exists(cand / "Inter-Regular.ttf", ec)) return cand.parent_path().lexically_normal().string();
    }
    return dir.string();
}

namespace {
const char* kMimeTypes =
    "image/jpeg;image/png;image/webp;image/gif;image/bmp;image/x-bmp;image/tiff;image/vnd.microsoft.icon;image/x-icon;"
    "image/heic;image/heif;image/avif;image/x-adobe-dng;image/x-canon-cr2;image/x-canon-cr3;image/x-canon-crw;"
    "image/x-fuji-raf;image/x-kodak-dcr;image/x-kodak-kdc;image/x-minolta-mrw;image/x-nikon-nef;image/x-nikon-nrw;"
    "image/x-olympus-orf;image/x-panasonic-rw;image/x-panasonic-rw2;image/x-pentax-pef;image/x-sony-arw;"
    "image/x-sony-sr2;image/x-sony-srf;image/x-dcraw;video/mp4;video/x-m4v;video/quicktime;video/x-matroska;video/webm;video/x-msvideo;"
    "video/x-ms-wmv;video/x-ms-asf;video/x-flv;video/mpeg;video/mp2t;video/3gpp;video/3gpp2;video/ogg;video/x-ogm+ogg;";
// Only for «Abrir con»: being the default viewer does not take the music away from the program that plays it
const char* kAudioMimeTypes =
    "audio/mpeg;audio/mp2;audio/mp4;audio/x-m4a;audio/x-m4b;audio/aac;audio/flac;audio/x-flac;audio/wav;audio/x-wav;"
    "audio/vnd.wave;audio/ogg;audio/x-vorbis+ogg;audio/x-flac+ogg;audio/x-opus+ogg;audio/opus;audio/x-ms-wma;audio/x-aiff;"
    "audio/x-aifc;audio/x-matroska;audio/webm;audio/AMR;audio/ac3;audio/vnd.dts;audio/x-ape;audio/x-wavpack;audio/x-musepack;"
    "audio/x-tta;audio/x-caf;audio/basic;audio/x-dsf;audio/x-dff;";
}

// ------------------------------------------------------------------------------------------------ install
namespace {
// What the downloaded folder has. Only these are copied and only these are deleted: nothing else that may be there.
const char* kProgramFiles[] = { "pachiri", "lib", "fonts", "icons", "LEEME.txt", "LICENSE.txt", "THIRD_PARTY_NOTICES.md",
                                "instalar.sh", "desinstalar.sh" }; // the two scripts: only 1.0.0 had them
bool IsProgramFile(const fs::path& name) {
    return std::any_of(std::begin(kProgramFiles), std::end(kProgramFiles), [&](const char* n) { return name == n; });
}

fs::path OwnDir() {
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec).parent_path();
}
fs::path InstallDir() { return fs::path(DataHome()) / "Pachiri"; }

bool Portable() { // the downloaded folder: its libraries are next to the program
    std::error_code ec;
    return fs::exists(OwnDir() / "lib/libSDL3.so.0", ec) && fs::exists(OwnDir() / "fonts", ec);
}
bool RunningInstalledCopy() {
    std::error_code ec;
    return fs::equivalent(OwnDir(), InstallDir(), ec);
}

std::string Output(const std::string& cmd) {
    std::string out;
    if (FILE* p = popen((cmd + " 2>/dev/null").c_str(), "r")) {
        char buf[256];
        while (fgets(buf, sizeof(buf), p)) out += buf;
        pclose(p);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return out;
}
std::string ShellQuote(const std::string& s) {
    std::string q = "'";
    for (char ch : s) { if (ch == '\'') q += "'\\''"; else q += ch; }
    return q + "'";
}
std::array<int, 3> VersionNumbers(const std::string& v) {
    std::array<int, 3> n{ 0, 0, 0 };
    sscanf(v.c_str(), "%d.%d.%d", &n[0], &n[1], &n[2]);
    return n;
}

std::vector<std::string> MimeTypes() {
    std::vector<std::string> types;
    std::stringstream ss(kMimeTypes);
    for (std::string t; std::getline(ss, t, ';');) if (!t.empty()) types.push_back(t);
    return types;
}

// A path as the Exec line of a .desktop file wants it: quoted, and escaped once for the quotes and once for the file
std::string ExecQuote(const std::string& path) {
    std::string q = "\"";
    for (char ch : path) {
        if (ch == '\\') q += "\\\\\\\\";
        else if (ch == '"' || ch == '`' || ch == '$') { q += "\\\\"; q += ch; }
        else if (ch == '%') q += "%%";
        else q += ch;
    }
    return q + "\"";
}

// Tells the desktop that there are new icons. GTK's icon cache is refreshed, never created: once there is one,
// icons that other programs add by hand would not be seen.
void IconsChanged() {
    std::error_code ec;
    const std::string dir = DataHome() + "/icons/hicolor";
    if (fs::exists(dir + "/icon-theme.cache", ec)) Run({ "gtk-update-icon-cache", "-f", "-t", dir });
    else fs::last_write_time(dir, fs::file_time_type::clock::now(), ec);
}

bool WriteMenuEntry(const std::string& exe, std::string& error) {
    std::error_code ec;
    const std::string apps = DataHome() + "/applications";
    fs::create_directories(apps, ec);
    std::ofstream f(apps + "/pachiri.desktop", std::ios::trunc);
    f << "[Desktop Entry]\n"
         "Type=Application\n"
         "Name=Pachiri\n"
         "GenericName=Visor de fotos, vídeos y audios\n"
         "Comment=Visor ligero y rápido de fotos, vídeos y audios\n"
         "Exec=" << ExecQuote(exe) << " %F\n"
         "Icon=pachiri\n"
         "Terminal=false\n"
         "Categories=Graphics;Viewer;AudioVideo;Audio;Video;Player;\n"
         "Keywords=foto;imagen;vídeo;audio;visor;photo;image;video;viewer;\n"
         "MimeType=" << kMimeTypes << kAudioMimeTypes << "\n";
    f.close();
    if (!f) { error = "No se pudo crear la entrada del menú en " + apps; return false; }
    // Icons: installed by a package (share/pachiri + share/icons) or next to the program
    std::string iconSrc;
    for (fs::path cand : { fs::path(DataDir()) / "../icons/hicolor", fs::path(DataDir()) / "icons/hicolor" })
        if (fs::exists(cand, ec)) { iconSrc = fs::weakly_canonical(cand, ec).string(); break; }
    if (!iconSrc.empty()) {
        for (auto& e : fs::recursive_directory_iterator(iconSrc, ec)) {
            if (e.path().filename().string().rfind("pachiri.", 0) != 0) continue;
            fs::path rel = fs::relative(e.path(), iconSrc, ec);
            fs::path dst = fs::path(DataHome()) / "icons/hicolor" / rel;
            fs::create_directories(dst.parent_path(), ec);
            fs::copy_file(e.path(), dst, fs::copy_options::overwrite_existing, ec);
        }
    }
    Run({ "update-desktop-database", apps });
    IconsChanged();
    return true;
}
} // namespace

static std::string InstalledProgram() { return (InstallDir() / "pachiri").string(); }

SetupState CheckSetup(const std::string& ownVersion) {
    SetupState s;
    if (!Portable() || RunningInstalledCopy()) return s;
    std::error_code ec;
    if (!fs::exists(InstalledProgram(), ec)) { s.what = SetupState::CanInstall; return s; }
    const std::string out = Output(ShellQuote(InstalledProgram()) + " --version"); // "Pachiri 1.0.1"
    s.installedVersion = out.substr(out.find_last_of(' ') + 1);
    if (VersionNumbers(s.installedVersion) < VersionNumbers(ownVersion)) s.what = SetupState::CanUpdate;
    return s;
}

bool Install(std::string& error) {
    if (!Portable() || RunningInstalledCopy()) return WriteMenuEntry(ExecutablePath(), error);
    // Copied under another name and then swapped: a full disk never leaves half a program
    std::error_code ec, ignored;
    const fs::path from = OwnDir(), to = InstallDir(), fresh = to.string() + ".nuevo", old = to.string() + ".viejo";
    fs::remove_all(fresh, ignored);
    fs::create_directories(fresh, ec);
    for (const char* name : kProgramFiles) {
        if (ec) break;
        if (fs::exists(from / name, ignored)) fs::copy(from / name, fresh / name, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    }
    if (!ec && fs::exists(to, ignored)) fs::rename(to, old, ec);
    if (!ec) {
        fs::rename(fresh, to, ec);
        if (ec && fs::exists(old, ignored)) fs::rename(old, to, ignored); // back to how it was
    }
    fs::remove_all(fresh, ignored);
    if (ec) { error = "No se pudo copiar a " + to.string() + ": " + ec.message(); return false; }
    // Anything else that was in the old folder is not ours: it stays
    std::vector<fs::path> others;
    for (auto& e : fs::directory_iterator(old, ignored)) if (!IsProgramFile(e.path().filename())) others.push_back(e.path());
    for (auto& p : others) fs::rename(p, to / p.filename(), ignored);
    for (const char* name : kProgramFiles) fs::remove_all(old / name, ignored);
    fs::remove(old, ignored);
    return WriteMenuEntry(InstalledProgram(), error);
}

void OpenInstalled() {
    // Nothing of this copy may be left in use: the folder it is in is about to be deleted
    if (g_ownHeifPlugins) unsetenv("LIBHEIF_PLUGIN_PATH");
    if (chdir(Home().c_str()) != 0) {}
    const std::string program = InstalledProgram(), now = std::to_string(time(nullptr));
    execl(program.c_str(), program.c_str(), "--recien-instalado", now.c_str(), (char*)nullptr);
}

bool MakeDefault() {
    std::vector<std::string> args = { "xdg-mime", "default", "pachiri.desktop" };
    for (auto& t : MimeTypes()) args.push_back(t);
    return Run(args) == 0;
}

bool IsDefault() {
    return Output("xdg-mime query default image/jpeg") == "pachiri.desktop" && Output("xdg-mime query default video/mp4") == "pachiri.desktop";
}

void Uninstall() {
    std::error_code ec;
    for (const char* name : kProgramFiles) fs::remove_all(InstallDir() / name, ec);
    fs::remove(InstallDir(), ec); // only if nothing else is left in it
    fs::remove(AppSettings::ConfigDir() + "/settings.ini", ec);
    fs::remove(AppSettings::ConfigDir(), ec);
    fs::remove(DataHome() + "/applications/pachiri.desktop", ec);
    std::vector<fs::path> icons; // collect first: removing while iterating is not safe
    for (auto& e : fs::recursive_directory_iterator(DataHome() + "/icons/hicolor", ec))
        if (e.path().filename().string().rfind("pachiri.", 0) == 0) icons.push_back(e.path());
    for (auto& p : icons) fs::remove(p, ec);
    if (!icons.empty()) IconsChanged();
    // Forget Pachiri as the default application (~/.config/mimeapps.list): the other entries stay as they are
    const char* cfg = getenv("XDG_CONFIG_HOME");
    std::string mimeapps = ((cfg && *cfg) ? std::string(cfg) : Home() + "/.config") + "/mimeapps.list";
    std::ifstream in(mimeapps);
    if (in) {
        std::string out, line;
        bool changed = false;
        while (std::getline(in, line)) {
            size_t eq = line.find('=');
            if (eq != std::string::npos && line[0] != '[') {
                std::string key = line.substr(0, eq), list = line.substr(eq + 1), kept;
                size_t a = 0;
                while (a <= list.size()) {
                    size_t b = list.find(';', a);
                    if (b == std::string::npos) b = list.size();
                    std::string item = list.substr(a, b - a);
                    if (item == "pachiri.desktop") changed = true;
                    else if (!item.empty()) kept += item + ";";
                    a = b + 1;
                }
                if (kept.empty()) continue;           // the only app for that type was Pachiri
                if (list.find(';') == std::string::npos) kept.pop_back(); // "a=b" lines had no trailing ';'
                line = key + "=" + kept;
            }
            out += line + "\n";
        }
        in.close();
        if (changed) {
            std::ofstream o(mimeapps + ".tmp", std::ios::trunc);
            o << out;
            o.close();
            fs::rename(mimeapps + ".tmp", mimeapps, ec);
        }
    }
    Run({ "update-desktop-database", DataHome() + "/applications" });
}

} // namespace Platform
