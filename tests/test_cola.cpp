// test_cola — en Windows nada puede dormir ni esperar sin plazo con un mutex de la capa Vulkan (pararía a los demás hilos), ni
// reiniciar un fence en uso; y el vigilante de atascos informa sin tomar esos mutex.
// Se prueba en Linux la rama de Windows de vulkan.cpp, sin GPU ni juego: _WIN32 se define después de las cabeceras del sistema.
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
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
#include <filesystem>
#include <fstream>
#include <future>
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

using namespace rt::android;

// Llama a la función como el juego, a través de su shim, y devuelve cuántos ms tarda.
static double call(const char* name, uint64_t x0, uint64_t x1, uint64_t x5 = 0) {
    alignas(16) uint64_t stack[8]{};
    rt::Ctx c{};
    c.sp = reinterpret_cast<uint64_t>(stack);
    c.x[0] = x0, c.x[1] = x1, c.x[5] = x5;
    const auto start = Clock::now();
    find_vulkan_shim(name)(&c);
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
static double call(const char* name) { return call(name, 0, 0x5357100000000001); }   // una swapchain virtual ya destruida: no llega al driver

static int g_bad = 0;
static void check(bool ok, const char* what) {
    g_bad += !ok;
    std::printf("%s: %s\n", ok ? "bien" : "FALLA", what);
}

// Driver simulado: devuelve lo que se le pida y apunta lo que recibe.
namespace fake {
VkResult fence = VK_SUCCESS, acquired = VK_SUCCESS;
int resets, copies, discards, presents, recreations;
uint64_t longest;   // el mayor plazo pedido
VkResult VKAPI_CALL wait(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t ns) { longest = std::max(longest, ns); return fence; }
VkResult VKAPI_CALL reset(VkDevice, uint32_t, const VkFence*) { resets++; return VK_SUCCESS; }
VkResult VKAPI_CALL acquire(VkDevice, VkSwapchainKHR, uint64_t ns, VkSemaphore, VkFence, uint32_t* i) { longest = std::max(longest, ns); *i = 0; return acquired; }
VkResult VKAPI_CALL submit(VkQueue, uint32_t, const VkSubmitInfo* s, VkFence) { (s->commandBufferCount ? copies : discards)++; return VK_SUCCESS; }
VkResult VKAPI_CALL present(VkQueue, const VkPresentInfoKHR*) { presents++; return VK_SUCCESS; }
VkResult VKAPI_CALL idle(VkDevice) { recreations++; return VK_ERROR_OUT_OF_HOST_MEMORY; }
VkResult VKAPI_CALL queue_idle(VkQueue) { return VK_SUCCESS; }
VkResult VKAPI_CALL pool(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool* p) { *p = (VkCommandPool)1; return VK_SUCCESS; }
VkResult VKAPI_CALL buffers(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer* b) { *b = (VkCommandBuffer)1; return VK_SUCCESS; }
uint64_t nothing() { return VK_SUCCESS; }
PFN_vkVoidFunction VKAPI_CALL proc(VkInstance, const char* name) {
    static const std::map<std::string_view, void*> table{
        {"vkWaitForFences", (void*)wait}, {"vkResetFences", (void*)reset}, {"vkAcquireNextImageKHR", (void*)acquire},
        {"vkQueueSubmit", (void*)submit}, {"vkQueuePresentKHR", (void*)present}, {"vkDeviceWaitIdle", (void*)idle},
        {"vkQueueWaitIdle", (void*)queue_idle}, {"vkCreateCommandPool", (void*)pool}, {"vkAllocateCommandBuffers", (void*)buffers},
        {"vkBeginCommandBuffer", (void*)nothing}, {"vkEndCommandBuffer", (void*)nothing}, {"vkResetCommandBuffer", (void*)nothing},
        {"vkCmdPipelineBarrier", (void*)nothing}, {"vkCmdCopyImage", (void*)nothing}};
    const auto it = table.find(name);
    return it == table.end() ? nullptr : reinterpret_cast<PFN_vkVoidFunction>(it->second);
}
}  // namespace fake

constexpr uint64_t kSwap = 0x5357100000000002;
static std::atomic<bool> g_minimized{false};
static double present() {
    const VkSemaphore rendered = (VkSemaphore)1;
    const auto swap = (VkSwapchainKHR)kSwap;
    const uint32_t image = 0;
    const VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &rendered, 1, &swap, &image, nullptr};
    fake::resets = fake::copies = fake::discards = fake::presents = fake::recreations = 0;
    return call("vkQueuePresentKHR", 1, reinterpret_cast<uint64_t>(&info));
}
// Cuántos ms está tomado g_sw_mu mientras corre f.
template <class F> double held_ms(F f) {
    std::atomic<bool> stop{false};
    double held = 0;
    std::thread sampler([&] {
        for (auto last = Clock::now(); !stop;) {
            const bool taken = g_sw_mu.owner;
            const auto now = Clock::now();
            if (taken) held += std::chrono::duration<double, std::milli>(now - last).count();
            last = now;
        }
    });
    f();
    stop = true;
    sampler.join();
    return held;
}

static void test_present() {
    g_minimized = true;
    double slept = 0;
    const double presenting = held_ms([] { for (int i = 0; i < 30; i++) present(); });
    check(presenting < 240, "30 cuadros con la ventana minimizada no duermen con la cola tomada (serían 480 ms)");
    uint32_t image = 0;
    const double acquiring = held_ms([&] { slept = call("vkAcquireNextImageKHR", 1, kSwap, reinterpret_cast<uint64_t>(&image)); });
    check(slept >= 15 && acquiring < slept / 2, "el cuadro siguiente descansa 16 ms, sin la cola");
    g_minimized = false;

    Swap& sw = g_swaps[(VkSwapchainKHR)kSwap];
    sw.need_recreate = false;
    present();
    check(fake::copies == 1 && fake::presents == 1 && sw.pending && g_presented == 1, "un cuadro normal se copia y se presenta");
    fake::fence = VK_TIMEOUT;
    present();
    present();
    check(!fake::resets && !fake::copies && fake::discards == 1 && sw.pending && !sw.need_recreate, "un fence sin señalar no se reinicia ni se reutiliza");
    fake::fence = VK_SUCCESS;
    present();
    check(fake::resets == 1 && fake::copies == 1, "al señalarse, sigue");
    fake::acquired = VK_TIMEOUT;
    present();
    check(!fake::copies && fake::discards == 1 && !fake::recreations && !sw.need_recreate, "sin imagen real en el plazo se descarta el cuadro");
    fake::acquired = VK_SUCCESS;
    present();
    check(fake::copies == 1 && !fake::resets, "y el siguiente se presenta");
    check(fake::longest <= 1'000'000'000, "ninguna espera pasa de 1 s");
    fake::fence = VK_ERROR_DEVICE_LOST;
    present();
    check(!fake::resets && !fake::copies && g_lost_call && !std::strcmp(g_lost_call, "vkWaitForFences (copia)"), "DEVICE_LOST se registra con su llamada");
}

static std::string stall_file() {
    std::ifstream f(g_out + "/atasco.txt");
    return {std::istreambuf_iterator<char>(f), {}};
}
static void test_watch() {
    StallWatch w;
    w.tick(250, false);   // recoge los cuadros de test_present
    for (int i = 0; i < 400; i++) w.tick(250, i % 39 == 38);
    check(stall_file().empty(), "minimizada o en pausa a ratos, sin 10 s seguidos a la vista: no avisa");
    w.tick(250, true);
    for (int i = 0; i < 400; i++) { if (i % 39 == 38) g_presented++; w.tick(250, false); }
    w.tick(250, true);
    check(stall_file().empty(), "un cuadro cada 9,75 s: no avisa");

    std::promise<void> compiled;
    std::thread compiler([&] {
        std::lock_guard l(g_tex_gpu_mu);
        driver_call("vkCreateComputePipelines (conversor BC7)", [&] { compiled.get_future().wait(); return VK_SUCCESS; });
    });
    while (!g_tex_gpu_mu.owner) std::this_thread::yield();
    std::thread uploader([] { CallScope scope("vkCmdCopyBufferToImage"); std::lock_guard l(g_tex_gpu_mu); });
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    g_sw_mu.lock(), g_mu.lock();   // con los tres tomados: si el vigilante pidiera alguno, no volvería
    g_presented++;
    auto watch = std::async(std::launch::async, [&] { w.tick(250, false); for (int i = 0; i < 480; i++) w.tick(250, false); });
    const bool returned = watch.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    check(returned, "el vigilante no toma los mutex");
    if (!returned) std::_Exit(1);
    g_mu.unlock(), g_sw_mu.unlock();
    compiled.set_value();
    compiler.join(), uploader.join();
    const std::string s = stall_file();
    auto count = [&](const char* what) { int n = 0; for (size_t i = 0; (i = s.find(what, i)) != s.npos; i++) n++; return n; };
    check(count("sin presentar") == 3 && count("== 10 s") == 1 && count("== 30 s") == 1 && count("== 60 s") == 1, "avisa a los 10, 30 y 60 s, una vez cada uno");
    check(count("vkCmdCopyBufferToImage (") == 3 && count("espera g_tex_gpu_mu") == 3 && count("vkCreateComputePipelines (conversor BC7) (") == 3 &&
          count("g_tex_gpu_mu lo tiene el hilo") == 3 && count("DEVICE_LOST: vkWaitForFences (copia)") == 3 && count("fence de la copia: la espera falló") == 3,
          "dice quién compila, quién espera, el fence y el error");
    g_presented++;
    w.tick(250, false);
    check(stall_file().find("se volvió a presentar tras 120 s") != std::string::npos, "y cuándo se recupera");
}

// Lo que atasco.txt dice de los hilos del juego: qué esperan, quién lo tiene y quién avisó por última vez.
static void test_guest_watch() {
    using rt::Watch, rt::WatchScope;
    alignas(8) static uint32_t mutex[10], sem[4];
    static rt::WatchedMutex port{"mutex de prueba"};
    std::promise<void> done;
    std::shared_future<void> finish = done.get_future().share();
    std::atomic<int> ready{0};
    auto shim = [](const char* name, void* obj, const std::function<void()>& body = {}) {
        rt::Ctx c{};
        c.x[0] = (uint64_t)obj;
        WatchScope scope(&c, name, rt::watch_kind(name));
        if (body) body();
        c.x[0] = 0;
    };
    std::thread owner([&] {
        shim("pthread_mutex_lock", mutex), shim("sem_post", sem);
        port.lock(), ready++, finish.wait(), port.unlock();
        shim("pthread_mutex_unlock", mutex);
    });
    while (ready < 1) std::this_thread::yield();
    std::thread a([&] { shim("pthread_mutex_lock", mutex, [&] { ready++, finish.wait(); }); });
    std::thread b([&] { shim("sem_wait", sem, [&] { ready++, finish.wait(); }); });
    std::thread d([&] { rt::WatchHost hook("enganche de prueba"); ready++; std::lock_guard l(port); });
    while (ready < 4) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const std::string s = rt::watch_report();
    done.set_value();
    owner.join(), a.join(), b.join(), d.join();
    auto after = [&](const char* first, const char* second) { const size_t i = s.find(first); return i != s.npos && s.find(second, i) < s.find("-- hilo", i); };
    check(after("en pthread_mutex_lock", "lo tiene el hilo"), "dice quién tiene el mutex que se espera");
    check(after("en sem_wait", "último aviso: sem_post del hilo"), "y quién avisó por última vez al semáforo");
    check(after("en el port: enganche de prueba", "en el port: mutex de prueba"), "y qué enganche está en curso y qué espera");
    check(rt::watch_report().find("enganche de prueba") == s.npos, "un hilo que termina deja de salir");
}

int main() {
    setenv("PB3_FPS", "1", 1);   // una espera de 1 s, para distinguirla de un retraso del sistema
    char dir[] = "/tmp/test_cola.XXXXXX";
    if (!mkdtemp(dir)) return 1;
    g_out = dir;
    VkPlatform platform;
    platform.window_size = [](uint32_t* w, uint32_t* h) { *w = 640, *h = 480; };
    platform.window_minimized = [] { return g_minimized.load(); };
    set_vk_platform(&platform);
    g_gipa = fake::proc, g_dev = (VkDevice)1, g_queue_family[(VkQueue)1] = 0;
    Swap& sw = g_swaps[(VkSwapchainKHR)kSwap];
    sw.ext = sw.render = {640, 480};
    sw.images = {(VkImage)1, (VkImage)2}, sw.rimages = {(VkImage)3, (VkImage)4}, sw.copy_sems = {(VkSemaphore)2, (VkSemaphore)3};
    sw.real = (VkSwapchainKHR)1, sw.acq_sem = (VkSemaphore)4, sw.fence = (VkFence)1;

    test_present();   // su vkAcquireNextImageKHR es el primer cuadro, que no espera al límite de FPS
    // El primero usa la cola (g_sw_mu); el segundo, las swapchains (g_mu). Los dos vuelven enseguida.
    for (const char* name : {"vkQueueWaitIdle", "vkGetSwapchainImagesKHR"}) {
        double waited = 0;
        std::thread game([&] { waited = call("vkAcquireNextImageKHR"); });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const double blocked = call(name);
        game.join();
        const bool ok = waited > 700 && blocked < 300;
        g_bad += !ok;
        std::printf("%s: %s tarda %.0f ms durante una espera de %.0f ms\n", ok ? "bien" : "FALLA", name, blocked, waited);
    }
    test_watch();
    test_guest_watch();
    std::printf("cola: %s\n", g_bad ? "FALLA" : "correcta");
    std::filesystem::remove_all(dir);
    std::fflush(nullptr);
    std::_Exit(g_bad != 0);   // queda algún hilo suelto preguntando por la memoria
}
