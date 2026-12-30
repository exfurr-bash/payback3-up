// bc7cache.cpp — ver bc7cache.hpp.
#include "bc7cache.hpp"

#include <fcntl.h>
#ifndef O_BINARY
#define O_BINARY 0
#endif
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace fs = std::filesystem;

namespace bc7 {
namespace {

struct Hash { uint64_t a, b; bool operator==(const Hash&) const = default; };
// MurmurHash3 x64 128 (Austin Appleby, dominio público).
Hash murmur3(const void* data, size_t len, uint64_t seed) {
    const uint64_t c1 = 0x87c37b91114253d5ull, c2 = 0x4cf5ad432745937full;
    auto rotl = [](uint64_t x, int r) { return x << r | x >> (64 - r); };
    auto mix = [](uint64_t k) { k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ull; return k ^ k >> 33; };
    auto* p = static_cast<const uint8_t*>(data);
    uint64_t h1 = seed, h2 = seed, k[2];
    size_t n = len / 16;
    for (size_t i = 0; i < n; i++) {
        std::memcpy(k, p + i * 16, 16);
        h1 ^= rotl(k[0] * c1, 31) * c2, h1 = (rotl(h1, 27) + h2) * 5 + 0x52dce729;
        h2 ^= rotl(k[1] * c2, 33) * c1, h2 = (rotl(h2, 31) + h1) * 5 + 0x38495ab5;
    }
    k[0] = k[1] = 0;
    std::memcpy(k, p + n * 16, len & 15);
    h2 ^= rotl(k[1] * c2, 33) * c1;
    h1 ^= rotl(k[0] * c1, 31) * c2;
    h1 ^= len, h2 ^= len, h1 += h2, h2 += h1, h1 = mix(h1), h2 = mix(h2), h1 += h2, h2 += h1;
    return {h1, h2};
}

struct Header {
    char magic[8];
    uint32_t bw, bh, w, h;
    Hash key, payload;
};
static_assert(sizeof(Header) == 56);
const char kMagic[8] = {'P', 'B', '3', 'B', 'C', '7', '0', '1'};

Header make_header(const Astc& a) {
    Header h{{}, (uint32_t)a.bw, (uint32_t)a.bh, (uint32_t)a.w, (uint32_t)a.h, {}, {}};
    std::memcpy(h.magic, kMagic, 8);
    Hash blocks = murmur3(a.blocks, a.bytes(), 0);
    uint64_t k[4] = {blocks.a, blocks.b, (uint64_t)a.bw << 32 | (uint32_t)a.bh, (uint64_t)a.w << 32 | (uint32_t)a.h};
    h.key = murmur3(k, sizeof k, 0);
    return h;
}
std::string hex(const Hash& h) {
    char s[33];
    std::snprintf(s, sizeof s, "%016llx%016llx", (unsigned long long)h.a, (unsigned long long)h.b);
    return s;
}
bool read_all(int fd, void* p, size_t n) {
    for (size_t k = 0; k < n;) {
        ssize_t r = read(fd, static_cast<char*>(p) + k, n - k);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        k += (size_t)r;
    }
    return true;
}
bool write_all(int fd, const void* p, size_t n) {
    for (size_t k = 0; k < n;) {
        ssize_t r = write(fd, static_cast<const char*>(p) + k, n - k);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        k += (size_t)r;
    }
    return true;
}
// 1: correcta y en out (bc7_bytes); 0: no existe; -1: dañada.
int load(const std::string& path, const Header& want, uint8_t* out) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_BINARY);
    if (fd < 0) return errno == ENOENT ? 0 : -1;
    size_t n = bc7_bytes((int)want.w, (int)want.h);
    Header h;
    struct stat st;
    bool ok = !fstat(fd, &st) && (uint64_t)st.st_size == sizeof h + n && read_all(fd, &h, sizeof h) && !std::memcmp(h.magic, want.magic, 8) && h.bw == want.bw &&
              h.bh == want.bh && h.w == want.w && h.h == want.h && h.key == want.key && read_all(fd, out, n) && murmur3(out, n, 1) == h.payload;
    close(fd);
    return ok ? 1 : -1;
}
bool replace_file(const std::string& dir, const std::string& name, const std::string& tmp, int flags, const void* head, size_t head_n, const void* data, size_t n) {
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | flags | O_CLOEXEC | O_BINARY, 0644);
    if (fd < 0) return false;
    bool ok = write_all(fd, head, head_n) && write_all(fd, data, n) && !fsync(fd);
    ok = !close(fd) && ok;
    if (!ok) { unlink(tmp.c_str()); return false; }
    {
        // rename de POSIX sustituye el destino; en Windows std::rename de la CRT falla si existe.
        std::error_code ec;
        fs::rename(tmp, dir + "/" + name, ec);
        if (ec) { unlink(tmp.c_str()); return false; }
    }
    if (int d = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); d >= 0) fsync(d), close(d);
    return true;
}
bool store(const std::string& dir, const std::string& name, Header h, const uint8_t* data) {
    static std::atomic<unsigned> serial{0};
    size_t n = bc7_bytes((int)h.w, (int)h.h);
    h.payload = murmur3(data, n, 1);
    return replace_file(dir, name, dir + "/" + name + ".tmp." + std::to_string(getpid()) + "." + std::to_string(serial++), O_EXCL, &h, sizeof h, data, n);
}
struct FileHeader { char magic[8]; uint64_t bytes; Hash key, payload; };
const char kFileMagic[8] = {'P', 'B', '3', 'P', 'I', 'P', '0', '1'};
uint64_t us() { return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

}  // namespace

const char* load_file(const std::string& path, const std::string& key, std::vector<uint8_t>* data) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_BINARY);
    if (fd < 0) return errno == ENOENT ? "no existe" : "no se puede leer";
    FileHeader h;
    struct stat st;
    const char* problem = "está dañado";
    if (!fstat(fd, &st) && read_all(fd, &h, sizeof h) && !std::memcmp(h.magic, kFileMagic, 8) && (uint64_t)st.st_size - sizeof h == h.bytes) {
        data->resize(h.bytes);
        if (read_all(fd, data->data(), h.bytes) && murmur3(data->data(), h.bytes, 1) == h.payload)
            problem = h.key == murmur3(key.data(), key.size(), 0) ? nullptr : "es de otra GPU, otro controlador u otra versión del conversor";
    }
    close(fd);
    if (problem) data->clear();
    return problem;
}
bool store_file(const std::string& path, const std::string& key, const std::vector<uint8_t>& data) {
    const fs::path p = path;
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    FileHeader h{{}, data.size(), murmur3(key.data(), key.size(), 0), murmur3(data.data(), data.size(), 1)};
    std::memcpy(h.magic, kFileMagic, 8);
    // Temporal con nombre fijo: el que deje un proceso cortado lo pisa el siguiente.
    return replace_file(p.parent_path().string(), p.filename().string(), path + ".tmp", O_TRUNC, &h, sizeof h, data.data(), data.size());
}

Cache::Cache(const std::string& dir) : dir_(dir + "/" + kEncoderName) {
    std::error_code ec;   // sin carpeta se sigue convirtiendo, solo que no se guarda
    fs::create_directories(dir_, ec);
    for (auto it = fs::directory_iterator(dir_, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string n = it->path().filename().string();
        size_t t = n.find(".tmp.");
        if (t == n.npos) continue;
        int pid = std::atoi(n.c_str() + t + 5);
        if (pid <= 0 || (kill(pid, 0) && errno == ESRCH)) unlink(it->path().string().c_str());
    }
}

bool Cache::get(const Astc& a, int threads, uint8_t* out) {
    stats.texels += (uint64_t)a.w * a.h;
    if (a.w * a.h < kMinTexels) {
        stats.small++;
        uint64_t t = us();
        bool ok = convert(a, encode_default, 1, out);
        stats.convert_us += us() - t;
        return ok;
    }
    uint64_t t0 = us();
    Header h = make_header(a);
    std::string name = hex(h.key) + ".bc7", path = dir_ + "/" + name;
    int r = load(path, h, out);
    uint64_t t1 = us();
    stats.read_us += t1 - t0;
    if (r == 1) { stats.hits++; return true; }
    if (r < 0) {
        stats.discarded++;
        std::fprintf(stderr, "[bc7] entrada dañada, se descarta y se rehace: %s\n", path.c_str());
        unlink(path.c_str());
    }
    if (!convert(a, encode_default, threads, out)) return false;
    uint64_t t2 = us();
    stats.convert_us += t2 - t1;
    stats.converted++;
    if (!store(dir_, name, h, out) && !stats.write_errors++) std::fprintf(stderr, "[bc7] no se puede escribir en %s: %s\n", dir_.c_str(), std::strerror(errno));
    stats.write_us += us() - t2;
    return true;
}

int Cache::check(bool fix, int* total, uint64_t* bytes) const {
    int bad = 0;
    *total = 0, *bytes = 0;
    for (auto& e : fs::directory_iterator(dir_)) {
        std::string n = e.path().filename().string();
        if (n.find(".tmp.") != n.npos) continue;
        ++*total, *bytes += e.file_size();
        Header h{};
        int fd = open(e.path().string().c_str(), O_RDONLY | O_CLOEXEC | O_BINARY);
        bool ok = fd >= 0 && read_all(fd, &h, sizeof h) && !std::memcmp(h.magic, kMagic, 8) && h.w && h.h && h.w <= 16384 && h.h <= 16384 && n == hex(h.key) + ".bc7";
        if (fd >= 0) close(fd);
        std::vector<uint8_t> buf(ok ? bc7_bytes((int)h.w, (int)h.h) : 0);
        ok = ok && load(e.path().string(), h, buf.data()) == 1;
        if (ok) continue;
        bad++;
        std::printf("dañada: %s\n", n.c_str());
        if (fix) unlink(e.path().string().c_str());
    }
    return bad;
}

std::string Cache::report() const {
    char b[512];
    std::snprintf(b, sizeof b, "%.1f Mtexels: %d de la caché, %d convertidas y guardadas, %d dañadas rehechas, %d pequeñas sin guardar, %d errores al escribir; leer %.0f ms, convertir %.0f ms, escribir %.0f ms",
                  stats.texels / 1e6, stats.hits.load(), stats.converted.load(), stats.discarded.load(), stats.small.load(), stats.write_errors.load(), stats.read_us / 1e3, stats.convert_us / 1e3, stats.write_us / 1e3);
    return b;
}

}  // namespace bc7
