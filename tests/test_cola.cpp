// test_cola — el límite de FPS no puede dormir con un mutex de la capa Vulkan: en Windows pararía a los demás hilos.
// Se prueba en Linux la rama de Windows de vulkan.cpp, sin GPU ni juego: _WIN32 se define después de las cabeceras del sistema.
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include <vulkan/vk_enum_string_helper.h>
#include <vulkan/utility/vk_format_utils.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "android/android.hpp"

#define _WIN32 1
#include "../runtime/android/vulkan.cpp"

using Clock = std::chrono::steady_clock;

// Llama a la función como el juego, a través de su shim, y devuelve cuántos ms tarda.
static double call(const char* name) {
    alignas(16) uint64_t stack[8]{};
    rt::Ctx c{};
    c.sp = reinterpret_cast<uint64_t>(stack);
    c.x[1] = 0x5357100000000001;   // una swapchain virtual ya destruida: no llega al driver
    const auto start = Clock::now();
    rt::android::find_vulkan_shim(name)(&c);
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

int main() {
    setenv("PB3_FPS", "1", 1);   // una espera de 1 s, para distinguirla de un retraso del sistema
    const rt::android::VkPlatform platform;
    rt::android::set_vk_platform(&platform);
    call("vkAcquireNextImageKHR");   // el primer cuadro no espera
    int bad = 0;
    // El primero usa la cola (g_sw_mu); el segundo, las swapchains (g_mu). Sin driver, los dos vuelven enseguida.
    for (const char* name : {"vkQueueWaitIdle", "vkGetSwapchainImagesKHR"}) {
        double waited = 0;
        std::thread game([&] { waited = call("vkAcquireNextImageKHR"); });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const double blocked = call(name);
        game.join();
        const bool ok = waited > 700 && blocked < 300;
        bad += !ok;
        std::printf("%s: %s tarda %.0f ms durante una espera de %.0f ms\n", ok ? "bien" : "FALLA", name, blocked, waited);
    }
    std::printf("cola: %s\n", bad ? "FALLA" : "correcta");
    return bad != 0;
}
