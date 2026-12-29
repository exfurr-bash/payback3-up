struct RenderImage {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize bytes = 0;
    VkCommandBuffer command = VK_NULL_HANDLE;
    VkSemaphore ready = VK_NULL_HANDLE;
    VkSemaphore captured = VK_NULL_HANDLE;
    VkFence presented = VK_NULL_HANDLE;
    bool present_pending = false;
};

struct ScaledSwap {
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<RenderImage> images;
};

struct PreparedRender {
    VkExtent2D extent{};
    VkFormat format{};
    VkImageUsageFlags usage{};
    ScaledSwap swap;
} g_prepared_render;   // imágenes reservadas desde el último present hasta la recreación

std::map<VkSwapchainKHR, ScaledSwap> g_scaled_swaps;
std::atomic<bool> g_have_scaled_swaps{false};
bool have_scaled_swaps() { return g_have_scaled_swaps.load(std::memory_order_relaxed); }
std::set<VkImage> g_scaled_images;
std::set<VkImageView> g_scaled_views;
std::set<VkFramebuffer> g_scaled_framebuffers;
std::map<VkRenderPass, VkRenderPass> g_scaled_passes;
VkDeviceSize g_scaled_bytes = 0;
VkDeviceSize g_scaled_peak = 0;
std::atomic<float> g_fixed_scene_scale{0.0f};
thread_local VkExtent2D t_swap_extent{};

struct AttachmentMemory { VkExtent2D extent, base; VkDeviceSize bytes; };
std::map<VkImage, AttachmentMemory> g_attachment_memory;
VkExtent2D g_attachment_base{};

bool same_extent(VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; }

VkExtent2D window_extent() {
    VkExtent2D extent{};
    g_plat->window_size(&extent.width, &extent.height);
    return extent;
}

uint64_t allocation_cap() {
    static const uint64_t cap = [] {   // la primera reserva llega con el dispositivo ya creado: g_phys es la GPU en uso
        if (const char* mb = std::getenv("PB3_VRAM_MB")) return std::strtoull(mb, nullptr, 10) << 20;
        VkPhysicalDeviceProperties gpu{};
        VkPhysicalDeviceMemoryProperties memory{};
        if (g_phys) {
            instance_proc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(g_phys, &gpu);
            instance_proc<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties")(g_phys, &memory);
        }
        const int mb = auto_gpu_mb(g_plat ? g_plat->ram_mb : 0, gpu.deviceType, memory);
        log(fmt("límite de memoria de GPU automático: %d MB (%s)", mb, gpu.deviceName));
        return static_cast<unsigned long long>(mb) << 20;
    }();
    return cap;
}

VkDeviceSize guest_allocated_bytes();
bool query_memory_budget(VkPhysicalDeviceMemoryProperties2& properties);

VkImageCreateInfo scaled_image_info(const VkSwapchainCreateInfoKHR& swap, VkExtent2D render) {
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = swap.imageFormat;
    image.extent = {render.width, render.height, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = swap.imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    return image;
}

const char* check_render_memory(const Swap& swap, VkExtent2D render) {
    // Presupuesta la nueva cadena de presentación y los adjuntos antes de retirar los actuales.
    // Los blancos de escena (incluidos los reducidos) siguen la proporción de la composición.
    const VkDeviceSize pixels = uint64_t(render.width) * render.height;
    const VkDeviceSize presentation = uint64_t(swap.ext.width) * swap.ext.height * 4 * swap.images.size();
    VkDeviceSize local;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        VkDeviceSize attachments = 0;
        for (const auto& [_, attachment] : g_attachment_memory) {
            const auto [w, h] = attachment.extent;
            const auto base = attachment.base;
            if (!base.width || !base.height) continue;
            const double expected_w = static_cast<double>(h) * base.width / base.height;
            if (w <= base.width + 16 && h <= base.height + 16 && std::abs(w - expected_w) <= 16) {
                const double ratio = static_cast<double>(pixels) / base.width / base.height;
                attachments += static_cast<VkDeviceSize>(std::ceil(attachment.bytes * ratio));
            }
        }
        // La recreación puede activar adjuntos que todavía no existen (carga, perfil gráfico o modo Foto).
        // Reserva como mínimo 192 bytes por píxel: los pases de escena a 1080p observaron unos 330 MiB.
        constexpr VkDeviceSize scene_bytes_per_pixel = 192;
        local = presentation + std::max(attachments, pixels * scene_bytes_per_pixel) + 2 * g::kVkBlock;
        const auto live = guest_allocated_bytes() + g_scaled_bytes;
        vlog(fmt("cambio de render: %llu MiB reservados o en uso + %llu MiB previstos (tope %llu MiB)",
                 (unsigned long long)(live >> 20), (unsigned long long)(local >> 20),
                 (unsigned long long)(allocation_cap() >> 20)));
        if (live + local > allocation_cap()) return "memoria insuficiente (PB3_VRAM_MB)";
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
    if (!query_memory_budget(properties)) return nullptr;
    const auto& memory = properties.memoryProperties;
    for (uint32_t heap = 0; heap < memory.memoryHeapCount; ++heap) {
        if ((memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) &&
            budget.heapBudget[heap] >= budget.heapUsage[heap] + local) return nullptr;
    }
    return "memoria insuficiente según el presupuesto de Vulkan";
}

const char* scale_supported(const VkSwapchainCreateInfoKHR& swap, VkExtent2D target, uint32_t& family) {
#ifndef _WIN32
    if (!g_scale_present_fences) return "el controlador no admite VK_EXT_swapchain_maintenance1";
#endif
    if (!(g_real_caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return "la superficie no admite TRANSFER_DST";
    if (swap.imageArrayLayers != 1 || swap.imageSharingMode != VK_SHARING_MODE_EXCLUSIVE || swap.flags)
        return "configuración de swapchain incompatible";
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_queue_family.empty()) return "no hay una cola gráfica con presentación";
        family = g_queue_family.begin()->second;
        for (auto [queue, index] : g_queue_family)
            if (index != family) return "el juego usa varias familias de colas";
    }
    VkBool32 present = VK_FALSE;
    if (instance_proc<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>("vkGetPhysicalDeviceSurfaceSupportKHR")(g_phys, family, swap.surface, &present) != VK_SUCCESS || !present)
        return "la cola gráfica no puede presentar en la superficie";
    uint32_t count = 0;
    auto queue_properties = instance_proc<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
    queue_properties(g_phys, &count, nullptr);
    std::vector<VkQueueFamilyProperties> queues(count);
    queue_properties(g_phys, &count, queues.data());
    if (family >= count || !(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) return "la cola de presentación no admite blit";
    VkFormatProperties props{};
    instance_proc<PFN_vkGetPhysicalDeviceFormatProperties>("vkGetPhysicalDeviceFormatProperties")(g_phys, swap.imageFormat, &props);
    constexpr auto features = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((props.optimalTilingFeatures & features) != features) return "el formato no admite blit lineal";
    VkImageFormatProperties image{};
    const VkImageUsageFlags usage = swap.imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (instance_proc<PFN_vkGetPhysicalDeviceImageFormatProperties>("vkGetPhysicalDeviceImageFormatProperties")(
            g_phys, swap.imageFormat, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &image) != VK_SUCCESS)
        return "el formato no admite el uso de las imágenes de render";
    VkPhysicalDeviceProperties device{};
    instance_proc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(g_phys, &device);
    if (!target.width || !target.height || target.width > image.maxExtent.width || target.height > image.maxExtent.height ||
        target.width > device.limits.maxFramebufferWidth || target.height > device.limits.maxFramebufferHeight)
        return "el tamaño de render supera los límites del dispositivo";
    return nullptr;
}

void destroy_scaled_swap(VkDevice device, ScaledSwap& swap) {
    if (swap.pool) D<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device, swap.pool, nullptr);
    VkDeviceSize freed = 0;
    for (const auto& img : swap.images) {
        if (img.present_pending) D<PFN_vkWaitForFences>("vkWaitForFences")(device, 1, &img.presented, VK_TRUE, UINT64_MAX);
        if (img.presented) D<PFN_vkDestroyFence>("vkDestroyFence")(device, img.presented, nullptr);
        if (img.ready) D<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device, img.ready, nullptr);
        if (img.captured) D<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device, img.captured, nullptr);
        if (img.image) D<PFN_vkDestroyImage>("vkDestroyImage")(device, img.image, nullptr);
        if (img.memory) D<PFN_vkFreeMemory>("vkFreeMemory")(device, img.memory, nullptr);
        freed += img.bytes;
    }
    std::lock_guard<std::mutex> lock(g_mu);
    g_scaled_bytes -= freed;
}

void discard_prepared_render(VkDevice device) {
    if (g_prepared_render.swap.images.empty()) return;
    destroy_scaled_swap(device, g_prepared_render.swap);
    g_prepared_render = {};
}

VkResult create_render_image(VkDevice device, const VkImageCreateInfo& info, const VkPhysicalDeviceMemoryProperties& memory,
                             VkDeviceSize* available, RenderImage& img) {
    VkResult result = D<PFN_vkCreateImage>("vkCreateImage")(device, &info, nullptr, &img.image);
    if (result != VK_SUCCESS) return result;
    VkMemoryRequirements req{};
    D<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(device, img.image, &req);
    uint32_t type = UINT32_MAX;
    bool device_local = false;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        const auto flags = memory.memoryTypes[i].propertyFlags;
        if (!(req.memoryTypeBits & (1u << i)) || !(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
            (flags & (VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT))) continue;
        device_local = true;
        if (req.size > available[memory.memoryTypes[i].heapIndex]) continue;
        type = i;
        if (!(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) break;
    }
    if (type == UINT32_MAX) return device_local ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_ERROR_FEATURE_NOT_PRESENT;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        const VkDeviceSize live = guest_allocated_bytes() + g_scaled_bytes;
        const uint32_t heap = memory.memoryTypes[type].heapIndex;
        if (live + req.size > allocation_cap()) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        const VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, type};
        result = D<PFN_vkAllocateMemory>("vkAllocateMemory")(device, &allocate, nullptr, &img.memory);
        if (result != VK_SUCCESS) return result;
        img.bytes = req.size;
        g_scaled_bytes += req.size;
        available[heap] -= req.size;
    }
    return D<PFN_vkBindImageMemory>("vkBindImageMemory")(device, img.image, img.memory, 0);
}

VkResult record_blit(VkCommandBuffer cmd, VkImage source, VkImage dest, VkExtent2D render, VkExtent2D window) {
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT};
    VkResult result = D<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(cmd, &begin);
    if (result != VK_SUCCESS) return result;
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = dest;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    auto pipeline_barrier = D<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(render.width), static_cast<int32_t>(render.height), 1};
    blit.dstOffsets[1] = {static_cast<int32_t>(window.width), static_cast<int32_t>(window.height), 1};
    D<PFN_vkCmdBlitImage>("vkCmdBlitImage")(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dest, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    // La transición de entrada del próximo render pass queda detrás de la lectura del blit.
    pipeline_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    return D<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(cmd);
}

VkResult allocate_scaled_images(VkDevice device, const VkSwapchainCreateInfoKHR& swap, VkExtent2D render,
                                uint32_t count, ScaledSwap& scaled) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
    const bool have_budget = query_memory_budget(properties);
    const auto& memory = properties.memoryProperties;
    if (!have_budget) instance_proc<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties")(g_phys, &properties.memoryProperties);
    VkDeviceSize available[VK_MAX_MEMORY_HEAPS]{};
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
        available[i] = have_budget ? budget.heapBudget[i] - std::min(budget.heapBudget[i], budget.heapUsage[i]) : memory.memoryHeaps[i].size;
    }
    const auto image = scaled_image_info(swap, render);
    const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    scaled.images.resize(count);
    for (auto& img : scaled.images) {
        VkResult result = create_render_image(device, image, memory, available, img);
        if (result != VK_SUCCESS) return result;
        result = D<PFN_vkCreateSemaphore>("vkCreateSemaphore")(device, &semaphore, nullptr, &img.ready);
        if (result != VK_SUCCESS) return result;
        result = D<PFN_vkCreateSemaphore>("vkCreateSemaphore")(device, &semaphore, nullptr, &img.captured);
        if (result != VK_SUCCESS) return result;
        result = D<PFN_vkCreateFence>("vkCreateFence")(device, &fence, nullptr, &img.presented);
        if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
}

VkResult create_scaled_swap(VkDevice device, const VkSwapchainCreateInfoKHR& swap, VkExtent2D render, uint32_t family,
                            const std::vector<VkImage>& real, ScaledSwap& scaled) {
    const uint32_t count = static_cast<uint32_t>(real.size());
    const VkImageUsageFlags usage = scaled_image_info(swap, render).usage;
    VkResult result;
    if (g_prepared_render.swap.images.size() == count && g_prepared_render.format == swap.imageFormat &&
        g_prepared_render.usage == usage && same_extent(g_prepared_render.extent, render)) {
        scaled.images.swap(g_prepared_render.swap.images);
    } else {
        discard_prepared_render(device);
        result = allocate_scaled_images(device, swap, render, count, scaled);
        if (result != VK_SUCCESS) return result;
    }
    const VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family};
    result = D<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device, &pool, nullptr, &scaled.pool);
    if (result != VK_SUCCESS) return result;
    const VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, scaled.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, count};
    std::vector<VkCommandBuffer> commands(count);
    result = D<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, &allocate, commands.data());
    if (result != VK_SUCCESS) return result;
    for (uint32_t i = 0; i < count; ++i) {
        auto& img = scaled.images[i];
        img.command = commands[i];
        result = record_blit(img.command, img.image, real[i], render, swap.imageExtent);
        if (result != VK_SUCCESS) return result;
    }
    return VK_SUCCESS;
}

RenderImage* scaled_image(VkSwapchainKHR swap, uint32_t index) {
    std::lock_guard<std::mutex> lock(g_mu);
    const auto it = g_scaled_swaps.find(swap);
    return it == g_scaled_swaps.end() ? nullptr : &it->second.images[index];
}

VkResult reuse_render_image(VkDevice device, RenderImage& image) {
    if (!image.present_pending) return VK_SUCCESS;
    // La adquisición sincroniza la imagen de WSI. La fence cubre también la última lectura de la imagen del juego.
    VkResult result = R<PFN_vkWaitForFences>("vkWaitForFences")(device, 1, &image.presented, VK_TRUE, UINT64_MAX);
    if (result != VK_SUCCESS) return result;
    result = R<PFN_vkResetFences>("vkResetFences")(device, 1, &image.presented);
    if (result == VK_SUCCESS) image.present_pending = false;
    return result;
}

VkResult submit_scaled_present(VkQueue queue, VkPresentInfoKHR& info, const RenderImage& image) {
    // El render del juego ya espera la adquisición. Cada imagen conserva su semáforo hasta que se readquiere.
    const VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    std::vector<VkPipelineStageFlags> stages;
    if (info.waitSemaphoreCount > 1) stages.assign(info.waitSemaphoreCount, transfer);
    const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, info.waitSemaphoreCount, info.pWaitSemaphores,
                              stages.empty() ? &transfer : stages.data(), 1, &image.command, 1, &image.ready};
    const VkResult result = R<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 1, &submit, VK_NULL_HANDLE);
    if (result == VK_SUCCESS) {
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &image.ready;
    }
    return result;
}

VkImageLayout render_image_layout(VkImageLayout layout) {
    return layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : layout;
}
