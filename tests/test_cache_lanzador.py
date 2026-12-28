#!/usr/bin/env python3
"""Prueba el enlace y la reutilización de objetos sin APK ni Vulkan."""
import contextlib
import ctypes
import hashlib
import io
import json
import os
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
import warnings
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]


class CacheLanzador(unittest.TestCase):
    def test_runtime_cambia_sin_actualizar_version(self):
        with tempfile.TemporaryDirectory() as tmp:
            raiz = Path(tmp)
            entorno = {f"XDG_{nombre}_HOME": str(raiz / nombre) for nombre in ("DATA", "CACHE", "STATE", "CONFIG")}
            with (patch.dict(os.environ, {**entorno, "PB3_PREFIX": tmp, "PB3_TRABAJOS": "3"}),
                  contextlib.redirect_stdout(io.StringIO()), warnings.catch_warnings()):
                warnings.filterwarnings("ignore", category=ResourceWarning, message="unclosed file")
                self.comprobar_reenlace(raiz)

    def test_hilos_elegidos(self):
        with tempfile.TemporaryDirectory() as tmp:
            share = Path(tmp, "share/payback3-up")
            share.mkdir(parents=True)
            (share / "VERSION").write_text("0.8.3-11\n")
            with (patch.dict(os.environ, {"PB3_PREFIX": tmp}), warnings.catch_warnings(),
                  patch.object(sys, "path", [str(ROOT / "tools/py"), str(ROOT / "tools/lanzador"), *sys.path])):
                warnings.simplefilter("ignore")
                e = runpy.run_path(str(ROOT / "tools/lanzador/payback3-up"), run_name="prueba")["plan_compilacion"].__globals__
        ram = {"MemTotal": 7000, "MemAvailable": 4096}
        with patch.dict(e, memoria_mb=lambda campo, defecto: ram[campo]), patch.object(os, "sched_getaffinity", return_value=range(8)):
            def plan(pedido):
                with patch.dict(os.environ, {"PB3_TRABAJOS": pedido}):
                    p = e["plan_compilacion"]()
                return p["trabajos"], "AVISO" in e["texto_plan"](p)

            self.assertEqual(plan(""), (3, False))        # hasta 8 GiB, automático: 3
            self.assertEqual(plan("1"), (1, False))
            self.assertEqual(plan("5"), (5, False))       # más que el automático, si el usuario lo pide
            self.assertEqual(plan("8"), (8, True))        # más de lo que cabe en la RAM: se respeta y se avisa
            self.assertEqual(plan("64"), (8, True))       # no más que los hilos del equipo
            ram.update(MemTotal=32000, MemAvailable=28000)
            self.assertEqual(plan(""), (8, False))
            ram.update(MemAvailable=500)
            self.assertEqual(plan(""), (1, False))
            for malo in ("0", "-2", "muchos"):
                self.assertRaises(e["Fallo"], plan, malo)

    def comprobar_reenlace(self, raiz):
        share = raiz / "share/payback3-up"
        version = "3.0.6"
        for d in ("include", "targets", "py"):
            (share / d).mkdir(parents=True)
        for modulo in ("apk.py", "meta.py"):
            shutil.copyfile(ROOT / "tools/py" / modulo, share / "py" / modulo)
        for modulo in ("protocolo.py", "configuracion.py"):
            shutil.copyfile(ROOT / "tools/lanzador" / modulo, share / "py" / modulo)
        (share / "VERSION").write_text("0.8.3-11\n")
        (share / "include/recomp_rt.hpp").write_text("#define SUMANDO 10\n")

        recomp = raiz / "libexec/payback3-up/recomp"
        recomp.parent.mkdir(parents=True)
        recomp.write_text("""#!/usr/bin/python3
import sys
from pathlib import Path
from types import SimpleNamespace

salida = Path(sys.argv[-4]) / "recomp/all"
salida.mkdir(parents=True)
(salida / "funcs_0.cpp").write_text('''
#include <recomp_rt.hpp>
extern "C" int valor_runtime();
extern "C" int valor_enlazado() { return SUMANDO + valor_runtime(); }
''')
""")
        recomp.chmod(0o755)

        runtime = raiz / "lib64/payback3-up/libpb3_rt.a"
        runtime.parent.mkdir(parents=True)
        objeto = raiz / "runtime.o"

        def archivar(valor):
            subprocess.run(["clang++", "-x", "c++", "-fPIC", "-c", "-", "-o", str(objeto)],
                           input=f'extern "C" int valor_runtime() {{ return {valor}; }}\n', text=True, check=True)
            subprocess.run(["llvm-ar", "rcsD", str(runtime), str(objeto)], check=True)

        archivar(1)
        juego = raiz / "DATA/payback3/juego" / version
        juego.mkdir(parents=True)
        so = juego / "libpayback3.so"
        shutil.copyfile(objeto, so)
        sha = hashlib.sha256(so.read_bytes()).hexdigest()
        (share / "targets" / f"{version}.meta").write_text(
            f"pb3-meta 1\nversion {version}\nso_sha256 {sha}\nso_bytes {so.stat().st_size}\n"
            "[funciones] 0\n[saltos] 0\n[enganches] 0\n[calientes] 0\n[valores] 0\n")

        lanzador = raiz / "payback3-up"
        shutil.copyfile(ROOT / "tools/lanzador/payback3-up", lanzador)
        motor = runpy.run_path(str(lanzador))
        motor["escribir_json"](str(juego / "completo.json"), {"so_sha256": sha})
        marca = Path(motor["marca_texturas"](sha))
        marca.parent.mkdir(parents=True)
        marca.touch()
        antigua = Path(motor["CACHE"], "lib", f'{sha[:16]}-{motor["VERSION_PORT"]}', "libpb3.so")
        antigua.parent.mkdir(parents=True)
        antigua.touch()
        ui = motor["Interfaz"]()

        self.assertEqual(motor["estado_instalacion"](), ("pendiente", version))
        lib1 = motor["recompilar"](ui, version, str(juego))
        self.assertEqual(ctypes.CDLL(lib1).valor_enlazado(), 11)
        self.assertEqual(motor["estado_instalacion"](), ("lista", version))
        estado = subprocess.check_output([sys.executable, "-I", str(lanzador), "--lanzador-interno", "estado"],
                                         cwd=raiz, text=True)
        self.assertEqual(json.loads(estado.splitlines()[0])["fase"], "lista")

        # Los terminales y la interfaz gráfica pueden diferir en NO_COLOR y
        # resolver el mismo directorio de clang++ a través de otro enlace.
        alias = raiz / "bin alternativo"
        alias.symlink_to(Path(shutil.which("clang++")).parent.resolve(), target_is_directory=True)
        with patch.dict(os.environ), patch.object(ui.control, "ejecutar") as ejecutar:
            path = os.environ["PATH"]
            for color, prefijo in ((None, ""), ("1", ""), (None, str(alias) + os.pathsep)):
                with self.subTest(no_color=color, ruta=prefijo):
                    if color is None:
                        os.environ.pop("NO_COLOR", None)
                    else:
                        os.environ["NO_COLOR"] = color
                    os.environ["PATH"] = prefijo + path
                    self.assertEqual(motor["estado_instalacion"](), ("lista", version))
                    self.assertEqual(motor["recompilar"](ui, version, str(juego)), lib1)
            ejecutar.assert_not_called()

        anterior = runtime.stat()
        archivar(2)
        os.utime(runtime, ns=(anterior.st_atime_ns, anterior.st_mtime_ns))
        self.assertEqual(runtime.stat().st_size, anterior.st_size)
        self.assertEqual(motor["estado_instalacion"](), ("pendiente", version))
        with patch.object(ui.control, "ejecutar", wraps=ui.control.ejecutar) as ejecutar:
            lib2 = motor["recompilar"](ui, version, str(juego))
            self.assertEqual(ejecutar.call_count, 1)
            self.assertIn("-shared", ejecutar.call_args.args[0])
            self.assertNotEqual(lib1, lib2)
            self.assertEqual(ctypes.CDLL(lib2).valor_enlazado(), 12)
            self.assertEqual(motor["estado_instalacion"](), ("lista", version))
            self.assertEqual(motor["recompilar"](ui, version, str(juego)), lib2)
            self.assertEqual(ejecutar.call_count, 1)


    def test_espacio_para_reanudar_y_discos_separados(self):
        # Los límites se evalúan en bytes y se suman solo si ambas rutas comparten disco.
        with tempfile.TemporaryDirectory() as tmp:
            raiz = Path(tmp)
            share = raiz / "share/payback3-up"
            (share / "py").mkdir(parents=True)
            for archivo in (ROOT / "tools/py/apk.py", ROOT / "tools/py/meta.py",
                            ROOT / "tools/lanzador/configuracion.py"):
                shutil.copyfile(archivo, share / "py" / archivo.name)
            (share / "VERSION").write_text("0.8.3-prueba")
            entorno = {"PB3_PREFIX": tmp, "HOME": tmp,
                       **{f"XDG_{k}_HOME": str(raiz / k) for k in ("DATA", "CACHE", "STATE", "CONFIG")}}
            with (patch.dict(os.environ, entorno), patch.dict(sys.modules), patch.object(sys, "path", sys.path.copy()),
                  warnings.catch_warnings()):
                warnings.filterwarnings("ignore", category=ResourceWarning, message="unclosed file")
                motor = runpy.run_path(str(ROOT / "tools/lanzador/payback3-up"))
            e = motor["espacio_preparacion"].__globals__
            mib = e["MB"]
            obra = raiz / "obra"
            objetos = obra / "obj.tmp"
            objetos.mkdir(parents=True)
            with (objetos / "compilado.o").open("wb") as f:
                f.truncate(400 * mib)
            with (objetos / "incompleto.o.tmp").open("wb") as f:
                f.truncate(200 * mib)
            archivo = raiz / "libpb3"
            version, sha = "3.0.6", "0" * 64
            with (patch.dict(e, versiones_admitidas=lambda: {version: (None, {"so_sha256": sha})},
                             rutas_recompilacion=lambda *_: (None, obra, archivo)),
                  patch.object(shutil, "disk_usage", return_value=SimpleNamespace(free=1200 * mib))):
                discos = e["espacio_preparacion"]()
                self.assertEqual(len(discos), 1)
                self.assertEqual(discos[0]["necesario"], 1250 * mib)
                self.assertEqual(e["falta_espacio"](discos), [("datos y caché", 50)])
                archivo.touch()
                discos = e["espacio_preparacion"]()
                self.assertEqual(discos[0]["necesario"], 900 * mib)
                self.assertEqual(e["falta_espacio"](discos), [])

                datos, cache = object(), object()
                class Disco:
                    def __init__(self, dispositivo):
                        self.dispositivo = dispositivo

                    def stat(self):
                        return SimpleNamespace(st_dev=self.dispositivo)

                destinos = dict(zip((e["DATOS"], e["CACHE"]), (Disco(datos), Disco(cache))))
                with (patch.dict(e, disco_destino=destinos.__getitem__),
                      patch.object(shutil, "disk_usage", side_effect=[
                          SimpleNamespace(free=500 * mib),
                          SimpleNamespace(free=440 * mib)])):
                    discos = e["espacio_preparacion"]()
                    self.assertEqual(len(discos), 2)
                    self.assertEqual(e["falta_espacio"](discos), [("caché", 10)])


if __name__ == "__main__":
    unittest.main()
