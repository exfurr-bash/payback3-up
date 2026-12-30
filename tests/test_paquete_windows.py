#!/usr/bin/env python3
"""Prueba el paquete de Windows ya armado: test_paquete_windows.py CARPETA. Se corre en Windows (o con Wine) con el Python del paquete.

No usa nada del juego: fabrica un .so AArch64 de unas pocas funciones y unos APK a su medida, y con ellos hace lo mismo que el jugador:
importar, traducir, compilar y enlazar con el compilador incluido, en rutas con espacios, acentos y ñ. Los programas enlazados se abren
para comprobar que Windows encuentra todas las DLL. No prueba el juego ni Vulkan."""
import json
import os
import runpy
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from hashlib import sha256
from pathlib import Path

PAQUETE = Path(sys.argv[1]).resolve()
RAIZ = Path(__file__).resolve().parents[1]
DLL_FALTANTE = {0xC0000135, 0xC0000139, 0xC000007B}   # DLL no encontrada, función no encontrada, imagen no válida

JUEGO = """
extern "C" {
unsigned long strlen(const char*);
#define F __attribute__((visibility("default"), noinline))
F int suma(int* v, int n) { int s = 0; for (int i = 0; i < n; i++) s += v[i]; return s; }
F float mezcla(float a, float b, float t) { return a + (b - a) * t; }
F double raiz(double x) { return __builtin_sqrt(x) * 0.5; }
F unsigned long largo(const char* s) { return strlen(s) + 1; }
F int elige(int x) { return x > 3 ? suma(&x, 1) : (int)mezcla((float)x, 2.f, .5f); }
%s
}
"""


def paso(texto):
    print("==", texto, flush=True)


def orden(*a, plazo=600, **k):
    return subprocess.run([str(x) for x in a], stdin=subprocess.DEVNULL, capture_output=True, timeout=plazo, **k)


def correcta(r, que):
    if r.returncode:
        sys.exit(f"{que}: código {r.returncode & 0xffffffff:#x}\n" + (r.stdout + r.stderr).decode(errors="replace")[-3000:])
    return r.stdout.decode(errors="replace")


def simbolos(so):
    """{nombre: (dirección, tamaño)} de las funciones de .dynsym."""
    d = so.read_bytes()
    shoff, = struct.unpack_from("<Q", d, 40)
    n, = struct.unpack_from("<H", d, 60)
    secs = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + 64 * i) for i in range(n)]
    out = {}
    for s in secs:
        if s[1] == 11:
            t = secs[s[6]][4]
            for k in range(s[5] // 24):
                nombre, info, _, seccion, valor, largo = struct.unpack_from("<IBBHQQ", d, s[4] + 24 * k)
                if seccion and info & 15 == 2:
                    out[d[t + nombre:d.index(b"\0", t + nombre)].decode()] = valor, largo
    return out


def main():
    manifest = runpy.run_path(str(RAIZ / "tests/manifiesto_apk.py"))["manifest"]
    with tempfile.TemporaryDirectory(prefix="Jugador Peña ", ignore_cleanup_errors=True) as t:
        t = Path(t)
        inst = t / "Mis programas ñandú" / "Payback 3 UP"
        paso(f"copia del paquete en {inst}")
        shutil.copytree(PAQUETE, inst, copy_function=shutil.copyfile)   # copy2 usa CopyFile2, que Wine 9 no tiene
        motor, clang = inst / "motor", inst / "motor/llvm/bin/clang++.exe"
        share = motor / "share/payback3-up"

        paso("programas del paquete")
        correcta(orden(motor / "libexec/payback3-up/pb3_config.exe", "defectos"), "pb3_config defectos")
        r = orden(motor / "libexec/payback3-up/pb3_config.exe", "cpu")
        print("   CPU con AVX2 y FMA:", "sí" if r.returncode == 0 else "no")
        correcta(orden(clang, "--version"), "clang")
        for f in sorted(inst.rglob("*.exe")):
            if f.name in ("recomp.exe", "clang.exe", "clang-23.exe", "ld.lld.exe"):
                r = orden(f, "--version")
                assert r.returncode & 0xffffffff not in DLL_FALTANTE, f"{f.name}: le falta una DLL"

        paso("juego fabricado")
        meta = next((share / "targets").glob("*.meta"))
        lineas = meta.read_text().splitlines()
        i = next(k for k, l in enumerate(lineas) if l.startswith("[enganches]"))
        ganchos = [l.split()[1] for l in lineas[i + 1:i + 1 + int(lineas[i].split()[1])]]
        version = next(l.split()[1] for l in lineas if l.startswith("version "))
        (t / "juego.cpp").write_text(JUEGO % "\n".join(f"F int gancho_{g}(int x) {{ return x * {k + 3} + 1; }}" for k, g in enumerate(ganchos)))
        so = t / "libpayback3.so"
        correcta(orden(clang, "--no-default-config", "--target=aarch64-linux-gnu", "-fuse-ld=lld", "-nostdlib", "-shared", "-fPIC", "-O2",
                       "-fno-exceptions", "-fno-asynchronous-unwind-tables", "-Wl,-z,max-page-size=4096", "-o", so, t / "juego.cpp"), "juego fabricado")
        f = simbolos(so)
        datos = so.read_bytes()
        funciones = sorted(f.values())
        meta.write_text(f"pb3-meta 1\nversion {version}\nso_sha256 {sha256(datos).hexdigest()}\nso_bytes {len(datos)}\n"
                        f"[funciones] {len(funciones)}\n" + "".join(f"{a:#x} {a + n:#x}\n" for a, n in funciones) +
                        f"[saltos] 0\n[enganches] {len(ganchos)}\n" + "".join(f"{f['gancho_' + g][0]:#x} {g} -\n" for g in ganchos) +
                        f"[calientes] 1\n{f['suma'][0]:#x} 1000\n[valores] 0\n", newline="\n")
        apk = t / "Mis APK"
        apk.mkdir()
        for nombre, attrs, dentro in (("base.apk", {"versionName": version}, {"assets/sintetico.txt": b"texto fabricado"}),
                                      ("split_config.arm64_v8a.apk", {"split": "config.arm64_v8a"}, {"lib/arm64-v8a/libpayback3.so": datos})):
            with zipfile.ZipFile(apk / nombre, "w") as z:
                z.writestr("AndroidManifest.xml", manifest({"package": "net.apex_designs.pb3", **attrs}))
                for k, v in dentro.items():
                    z.writestr(k, v)

        # El motor de verdad, sin GPU ni su conversor (las máquinas de GitHub no tienen) y sin texturas (son del juego).
        arranque = t / "arranque.py"
        arranque.write_text("""
import runpy, sys, types
motor = sys.argv[1]
sys.argv = sys.argv[1:]
m = types.ModuleType("motor_prueba")
m.__dict__.update(runpy.run_path(motor, run_name="motor_prueba"))
g = m.recompilar.__globals__
sys.modules["motor_prueba"] = m
import windows
windows.gpus = lambda *a: ["GPU de prueba"]
def sin_texturas(ui, juego, lib):
    marca = g["marca_texturas"](g["leer_json"](g["os"].path.join(juego, "completo.json"))["so_sha256"])
    g["os"].makedirs(g["os"].path.dirname(marca), exist_ok=True)
    g["escribir_json"](marca, {})
g["preparar_texturas"] = sin_texturas
g["preparar_conversor"] = lambda *_: None
import protocolo
sys.exit(protocolo.main(m, sys.argv[1:]))
""", encoding="utf-8")
        local = t / "Datos de Iñaki"
        local.mkdir()
        env = dict(os.environ, LOCALAPPDATA=str(local))

        def adb(accion):
            """El identificador del error con que termina: aquí nunca hay un teléfono."""
            r = subprocess.run([str(inst / "python/python.exe"), "-I", "-X", "utf8", str(arranque), str(motor / "bin/payback3-up"), accion],
                               input=b"", capture_output=True, env=env, timeout=700)
            m = [json.loads(l) for l in r.stdout.splitlines()]
            return next((x["id"] for x in m if x["tipo"] == "error"), (r.returncode, m, r.stderr[-2000:]))

        def protocolo(*a, entrada=None):
            r = subprocess.run([str(inst / "python/python.exe"), "-I", "-X", "utf8", str(arranque), str(motor / "bin/payback3-up"), *map(str, a)],
                               input=entrada or b"", capture_output=True, env=env, timeout=1200)
            m = [json.loads(l) for l in r.stdout.splitlines()]
            if r.returncode or not m or m[-1]["tipo"] != "fin":
                registro = next(local.rglob("lanzador.log"), None)
                sys.exit(f"{a}: código {r.returncode}\n" + "\n".join(map(str, m[-8:])) + "\n" + r.stderr.decode(errors="replace")[-3000:] +
                         (registro.read_text(errors="replace")[-3000:] if registro else ""))
            return m

        paso("requisitos y preparación con el protocolo de la ventana")
        assert protocolo("estado")[-1]
        for m in protocolo("requisitos", apk):
            if m["tipo"] == "requisito":
                print("  ", m["id"], m["ok"], m["detalle"])
        env["PB3_TRABAJOS"] = "2"   # como al elegir 2 hilos en la ventana
        mensajes = protocolo("preparar", apk)
        del env["PB3_TRABAJOS"]
        plan = next(m for m in mensajes if m["tipo"] == "plan")
        assert plan["trabajos"] == min(2, plan["hilos"]), plan
        etapas = [m["id"] for m in mensajes if m["tipo"] == "etapa"]
        print("   etapas:", etapas)
        assert (inst / "F7/port.toml").is_file(), list(local.rglob("*"))[:40]
        hechos = list((local / "payback3-up/cache/lib").glob("*/*.exe"))
        assert sorted(p.name for p in hechos) == ["pb3_cache.exe", "pb3_m4.exe"], hechos
        for p in hechos:
            r = orden(p)
            print(f"   {p.name}: {p.stat().st_size >> 20} MB, código {r.returncode & 0xffffffff:#x},", (r.stdout + r.stderr).decode(errors="replace").strip()[:120])
            assert r.returncode & 0xffffffff not in DLL_FALTANTE, f"{p.name}: le falta una DLL"
        antes = {p: p.stat().st_mtime_ns for p in hechos}
        protocolo("preparar")
        assert antes == {p: p.stat().st_mtime_ns for p in hechos}, "ha recompilado sin motivo"

        curl = Path(os.environ.get("SystemRoot", "C:/Windows"), "System32/curl.exe")
        if shutil.which("adb"):
            print("== ADB: ya hay uno en el PATH, no se prueba la descarga")
        else:
            paso("importar del teléfono sin ADB" + ("" if curl.is_file() else " (sin curl.exe: solo los avisos)"))
            assert (e := adb("adb-importar")) == "adb_descargable", e
            carpeta = local / "payback3-up/datos/platform-tools"
            assert not carpeta.exists()
            e = adb("adb-instalar")   # lo baja de Google, abre el servidor y busca el teléfono
            assert e == ("adb_sin_telefono" if curl.is_file() else "adb_descarga"), e
            assert sorted(p.name for p in carpeta.glob("*.exe")) == (["adb.exe"] if curl.is_file() else [])
            assert not carpeta.with_name(".platform-tools.tmp").exists()

        paso("configuración")
        conf = next(m for m in protocolo("config-leer") if m["tipo"] == "configuracion")
        port = inst / "F7/port.toml"
        antes = port.read_text(encoding="utf-8")
        assert 'idioma = "@' not in antes and 'modo = "sin_bordes"' in antes, antes
        protocolo("config-guardar", entrada=json.dumps({"v": 1, "revision": conf["revision"], "cambios": {"ventana.ancho": 1111}}).encode() + b"\n")
        assert "ancho = 1111" in port.read_text(encoding="utf-8")

        paso("respaldo y restauración de partidas")
        partida = local / "payback3-up/datos/partidas/data/misión 1"
        partida.parent.mkdir(parents=True)
        partida.write_bytes(b"uno")
        def mantenimiento(accion, **pedido):
            return next(m for m in protocolo("mantenimiento-" + accion, entrada=json.dumps({"v": 1, **pedido}).encode() + b"\n") if m["tipo"] == "mantenimiento")
        respaldo = mantenimiento("respaldar")["respaldo"]
        partida.write_bytes(b"dos")
        mantenimiento("restaurar", respaldo=respaldo, confirmado=True)
        assert partida.read_bytes() == b"uno"
        assert len(mantenimiento("listar")["respaldos"]) == 2

        paso("ventana")
        p = subprocess.Popen([str(inst / "Payback 3 UP.exe")], env=dict(env, QT_QPA_PLATFORM=os.environ.get("QT_QPA_PLATFORM", "windows")),
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            salida, _ = p.communicate(timeout=15)
            sys.exit(f"la ventana se cerró sola: código {p.returncode & 0xffffffff:#x}\n" + salida.decode(errors="replace")[-2000:])
        except subprocess.TimeoutExpired:
            p.kill()
            p.communicate()
    print("paquete de Windows: correcto")


if __name__ == "__main__":
    main()
