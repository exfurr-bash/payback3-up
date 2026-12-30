// bc7cache.hpp — caché en disco de texturas ya convertidas a BC7 (M6, tarea 3). Aguanta cortes de luz y SIGKILL:
//   - cada entrada se escribe en un temporal, fsync, rename al nombre definitivo y fsync de la carpeta: o está entera o no está;
//   - al leerla se comprueban tamaño, clave y hash del contenido: lo que no cuadre se borra y se vuelve a convertir.
// El nombre es la clave: hash de 128 bits de los bloques ASTC, el tamaño de bloque y las dimensiones, dentro de una
// carpeta por codificador y perfil (DIR/<codificador>/). Cambiar de codificador usa otra carpeta y no toca la anterior.
// sRGB/UNORM no entra en la clave: con la regla de Mesa los dos se decodifican igual y los bloques BC7 son los mismos.
#pragma once

#include <atomic>
#include <string>

#include "bc7conv.hpp"

namespace bc7 {

class Cache {
public:
    explicit Cache(const std::string& dir);   // crea la carpeta y borra los temporales que dejaron procesos muertos
    // BC7 de la región en out (bc7_bytes(w, h)): de la caché o, si no está, convertida y guardada. false: ASTC no válido.
    bool get(const Astc& a, int threads, uint8_t* out);
    // Comprueba todas las entradas; las malas se borran si fix. Devuelve cuántas había mal.
    int check(bool fix, int* total, uint64_t* bytes) const;
    const std::string& dir() const { return dir_; }
    struct Stats { std::atomic<int> hits{0}, converted{0}, discarded{0}, small{0}, write_errors{0}; std::atomic<uint64_t> texels{0}, read_us{0}, convert_us{0}, write_us{0}; } stats;
    std::string report() const;
    // Por debajo de esto convertir (~1 ms) cuesta menos que un fichero con su fsync: no se guarda.
    static constexpr int kMinTexels = 128 * 128;

private:
    std::string dir_;
};

// Un archivo suelto con las mismas garantías; la clave son bytes cualesquiera. Lo usa el VkPipelineCache del conversor de la GPU.
// load_file devuelve nullptr si vale o por qué no.
const char* load_file(const std::string& path, const std::string& key, std::vector<uint8_t>* data);
bool store_file(const std::string& path, const std::string& key, const std::vector<uint8_t>& data);   // un solo proceso a la vez

}  // namespace bc7
