// The VST3 bundle's folders on macOS, for src/ob12_vst3.cpp and the panel (see ob12_mac.h).
// The Audio Unit has its own in ob12_au.mm; the two bundles are separate images.
#include <dlfcn.h>
#include <sys/stat.h>
#include <cstdlib>
#include <string>
#include "ob12_mac.h"

namespace {

std::string bundle_path() {  // .../OB12.vst3
    Dl_info info;
    if (!dladdr((const void*)&bundle_path, &info) || !info.dli_fname) return "";
    std::string binary = info.dli_fname;  // .../OB12.vst3/Contents/MacOS/OB12
    for (int i = 0; i < 3; i++) binary = binary.substr(0, binary.find_last_of('/'));
    return binary;
}

bool exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

}  // namespace

namespace ob12mac {

std::string support_folder(bool make) {
    const char* home = getenv("HOME");
    std::string folder = std::string(home ? home : "/tmp") + "/Library/Application Support/OB12";
    if (make) mkdir(folder.c_str(), 0755);
    return folder;
}

std::string rom_folder() {
    if (const char* env = getenv("OB12_ROM")) return env;
    std::string inside = bundle_path() + "/Contents/Resources/rom";
    if (exists(inside + "/12cpu152-CPU-v1.52-FINAL.bin")) return inside;
    return support_folder(false) + "/rom";
}

}  // namespace ob12mac
