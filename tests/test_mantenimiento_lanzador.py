#!/usr/bin/env python3
"""Prueba el motor con un perfil aislado y fallos de disco y proceso reproducibles."""
import fcntl
import json
import os
import signal
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

MOTOR = Path(sys.argv.pop(1)).resolve()

# Intercepta una escritura o la publicación antes/después del punto atómico.
FALLO = """
import errno, os, runpy, signal, sys, types
from pathlib import Path
from unittest.mock import patch

ruta, accion, fallo = sys.argv[1:]
sys.argv = [ruta]
motor = types.SimpleNamespace(**runpy.run_path(ruta))
import mantenimiento, protocolo

def cortar():
    if fallo == 'lleno':
        raise OSError(errno.ENOSPC, 'disco lleno simulado')
    os.kill(os.getpid(), signal.SIGKILL)

if accion == 'mantenimiento-aplicar':
    original = Path.rename
    def renombrar(raiz, destino):
        if str(destino).endswith('.limpieza'):
            if fallo == 'durante':
                original(raiz, destino)
            cortar()
        return original(raiz, destino)
    parche = patch.object(Path, 'rename', renombrar)
elif accion == 'mantenimiento-restaurar' and fallo in ('antes', 'despues'):
    original = mantenimiento.intercambiar
    def intercambiar(a, b):
        if fallo == 'despues':
            original(a, b)
        cortar()
    parche = patch.object(mantenimiento, 'intercambiar', intercambiar)
else:
    original = Path.open
    def abrir(ruta, mode='r', *args, **kwargs):
        if mode == 'xb':
            if fallo == 'durante':
                with original(ruta, mode, *args, **kwargs) as parcial:
                    parcial.write(b'parcial')
            cortar()
        return original(ruta, mode, *args, **kwargs)
    parche = patch.object(Path, 'open', abrir)
with parche:
    sys.exit(protocolo.iniciar(motor, accion, None))
"""


class Mantenimiento(unittest.TestCase):
    def setUp(self):
        perfil = tempfile.TemporaryDirectory()
        self.addCleanup(perfil.cleanup)
        self.home = Path(perfil.name)
        self.env = dict(os.environ, HOME=perfil.name,
                        **{f"XDG_{k}_HOME": str(self.home / k) for k in ("DATA", "CACHE", "CONFIG", "STATE")})
        self.datos = self.home / "DATA/payback3"
        self.partidas = self.datos / "partidas"
        self.respaldos = self.datos / "respaldos/partidas"
        self.port = self.datos / "juego/F7/port.toml"
        self.cache = self.home / "CACHE/payback3"
        self.juego = self.datos / "juego"
        self.nivel = self.partidas / "data/misión"
        self.foto = self.partidas / "data/fotos/foto.png"
        (self.partidas / "ext/vacia").mkdir(parents=True)
        for archivo, datos in ((self.nivel, b"partida uno"), (self.foto, b"foto personal"),
                               (self.port, b'[radio]\ncarpeta = "/home/Jose/Cancion"\n'),
                               (self.cache / "bc7/una-textura", b"cache"),
                               (self.juego / "recurso", b"instalacion")):
            archivo.parent.mkdir(parents=True, exist_ok=True)
            archivo.write_bytes(datos)
        self.config_original = self.port.read_bytes()

    def motor(self, accion, peticion=None, fallo=None):
        entrada = json.dumps({"v": 1, **peticion}).encode() + b"\n" if peticion is not None else b""
        nombre = "mantenimiento-" + accion
        orden = [MOTOR, "--lanzador-interno", nombre] if fallo is None else [
            sys.executable, "-I", "-c", FALLO, MOTOR, nombre, fallo]
        p = subprocess.run(orden, input=entrada, capture_output=True, env=self.env, timeout=12)
        if fallo and fallo != "lleno":
            self.assertEqual(p.returncode, -signal.SIGKILL, p.stderr)
            return None
        mensajes = [json.loads(line) for line in p.stdout.splitlines()]
        self.assertEqual(mensajes[-1]["tipo"], "fin", p.stderr)
        self.assertEqual(mensajes[-1]["codigo"], p.returncode, p.stderr)
        return next(m for m in mensajes if m["tipo"] in {"mantenimiento", "error"})

    def captura_partidas(self):
        return {str(p.relative_to(self.partidas)): p.read_bytes() if p.is_file() else None
                for p in self.partidas.rglob("*")}

    def protegido(self, antes):
        self.assertEqual(self.captura_partidas(), antes)
        self.assertEqual(self.port.read_bytes(), self.config_original)
        self.assertEqual((self.juego / "recurso").read_bytes(), b"instalacion")

    def test_respaldo_y_restauracion(self):
        antes = self.captura_partidas()
        inicial = self.motor("respaldar")["respaldo"]
        self.protegido(antes)
        self.assertFalse((self.respaldos / inicial / "partidas/data/fotos").exists())
        self.nivel.write_bytes(b"partida dos")
        nuevo = self.captura_partidas()
        self.assertEqual(self.motor("restaurar", {"respaldo": inicial})["id"], "confirmacion")
        self.assertEqual(self.motor("restaurar", {"respaldo": "../../externo", "confirmado": True})["id"], "respaldo")
        self.protegido(nuevo)
        previo = self.motor("restaurar", {"respaldo": inicial, "confirmado": True})["respaldo"]
        self.protegido(antes)
        self.assertEqual((self.respaldos / previo / "partidas/data/misión").read_bytes(), b"partida dos")
        self.assertEqual({x["id"] for x in self.motor("listar")["respaldos"]}, {inicial, previo})
        (self.respaldos / previo / "partidas/data/misión").write_bytes(b"manipulada")
        self.assertEqual(self.motor("restaurar", {"respaldo": previo, "confirmado": True})["id"], "respaldo")
        self.protegido(antes)

    def test_disco_lleno_y_sigkill_en_respaldo(self):
        antes = self.captura_partidas()
        self.assertEqual(self.motor("respaldar", fallo="lleno")["id"], "espacio")
        self.protegido(antes)
        self.motor("respaldar", fallo="durante")
        self.protegido(antes)
        self.assertEqual(self.motor("listar")["respaldos"], [])
        self.motor("respaldar")
        self.assertFalse((self.respaldos / ".respaldo.tmp").exists())
        self.protegido(antes)

    def test_disco_lleno_y_sigkill_en_restauracion(self):
        antes = self.captura_partidas()
        inicial = self.motor("respaldar")["respaldo"]
        self.nivel.write_bytes(b"partida dos")
        nuevo = self.captura_partidas()
        pedido = {"respaldo": inicial, "confirmado": True}
        self.assertEqual(self.motor("restaurar", pedido, fallo="lleno")["id"], "espacio")
        self.protegido(nuevo)
        for momento in ("durante", "antes"):
            self.motor("restaurar", pedido, fallo=momento)
            self.protegido(nuevo)
        self.motor("restaurar", pedido, fallo="despues")
        self.protegido(antes)
        respaldos = self.motor("listar")["respaldos"]
        self.assertTrue(any((self.respaldos / r["id"] / "partidas/data/misión").read_bytes() == b"partida dos"
                            for r in respaldos))
        self.motor("restaurar", pedido)
        self.assertFalse((self.datos / ".partidas-restauracion.tmp").exists())

    def test_disco_lleno_y_sigkill_en_limpieza(self):
        antes = self.captura_partidas()
        pedido = {"operacion": "limpiar"}
        plan = self.motor("plan", pedido)
        self.assertEqual(plan["entradas"], [{"id": "bc7", "ruta": str(self.cache / "bc7"), "bytes": 5}])
        pedido["revision"] = plan["revision"]
        self.assertEqual(self.motor("aplicar", pedido, fallo="lleno")["id"], "espacio")
        self.assertTrue((self.cache / "bc7").exists())
        self.protegido(antes)
        self.motor("aplicar", pedido, fallo="durante")
        self.protegido(antes)
        self.assertEqual(self.motor("aplicar", pedido)["id"], "plan_cambio")
        pedido["revision"] = self.motor("plan", pedido)["revision"]
        self.assertTrue(self.motor("aplicar", pedido)["completo"])
        self.assertFalse(any(self.cache.iterdir()))
        self.protegido(antes)

    def test_carpetas_diagnostico_y_bloqueo(self):
        for nombre, ruta in (("partidas", self.partidas), ("fotos", self.foto.parent),
                             ("registros", self.home / "STATE/payback3/registros")):
            self.assertEqual(self.motor("carpeta", {"carpeta": nombre})["ruta"], str(ruta))
            self.assertTrue(ruta.is_dir())
        texto = self.motor("diagnostico")["texto"]
        self.assertIn("Payback 3 UP", texto)
        for dato in (str(self.home), "Jose", "Cancion", "/"):
            self.assertNotIn(dato, texto)
        with (self.datos / ".lanzador.lock").open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            for accion, pedido in (("respaldar", None), ("restaurar", {"confirmado": True}),
                                    ("plan", {"operacion": "limpiar"}), ("diagnostico", None)):
                self.assertEqual(self.motor(accion, pedido)["id"], "ocupada")
        with self.port.with_name("port.toml.lock").open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            self.assertEqual(self.motor("respaldar")["id"], "ocupada")

    def test_fotos_en_una_carpeta_de_cache(self):
        foto = self.cache / "bc7/fotos/recuerdo.png"
        foto.parent.mkdir()
        foto.write_bytes(b"captura personal")
        self.env["PB3_FOTO_DIR"] = str(foto.parent)
        antes = self.captura_partidas()
        self.assertEqual(self.motor("plan", {"operacion": "limpiar"})["id"], "carpeta")
        self.assertEqual(foto.read_bytes(), b"captura personal")
        self.protegido(antes)


if __name__ == "__main__":
    unittest.main()
