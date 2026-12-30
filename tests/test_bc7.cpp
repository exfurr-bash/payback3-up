// test_bc7 — conversión ASTC -> BC7 y caché en disco, con bloques sintéticos (nada del juego).
//   test_bc7 DIR_TEMPORAL
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "bc7cache.hpp"
#include "transcoder/basisu_transcoder.h"
#include "transcoder/basisu_transcoder_internal.h"

namespace fs = std::filesystem;
static int g_bad = 0;
static void expect(bool ok, const char* what) { if (!ok) g_bad++, std::printf("FALLA: %s\n", what); }

// Bloques de color constante (void-extent), cada uno de un color.
static std::vector<uint8_t> blocks(int bw, int bh, int w, int h) {
    bc7::Astc a{bw, bh, w, h, nullptr};
    std::vector<uint8_t> v(a.bytes());
    for (size_t i = 0; i < v.size() / 16; i++) {
        const uint8_t head[8] = {0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        std::memcpy(&v[i * 16], head, 8);
        for (int c = 0; c < 4; c++) v[i * 16 + 8 + c * 2] = v[i * 16 + 9 + c * 2] = (uint8_t)(i * 37 + c * 61);
    }
    return v;
}
static fs::path only_entry(const std::string& dir) {
    fs::path p;
    for (auto& e : fs::directory_iterator(dir)) p = e.path();
    return p;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string dir = argv[1];
    fs::remove_all(dir + "/bc7f-parcial-1");
    // Tamaños que no son múltiplos de 4 ni del bloque ASTC; 130 y 247 filas cruzan la franja de conversión.
    const int sizes[][4] = {{8, 8, 64, 64}, {8, 5, 203, 247}, {12, 12, 130, 130}, {5, 5, 7, 3}, {6, 6, 1, 1}};
    for (auto& s : sizes) {
        auto src = blocks(s[0], s[1], s[2], s[3]);
        bc7::Astc a{s[0], s[1], s[2], s[3], src.data()};
        std::vector<uint8_t> out(bc7::bc7_bytes(a.w, a.h)), one(out.size());
        expect(bc7::convert(a, bc7::encode_default, 8, out.data()) && bc7::convert(a, bc7::encode_default, 1, one.data()) && out == one, "convert: igual con 1 y 8 hilos");
        int worst = 0;
        for (int y = 0; y < a.h; y++)
            for (int x = 0; x < a.w; x++) {
                // Solo los bloques BC7 que caen dentro de un bloque ASTC: ahí el color es exacto, sin mezcla de vecinos.
                int bx = x & ~3, by = y & ~3;
                if (bx / a.bw != std::min(bx + 3, a.w - 1) / a.bw || by / a.bh != std::min(by + 3, a.h - 1) / a.bh) continue;
                basist::color_rgba px[16];
                basist::bc7u::unpack_bc7(&out[((size_t)(y / 4) * ((a.w + 3) / 4) + x / 4) * 16], px);
                const uint8_t* want = &src[((size_t)(y / a.bh) * ((a.w + a.bw - 1) / a.bw) + x / a.bw) * 16 + 8];
                for (int c = 0; c < 4; c++) worst = std::max(worst, std::abs(px[(y & 3) * 4 + (x & 3)][c] - want[c * 2 + 1]));
            }
        expect(worst <= 2, "convert: colores");
    }

    auto src = blocks(8, 5, 203, 247);
    bc7::Astc a{8, 5, 203, 247, src.data()};
    std::vector<uint8_t> good(bc7::bc7_bytes(a.w, a.h)), out(good.size());
    {
        bc7::Cache c(dir);
        expect(c.get(a, 2, good.data()) && c.stats.converted == 1 && c.stats.hits == 0, "primera vez: se convierte");
        expect(c.get(a, 2, out.data()) && c.stats.hits == 1 && out == good, "segunda vez: de la caché, idéntica");
    }
    fs::path p = only_entry(dir + "/bc7f-parcial-1");
    const auto size = fs::file_size(p);
    auto spoil = [&](const char* what, auto f) {
        f();
        bc7::Cache c(dir);
        std::fill(out.begin(), out.end(), 0);
        expect(c.get(a, 2, out.data()) && c.stats.discarded == 1 && c.stats.converted == 1 && out == good, what);
        expect(c.get(a, 2, out.data()) && c.stats.hits == 1, "tras rehacerla vuelve a valer");
    };
    auto flip = [&](std::streamoff o) { std::fstream f(p, std::ios::in | std::ios::out | std::ios::binary); f.seekg(o); char x = (char)f.get(); f.seekp(o); f.put((char)(x ^ 1)); };
    spoil("un bit cambiado en los datos", [&] { flip((std::streamoff)size - 5); });
    spoil("un bit cambiado en la cabecera", [&] { flip(30); });
    spoil("fichero cortado", [&] { fs::resize_file(p, size / 2); });
    spoil("fichero vacío", [&] { fs::resize_file(p, 0); });
    spoil("lleno de ceros", [&] { fs::resize_file(p, 0); fs::resize_file(p, size); });
    // Temporales: se borran los de procesos muertos, no los de otro proceso vivo.
    std::ofstream(p.string() + ".tmp.999999999.0") << "a medias";
    std::ofstream(p.string() + ".tmp." + std::to_string(getpid()) + ".7") << "en curso";
    bc7::Cache c(dir);
    expect(!fs::exists(p.string() + ".tmp.999999999.0") && fs::exists(p.string() + ".tmp." + std::to_string(getpid()) + ".7"), "temporales");
    auto src2 = src;
    src2[8] ^= 1;
    bc7::Astc b{8, 5, 203, 247, src2.data()};
    expect(c.get(b, 2, out.data()) && c.stats.converted == 1, "otro contenido, otra entrada");
    int total;
    uint64_t bytes;
    expect(c.check(false, &total, &bytes) == 0 && total == 2, "check: todo bien");
    flip((std::streamoff)size - 5);
    expect(c.check(true, &total, &bytes) == 1 && !fs::exists(p), "check: encuentra y borra la dañada");

    // El archivo suelto (el VkPipelineCache del conversor de la GPU): entero y de esta clave, o nada.
    const std::string blob = dir + "/sub/conversor.bin", key = std::string("gpu\0driver", 10);
    const std::vector<uint8_t> want(5003, 7);
    std::vector<uint8_t> got;
    auto says = [&](const std::string& k, const char* text) { const char* r = bc7::load_file(blob, k, &got); return r && std::strstr(r, text) && got.empty(); };
    fs::remove_all(dir + "/sub");
    expect(says(key, "no existe"), "archivo: no existe");
    fs::create_directories(dir + "/sub");
    std::ofstream(blob + ".tmp") << "lo que dejó un proceso cortado";
    expect(says(key, "no existe"), "archivo: un temporal a medias no cuenta");
    expect(bc7::store_file(blob, key, want) && !bc7::load_file(blob, key, &got) && got == want && !fs::exists(blob + ".tmp"), "archivo: se guarda y se lee");
    expect(says("otro driver", "otro controlador"), "archivo: otra clave");
    p = blob;
    for (std::streamoff o : {0, 9, 20, 40, 60, 5050}) {
        flip(o);
        expect(bc7::load_file(blob, key, &got) && got.empty(), "archivo: un bit cambiado");
        flip(o);
    }
    expect(!bc7::load_file(blob, key, &got), "archivo: deshecho el cambio, vale");
    for (int n : {2000, 30, 0}) {
        fs::resize_file(blob, n);
        expect(says(key, "dañado"), "archivo: cortado");
    }
    expect(bc7::store_file(blob, key, want) && !bc7::load_file(blob, key, &got), "archivo: se rehace encima del dañado");
    std::printf("bc7: %s\n", g_bad ? "con fallos" : "correcto");
    return g_bad != 0;
}
