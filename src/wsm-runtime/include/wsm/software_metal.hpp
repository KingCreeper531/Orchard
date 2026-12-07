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
#include <string>

namespace wsm::runtime {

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
    return " --gpu auto --env VK_LAYER_PATH= --env VK_INSTANCE_LAYERS= --env VK_LOADER_LAYERS_ENABLE=";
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

}  // namespace wsm::runtime
