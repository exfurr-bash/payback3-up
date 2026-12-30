// vk_dump.inc — depuración (M4): qué hay en cada render target de un frame. Lo incluye vulkan.cpp.
//
// PB3_VK_DUMP=ms: los 6 primeros frames completos después de ese instante (desde el primer present)
// se registran en OUT/dump/frame.txt (passes con sus imágenes, dibujos y dispatches, en el orden en que
// se graban) y después se copian todas las imágenes en las que el juego dibuja: una línea por imagen
// con mínimo/máximo/media/NaN por canal y un PNG recortado a [0, 1].
// shortcut: el layout de cada imagen se sigue por orden de GRABACIÓN y solo mip 0 / capa 0; vale
// mientras el juego envíe los command buffers en el orden en que los graba.

double dump_ms() { static double t = [] { const char* e = std::getenv("PB3_VK_DUMP"); return e && *e ? std::atof(e) : -1.0; }(); return t; }
bool dump_on() { return dump_ms() >= 0; }
struct DImg { int id; VkImageCreateInfo ci; VkImageLayout layout; };
std::mutex g_dmu;
std::map<VkImage, DImg> g_dimg;
std::map<VkImageView, VkImage> g_dview;
std::map<VkFramebuffer, std::vector<VkImage>> g_dfb;
std::map<VkRenderPass, std::vector<VkAttachmentDescription>> g_drp;
struct DPass { std::string txt; int draws = 0; bool swap = false; };
std::map<VkCommandBuffer, DPass> g_dpass;
FILE* g_dframe = nullptr;   // abierto solo mientras se graba el frame elegido
int g_dnext = 0;

std::string dname(VkImage i) {
    auto it = g_dimg.find(i);
    if (it == g_dimg.end()) return g_swap_images.count(i) ? "SWAPCHAIN" : "?";
    auto& c = it->second.ci;
    return fmt("#%d %s %ux%u", it->second.id, string_VkFormat(c.format) + 10, c.extent.width, c.extent.height);
}
void dump_image(VkImage i, const VkImageCreateInfo& ci) {
    if (!dump_on()) return;
    std::lock_guard<std::mutex> l(g_dmu);
    g_dimg[i] = {g_dnext++, ci, VK_IMAGE_LAYOUT_UNDEFINED};
}
void tex_forget(VkImage i);   // vk_tex.inc
uint64_t sp_vkDestroyImage(uint64_t* a, void* f) {
    tex_forget((VkImage)a[1]);
    if (may_scale_swapchain()) {
        std::lock_guard lock(g_mu);
        g_attachment_memory.erase((VkImage)a[1]);
    }
    if (dump_on()) { std::lock_guard<std::mutex> l(g_dmu); g_dimg.erase((VkImage)a[1]); }
    FWD(f, PFN_vkDestroyImage)(reinterpret_cast<VkDevice>(a[0]), (VkImage)a[1], nullptr);
    return 0;
}
void dump_view(VkImageView v, VkImage i) {
    if (!dump_on()) return;
    std::lock_guard<std::mutex> l(g_dmu);
    g_dview[v] = i;
}
void dump_renderpass(VkRenderPass r, const VkRenderPassCreateInfo& ci) {
    if (!dump_on()) return;
    std::lock_guard<std::mutex> l(g_dmu);
    g_drp[r].assign(ci.pAttachments, ci.pAttachments + ci.attachmentCount);
}
uint64_t sp_vkCreateFramebuffer(uint64_t* a, void* f) {
    auto ci = *reinterpret_cast<const VkFramebufferCreateInfo*>(a[1]);
    VkRenderPass original = ci.renderPass;
    if (have_scaled_swaps()) {
        std::lock_guard lock(g_mu);
        if (const auto pass = g_scaled_passes.find(original); pass != g_scaled_passes.end()) {
            for (uint32_t i = 0; i < ci.attachmentCount; ++i) {
                if (g_scaled_views.count(ci.pAttachments[i])) {
                    ci.renderPass = pass->second;
                    break;
                }
            }
        }
    }
    VkResult r = FWD(f, PFN_vkCreateFramebuffer)(reinterpret_cast<VkDevice>(a[0]), &ci, nullptr, reinterpret_cast<VkFramebuffer*>(a[3]));
    if (r == VK_SUCCESS && ci.renderPass != original) {
        std::lock_guard lock(g_mu);
        g_scaled_framebuffers.insert(*reinterpret_cast<VkFramebuffer*>(a[3]));
    }
    if (dump_on() && r == VK_SUCCESS) {
        std::lock_guard<std::mutex> l(g_dmu);
        auto& v = g_dfb[*reinterpret_cast<VkFramebuffer*>(a[3])];
        v.clear();
        for (uint32_t i = 0; i < ci.attachmentCount; i++) v.push_back(g_dview[ci.pAttachments[i]]);
    }
    return RES(r);
}
uint64_t sp_vkDestroyFramebuffer(uint64_t* a, void* f) {
    if (g_scale_present_fences) {
        std::lock_guard lock(g_mu);
        g_scaled_framebuffers.erase((VkFramebuffer)a[1]);
    }
    FWD(f, PFN_vkDestroyFramebuffer)(reinterpret_cast<VkDevice>(a[0]), (VkFramebuffer)a[1], nullptr);
    return 0;
}
uint64_t sp_vkCmdBeginRenderPass(uint64_t* a, void* f) {
    auto* bi = reinterpret_cast<const VkRenderPassBeginInfo*>(a[1]);
    if (dump_on()) {
        std::lock_guard<std::mutex> l(g_dmu);
        auto& im = g_dfb[bi->framebuffer];
        auto& at = g_drp[bi->renderPass];
        std::string s = fmt("cb %04x pass %ux%u", (unsigned)(a[0] >> 4 & 0xFFFF), bi->renderArea.extent.width, bi->renderArea.extent.height);
        for (size_t i = 0; i < im.size() && i < at.size(); i++) {
            auto it = g_dimg.find(im[i]);
            if (it != g_dimg.end()) it->second.layout = at[i].finalLayout;
            s += fmt("\n      %s  load %s store %s -> %s", dname(im[i]).c_str(), string_VkAttachmentLoadOp(at[i].loadOp) + 22,
                     string_VkAttachmentStoreOp(at[i].storeOp) + 23, string_VkImageLayout(at[i].finalLayout) + 16);
            if (at[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR && i < bi->clearValueCount) {
                const float* c = bi->pClearValues[i].color.float32;
                s += fmt(" (clear %g %g %g %g)", c[0], c[1], c[2], c[3]);
            }
        }
        if (g_dframe) g_dpass[reinterpret_cast<VkCommandBuffer>(a[0])] = {s, 0, s.find("SWAPCHAIN") != s.npos};
    }
    VkRenderPassBeginInfo scaled;
    if (have_scaled_swaps()) {
        std::lock_guard lock(g_mu);
        if (g_scaled_framebuffers.count(bi->framebuffer)) {
            if (const auto variant = g_scaled_passes.find(bi->renderPass); variant != g_scaled_passes.end()) {
                scaled = *bi;
                scaled.renderPass = variant->second;
                bi = &scaled;
            }
        }
    }
    FWD(f, PFN_vkCmdBeginRenderPass)(reinterpret_cast<VkCommandBuffer>(a[0]), bi, (VkSubpassContents)a[2]);
    return 0;
}
uint64_t sp_vkCmdEndRenderPass(uint64_t* a, void* f) {
    if (dump_on()) {
        std::lock_guard<std::mutex> l(g_dmu);
        auto it = g_dpass.find(reinterpret_cast<VkCommandBuffer>(a[0]));
        if (g_dframe && it != g_dpass.end()) std::fprintf(g_dframe, "%s\n      dibujos: %d\n", it->second.txt.c_str(), it->second.draws);
        if (it != g_dpass.end()) g_dpass.erase(it);
    }
    FWD(f, PFN_vkCmdEndRenderPass)(reinterpret_cast<VkCommandBuffer>(a[0]));
    return 0;
}
void dump_draw(uint64_t cb, const char* what, uint64_t n) {
    if (!dump_on()) return;
    std::lock_guard<std::mutex> l(g_dmu);
    auto it = g_dpass.find(reinterpret_cast<VkCommandBuffer>(cb));
    if (it == g_dpass.end()) return;
    it->second.draws++;
    if (it->second.swap) it->second.txt += fmt("\n        %s %u", what, (unsigned)n);
}
// Constantes y pipeline de lo que se dibuja en el swapchain (la composición final y la interfaz).
void tex_track_push(uint64_t* a);       // vk_tex.inc: estado de compute del juego
void tex_track_pipeline(uint64_t* a);
uint64_t sp_vkCmdPushConstants(uint64_t* a, void* f) {
    tex_track_push(a);
    if (dump_on()) {
        std::lock_guard<std::mutex> l(g_dmu);
        auto it = g_dpass.find(reinterpret_cast<VkCommandBuffer>(a[0]));
        if (it != g_dpass.end() && it->second.swap) {
            it->second.txt += fmt("\n        constantes (+%u):", (unsigned)a[3]);
            for (uint32_t i = 0; i < (uint32_t)a[4] / 4; i++) it->second.txt += fmt(" %g", ld<float>(a[5] + 4 * i));
            if (a[3] == 0) it->second.txt += "\n" + guest_backtrace(thread_ctx());
        }
    }
    FWD(f, PFN_vkCmdPushConstants)(reinterpret_cast<VkCommandBuffer>(a[0]), (VkPipelineLayout)a[1], (VkShaderStageFlags)a[2], (uint32_t)a[3], (uint32_t)a[4],
                                   reinterpret_cast<const void*>(a[5]));
    return 0;
}
// SPIR-V de cada shader en OUT/dump/sh_N.spv, y qué shaders tiene cada pipeline gráfico.
std::map<VkShaderModule, int> g_dsh;
std::map<VkPipeline, std::string> g_dpipe;
uint64_t sp_vkCreateShaderModule(uint64_t* a, void* f) {
    auto* ci = reinterpret_cast<const VkShaderModuleCreateInfo*>(a[1]);
    VkResult r = FWD(f, PFN_vkCreateShaderModule)(reinterpret_cast<VkDevice>(a[0]), ci, nullptr, reinterpret_cast<VkShaderModule*>(a[3]));
    if (dump_on() && r == VK_SUCCESS) {
        std::lock_guard<std::mutex> l(g_dmu);
        static int n = 0;
        mkdir((g_out + "/dump").c_str(), 0755);
        std::ofstream(g_out + fmt("/dump/sh_%d.spv", n), std::ios::binary).write(reinterpret_cast<const char*>(ci->pCode), (std::streamsize)ci->codeSize);
        g_dsh[*reinterpret_cast<VkShaderModule*>(a[3])] = n++;
    }
    return RES(r);
}
uint64_t sp_vkCreateGraphicsPipelines(uint64_t* a, void* f) {
    auto* ci = reinterpret_cast<const VkGraphicsPipelineCreateInfo*>(a[3]);
    auto* out = reinterpret_cast<VkPipeline*>(a[5]);
    VkResult r = FWD(f, PFN_vkCreateGraphicsPipelines)(reinterpret_cast<VkDevice>(a[0]), (VkPipelineCache)a[1], (uint32_t)a[2], ci, nullptr, out);
    if (dump_on() && r == VK_SUCCESS) {
        std::lock_guard<std::mutex> l(g_dmu);
        for (uint32_t i = 0; i < (uint32_t)a[2]; i++) {
            std::string t;
            for (uint32_t k = 0; k < ci[i].stageCount; k++) t += fmt(" sh_%d", g_dsh[ci[i].pStages[k].module]);
            g_dpipe[out[i]] = t;
        }
    }
    return RES(r);
}
uint64_t sp_vkCmdBindPipeline(uint64_t* a, void* f) {
    tex_track_pipeline(a);
    if (dump_on()) {
        std::lock_guard<std::mutex> l(g_dmu);
        auto it = g_dpass.find(reinterpret_cast<VkCommandBuffer>(a[0]));
        if (it != g_dpass.end() && it->second.swap) it->second.txt += "\n        pipeline" + g_dpipe[(VkPipeline)a[2]];
    }
    FWD(f, PFN_vkCmdBindPipeline)(reinterpret_cast<VkCommandBuffer>(a[0]), (VkPipelineBindPoint)a[1], (VkPipeline)a[2]);
    return 0;
}
uint64_t sp_vkCmdDraw(uint64_t* a, void* f) {
    dump_draw(a[0], "draw", a[1]);
    FWD(f, PFN_vkCmdDraw)(reinterpret_cast<VkCommandBuffer>(a[0]), (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3], (uint32_t)a[4]);
    return 0;
}
uint64_t sp_vkCmdDrawIndexed(uint64_t* a, void* f) {
    dump_draw(a[0], "drawIndexed", a[1]);
    FWD(f, PFN_vkCmdDrawIndexed)(reinterpret_cast<VkCommandBuffer>(a[0]), (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3], (int32_t)a[4], (uint32_t)a[5]);
    return 0;
}
uint64_t sp_vkCmdDrawIndexedIndirect(uint64_t* a, void* f) {
    dump_draw(a[0], "drawIndexedIndirect", a[3]);
    FWD(f, PFN_vkCmdDrawIndexedIndirect)(reinterpret_cast<VkCommandBuffer>(a[0]), (VkBuffer)a[1], a[2], (uint32_t)a[3], (uint32_t)a[4]);
    return 0;
}
uint64_t sp_vkCmdDispatch(uint64_t* a, void* f) {
    if (dump_on()) {
        std::lock_guard<std::mutex> l(g_dmu);
        if (g_dframe) std::fprintf(g_dframe, "cb %04x dispatch %ux%ux%u\n", (unsigned)(a[0] >> 4 & 0xFFFF), (unsigned)a[1], (unsigned)a[2], (unsigned)a[3]);
    }
    FWD(f, PFN_vkCmdDispatch)(reinterpret_cast<VkCommandBuffer>(a[0]), (uint32_t)a[1], (uint32_t)a[2], (uint32_t)a[3]);
    return 0;
}
uint64_t sp_vkCmdPipelineBarrier(uint64_t* a, void* f) {
    auto* im = reinterpret_cast<const VkImageMemoryBarrier*>(a[9]);
    std::vector<VkImageMemoryBarrier> scaled;
    if (a[8] && have_scaled_swaps()) {
        for (uint32_t i = 0; i < static_cast<uint32_t>(a[8]); ++i) {
            if (im[i].oldLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR || im[i].newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) {
                std::lock_guard lock(g_mu);
                if (!g_scaled_images.count(im[i].image)) continue;
                if (scaled.empty()) scaled.assign(im, im + a[8]);
                scaled[i].oldLayout = render_image_layout(im[i].oldLayout);
                scaled[i].newLayout = render_image_layout(im[i].newLayout);
            }
        }
        if (!scaled.empty()) im = scaled.data();
    }
    if (dump_on()) {
        std::lock_guard<std::mutex> l(g_dmu);
        for (uint32_t i = 0; i < (uint32_t)a[8]; i++) {
            auto it = g_dimg.find(im[i].image);
            if (it != g_dimg.end() && im[i].subresourceRange.baseMipLevel == 0 && im[i].subresourceRange.baseArrayLayer == 0) it->second.layout = im[i].newLayout;
        }
    }
    FWD(f, PFN_vkCmdPipelineBarrier)(reinterpret_cast<VkCommandBuffer>(a[0]), (VkPipelineStageFlags)a[1], (VkPipelineStageFlags)a[2], (VkDependencyFlags)a[3],
                                     (uint32_t)a[4], reinterpret_cast<const VkMemoryBarrier*>(a[5]), (uint32_t)a[6],
                                     reinterpret_cast<const VkBufferMemoryBarrier*>(a[7]), (uint32_t)a[8], im);
    return 0;
}

// ---------------------------------------------------------------- lectura de píxeles
float half_f(uint16_t h) {
    int e = h >> 10 & 31, m = h & 1023;
    float v = e == 31 ? (m ? NAN : INFINITY) : e ? std::ldexp((float)(m | 1024), e - 25) : std::ldexp((float)m, -24);
    return h & 0x8000 ? -v : v;
}
float small_f(uint32_t v, int mb) {   // flotantes sin signo de 11/10 bits (6/5 de mantisa)
    int e = v >> mb, m = v & ((1 << mb) - 1);
    return e == 31 ? (m ? NAN : INFINITY) : e ? std::ldexp((float)(m | 1 << mb), e - 15 - mb) : std::ldexp((float)m, -14 - mb);
}
// Bytes por píxel y canales (0 = formato que el volcado no sabe leer).
std::pair<int, int> px_info(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_UINT: return {1, 1};
        case VK_FORMAT_R8G8_UNORM: return {2, 2};
        case VK_FORMAT_R16_SFLOAT: return {2, 1};
        case VK_FORMAT_R16G16_SFLOAT: return {4, 2};
        case VK_FORMAT_R16G16B16A16_SFLOAT: return {8, 4};
        case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return {4, 1};
        case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UINT: return {4, 4};
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return {4, 4};
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return {4, 3};
        default: return {0, 0};
    }
}
void px_read(VkFormat f, const uint8_t* p, float* o) {
    uint32_t v = 0;
    std::memcpy(&v, p, std::min(4, px_info(f).first));
    auto h = [&](int i) { uint16_t x; std::memcpy(&x, p + 2 * i, 2); return half_f(x); };
    switch (f) {
        case VK_FORMAT_R16_SFLOAT: o[0] = h(0); break;
        case VK_FORMAT_R16G16_SFLOAT: o[0] = h(0), o[1] = h(1); break;
        case VK_FORMAT_R16G16B16A16_SFLOAT: for (int i = 0; i < 4; i++) o[i] = h(i); break;
        case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: std::memcpy(o, p, 4); break;
        case VK_FORMAT_R8G8B8A8_SNORM: for (int i = 0; i < 4; i++) o[i] = (int8_t)p[i] / 127.f; break;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: for (int i = 0; i < 3; i++) o[i] = (v >> 10 * i & 1023) / 1023.f; o[3] = (v >> 30) / 3.f; break;
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32: o[0] = small_f(v & 2047, 6), o[1] = small_f(v >> 11 & 2047, 6), o[2] = small_f(v >> 22, 5); break;
        default: for (int i = 0; i < px_info(f).first; i++) o[i] = p[i] / 255.f;
    }
}

void dump_targets(VkQueue q, uint32_t fam, FILE* o) {
#define DF(n) auto n = D<PFN_##n>(#n)
    DF(vkCreateCommandPool); DF(vkAllocateCommandBuffers); DF(vkBeginCommandBuffer); DF(vkEndCommandBuffer); DF(vkCmdPipelineBarrier);
    DF(vkCmdCopyImageToBuffer); DF(vkQueueSubmit); DF(vkQueueWaitIdle); DF(vkCreateBuffer); DF(vkGetBufferMemoryRequirements);
    DF(vkAllocateMemory); DF(vkBindBufferMemory); DF(vkMapMemory); DF(vkDestroyBuffer); DF(vkFreeMemory); DF(vkDestroyCommandPool);
#undef DF
    vkQueueWaitIdle(q);
    VkCommandPool pool;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, fam};
    vkCreateCommandPool(g_dev, &pci, nullptr, &pool);
    std::vector<std::pair<VkImage, DImg>> all;
    { std::lock_guard<std::mutex> l(g_dmu); all.assign(g_dimg.begin(), g_dimg.end()); }
    std::sort(all.begin(), all.end(), [](auto& x, auto& y) { return x.second.id < y.second.id; });
    for (auto& [img, d] : all) {
        auto& ci = d.ci;
        const VkImageUsageFlags drawn = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        auto [bpp, ch] = px_info(ci.format);
        if (!(ci.usage & drawn) || !(ci.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || d.layout == VK_IMAGE_LAYOUT_UNDEFINED || ci.samples != VK_SAMPLE_COUNT_1_BIT || !bpp) continue;
        bool depth = ci.usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        uint32_t w = ci.extent.width, h = ci.extent.height;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = (VkDeviceSize)w * h * bpp, bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkBuffer buf;
        if (vkCreateBuffer(g_dev, &bi, nullptr, &buf) != VK_SUCCESS) continue;
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(g_dev, buf, &mr);
        const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        uint32_t type = 0;
        while (type < g_memprops.memoryTypeCount && !((mr.memoryTypeBits >> type & 1) && (g_memprops.memoryTypes[type].propertyFlags & want) == want)) type++;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, type};
        VkDeviceMemory mem;
        if (type == g_memprops.memoryTypeCount || vkAllocateMemory(g_dev, &ai, nullptr, &mem) != VK_SUCCESS) { vkDestroyBuffer(g_dev, buf, nullptr); continue; }
        vkBindBufferMemory(g_dev, buf, mem, 0);
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cb;
        vkAllocateCommandBuffers(g_dev, &cai, &cb);
        VkCommandBufferBeginInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vkBeginCommandBuffer(cb, &cbi);
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.oldLayout = d.layout, b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        VkImageAspectFlags asp = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange = {asp | (ci.format == VK_FORMAT_D32_SFLOAT_S8_UINT ? (VkImageAspectFlags)VK_IMAGE_ASPECT_STENCIL_BIT : 0), 0, 1, 0, 1};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy rg{};
        rg.imageSubresource = {asp, 0, 0, 1};
        rg.imageExtent = {w, h, 1};
        vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &rg);
        std::swap(b.oldLayout, b.newLayout);
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT, b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        vkEndCommandBuffer(cb);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1, si.pCommandBuffers = &cb;
        vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(q);
        void* p = nullptr;
        vkMapMemory(g_dev, mem, 0, VK_WHOLE_SIZE, 0, &p);
        std::vector<uint8_t> rgba((size_t)w * h * 4, 255);
        float lo[4], hi[4], v[4];
        double sum[4] = {};
        size_t nan = 0, inf = 0;
        for (int c = 0; c < 4; c++) lo[c] = INFINITY, hi[c] = -INFINITY;
        for (size_t i = 0; i < (size_t)w * h; i++) {
            px_read(ci.format, static_cast<uint8_t*>(p) + i * bpp, v);
            for (int c = 0; c < ch; c++) {
                if (std::isnan(v[c])) { nan++; continue; }
                if (std::isinf(v[c])) { inf++; continue; }
                lo[c] = std::min(lo[c], v[c]), hi[c] = std::max(hi[c], v[c]), sum[c] += v[c];
            }
            for (int c = 0; c < 3; c++) rgba[i * 4 + c] = (uint8_t)(std::clamp(v[std::min(c, ch - 1)], 0.f, 1.f) * 255);
        }
        std::string name = dname(img);
        std::fprintf(o, "%-45s mips %u capas %u %s:", name.c_str(), ci.mipLevels, ci.arrayLayers, string_VkImageLayout(d.layout) + 16);
        for (int c = 0; c < ch; c++) std::fprintf(o, "  [%g, %g] media %g", lo[c], hi[c], sum[c] / ((double)w * h));
        std::fprintf(o, "%s\n", nan || inf ? fmt("  NaN %zu Inf %zu", nan, inf).c_str() : "");
        for (char& x : name) if (x == ' ') x = '_';
        if (w > 1 && h > 1) g_plat->save_png(g_out + "/dump/" + name.substr(1) + ".png", w, h, rgba.data());
        vkDestroyBuffer(g_dev, buf, nullptr);
        vkFreeMemory(g_dev, mem, nullptr);
    }
    vkDestroyCommandPool(g_dev, pool, nullptr);
}

// PB3_PEEK=off,off...: globales del juego (offsets hex en el .so) una vez por segundo en OUT/peek.tsv,
// como entero y como float.
void peek(double t_ms) {
    static const char* e = std::getenv("PB3_PEEK");
    static double next = 0;
    static FILE* o = e ? std::fopen((g_out + "/peek.tsv").c_str(), "w") : nullptr;
    if (!o || t_ms < next) return;
    if (next == 0) std::fprintf(o, "# g_base 0x%llx (quién escribe una global: PB3_GDB con watch *(unsigned*)(rt::g_base+OFF); ver scripts/m4_run.sh)\n", (unsigned long long)g_base);
    next = t_ms + 1000;
    std::fprintf(o, "%.0f", t_ms);
    for (const char* p = e; *p;) {
        char* q;
        uint32_t v = ld<uint32_t>(g_base + (std::strtoull(p, &q, 16) & ~3ull));
        float f;
        std::memcpy(&f, &v, 4);
        std::fprintf(o, "\t%llx=%x/%g", std::strtoull(p, nullptr, 16), v, f);
        p = *q ? q + 1 : q;
    }
    std::fprintf(o, "\n");
    std::fflush(o);
}

// En cada present: 0 = esperando el instante, 1 = grabando frames, 2 = hecho.
void dump_present(VkQueue q, double t_ms) {
    static int state = 0;
    if (!dump_on() || state == 2 || t_ms < dump_ms()) return;
    if (state == 0) {
        std::lock_guard<std::mutex> l(g_dmu);
        mkdir((g_out + "/dump").c_str(), 0755);
        g_dframe = std::fopen((g_out + "/dump/frame.txt").c_str(), "w");
        state = g_dframe ? 1 : 2;
        return;
    }
    static int frames = 0;
    FILE* o;
    {
        std::lock_guard<std::mutex> l(g_dmu);
        std::fprintf(g_dframe, "======== present %d a los %.1f ms\n", frames, t_ms);
        if (++frames < 6) return;
    }
    { std::lock_guard<std::mutex> l(g_dmu); o = g_dframe; g_dframe = nullptr; state = 2; }
    std::fprintf(o, "\n## imágenes\n");
    dump_targets(q, g_queue_family[q], o);
    std::fclose(o);
    log(fmt("volcado de render targets a los %.0f ms en dump/", t_ms));
}
