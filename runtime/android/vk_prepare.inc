// vk_prepare.inc — pb3_m4 --conversor: compila los shaders del conversor de texturas antes de abrir el juego. Se incluye en vulkan.cpp.
//
// Sigue el camino del juego, con sus mismos shims (instancia, superficie, elección de GPU y dispositivo): así la GPU y las opciones
// del dispositivo, que el driver puede meter en la clave de sus pipelines, son las que el juego tendrá.
// Lo que lee el lanzador, por stdout: "[conversor] compila: MOTIVO", "[conversor] shader N de 2, S s" cada segundo y
// "[conversor] error: MENSAJE", o "[conversor] bloquea: MENSAJE" si el juego tampoco podría abrirse. Si el caché vale, nada de eso.

namespace {
void prepare_say(const std::string& s) {
    std::printf("[conversor] %s\n", s.c_str());
    std::fflush(stdout);   // el lanzador lo lee por una tubería
}
int prepare_fail(const std::string& s) { prepare_say("error: " + s); return EXIT_FAILURE; }
int prepare_block(const std::string& s) { prepare_say("bloquea: " + s); return EXIT_FAILURE; }   // falta Vulkan o una GPU compatible
int prepare_on(VkInstance instance) {
    const std::string driver = "Instala o actualiza el controlador de tu GPU.";
    uint64_t surface = 0;
    const VkAndroidSurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    uint64_t sa[4]{(uint64_t)instance, (uint64_t)&si, 0, (uint64_t)&surface};
    if ((VkResult)(int32_t)sp_vkCreateAndroidSurfaceKHR(sa, nullptr) != VK_SUCCESS) return prepare_fail("Vulkan no pudo usar la ventana. " + driver);
    const auto enumerate = instance_proc<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
    if (select_physical_device()) {
        g_gpu_selection = choose_gpu(instance, enumerate);
        if (g_gpu_selection->result == VK_ERROR_INCOMPATIBLE_DRIVER)
            return prepare_block("No hay una GPU compatible con el juego para gpu.dispositivo = \"" + g_plat->device_selector +
                                "\". Revisa ese ajuste en Configuración o actualiza el controlador de tu GPU.");
        if (g_gpu_selection->result != VK_SUCCESS) return prepare_fail(fmt("Vulkan no pudo buscar la GPU (%s). ", string_VkResult(g_gpu_selection->result)) + driver);
    }
    uint32_t count = 0;
    uint64_t ea[3]{(uint64_t)instance, (uint64_t)&count, 0};
    sp_vkEnumeratePhysicalDevices(ea, (void*)enumerate);
    std::vector<VkPhysicalDevice> devices(count);
    ea[2] = (uint64_t)devices.data();
    if (!count || (VkResult)(int32_t)sp_vkEnumeratePhysicalDevices(ea, (void*)enumerate) < 0) return prepare_block("Vulkan no encontró ninguna GPU. " + driver);
    const VkPhysicalDevice physical = devices[0];   // sin selector (Windows) el juego toma la primera
    VkPhysicalDeviceProperties props;
    instance_proc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(physical, &props);

    const std::string key = tex_pipelines_key(physical);
    std::vector<uint8_t> data;
    const char* problem = g_plat->load_pipelines(key, &data);
    if (!problem) {
        prepare_say(fmt("el caché de %s vale", props.deviceName));
        return EXIT_SUCCESS;
    }
    prepare_say(fmt("compila: el caché %s (%s)", problem, props.deviceName));

    // El dispositivo que pide el juego: una cola y todo lo que ofrece la GPU menos robustBufferAccess.
    VkPhysicalDeviceFeatures features;
    uint64_t fa[2]{(uint64_t)physical, (uint64_t)&features};
    sp_vkGetPhysicalDeviceFeatures(fa, (void*)instance_proc<PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures"));
    if (!features.textureCompressionBC) return prepare_block(std::string(props.deviceName) + " no admite texturas BC7, que el juego necesita. " + driver);
    features.robustBufferAccess = VK_FALSE;
    const float priority = 1;
    const char* swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    const VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &priority};
    const VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &qi, 0, nullptr, 1, &swapchain, &features};
    VkDevice device = VK_NULL_HANDLE;
    uint64_t da[4]{(uint64_t)physical, (uint64_t)&di, 0, (uint64_t)&device};
    g_tex_preparing = true;   // antes de vkCreateDevice, que ya empieza a compilar
    const auto created = (VkResult)(int32_t)sp_vkCreateDevice(da, (void*)instance_proc<PFN_vkCreateDevice>("vkCreateDevice"));
    if (created != VK_SUCCESS) return prepare_fail(fmt("%s no se pudo abrir con Vulkan (%s). ", props.deviceName, string_VkResult(created)) + driver);

    const int64_t start = now_ns();
    auto compiled = std::async(std::launch::async, [] { std::lock_guard l(g_tex_gpu_mu); return tex_gpu().ok; });
    while (compiled.wait_for(std::chrono::seconds(1)) != std::future_status::ready)
        prepare_say(fmt("shader %d de 2, %d s", g_tex_step.load(), (int)((now_ns() - start) / 1'000'000'000)));
    if (!compiled.get())
        return prepare_fail(fmt("El controlador de %s no pudo compilar el conversor de texturas (%s). Actualízalo y vuelve a intentarlo.", props.deviceName,
                                string_VkResult((VkResult)g_error_result.load())));
    const auto get = D<PFN_vkGetPipelineCacheData>("vkGetPipelineCacheData");
    size_t n = 0;
    if (!g_tex_pipelines || get(g_dev, g_tex_pipelines, &n, nullptr) != VK_SUCCESS) n = 0;
    data.resize(n);
    if (!n || get(g_dev, g_tex_pipelines, &n, data.data()) != VK_SUCCESS)
        return prepare_fail(fmt("El controlador de %s no entregó el conversor compilado. Actualízalo y vuelve a intentarlo.", props.deviceName));
    data.resize(n);
    if (!g_plat->save_pipelines(key, data))
        return prepare_fail(fmt("No se pudo guardar el conversor compilado (%s). Revisa el espacio libre y los permisos de la carpeta de caché.", std::strerror(errno)));
    prepare_say(fmt("guardado: %zu KB, %.1f s", n >> 10, (now_ns() - start) / 1e9));
    return EXIT_SUCCESS;
}
}  // namespace

int vk_prepare_converter() {
    if (tex_mode() == TEX_DRIVER) return EXIT_SUCCESS;   // no se usa
    const auto create = g_gipa ? instance_proc<PFN_vkCreateInstance>("vkCreateInstance") : nullptr;
    const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "Payback 3", 0, "Payback 3", 0, VK_API_VERSION_1_0};
    const VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app};
    VkInstance instance = VK_NULL_HANDLE;
    uint64_t a[3]{(uint64_t)&ci, 0, (uint64_t)&instance};
    if (!create || (VkResult)(int32_t)sp_vkCreateInstance(a, (void*)create) != VK_SUCCESS)
        return prepare_block("Vulkan no funciona en este equipo. Instala o actualiza el controlador de tu GPU.");
    const int code = prepare_on(instance);
    std::fflush(nullptr);
    std::_Exit(code);   // sin destruir nada: el proceso solo existe para esto
}
