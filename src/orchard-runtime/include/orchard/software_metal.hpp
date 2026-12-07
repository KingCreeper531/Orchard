#pragma once
// Software Metal: Orchard's Mac graphics on a PC whose graphics card is below Vulkan 1.3.
//
// Orchard's Metal translator (reims-vgpu's metal2vulkan runtime) needs Vulkan 1.3. On an older
// card it can run on Mesa's lavapipe instead, a Vulkan 1.4 driver that draws on the processor,
// with Orchard's QPC time-domain layer under it (lavapipe lists no QueryPerformanceCounter clock,
// the one thing the translator still asked for). macOS then has Metal, slower than on a GPU.
// The files ship in <install>\runtime\metal-compat; without them Orchard falls back to VMware
// SVGA (no Metal).
#include <filesystem>
#include <fstream>
#include <string>

namespace orchard::runtime {

inline constexpr const char* kSoftwareMetalLayer = "VK_LAYER_ORCHARD_qpc_timestamps";

inline std::string software_metal_dir(const std::string& root) { return root + "\\runtime\\metal-compat"; }

inline bool software_metal_available(const std::string& root) {
    const std::string d = software_metal_dir(root);
    std::error_code ec;
    for (const char* f : {"lvp_icd.x86_64.json", "vulkan_lvp.dll", "VkLayer_orchard_qpc.json", "orchard_qpc_layer.dll"})
        if (!std::filesystem::is_regular_file(d + "\\" + f, ec)) return false;
    return true;
}

// reims-ctl set options that put a VM on lavapipe with the layer. The variables cover old and
// new Vulkan loaders alike: VK_LAYER_PATH + VK_INSTANCE_LAYERS for any loader, and
// VK_LOADER_LAYERS_ENABLE, which newer loaders honour even where layers are otherwise disabled.
inline std::string software_metal_set_args(const std::string& root) {
    const std::string d = software_metal_dir(root);
    return " --gpu \"" + d + "\\lvp_icd.x86_64.json\" --env \"VK_LAYER_PATH=" + d + "\" --env VK_INSTANCE_LAYERS=" +
           kSoftwareMetalLayer + " --env VK_LOADER_LAYERS_ENABLE=" + kSoftwareMetalLayer;
}

// Back to the PC's own GPU (or none of this, for VMware SVGA).
inline std::string software_metal_clear_args() {
    return " --gpu auto --env VK_LAYER_PATH= --env VK_INSTANCE_LAYERS= --env VK_LOADER_LAYERS_ENABLE= --env LP_NUM_THREADS=";
}

inline bool toml_uses_software_metal(const std::string& toml);   // below

// ---- Settings > Graphics
// The user's choice, in <root>\runtime\config\graphics-mode. Auto (no file) is 0.3.1's behaviour:
// the card when it has Vulkan 1.3, else software Metal, else basic graphics (VMware SVGA, no Metal).
enum class GraphicsMode { Auto, Card, Software, Basic };
// What a vm.toml has macOS on.
enum class Graphics { Card, Software, Basic };

inline const char* graphics_mode_name(GraphicsMode m) {
    switch (m) {
        case GraphicsMode::Card: return "card";
        case GraphicsMode::Software: return "software";
        case GraphicsMode::Basic: return "basic";
        default: return "auto";
    }
}
inline const char* graphics_name(Graphics g) {
    return g == Graphics::Software ? "software" : g == Graphics::Basic ? "basic" : "card";
}
inline bool parse_graphics_mode(std::string s, GraphicsMode& m) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    if (s == "auto") m = GraphicsMode::Auto;
    else if (s == "card") m = GraphicsMode::Card;
    else if (s == "software") m = GraphicsMode::Software;
    else if (s == "basic") m = GraphicsMode::Basic;
    else return false;
    return true;
}
inline std::string graphics_mode_file(const std::string& root) { return root + "\\runtime\\config\\graphics-mode"; }
inline std::string software_metal_refused_file(const std::string& root) { return root + "\\runtime\\config\\software-metal-refused"; }
inline GraphicsMode read_graphics_mode(const std::string& root) {
    std::ifstream f(graphics_mode_file(root));
    std::string s;
    std::getline(f, s);
    GraphicsMode m = GraphicsMode::Auto;
    return parse_graphics_mode(s, m) ? m : GraphicsMode::Auto;
}
inline bool write_graphics_mode(const std::string& root, GraphicsMode m) {
    std::error_code ec;
    if (m == GraphicsMode::Auto) { std::filesystem::remove(graphics_mode_file(root), ec); return !ec; }
    std::filesystem::create_directories(root + "\\runtime\\config", ec);
    std::ofstream f(graphics_mode_file(root), std::ios::trunc);
    f << graphics_mode_name(m) << "\n";
    return static_cast<bool>(f);
}

inline Graphics toml_graphics(const std::string& toml) {
    if (toml.find("graphics = \"vmware-svga\"") != std::string::npos) return Graphics::Basic;
    return toml_uses_software_metal(toml) ? Graphics::Software : Graphics::Card;
}

// The graphics a start should put macOS on. card_ok: the card has Vulkan 1.3; software_ok: this
// install has the software Metal files. A choice this PC can't do falls back to Auto. Auto never
// moves macOS off the card it already uses (a failed probe must not move a working PC).
inline Graphics wanted_graphics(GraphicsMode mode, Graphics current, bool card_ok, bool software_ok, bool software_refused) {
    if (mode == GraphicsMode::Basic) return Graphics::Basic;
    if (mode == GraphicsMode::Card && card_ok) return Graphics::Card;
    if (mode == GraphicsMode::Software && software_ok) return Graphics::Software;
    switch (current) {
        case Graphics::Basic:
            if (card_ok) return Graphics::Card;
            return software_ok && !software_refused ? Graphics::Software : Graphics::Basic;
        case Graphics::Software:
            return card_ok ? Graphics::Card : Graphics::Software;
        default:
            return Graphics::Card;
    }
}

// ---- Settings > "Leave room for Windows": lavapipe otherwise starts a drawing thread per
// processor thread, which can starve Windows on a 4-core PC. Present = limited.
inline std::string software_metal_limit_file(const std::string& root) { return root + "\\runtime\\config\\software-metal-limit"; }
inline unsigned software_metal_thread_cap(unsigned host_threads) { return host_threads / 2 < 2 ? 2u : host_threads / 2; }
// The value of an [extra_env] entry in vm.toml ("" when absent).
inline std::string toml_env_value(const std::string& toml, const std::string& key) {
    for (size_t at = 0; (at = toml.find(key, at)) != std::string::npos; at += key.size()) {
        if (at > 0 && toml[at - 1] != '\n' && toml[at - 1] != ' ' && toml[at - 1] != '"') continue;
        size_t p = at + key.size();
        if (p < toml.size() && toml[p] == '"') ++p;
        while (p < toml.size() && toml[p] == ' ') ++p;
        if (p >= toml.size() || toml[p] != '=') continue;
        ++p;
        while (p < toml.size() && toml[p] == ' ') ++p;
        if (p < toml.size() && (toml[p] == '"' || toml[p] == '\'')) {
            const char q = toml[p];
            const size_t e = toml.find(q, p + 1);
            return e == std::string::npos ? std::string() : toml.substr(p + 1, e - p - 1);
        }
    }
    return {};
}

// Whether a vm.toml has the VM on lavapipe; with root, on this installation's copy of it.
inline bool toml_uses_software_metal(const std::string& toml) { return toml.find("lvp_icd.x86_64.json") != std::string::npos; }
inline bool toml_uses_software_metal_at(const std::string& toml, const std::string& root) {
    return toml_uses_software_metal(toml) && toml.find(software_metal_dir(root) + "\\lvp_icd.x86_64.json") != std::string::npos &&
           toml.find(kSoftwareMetalLayer) != std::string::npos;
}

// QEMU's own words when the translator refuses the Vulkan device it was given (lavapipe without
// the layer prints "below the runtime's floor"), or when the GPU device fails to start at all.
inline bool metal_device_refused(const std::string& qemu_output) {
    return qemu_output.find("below the runtime's floor") != std::string::npos ||
           qemu_output.find("rt-refused-no-device") != std::string::npos ||
           qemu_output.find("reims-graphics-pci:") != std::string::npos;
}

}  // namespace orchard::runtime
