// What the Audio Unit, the app, the VST3 and the CLAP share outside the machine: where the user data and the
// firmware are.
#include <dlfcn.h>
#include <sys/stat.h>
#include <cstdlib>
#include <string>
#include "ob12_mac.h"

namespace {

std::string bundle_path() {  // .../OB12.component, .vst3, .clap or .../OB-12.app: the bundle this image is in
    Dl_info info;
    if (!dladdr((const void*)&bundle_path, &info) || !info.dli_fname) return "";
    std::string binary = info.dli_fname;  // .../Contents/MacOS/<executable>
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
