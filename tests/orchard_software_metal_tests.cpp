// Software Metal (lavapipe + Orchard's QPC layer) settings: what reims-ctl is given and how a
// vm.toml written by it is recognised.
#include "orchard/software_metal.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

int main() {
    using namespace orchard::runtime;
    const std::string root = "C:\\Users\\A B\\AppData\\Local\\Programs\\Orchard";
    const std::string args = software_metal_set_args(root);
    CHECK(args.find(" --gpu \"C:\\Users\\A B\\AppData\\Local\\Programs\\Orchard\\runtime\\metal-compat\\lvp_icd.x86_64.json\"") != std::string::npos);
    CHECK(args.find("--env \"VK_LAYER_PATH=C:\\Users\\A B\\AppData\\Local\\Programs\\Orchard\\runtime\\metal-compat\"") != std::string::npos);
    CHECK(args.find("--env VK_INSTANCE_LAYERS=VK_LAYER_ORCHARD_qpc_timestamps") != std::string::npos);
    CHECK(args.find("--env VK_LOADER_LAYERS_ENABLE=VK_LAYER_ORCHARD_qpc_timestamps") != std::string::npos);
    CHECK(software_metal_clear_args().find("--gpu auto") != std::string::npos);
    CHECK(software_metal_clear_args().find("--env VK_LAYER_PATH=") != std::string::npos);

    // vm.toml as reims-ctl 0.x writes it after `set --gpu <json> --env ...`.
    const std::string toml =
        "graphics = \"reims-vgpu\"\n\n[gpu]\ndriver_file = 'C:\\Users\\A B\\AppData\\Local\\Programs\\Orchard\\runtime\\metal-compat\\lvp_icd.x86_64.json'\n\n"
        "[extra_env]\nREIMS_VGPU_WINDOW = \"0\"\nVK_INSTANCE_LAYERS = \"VK_LAYER_ORCHARD_qpc_timestamps\"\n"
        "VK_LAYER_PATH = 'C:\\Users\\A B\\AppData\\Local\\Programs\\Orchard\\runtime\\metal-compat'\n";
    CHECK(toml_uses_software_metal(toml));
    CHECK(toml_uses_software_metal_at(toml, root));
    CHECK(!toml_uses_software_metal_at(toml, "D:\\Other\\Orchard"));
    CHECK(!toml_uses_software_metal("graphics = \"reims-vgpu\"\n\n[gpu]\n"));

    CHECK(metal_device_refused("refused it (llvmpipe: the device is below the runtime's floor: it lacks ...)"));
    CHECK(metal_device_refused("degradation counts: rt-refused-no-device 1"));
    CHECK(!metal_device_refused("WHPX: Failed to create a virtual processor"));

    // The processor limit is cleared with the rest.
    CHECK(software_metal_clear_args().find("--env LP_NUM_THREADS=") != std::string::npos);
    CHECK(software_metal_thread_cap(8) == 4);
    CHECK(software_metal_thread_cap(4) == 2);
    CHECK(software_metal_thread_cap(2) == 2);
    CHECK(software_metal_thread_cap(1) == 2);
    CHECK(software_metal_thread_cap(32) == 16);
    CHECK(toml_env_value(toml, "LP_NUM_THREADS").empty());
    CHECK(toml_env_value(toml, "REIMS_VGPU_WINDOW") == "0");
    CHECK(toml_env_value(toml + "LP_NUM_THREADS = \"4\"\n", "LP_NUM_THREADS") == "4");
    CHECK(toml_env_value("XLP_NUM_THREADS = \"9\"\n", "LP_NUM_THREADS").empty());
    CHECK(toml_env_value(toml, "VK_LAYER_PATH") == "C:\\Users\\A B\\AppData\\Local\\Programs\\Orchard\\runtime\\metal-compat");

    // What a vm.toml has macOS on.
    CHECK(toml_graphics(toml) == Graphics::Software);
    CHECK(toml_graphics("graphics = \"vmware-svga\"\n") == Graphics::Basic);
    CHECK(toml_graphics("graphics = \"reims-vgpu\"\n[gpu]\ndriver_file = 'auto'\n") == Graphics::Card);

    // Settings > Graphics: the user's choice when this PC can do it, else 0.3.1's automatic rules.
    using G = Graphics; using M = GraphicsMode;
    CHECK(wanted_graphics(M::Basic, G::Card, true, true, false) == G::Basic);
    CHECK(wanted_graphics(M::Card, G::Software, true, true, false) == G::Card);
    CHECK(wanted_graphics(M::Card, G::Software, false, true, false) == G::Software);   // card below 1.3: Auto
    CHECK(wanted_graphics(M::Software, G::Card, true, true, false) == G::Software);
    CHECK(wanted_graphics(M::Software, G::Basic, false, true, true) == G::Software);  // explicit retry
    CHECK(wanted_graphics(M::Software, G::Card, true, false, false) == G::Card);      // no files: Auto
    CHECK(wanted_graphics(M::Auto, G::Card, false, true, false) == G::Card);          // never moves off the card
    CHECK(wanted_graphics(M::Auto, G::Basic, false, true, false) == G::Software);     // 0.3.1-beta1 installs
    CHECK(wanted_graphics(M::Auto, G::Basic, false, true, true) == G::Basic);         // refused before
    CHECK(wanted_graphics(M::Auto, G::Basic, true, true, false) == G::Card);          // back from Basic
    CHECK(wanted_graphics(M::Auto, G::Software, true, true, false) == G::Card);       // new card
    CHECK(wanted_graphics(M::Auto, G::Software, false, false, false) == G::Software);
    GraphicsMode pm = M::Auto;
    CHECK(parse_graphics_mode("software\r\n", pm) && pm == M::Software);
    CHECK(parse_graphics_mode("basic", pm) && pm == M::Basic);
    CHECK(!parse_graphics_mode("fast", pm) && pm == M::Basic);

    // Available only with all four files.
    const auto dir = std::filesystem::temp_directory_path() / "orchard_software_metal_test";
    std::filesystem::remove_all(dir);
    const std::string r = dir.string();
    std::filesystem::create_directories(software_metal_dir(r));
    CHECK(!software_metal_available(r));
    for (const char* f : {"lvp_icd.x86_64.json", "vulkan_lvp.dll", "VkLayer_orchard_qpc.json"})
        std::ofstream(software_metal_dir(r) + "\\" + f) << "x";
    CHECK(!software_metal_available(r));
    std::ofstream(software_metal_dir(r) + "\\orchard_qpc_layer.dll") << "x";
    CHECK(software_metal_available(r));
    // The choice on disk: Auto is no file at all.
    CHECK(read_graphics_mode(r) == GraphicsMode::Auto);
    CHECK(write_graphics_mode(r, GraphicsMode::Basic) && read_graphics_mode(r) == GraphicsMode::Basic);
    CHECK(write_graphics_mode(r, GraphicsMode::Auto) && !std::filesystem::exists(graphics_mode_file(r)));
    std::ofstream(graphics_mode_file(r)) << "nonsense\n";
    CHECK(read_graphics_mode(r) == GraphicsMode::Auto);
    std::filesystem::remove_all(dir);

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("software metal tests passed");
    return 0;
}
