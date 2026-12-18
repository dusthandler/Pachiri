#pragma once
// Linux desktop integration: Trash, "show in folder", clipboard and menu/file-association install.

#include <cstdint>
#include <string>
#include <vector>

namespace Platform {

// Moves a file to the Trash (freedesktop.org Trash spec, the one Dolphin and Nautilus use).
bool MoveToTrash(const std::string& path, std::string& error);

// Opens the file manager with the file selected (org.freedesktop.FileManager1), or the folder.
void RevealInFileManager(const std::string& path);

// Copies premultiplied RGBA pixels to the clipboard as a PNG image.
bool CopyImageToClipboard(const std::vector<uint8_t>& rgbaPremul, int w, int h);
void CopyTextToClipboard(const std::string& text);

// file:// URI of an absolute path
std::string FileUri(const std::string& absPath);

// Portable folder: point libheif and libva at the plugins/drivers paths that work with the bundled copies
void UseBundledPlugins();

// Folder with the app's data (fonts, icons): next to the executable or in ../share/pachiri
std::string DataDir();
std::string ExecutablePath();

// Menu entry and file associations for the current user (~/.local/share). Returns a message for the user.
std::string InstallDesktopEntry(bool makeDefault);
std::string UninstallDesktopEntry();

} // namespace Platform
