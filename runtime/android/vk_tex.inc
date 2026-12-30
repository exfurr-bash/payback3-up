// vk_tex.inc — texturas ASTC en un driver que no las tiene (M6). Se incluye en vulkan.cpp.
//
// El juego ve ASTC; la capa crea la imagen en BC7 (PB3_TEXTURAS=bc7) o RGBA8 (rgba8, depuración) y convierte los datos
// de cada vkCmdCopyBufferToImage:
//   - ruta CPU (el buffer es memoria mapeada): se leen al GRABAR el comando, se convierten (VkPlatform::convert_texture,
//     que tiene la caché en disco) a un staging propio y se graba la copia desde él. Vale porque el juego escribe el
//     staging antes de grabar: 0 de 203 regiones cambiaron entre grabar y enviar (PB3_VK_TEXLOG).
//   - ruta GPU (memoria que escribió la GPU: los mips que genera MipEncode en el primer arranque; después el juego los
//     guarda en su caché y llegan por la otra ruta): en el mismo command buffer, dos pases de compute (ASTC -> RGBA8 ->
//     BC7) y la copia desde su resultado. No se guarda en la caché: el siguiente arranque los convierte la CPU, mejor.
// Los temporales de cada command buffer se liberan con un fence propio tras enviarlo. Las barreras y semáforos del
// juego siguen valiendo: la copia es el mismo comando, sobre la misma imagen y en el mismo punto.
//
// PB3_VK_TEXLOG=1: OUT/texturas.tsv, una línea por región de cada copia desde o hacia una imagen ASTC: instante, hilo,
// origen y destino. Si el origen es memoria mapeada se guarda su hash al grabar el comando y se repite al enviarlo:
// así se sabe si el juego escribe el staging después de grabar.

struct TexImg { VkImageCreateInfo ci; AstcFmt af; };
std::map<VkImage, TexImg> g_tex;   // imágenes que el juego creó como ASTC (con g_mu)
struct CopySource { VkFormat format; uint32_t layers; };
std::map<VkImage, CopySource> g_copy_sources;   // formato real de las imágenes TRANSFER_SRC (con g_mu)

// ---------------------------------------------------------------- registro
struct TexPend { std::string line; const uint8_t* p; size_t n; uint64_t h; };
std::map<VkCommandBuffer, std::vector<TexPend>> g_tex_pend;
FILE* g_texlog = nullptr;
bool texlog() { static bool on = env_on("PB3_VK_TEXLOG"); return on; }
uint64_t fnv(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i + 8 <= n; i += 8) { uint64_t v; std::memcpy(&v, p + i, 8); h = (h ^ v) * 1099511628211ull; h ^= h >> 29; }
    return h;
}
void tex_line(const std::string& s) {   // con g_mu
    if (!g_texlog) {
        g_texlog = std::fopen((g_out + "/texturas.tsv").c_str(), "w");
        if (!g_texlog) return;
        std::fputs("# ms\thilo\torden\torigen\tdestino\tregión\tstaging al enviar\n", g_texlog);
    }
    std::fprintf(g_texlog, "%s\n", s.c_str());
    std::fflush(g_texlog);
}
std::string tex_name(VkImage i) {
    auto it = g_tex.find(i);
    if (it == g_tex.end()) return fmt("imagen %llx", (unsigned long long)i);
    auto& t = it->second;
    return fmt("%llx ASTC_%dx%d_%s %ux%u mips %u", (unsigned long long)i, t.af.bw, t.af.bh, t.af.srgb ? "SRGB" : "UNORM", t.ci.extent.width, t.ci.extent.height, t.ci.mipLevels);
}
std::string buf_name(VkBuffer b, uint8_t** map) {
    auto& x = g_bufs[b];
    auto it = g_mem_log.find(x.mem);
    const MemRow* r = it == g_mem_log.end() ? nullptr : &g_mem_rows[it->second];
    if (map) *map = r && r->map ? r->map + x.off : nullptr;
    return fmt("buffer %llx %llu KB uso 0x%x %s%s", (unsigned long long)b, (unsigned long long)(x.size >> 10), x.usage,
               r ? string_VkMemoryPropertyFlags(g_memprops.memoryTypes[r->type].propertyFlags).c_str() : "?", r && r->map ? " mapeado" : "");
}
std::string tex_head(const char* what) { return fmt("%.0f\t%x\t%s\t", since_oncreate_ms(), (unsigned)(uint64_t)pthread_self() >> 8 & 0xfffff, what); }
std::string sub_str(const VkImageSubresourceLayers& s, const VkOffset3D& o) { return fmt("mip %u capa %u+%u (%d,%d)", s.mipLevel, s.baseArrayLayer, s.layerCount, o.x, o.y); }

void tex_forget(VkImage i) {
    std::lock_guard l(g_mu);
    g_tex.erase(i);
    g_copy_sources.erase(i);
}

// ---------------------------------------------------------------- conversión
struct TexTmp { VkBuffer buf; VkDeviceMemory mem; uint64_t size; };
// Lo que el juego tiene puesto en compute en un command buffer: la ruta GPU lo pisa y lo vuelve a poner.
struct TexSets { VkPipelineLayout layout; std::vector<VkDescriptorSet> sets; std::vector<uint32_t> dyn; };
struct TexPush { VkPipelineLayout layout; VkShaderStageFlags stages; uint32_t offset; std::vector<uint8_t> data; };
struct TexCb {
    bool once = false;
    std::vector<TexTmp> tmp;
    VkPipeline pipe = VK_NULL_HANDLE;
    std::map<uint32_t, TexSets> sets;   // por el primer conjunto
    std::vector<TexPush> push;
};
std::map<VkCommandBuffer, TexCb> g_tex_cb;                 // temporales de lo grabado y aún no enviado (con g_mu)
struct TexFlight { VkFence fence; std::vector<TexTmp> tmp; };
std::vector<TexFlight> g_tex_flight;                       // enviados: se liberan cuando acabe su fence (con g_mu)
struct { uint64_t cpu = 0, gpu = 0, lost = 0, texels = 0, gpu_texels = 0, live = 0, peak = 0; double cpu_ms = 0; } g_tex_n;   // con g_mu

void tex_free(std::vector<TexTmp>& v) {   // con g_mu
    for (auto& t : v) {
        R<PFN_vkDestroyBuffer>("vkDestroyBuffer")(g_dev, t.buf, nullptr);
        R<PFN_vkFreeMemory>("vkFreeMemory")(g_dev, t.mem, nullptr);
        g_tex_n.live -= t.size;
    }
    v.clear();
}
void tex_reap() {   // con g_mu
    for (size_t i = 0; i < g_tex_flight.size();) {
        auto& f = g_tex_flight[i];
        if (driver_call("vkGetFenceStatus (texturas)", R<PFN_vkGetFenceStatus>("vkGetFenceStatus"), g_dev, f.fence) != VK_SUCCESS) { i++; continue; }
        tex_free(f.tmp);
        R<PFN_vkDestroyFence>("vkDestroyFence")(g_dev, f.fence, nullptr);
        g_tex_flight.erase(g_tex_flight.begin() + (long)i);
    }
}
// Un buffer temporal: en memoria de la CPU con caché (map) o solo de la GPU. buf NULL si falla.
TexTmp tex_buffer(uint64_t size, VkBufferUsageFlags usage, uint8_t** map) {
    TexTmp t{VK_NULL_HANDLE, VK_NULL_HANDLE, size};
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size, bi.usage = usage;
    if (R<PFN_vkCreateBuffer>("vkCreateBuffer")(g_dev, &bi, nullptr, &t.buf) != VK_SUCCESS) return {};
    VkMemoryRequirements mr;
    R<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(g_dev, t.buf, &mr);
    const VkMemoryPropertyFlags want = map ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, ~0u};
    for (uint32_t i = g_memprops.memoryTypeCount; i-- > 0;)
        if ((mr.memoryTypeBits >> i & 1) && (g_memprops.memoryTypes[i].propertyFlags & want) == want && !(g_memprops.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_PROTECTED_BIT)) ai.memoryTypeIndex = i;
    bool ok = ai.memoryTypeIndex != ~0u && R<PFN_vkAllocateMemory>("vkAllocateMemory")(g_dev, &ai, nullptr, &t.mem) == VK_SUCCESS;
    ok = ok && R<PFN_vkBindBufferMemory>("vkBindBufferMemory")(g_dev, t.buf, t.mem, 0) == VK_SUCCESS;
    if (ok && map) ok = R<PFN_vkMapMemory>("vkMapMemory")(g_dev, t.mem, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(map)) == VK_SUCCESS;
    if (!ok) {
        R<PFN_vkDestroyBuffer>("vkDestroyBuffer")(g_dev, t.buf, nullptr);
        if (t.mem) R<PFN_vkFreeMemory>("vkFreeMemory")(g_dev, t.mem, nullptr);
        return {};
    }
    std::lock_guard l(g_mu);
    g_tex_n.live += size, g_tex_n.peak = std::max(g_tex_n.peak, g_tex_n.live);
    return t;
}
// Los datos ASTC de una región: bloques por fila y por capa en el buffer (bufferRowLength e ImageHeight van en píxeles).
struct TexSrc { uint32_t bx, by, row, layer; };
TexSrc tex_src(const VkBufferImageCopy& r, const AstcFmt& af) {
    TexSrc s;
    s.bx = (r.imageExtent.width + af.bw - 1) / af.bw, s.by = (r.imageExtent.height + af.bh - 1) / af.bh;
    s.row = r.bufferRowLength ? (r.bufferRowLength + af.bw - 1) / af.bw : s.bx;
    s.layer = s.row * (r.bufferImageHeight ? (r.bufferImageHeight + af.bh - 1) / af.bh : s.by);
    return s;
}
uint64_t tex_bytes(uint32_t w, uint32_t h) { return tex_mode() == TEX_BC7 ? (uint64_t)((w + 3) / 4) * ((h + 3) / 4) * 16 : (uint64_t)w * h * 4; }
void tex_problem(const std::string& s) {
    { std::lock_guard l(g_mu); g_tex_n.lost++; }
    vlog("TEXTURAS: " + s);
    if (first_time("tex " + s.substr(0, 20))) log("texturas: " + s);
}

// ---------------------------------------------------------------- estado de compute del juego
void tex_track_pipeline(uint64_t* a) {
    if (tex_mode() == TEX_DRIVER || a[1] != VK_PIPELINE_BIND_POINT_COMPUTE) return;
    std::lock_guard l(g_mu);
    g_tex_cb[reinterpret_cast<VkCommandBuffer>(a[0])].pipe = (VkPipeline)a[2];
}
void tex_track_push(uint64_t* a) {
    if (tex_mode() == TEX_DRIVER || !(a[2] & VK_SHADER_STAGE_COMPUTE_BIT)) return;
    auto* p = reinterpret_cast<const uint8_t*>(a[5]);
    TexPush n{(VkPipelineLayout)a[1], (VkShaderStageFlags)a[2], (uint32_t)a[3], {p, p + (uint32_t)a[4]}};
    std::lock_guard l(g_mu);
    auto& v = g_tex_cb[reinterpret_cast<VkCommandBuffer>(a[0])].push;
    v.erase(std::remove_if(v.begin(), v.end(), [&](auto& x) { return x.offset >= n.offset && x.offset + x.data.size() <= n.offset + n.data.size(); }), v.end());
    v.push_back(std::move(n));
}
uint64_t sp_vkCmdBindDescriptorSets(uint64_t* a, void* f) {   // (cb, punto, layout, primero, n, conjuntos, n dinámicos, dinámicos)
    auto cb = reinterpret_cast<VkCommandBuffer>(a[0]);
    auto* sets = reinterpret_cast<const VkDescriptorSet*>(a[5]);
    auto* dyn = reinterpret_cast<const uint32_t*>(a[7]);
    if (tex_mode() != TEX_DRIVER && a[1] == VK_PIPELINE_BIND_POINT_COMPUTE) {
        std::lock_guard l(g_mu);
        auto& m = g_tex_cb[cb].sets;
        m.erase(m.lower_bound((uint32_t)a[3]), m.lower_bound((uint32_t)a[3] + (uint32_t)a[4]));
        m[(uint32_t)a[3]] = {(VkPipelineLayout)a[2], {sets, sets + (uint32_t)a[4]}, {dyn, dyn + (uint32_t)a[6]}};
    }
    FWD(f, PFN_vkCmdBindDescriptorSets)(cb, (VkPipelineBindPoint)a[1], (VkPipelineLayout)a[2], (uint32_t)a[3], (uint32_t)a[4], sets, (uint32_t)a[6], dyn);
    return 0;
}
void tex_restore(VkCommandBuffer cb) {
    std::lock_guard l(g_mu);
    TexCb& c = g_tex_cb[cb];
    for (auto& [first, s] : c.sets)
        R<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets")(cb, VK_PIPELINE_BIND_POINT_COMPUTE, s.layout, first, (uint32_t)s.sets.size(), s.sets.data(), (uint32_t)s.dyn.size(), s.dyn.data());
    for (auto& p : c.push) R<PFN_vkCmdPushConstants>("vkCmdPushConstants")(cb, p.layout, p.stages, p.offset, (uint32_t)p.data.size(), p.data.data());
    if (c.pipe) R<PFN_vkCmdBindPipeline>("vkCmdBindPipeline")(cb, VK_PIPELINE_BIND_POINT_COMPUTE, c.pipe);
}

// ---------------------------------------------------------------- ruta GPU
struct TexParams { uint32_t src, row; int32_t w, h, bw, bh; };   // Params de astc_decode.wgsl; bc7_encode.wgsl usa {w, h}
struct TexGpu {
    bool ok = false;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkPipeline decode, encode;
    PFN_vkCmdPushDescriptorSetKHR push;
    TexTmp lut{}, rgba{}, bc7{};   // rgba y bc7: de paso, compartidos por todos los command buffers (hay una sola cola)
};
// El codificador puede tardar segundos o minutos en compilar. El lanzador lo hace antes de abrir el juego (vk_prepare.inc) y deja
// el VkPipelineCache en disco; el juego solo lo carga. Si falta o no vale, compila como si no existiera.
VkPipelineCache g_tex_pipelines = VK_NULL_HANDLE;
bool g_tex_loaded = false;
std::atomic<int> g_tex_step{0};   // el shader que se compila: 1 o 2
std::string tex_pipelines_key(VkPhysicalDevice physical) {
    VkPhysicalDeviceProperties p;
    instance_proc<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(physical, &p);
    std::string key = fmt("%08x %08x %08x ", p.vendorID, p.deviceID, p.driverVersion);
    key.append(reinterpret_cast<const char*>(p.pipelineCacheUUID), VK_UUID_SIZE);
    key.append(reinterpret_cast<const char*>(g_plat->tex_decode), g_plat->tex_decode_bytes);
    return key.append(reinterpret_cast<const char*>(g_plat->tex_encode), g_plat->tex_encode_bytes);
}
void tex_open_pipelines() {
    std::vector<uint8_t> data;
    if (!g_tex_preparing) {
        if (!g_plat->load_pipelines) return;
        const char* problem = g_plat->load_pipelines(tex_pipelines_key(g_phys), &data);
        const std::string s = std::string("conversor BC7: el caché de pipelines ") + (problem ? problem : "vale");
        log(s), vlog(s);
        if (problem) return;
    }
    VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, data.size(), data.data()};
    if (const VkResult r = D<PFN_vkCreatePipelineCache>("vkCreatePipelineCache")(g_dev, &ci, nullptr, &g_tex_pipelines); r != VK_SUCCESS) {
        g_tex_pipelines = VK_NULL_HANDLE;
        log(fmt("conversor BC7: vkCreatePipelineCache = %s", string_VkResult(r)));
    }
    g_tex_loaded = g_tex_pipelines && !g_tex_preparing;
}
VkPipeline tex_pipeline(const char* what, VkPipelineLayout layout, const uint32_t* spv, size_t n) {
    // Cada línea va a stderr.txt al momento: si el driver no vuelve, queda el inicio sin su fin.
    auto note = [&](const std::string& t) { log(fmt("conversor BC7, %s: ", what) + t); vlog(fmt("conversor BC7, %s: ", what) + t); };
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, n, spv};
    VkShaderModule m;
    if (const VkResult r = driver_call("vkCreateShaderModule (conversor BC7)", R<PFN_vkCreateShaderModule>("vkCreateShaderModule"), g_dev, &mi, nullptr, &m); r != VK_SUCCESS) {
        note(fmt("vkCreateShaderModule = %s", string_VkResult(r)));
        return VK_NULL_HANDLE;
    }
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = layout;
    VkPipeline p = VK_NULL_HANDLE;
    g_tex_step = spv == g_plat->tex_encode ? 2 : 1;
    note(fmt("empieza a compilar a los %.1f s de onCreate", since_oncreate_ms() / 1000));
    const int64_t start = now_ns();
    const VkResult r = driver_call("vkCreateComputePipelines (conversor BC7)", [&] {
        // PB3_BC7_RETRASO=segundos: imita un driver que tarda en compilar el codificador (solo para pruebas).
        static const int delay = std::getenv("PB3_BC7_RETRASO") ? std::atoi(std::getenv("PB3_BC7_RETRASO")) : 0;
        if (spv == g_plat->tex_encode && delay > 0 && !g_tex_loaded) std::this_thread::sleep_for(std::chrono::seconds(delay));
        return R<PFN_vkCreateComputePipelines>("vkCreateComputePipelines")(g_dev, g_tex_pipelines, 1, &ci, nullptr, &p);
    });
    note(fmt("termina a los %.1f s, en %.0f ms: %s", since_oncreate_ms() / 1000, (now_ns() - start) / 1e6, string_VkResult(r)));
    R<PFN_vkDestroyShaderModule>("vkDestroyShaderModule")(g_dev, m, nullptr);
    return p;
}
TexGpu& tex_gpu() {   // con g_tex_gpu_mu
    static TexGpu g = [] {
        TexGpu x;
        if (!g_plat || !g_plat->tex_decode) return x;
        x.push = D<PFN_vkCmdPushDescriptorSetKHR>("vkCmdPushDescriptorSetKHR");
        if (!x.push) {
            log("Vulkan: falta la función vkCmdPushDescriptorSetKHR");
            return x;
        }
        VkDescriptorSetLayoutBinding b[3];
        for (uint32_t i = 0; i < 3; i++) b[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, 3, b};
        if (R<PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout")(g_dev, &li, nullptr, &x.dsl) != VK_SUCCESS) return x;
        VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(TexParams)};
        VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &x.dsl, 1, &pr};
        if (R<PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout")(g_dev, &pi, nullptr, &x.layout) != VK_SUCCESS) return x;
        tex_open_pipelines();
        x.decode = tex_pipeline("decodificador", x.layout, g_plat->tex_decode, g_plat->tex_decode_bytes);
        x.encode = tex_pipeline("codificador", x.layout, g_plat->tex_encode, g_plat->tex_encode_bytes);
        x.ok = x.decode && x.encode;
        return x;
    }();
    return g;
}
// Sin el caché de disco, compilar el codificador le cuesta a RADV entre 6 y 34 s: se empieza al crear el dispositivo, en otro
// hilo, para no parar el que sube los mips hasta que los necesite.
void tex_gpu_warm() { std::thread([] { std::lock_guard l(g_tex_gpu_mu); tex_gpu(); }).detach(); }
// Graba la conversión y la copia de las regiones (ya con bufferOffset del juego) de un buffer de la GPU.
void tex_upload_gpu(VkCommandBuffer cb, VkBuffer buf, const TexImg& t, VkImage img, VkImageLayout layout, uint32_t n, const VkBufferImageCopy* rg, PFN_vkCmdCopyBufferToImage copy) {
    uint64_t need = 0;
    for (uint32_t i = 0; i < n; i++) need = std::max(need, (uint64_t)((rg[i].imageExtent.width + 3) & ~3u) * ((rg[i].imageExtent.height + 3) & ~3u));
    VkBuffer lut, rgba, bc7;
    TexGpu* g;
    {
        std::lock_guard l(g_tex_gpu_mu);
        g = &tex_gpu();
        if (g->ok && !g->lut.buf) {
            uint8_t* p = nullptr;
            g->lut = tex_buffer(g_plat->tex_lut_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &p);
            if (p) std::memcpy(p, g_plat->tex_lut, g_plat->tex_lut_bytes);
        }
        if (g->ok && g->rgba.size < need * 4) {
            // El primero ya vale para el mip 1 de 4096x4096, el mayor del juego.
            // shortcut: si hiciera falta crecer, los anteriores no se liberan (pueden estar en uso).
            need = std::max<uint64_t>(need, 2048 * 2048);
            g->rgba = tex_buffer(need * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nullptr);
            g->bc7 = tex_buffer(need, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, nullptr);
        }
        lut = g->lut.buf, rgba = g->rgba.buf, bc7 = g->bc7.buf;
    }
    VkBufferUsageFlags usage;
    { std::lock_guard l(g_mu); usage = g_bufs[buf].usage; }
    if (!g->ok || !lut || !rgba || !bc7 || !(usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) { tex_problem("ruta GPU no disponible"); return; }
    auto bind = [&](VkPipeline p, std::initializer_list<VkBuffer> bufs, const void* pc, uint32_t size) {
        VkDescriptorBufferInfo bi[3];
        VkWriteDescriptorSet w[3];
        uint32_t k = 0;
        for (VkBuffer b : bufs) {
            bi[k] = {b, 0, VK_WHOLE_SIZE};
            w[k] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, k, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi[k], nullptr};
            k++;
        }
        R<PFN_vkCmdBindPipeline>("vkCmdBindPipeline")(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
        g->push(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g->layout, 0, k, w);
        R<PFN_vkCmdPushConstants>("vkCmdPushConstants")(cb, g->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, size, pc);
    };
    auto barrier = [&](VkPipelineStageFlags from, VkAccessFlags fa, VkPipelineStageFlags to, VkAccessFlags ta) {
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, fa, ta};
        R<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(cb, from, to, 0, 1, &mb, 0, nullptr, 0, nullptr);
    };
    auto dispatch = R<PFN_vkCmdDispatch>("vkCmdDispatch");
    const VkPipelineStageFlags CS = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, TR = VK_PIPELINE_STAGE_TRANSFER_BIT;
    uint64_t done = 0, texels = 0;
    for (uint32_t i = 0; i < n; i++) {
        const TexSrc s = tex_src(rg[i], t.af);
        for (uint32_t c = 0; c < rg[i].imageSubresource.layerCount; c++) {
            VkBufferImageCopy r = rg[i];
            const uint32_t w = r.imageExtent.width, h = r.imageExtent.height, w4 = (w + 3) & ~3u, h4 = (h + 3) & ~3u;
            // Lo que escribió la GPU (el juego solo lo hizo visible para la copia) y lo que aún lean de rgba y bc7.
            barrier(CS | TR, VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, CS, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            TexParams p{(uint32_t)((r.bufferOffset + (uint64_t)c * s.layer * 16) / 4), s.row, (int32_t)w, (int32_t)h, t.af.bw, t.af.bh};
            bind(g->decode, {buf, rgba, lut}, &p, sizeof p);
            dispatch(cb, (w4 + 7) / 8, (h4 + 7) / 8, 1);
            if (tex_mode() == TEX_BC7) {
                barrier(CS, VK_ACCESS_SHADER_WRITE_BIT, CS, VK_ACCESS_SHADER_READ_BIT);
                const uint32_t e[2] = {w, h};
                bind(g->encode, {rgba, bc7, lut}, e, sizeof e);
                dispatch(cb, (w4 / 4 + 7) / 8, (h4 / 4 + 7) / 8, 1);
            }
            barrier(CS, VK_ACCESS_SHADER_WRITE_BIT, TR, VK_ACCESS_TRANSFER_READ_BIT);
            r.bufferOffset = 0, r.bufferRowLength = w4, r.bufferImageHeight = h4;
            r.imageSubresource.baseArrayLayer += c, r.imageSubresource.layerCount = 1;
            copy(cb, tex_mode() == TEX_BC7 ? bc7 : rgba, img, layout, 1, &r);
            done++, texels += (uint64_t)w * h;
        }
    }
    tex_restore(cb);
    std::lock_guard l(g_mu);
    g_tex_n.gpu += done, g_tex_n.gpu_texels += texels;
}

// ---------------------------------------------------------------- comparación de calidad
// PB3_TEXTURAS=rgba8 PB3_TEX_AB=1: se guarda el ASTC de todo lo subido y la orden "texturas" del guion (vk_tex_swap)
// cambia el contenido de las mismas imágenes, entre dos frames, por ASTC -> BC7 -> RGBA8, que es lo que la GPU ve con BC7;
// otra vez, y vuelve el original. Así se fotografía la misma escena congelada con las dos versiones.
// PB3_TEX_AB=2, control: los colores de la versión BC7 van invertidos, para ver que el cambio llega a la pantalla.
struct TexKept { VkImage img; AstcFmt af; VkImageSubresourceLayers sub; VkExtent3D ext; std::vector<uint8_t> astc; };
std::vector<TexKept> g_tex_kept;   // con g_mu
std::atomic<bool> g_tex_swap{false};
void tex_ab_keep(VkImage img, const TexImg& t, const VkBufferImageCopy& r, uint32_t layer, const uint8_t* p, size_t n) {
    static const bool on = env_on("PB3_TEX_AB");
    if (!on || tex_mode() != TEX_RGBA8) return;
    VkImageSubresourceLayers sub = r.imageSubresource;
    sub.baseArrayLayer += layer, sub.layerCount = 1;
    std::lock_guard l(g_mu);
    g_tex_kept.push_back({img, t.af, sub, r.imageExtent, {p, p + n}});
}
void tex_swap_present(VkQueue q) {   // en vkQueuePresentKHR: la cola es de este hilo
    if (!g_tex_swap.exchange(false)) return;
    static bool via_bc7 = false;
    via_bc7 = !via_bc7;
    std::vector<TexKept> kept;
    uint32_t fam;
    { std::lock_guard l(g_mu); for (auto& k : g_tex_kept) if (g_tex.count(k.img)) kept.push_back(k); fam = g_queue_family[q]; }
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, fam};
    VkCommandPool pool;
    VkCommandBuffer cb;
    D<PFN_vkCreateCommandPool>("vkCreateCommandPool")(g_dev, &pi, nullptr, &pool);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    D<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(g_dev, &ai, &cb);
    auto idle = D<PFN_vkQueueWaitIdle>("vkQueueWaitIdle");
    idle(q);
    int bad = 0;
    for (auto& k : kept) {
        uint8_t* p = nullptr;
        TexTmp t = tex_buffer((uint64_t)k.ext.width * k.ext.height * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &p);
        if (!t.buf || !g_plat->convert_texture(k.af.bw, k.af.bh, (int)k.ext.width, (int)k.ext.height, k.astc.data(), via_bc7 ? VkPlatform::TO_RGBA8_VIA_BC7 : VkPlatform::TO_RGBA8, p)) { bad++; continue; }
        static const bool control = std::string_view(std::getenv("PB3_TEX_AB")) == "2";
        if (control && via_bc7) for (size_t i = 0; i < (size_t)k.ext.width * k.ext.height * 4; i++) if (i % 4 != 3) p[i] ^= 0xff;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        D<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(cb, &bi);
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, k.img, {VK_IMAGE_ASPECT_COLOR_BIT, k.sub.mipLevel, 1, k.sub.baseArrayLayer, 1}};
        auto barrier = D<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
        barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy r{0, 0, 0, k.sub, {0, 0, 0}, k.ext};
        D<PFN_vkCmdCopyBufferToImage>("vkCmdCopyBufferToImage")(cb, t.buf, k.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        std::swap(b.oldLayout, b.newLayout), b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        D<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(cb);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb, 0, nullptr};
        D<PFN_vkQueueSubmit>("vkQueueSubmit")(q, 1, &si, VK_NULL_HANDLE);
        idle(q);
        std::vector<TexTmp> v{t};
        std::lock_guard l(g_mu);
        tex_free(v);
    }
    D<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(g_dev, pool, nullptr);
    log(fmt("texturas: %zu regiones cambiadas a %s, %d con fallos", kept.size(), via_bc7 ? "BC7" : "ASTC", bad));
}

// Convierte las regiones y graba la copia.
void tex_upload(VkCommandBuffer cb, VkBuffer buf, VkImage img, VkImageLayout layout, uint32_t n, const VkBufferImageCopy* rg, PFN_vkCmdCopyBufferToImage copy) {
    TexImg t;
    uint8_t* map;
    {
        std::lock_guard l(g_mu);
        t = g_tex[img];
        buf_name(buf, &map);
    }
    std::vector<VkBufferImageCopy> out;
    uint64_t total = 0;
    for (uint32_t i = 0; i < n; i++) {
        VkBufferImageCopy r = rg[i];
        // shortcut: un desplazamiento que no sea múltiplo de 4 obligaría a rehacer bloques BC7 a medias con los píxeles
        // vecinos; el juego siempre sube mips enteros (0c). Si un día aparece, se verá en el registro.
        if (tex_mode() == TEX_BC7 && ((r.imageOffset.x | r.imageOffset.y) & 3)) { tex_problem(fmt("región sin alinear a 4 en (%d,%d)", r.imageOffset.x, r.imageOffset.y)); continue; }
        r.bufferRowLength = r.bufferImageHeight = 0;
        r.bufferOffset = total;
        out.push_back(r);
        total += tex_bytes(r.imageExtent.width, r.imageExtent.height) * r.imageSubresource.layerCount;
    }
    if (out.empty()) return;
    if (!map) {
        for (uint32_t i = 0, k = 0; i < n; i++)   // las mismas regiones, con su sitio en el buffer del juego
            if (k < out.size() && !(tex_mode() == TEX_BC7 && ((rg[i].imageOffset.x | rg[i].imageOffset.y) & 3))) out[k++] = rg[i];
        tex_upload_gpu(cb, buf, t, img, layout, (uint32_t)out.size(), out.data(), copy);
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    uint8_t* dst = nullptr;
    TexTmp tmp = tex_buffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &dst);
    if (!tmp.buf) { tex_problem("sin memoria para el staging"); return; }
    uint64_t texels = 0;
    for (uint32_t i = 0, k = 0; i < n; i++) {
        auto& r = rg[i];
        if (tex_mode() == TEX_BC7 && ((r.imageOffset.x | r.imageOffset.y) & 3)) continue;
        const TexSrc s = tex_src(r, t.af);
        const uint32_t w = r.imageExtent.width, h = r.imageExtent.height;
        uint8_t* o = dst + out[k++].bufferOffset;
        for (uint32_t c = 0; c < r.imageSubresource.layerCount; c++, o += tex_bytes(w, h), texels += (uint64_t)w * h) {
            const uint8_t* p = map + r.bufferOffset + (uint64_t)c * s.layer * 16;
            std::vector<uint8_t> tight;
            if (s.row != s.bx) {
                tight.resize((size_t)s.bx * s.by * 16);
                for (uint32_t y = 0; y < s.by; y++) std::memcpy(&tight[(size_t)y * s.bx * 16], p + (uint64_t)y * s.row * 16, (size_t)s.bx * 16);
                p = tight.data();
            }
            tex_ab_keep(img, t, r, c, p, (size_t)s.bx * s.by * 16);
            if (!g_plat || !g_plat->convert_texture || !g_plat->convert_texture(t.af.bw, t.af.bh, (int)w, (int)h, p, tex_mode() == TEX_BC7 ? VkPlatform::TO_BC7 : VkPlatform::TO_RGBA8, o)) {
                tex_problem("no se pudo convertir una región");
                std::memset(o, 0, tex_bytes(w, h));
            }
        }
    }
    copy(cb, tmp.buf, img, layout, (uint32_t)out.size(), out.data());
    std::lock_guard l(g_mu);
    g_tex_cb[cb].tmp.push_back(tmp);
    g_tex_n.cpu += out.size(), g_tex_n.texels += texels;
    g_tex_n.cpu_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
uint64_t sp_vkBeginCommandBuffer(uint64_t* a, void* f) {
    auto* bi = reinterpret_cast<const VkCommandBufferBeginInfo*>(a[1]);
    if (tex_mode() != TEX_DRIVER) {
        std::lock_guard l(g_mu);
        // Si se vuelve a grabar ya no está en uso: lo que quede de la vez anterior sobra.
        // shortcut: los temporales de un command buffer grabado y destruido sin enviarlo se quedan hasta que se reutilice
        // su handle; el juego envía todo lo que graba.
        TexCb& c = g_tex_cb[reinterpret_cast<VkCommandBuffer>(a[0])];
        tex_free(c.tmp);
        c.pipe = VK_NULL_HANDLE, c.sets.clear(), c.push.clear();
        c.once = bi->flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    }
    return RES(FWD(f, PFN_vkBeginCommandBuffer)(reinterpret_cast<VkCommandBuffer>(a[0]), bi));
}
std::string tex_report() {   // con g_mu
    return fmt("modo %s: %llu regiones por la CPU (%.0f Mtexels, %.0f ms), %llu por la GPU (%.0f Mtexels), %llu sin convertir; temporales: pico %llu MB, vivos %llu MB",
               tex_mode() == TEX_BC7 ? "bc7" : "rgba8", (unsigned long long)g_tex_n.cpu, g_tex_n.texels / 1e6, g_tex_n.cpu_ms, (unsigned long long)g_tex_n.gpu, g_tex_n.gpu_texels / 1e6,
               (unsigned long long)g_tex_n.lost, (unsigned long long)(g_tex_n.peak >> 20), (unsigned long long)(g_tex_n.live >> 20));
}

uint64_t sp_vkCmdCopyBufferToImage(uint64_t* a, void* f) {   // (cb, buffer, imagen, layout, n, regiones)
    auto* rg = reinterpret_cast<const VkBufferImageCopy*>(a[5]);
    if (texlog()) {
        std::lock_guard l(g_mu);
        if (auto it = g_tex.find((VkImage)a[2]); it != g_tex.end())
            for (uint32_t i = 0; i < (uint32_t)a[4]; i++) {
                auto& r = rg[i];
                AstcFmt af = it->second.af;
                size_t n = (size_t)((r.imageExtent.width + af.bw - 1) / af.bw) * ((r.imageExtent.height + af.bh - 1) / af.bh) * 16;
                uint8_t* map;
                std::string s = tex_head("CopyBufferToImage") + buf_name((VkBuffer)a[1], &map) + fmt(" +%llu", (unsigned long long)r.bufferOffset) + "\t" + tex_name((VkImage)a[2]) + "\t" +
                                sub_str(r.imageSubresource, r.imageOffset) + fmt(" %ux%u fila %u alto %u", r.imageExtent.width, r.imageExtent.height, r.bufferRowLength, r.bufferImageHeight);
                const uint8_t* p = map ? map + r.bufferOffset : nullptr;
                g_tex_pend[reinterpret_cast<VkCommandBuffer>(a[0])].push_back({s, p, n, p ? fnv(p, n) : 0});
            }
    }
    bool ours = false;
    if (tex_mode() != TEX_DRIVER) { std::lock_guard l(g_mu); ours = g_tex.count((VkImage)a[2]); }
    auto cb = reinterpret_cast<VkCommandBuffer>(a[0]);
    auto copy = FWD(f, PFN_vkCmdCopyBufferToImage);
    if (ours) tex_upload(cb, (VkBuffer)a[1], (VkImage)a[2], (VkImageLayout)a[3], (uint32_t)a[4], rg, copy);
    else copy(cb, (VkBuffer)a[1], (VkImage)a[2], (VkImageLayout)a[3], (uint32_t)a[4], rg);
    return 0;
}
// Entre dos imágenes ASTC convertidas la copia vale tal cual: las dos son BC7 (o RGBA8) del mismo tamaño.
uint64_t sp_vkCmdCopyImage(uint64_t* a, void* f) {   // (cb, origen, layout, destino, layout, n, regiones)
    auto* rg = reinterpret_cast<const VkImageCopy*>(a[6]);
    if (texlog()) {
        std::lock_guard l(g_mu);
        if (g_tex.count((VkImage)a[1]) || g_tex.count((VkImage)a[3]))
            for (uint32_t i = 0; i < (uint32_t)a[5]; i++)
                tex_line(tex_head("CopyImage") + tex_name((VkImage)a[1]) + "\t" + tex_name((VkImage)a[3]) + "\t" + sub_str(rg[i].srcSubresource, rg[i].srcOffset) + " -> " +
                         sub_str(rg[i].dstSubresource, rg[i].dstOffset) + fmt(" %ux%u\t", rg[i].extent.width, rg[i].extent.height));
    }
    FWD(f, PFN_vkCmdCopyImage)(reinterpret_cast<VkCommandBuffer>(a[0]), (VkImage)a[1], (VkImageLayout)a[2], (VkImage)a[3], (VkImageLayout)a[4], (uint32_t)a[5], rg);
    return 0;
}
// Lo que el juego nunca hace con una textura ASTC (0c): no se convierte, solo se registra.
void tex_unexpected(const char* what, VkImage i) {
    std::lock_guard l(g_mu);
    if (tex_mode() != TEX_DRIVER && g_tex.count(i)) vlog(std::string("TEXTURAS: operación no prevista: ") + what), g_tex_n.lost++;
    if (g_tex.count(i) && texlog()) tex_line(tex_head(what) + tex_name(i) + "\t\t\t");
}
CopySource copy_source(VkImage image) {
    std::lock_guard l(g_mu);
    if (auto it = g_copy_sources.find(image); it != g_copy_sources.end()) return it->second;
    for (const auto& [handle, swap] : g_swaps) {
        if (std::find(swap.images.begin(), swap.images.end(), image) != swap.images.end()) return {swap.fmt, swap.layers};
        if (auto scaled = g_scaled_swaps.find(handle); scaled != g_scaled_swaps.end()) {
            for (const auto& render : scaled->second.images)
                if (render.image == image) return {swap.fmt, 1};
        }
    }
    return {};
}
VkDeviceSize copy_buffer_span(CopySource source, const VkBufferImageCopy& region) {
    const auto& sub = region.imageSubresource;
    VkFormat format = source.format;
    if (sub.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT) format = VK_FORMAT_S8_UINT;
    else if (vkuFormatIsMultiplane(format)) format = vkuFindMultiplaneCompatibleFormat(format, static_cast<VkImageAspectFlagBits>(sub.aspectMask));
    else if (format == VK_FORMAT_D16_UNORM_S8_UINT) format = VK_FORMAT_D16_UNORM;
    else if (format == VK_FORMAT_D24_UNORM_S8_UINT) format = VK_FORMAT_X8_D24_UNORM_PACK32;
    else if (format == VK_FORMAT_D32_SFLOAT_S8_UINT) format = VK_FORMAT_D32_SFLOAT;

    const auto block = vkuFormatTexelBlockExtent(format);
    const VkDeviceSize bytes = vkuFormatTexelBlockSize(format);
    const auto blocks = [](VkDeviceSize texels, uint32_t block_extent) { return (texels + block_extent - 1) / block_extent; };
    const auto& extent = region.imageExtent;
    const VkDeviceSize row = blocks(std::max(region.bufferRowLength, extent.width), block.width) * bytes;
    const VkDeviceSize slice = blocks(std::max(region.bufferImageHeight, extent.height), block.height) * row;
    const uint32_t layers = sub.layerCount == VK_REMAINING_ARRAY_LAYERS ? source.layers - sub.baseArrayLayer : sub.layerCount;
    // El último bloque escrito, sin el relleno que pueda quedar después de él.
    return (blocks(extent.depth, block.depth) * layers - 1) * slice
         + (blocks(extent.height, block.height) - 1) * row + blocks(extent.width, block.width) * bytes;
}
uint64_t sp_vkCmdCopyImageToBuffer(uint64_t* a, void* f) {
    const auto cb = reinterpret_cast<VkCommandBuffer>(a[0]);
    const auto image = (VkImage)a[1];
    const auto buffer = (VkBuffer)a[3];
    const auto count = (uint32_t)a[4];
    const auto* regions = reinterpret_cast<const VkBufferImageCopy*>(a[5]);
    tex_unexpected("CopyImageToBuffer", image);
    const auto source = copy_source(image);
    if (source.format != VK_FORMAT_UNDEFINED && count) {
        VkBufferMemoryBarrier single;
        std::vector<VkBufferMemoryBarrier> multiple(count > 1 ? count : 0);
        auto* barriers = count == 1 ? &single : multiple.data();
        // El juego reutiliza los destinos de lectura entre envíos a la misma cola.
        for (uint32_t i = 0; i < count; ++i) {
            barriers[i] = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_ACCESS_TRANSFER_WRITE_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                           buffer, regions[i].bufferOffset, copy_buffer_span(source, regions[i])};
        }
        R<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                            0, 0, nullptr, count, barriers, 0, nullptr);
    }
    FWD(f, PFN_vkCmdCopyImageToBuffer)(cb, image, (VkImageLayout)a[2], buffer, count, regions);
    return 0;
}
uint64_t sp_vkCmdBlitImage(uint64_t* a, void* f) {
    tex_unexpected("BlitImage origen", (VkImage)a[1]);
    tex_unexpected("BlitImage destino", (VkImage)a[3]);
    FWD(f, PFN_vkCmdBlitImage)(reinterpret_cast<VkCommandBuffer>(a[0]), (VkImage)a[1], (VkImageLayout)a[2], (VkImage)a[3], (VkImageLayout)a[4], (uint32_t)a[5],
                               reinterpret_cast<const VkImageBlit*>(a[6]), (VkFilter)a[7]);
    return 0;
}
uint64_t sp_vkCmdCopyBuffer(uint64_t* a, void* f) {
    if (texlog()) {   // la lectura de vuelta de MipGen: de un buffer de la GPU a uno mapeado
        std::lock_guard l(g_mu);
        auto* r = reinterpret_cast<const VkBufferCopy*>(a[4]);
        if (!(g_bufs[(VkBuffer)a[1]].usage & ~0x23u) && g_bufs[(VkBuffer)a[2]].usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT)
            tex_line(tex_head("CopyBuffer") + buf_name((VkBuffer)a[1], nullptr) + "\t" + buf_name((VkBuffer)a[2], nullptr) + fmt("\t+%llu %llu bytes\t", (unsigned long long)r->dstOffset, (unsigned long long)r->size));
    }
    FWD(f, PFN_vkCmdCopyBuffer)(reinterpret_cast<VkCommandBuffer>(a[0]), (VkBuffer)a[1], (VkBuffer)a[2], (uint32_t)a[3], reinterpret_cast<const VkBufferCopy*>(a[4]));
    return 0;
}
uint64_t sp_vkQueueSubmit(uint64_t* a, void* f) {   // (cola, n, submits, fence)
    auto* si = reinterpret_cast<const VkSubmitInfo*>(a[2]);
    if (texlog()) {
        std::lock_guard l(g_mu);
        for (uint32_t i = 0; i < (uint32_t)a[1]; i++)
            for (uint32_t k = 0; k < si[i].commandBufferCount; k++) {
                auto it = g_tex_pend.find(si[i].pCommandBuffers[k]);
                if (it == g_tex_pend.end()) continue;
                for (auto& p : it->second) tex_line(p.line + "\t" + (!p.p ? "GPU" : fnv(p.p, p.n) == p.h ? "igual" : "DISTINTO"));
                g_tex_pend.erase(it);
            }
    }
    auto q = reinterpret_cast<VkQueue>(a[0]);
    auto submit = FWD(f, PFN_vkQueueSubmit);
    VkResult r = submit(q, (uint32_t)a[1], si, (VkFence)a[3]);
    if (tex_mode() == TEX_DRIVER) return RES(r);
    std::lock_guard l(g_mu);
    tex_reap();
    TexFlight fl{};
    for (uint32_t i = 0; r == VK_SUCCESS && i < (uint32_t)a[1]; i++)
        for (uint32_t k = 0; k < si[i].commandBufferCount; k++)
            if (auto it = g_tex_cb.find(si[i].pCommandBuffers[k]); it != g_tex_cb.end() && it->second.once) {
                fl.tmp.insert(fl.tmp.end(), it->second.tmp.begin(), it->second.tmp.end());
                it->second.tmp.clear();
            }
    if (fl.tmp.empty()) return RES(r);
    // Un envío vacío con fence propio termina cuando termina todo lo anterior de la cola. El juego ya serializa los
    // accesos a la cola y este va dentro de su misma llamada.
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (R<PFN_vkCreateFence>("vkCreateFence")(g_dev, &fi, nullptr, &fl.fence) != VK_SUCCESS || driver_call("vkQueueSubmit (texturas)", submit, q, 0, nullptr, fl.fence) != VK_SUCCESS) {
        vlog("TEXTURAS: sin fence para liberar el staging");   // se pierde esa memoria: mejor que liberarla en uso
        return RES(r);
    }
    g_tex_flight.push_back(std::move(fl));
    return RES(r);
}
