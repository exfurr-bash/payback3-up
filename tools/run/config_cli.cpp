// Puente de configuración para el motor. UTF-8 por stdin/stdout, sin arrancar el juego.
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <iostream>
#include <iterator>
#include <stdexcept>

#include <algorithm>

#include "gpu_limit.hpp"
#include "host.hpp"
#ifdef PB3_CONFIG_RADIO
#include "radio/library.hpp"
#endif

namespace {
// Sin detalle: "nombre\tlímite automático" terminado en NUL, primero la que se usa con gpu.dispositivo = "auto".
// Con detalle: "nombre\tBC7\tde hardware" por línea (requisitos en Windows, donde no hay vulkaninfo). Devuelve las que vio.
int list_gpus(bool detail) {
    int seen = 0;
#ifdef _WIN32
    const auto loader = "vulkan-1.dll";
#else
    const auto loader = "libvulkan.so.1";
#endif
    auto* library = SDL_LoadObject(loader);
    if (!library) return 0;
    const auto list = [library, detail, &seen] {
        const auto proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_LoadFunction(library, "vkGetInstanceProcAddr"));
        if (!proc) return;
        const auto create = reinterpret_cast<PFN_vkCreateInstance>(proc(nullptr, "vkCreateInstance"));
        const VkInstanceCreateInfo info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        VkInstance instance{};
        if (!create || create(&info, nullptr, &instance) != VK_SUCCESS) return;
        const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(proc(instance, "vkDestroyInstance"));
        const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(proc(instance, "vkEnumeratePhysicalDevices"));
        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(proc(instance, "vkGetPhysicalDeviceProperties"));
        const auto get_memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(proc(instance, "vkGetPhysicalDeviceMemoryProperties"));
        const auto get_features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(proc(instance, "vkGetPhysicalDeviceFeatures"));
        struct Gpu { std::string name; int rank, limit; };
        std::vector<Gpu> gpus;
        uint32_t count = 0;
        if (enumerate && properties && enumerate(instance, &count, nullptr) == VK_SUCCESS && count) {
            std::vector<VkPhysicalDevice> devices(count);
            if (enumerate(instance, &count, devices.data()) >= VK_SUCCESS) {
                for (uint32_t i = 0; i < count; ++i) {
                    VkPhysicalDeviceProperties gpu{};
                    properties(devices[i], &gpu);
                    ++seen;
                    VkPhysicalDeviceFeatures features{};
                    if (get_features) get_features(devices[i], &features);
                    if (!detail) {
                        VkPhysicalDeviceMemoryProperties memory{};
                        if (get_memory) get_memory(devices[i], &memory);
                        const auto type = gpu.deviceType;
                        // El orden de choose_gpu (vk_gpu.inc).
                        const int rank = !features.textureCompressionBC || type == VK_PHYSICAL_DEVICE_TYPE_CPU ? 3 :
                                         type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 0 : type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 2;
                        gpus.push_back({gpu.deviceName, rank, auto_gpu_mb(SDL_GetSystemRAM(), type, memory)});
                        continue;
                    }
                    std::cout << gpu.deviceName << '\t' << (features.textureCompressionBC ? 1 : 0) << '\t'
                              << (gpu.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU ? 1 : 0) << '\n';
                }
            }
        }
#ifdef _WIN32
        for (auto& gpu : gpus) gpu.limit = gpus.front().limit;   // el juego toma la primera; gpu.dispositivo solo vale en Linux
#else
        std::ranges::stable_sort(gpus, {}, &Gpu::rank);
#endif
        for (const auto& gpu : gpus) std::cout << gpu.name << '\t' << gpu.limit << '\0';
        destroy(instance, nullptr);
    };
    list();
    SDL_UnloadObject(library);
    return seen;
}

#ifdef PB3_CONFIG_RADIO
void scan_radio(const host::radio::Settings& settings, host::radio::ScanScope scope) {
    using namespace host::radio;
    Scanner scanner({});
    const auto library = scanner.scan(settings, {}, {}, scope,
        [](int index, const std::filesystem::path& path, ScanIssue issue) {
            const char* reason = "";
            switch (issue) {
            case ScanIssue::missing_folder: reason = "carpeta_ausente"; break;
            case ScanIssue::not_directory: reason = "no_es_carpeta"; break;
            case ScanIssue::unreadable_folder: reason = "carpeta_inaccesible"; break;
            case ScanIssue::unreadable_file: reason = "archivo_inaccesible"; break;
            case ScanIssue::link_skipped: reason = "enlace"; break;
            case ScanIssue::unsupported_format: reason = "formato"; break;
            case ScanIssue::empty_file: reason = "vacio"; break;
            case ScanIssue::invalid_audio: reason = "audio_invalido"; break;
            case ScanIssue::playback_failed: reason = "fallo_reproduccion"; break;
            }
            std::cout << "{\"v\":1,\"tipo\":\"radio-rechazo\",\"indice\":" << index
                      << ",\"ruta\":" << host::toml_string(utf8(path))
                      << ",\"motivo\":" << host::toml_string(reason) << "}\n";
        });
    const auto summary = [](int index, const Playlist& list) {
        const char* reason = !list.accessible ? "carpeta" :
            index >= 0 && !list.playable_station() ? "minimo" : list.tracks.empty() ? "sin_canciones" : "";
        std::cout << "{\"v\":1,\"tipo\":\"radio-resultado\",\"indice\":" << index
                  << ",\"nombre\":" << host::toml_string(list.name)
                  << ",\"cantidad\":" << list.tracks.size()
                  << ",\"motivo\":" << host::toml_string(reason) << "}\n";
    };
    if (scope == ScanScope::local) summary(-1, library.local);
    for (size_t i = 0; i < library.stations.size(); ++i)
        summary(static_cast<int>(i), library.stations[i]);
}
#endif
}

int main(int argc, char** argv) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    try {
        const std::string_view command = argc == 2 ? argv[1] : "";
        if (command == "defectos") std::cout << host::config_defaults();
        else if (command == "gpu") list_gpus(false);
        else if (command == "gpu-bc7") return list_gpus(true) && std::cout.flush() ? 0 : 1;
        else if (command == "cpu") return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma") ? 0 : 1;
        else {
            const std::string input{std::istreambuf_iterator<char>(std::cin), {}};
            if (command == "leer") std::cout << host::config_model(input);
#ifdef PB3_CONFIG_RADIO
            else if (command == "radio-local" || command == "radio-estaciones")
                scan_radio(host::parse_config(input).radio,
                           command == "radio-local" ? host::radio::ScanScope::local : host::radio::ScanScope::stations);
#endif
            else if (command == "editar") {
                const auto split = input.find('\0');
                if (split == input.npos) throw std::runtime_error("faltan los cambios de configuración");
                std::cout << host::config_edit(input.substr(0, split), input.substr(split + 1));
            } else throw std::runtime_error("operación de configuración desconocida");
        }
        return std::cout ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 2;
    }
}
