// Software Metal (lavapipe + Orchard's QPC layer) settings: what reims-ctl is given and how a
// vm.toml written by it is recognised.
#include "wsm/software_metal.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

int main() {
    using namespace wsm::runtime;
    const std::string root = "C:\\Users\\A B\\AppData\\Local\\Programs\\WSM";
    const std::string args = software_metal_set_args(root);
    CHECK(args.find(" --gpu \"C:\\Users\\A B\\AppData\\Local\\Programs\\WSM\\runtime\\metal-compat\\lvp_icd.x86_64.json\"") != std::string::npos);
    CHECK(args.find("--env \"VK_LAYER_PATH=C:\\Users\\A B\\AppData\\Local\\Programs\\WSM\\runtime\\metal-compat\"") != std::string::npos);
    CHECK(args.find("--env VK_INSTANCE_LAYERS=VK_LAYER_ORCHARD_qpc_timestamps") != std::string::npos);
    CHECK(args.find("--env VK_LOADER_LAYERS_ENABLE=VK_LAYER_ORCHARD_qpc_timestamps") != std::string::npos);
    CHECK(software_metal_clear_args().find("--gpu auto") != std::string::npos);
    CHECK(software_metal_clear_args().find("--env VK_LAYER_PATH=") != std::string::npos);

    // vm.toml as reims-ctl 0.x writes it after `set --gpu <json> --env ...`.
    const std::string toml =
        "graphics = \"reims-vgpu\"\n\n[gpu]\ndriver_file = 'C:\\Users\\A B\\AppData\\Local\\Programs\\WSM\\runtime\\metal-compat\\lvp_icd.x86_64.json'\n\n"
        "[extra_env]\nREIMS_VGPU_WINDOW = \"0\"\nVK_INSTANCE_LAYERS = \"VK_LAYER_ORCHARD_qpc_timestamps\"\n"
        "VK_LAYER_PATH = 'C:\\Users\\A B\\AppData\\Local\\Programs\\WSM\\runtime\\metal-compat'\n";
    CHECK(toml_uses_software_metal(toml));
    CHECK(toml_uses_software_metal_at(toml, root));
    CHECK(!toml_uses_software_metal_at(toml, "D:\\Other\\WSM"));
    CHECK(!toml_uses_software_metal("graphics = \"reims-vgpu\"\n\n[gpu]\n"));

    CHECK(metal_device_refused("refused it (llvmpipe: the device is below the runtime's floor: it lacks ...)"));
    CHECK(metal_device_refused("degradation counts: rt-refused-no-device 1"));
    CHECK(!metal_device_refused("WHPX: Failed to create a virtual processor"));

    // Available only with all four files.
    const auto dir = std::filesystem::temp_directory_path() / "wsm_software_metal_test";
    std::filesystem::remove_all(dir);
    const std::string r = dir.string();
    std::filesystem::create_directories(software_metal_dir(r));
    CHECK(!software_metal_available(r));
    for (const char* f : {"lvp_icd.x86_64.json", "vulkan_lvp.dll", "VkLayer_orchard_qpc.json"})
        std::ofstream(software_metal_dir(r) + "\\" + f) << "x";
    CHECK(!software_metal_available(r));
    std::ofstream(software_metal_dir(r) + "\\orchard_qpc_layer.dll") << "x";
    CHECK(software_metal_available(r));
    std::filesystem::remove_all(dir);

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("software metal tests passed");
    return 0;
}
