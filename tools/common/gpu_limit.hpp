// gpu_limit.hpp — gpu.limite_mb automático. Lo usan el runtime, con la GPU que recibe el juego, y pb3_config, para la ventana.
#pragma once

#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <cstdint>

constexpr int kAutoGpuMb = 2600;   // en port.toml, este valor significa automático
constexpr int kMaxAutoGpuMb = 12288;

// El 75 % de la VRAM con una GPU dedicada y más de 8 GB de RAM; en los demás casos, y si no se conoce la VRAM, kAutoGpuMb.
inline int auto_gpu_mb(int ram_mb, VkPhysicalDeviceType type, const VkPhysicalDeviceMemoryProperties& memory) {
    if (ram_mb <= 8192 || type != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) return kAutoGpuMb;
    VkDeviceSize vram = 0;   // el mayor de los locales: sin ReBAR, la parte visible a la CPU es otro
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i)
        if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) vram = std::max(vram, memory.memoryHeaps[i].size);
    const auto gib = (vram >> 30) + (vram >> 29 & 1);   // redondeada: el driver publica algo menos de la que tiene la tarjeta
    return static_cast<int>(std::clamp<VkDeviceSize>(gib * 768, kAutoGpuMb, kMaxAutoGpuMb));
}
