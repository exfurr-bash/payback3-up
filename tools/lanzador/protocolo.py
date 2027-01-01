"""Protocolo local, versión 1. Una operación por proceso y un objeto JSON por línea de stdout.

estado no escribe. requisitos publica estado y comprobaciones. preparar acepta una ruta
opcional y conserva la selección hasta extraerla. jugar exige una instalación lista.
Los dos crean antes, si falta o cambió el controlador, el caché del conversor de texturas
(etapa conversor). Si no se pudo compilar, terminan con el error conversor; se puede reintentar la misma
operación o usar jugar sin-conversor, que no lo intenta. progreso con total null: no se sabe cuánto falta.
SIGTERM cancela la preparación. Con PB3_LANZADOR_STDIN=1, cerrar stdin también cancela
la operación. fin cierra la operación con el estado actual.

adb-importar copia los APK del teléfono. En Windows, si falta ADB, termina con el error
adb_descargable; adb-instalar lo baja de Google y después importa.

plan publica trabajos (los que se usarán), hilos (los del equipo), automatico, tareas_ram
(las que caben en la RAM libre) y detalle. PB3_TRABAJOS elige trabajos, de 1 a hilos.

config-leer publica configuracion con el esquema, los valores, su revisión, los dispositivos y
limites_gpu: el gpu.limite_mb automático de cada dispositivo y de auto.
config-guardar acepta una línea JSON por stdin con v, revision y cambios (id: valor).
Publica configuracion al guardar o error con id, seguido de fin.
radio-analizar acepta v, grupo y opciones (id: valor); publica radio-rechazo y radio-resultado.

"""
import errno
import json
import os
import shutil
import subprocess
import sys
import time
import traceback
from contextlib import nullcontext
from pathlib import Path
from threading import Thread

import configuracion


def emitir(tipo, **datos):
    print(json.dumps({"v": 1, "tipo": tipo, **datos}), flush=True)


def estado(motor):
    fase, version = motor.estado_instalacion()
    importacion = motor.importacion_pendiente()
    ruta = importacion.get("ruta")
    previo = motor.leer_json(os.path.join(motor.ESTADO, "ultimo-fallo.json"))
    registro = previo.get("registro")
    return {"fase": fase, "version": version, "admitidas": list(motor.versiones_admitidas()),
            "port": motor.VERSION_PORT, "ruta": ruta, "adb": importacion.get("origen") == "adb",
            "registro": registro if isinstance(registro, str) and os.path.isfile(registro) else None}


def requisitos(motor, ui, ruta=None):
    if os.name == "nt":
        import windows
        cpu = windows.cpu_compatible(motor)
    elif os.uname().machine != "x86_64":
        cpu = False
    else:
        with open("/proc/cpuinfo") as f:
            flags = next((l.split(":", 1)[1].split() for l in f if l.startswith("flags")), [])
        cpu = {"avx2", "fma"}.issubset(flags)
    emitir("requisito", id="cpu", ok=cpu,
           detalle="x86-64 con AVX2 y FMA." if cpu else "Procesador no compatible. Se requiere x86-64 con AVX2 y FMA.")

    if os.name == "nt":
        faltan = [r for r in (windows.compilador(motor.PREFIX), *(motor.programa(p) for p in ("recomp", "pb3_config"))) if not os.path.isfile(r)]
        detalle = ("La instalación está incompleta. Vuelve a instalar Payback 3 UP." if faltan else "Compilador incluido.")
    elif faltan := [p for p in ("clang++", "ld.lld") if not shutil.which(p)]:
        detalle = f"Falta {', '.join(faltan)}. En Fedora, instala clang y lld."
    elif any(not os.access(os.path.join(motor.LIBEXEC, p), os.X_OK) for p in ("recomp", "pb3_cache", "pb3_m4")):
        faltan = ["port"]
        detalle = "La instalación del port está incompleta. Vuelve a construirlo o reinstala el paquete."
    else:
        detalle = "clang y lld disponibles."
    emitir("requisito", id="herramientas", ok=not faltan, detalle=detalle)

    try:
        gpu = motor.gpu_vulkan(ui.control, bc7=True)
        emitir("requisito", id="gpu", ok=True, detalle=", ".join(gpu) + " · BC7 disponible.")
    except motor.Fallo as e:
        if isinstance(e, motor.Cancelado):
            raise
        emitir("requisito", id="gpu", ok=False, detalle=str(e))

    ram = motor.memoria_mb("MemTotal", 0)
    emitir("requisito", id="ram", ok=True, detalle=f"{ram / 1024:.1f} GiB instalados. Se recomiendan 8 GiB.")
    try:
        ui.plan(motor.plan_compilacion())
    except motor.Fallo as e:
        emitir("requisito", id="ram", ok=False, detalle=str(e))

    discos = motor.espacio_preparacion(ruta)
    faltantes = motor.falta_espacio(discos)
    justo = any(d["necesario"] and (d["libre"] < 3 * 1024 * motor.MB or
                                      d["libre"] - d["necesario"] < 1024 * motor.MB) for d in discos)
    libre = ". ".join(f'{d["libre"] / (1024 * motor.MB):.1f} GiB libres para {" y ".join(d["destinos"])}'
                      for d in discos)
    emitir("requisito", id="disco", ok=not faltantes, aviso=justo,
           faltantes=[{"destino": destino, "mib": mib} for destino, mib in faltantes],
           detalle=libre + ". Se recomiendan 3 GiB libres.")


def interfaz(motor):
    class Protocolo(motor.Interfaz):
        def __init__(self):
            self.control = motor.Control()
            self.log = None

        def registro(self, texto):
            try:
                super().registro(texto)
            except OSError:
                self.log = None

        def etapa(self, nombre, titulo):
            self.control.comprobar()
            self.registro(titulo)
            emitir("etapa", id=nombre, detalle=titulo)

        def progreso(self, nombre, titulo):
            self.etapa(nombre, titulo)
            return Avance(self, nombre)

        def info(self, texto):
            self.registro(texto)

        def reintentar_conversor(self, fallo):
            raise fallo   # lo pregunta la ventana

        def plan(self, plan):
            self.registro(motor.texto_plan(plan))
            emitir("plan", **plan)

    return Protocolo()


class Avance:
    def __init__(self, ui, nombre):
        self.ui, self.nombre = ui, nombre
        self.ultimo = 0

    def __call__(self, hecho, total, detalle=""):
        self.ui.control.comprobar()
        ahora = time.monotonic()
        if total and hecho < total and ahora - self.ultimo < 0.12:
            return
        self.ultimo = ahora
        emitir("progreso", id=self.nombre, hecho=hecho, total=total, detalle=detalle)

    def fin(self, texto):
        self.ui.registro(texto)


def registrar_fallo(motor, ui, mensaje, registro=None, **datos):
    ui.registro("ERROR: " + mensaje)
    if not registro and ui.log:
        registro = ui.log.name
    if registro:
        try:
            motor.escribir_json(os.path.join(motor.ESTADO, "ultimo-fallo.json"), {"registro": registro})
        except OSError:
            pass
    emitir("error", detalle=mensaje, registro=registro, **datos)


def herramienta_config(motor):
    return Path(motor.LIBEXEC, "pb3_config.exe" if os.name == "nt" else "pb3_config")


def leer_peticion():
    linea = sys.stdin.buffer.readline(256 * 1024 + 1)
    try:
        if not linea.endswith(b"\n") or len(linea) > 256 * 1024:
            raise ValueError()
        pedido = json.loads(linea)
        if not isinstance(pedido, dict) or pedido.get("v") != 1:
            raise ValueError()
        return pedido
    except (ValueError, UnicodeError) as exc:
        raise configuracion.ErrorConfig("invalida", "Petición de configuración inválida.") from exc


def ajustes(motor, accion):
    archivo = Path(motor.PORT_TOML)
    herramienta = herramienta_config(motor)
    inicial = motor.port_toml_inicial()
    if accion == "config-leer":
        datos = configuracion.modelo(archivo, herramienta, inicial)
        try:
            salida = subprocess.check_output([herramienta, "gpu"], stderr=subprocess.DEVNULL, timeout=3)
            limites = {}
            for gpu in salida.decode("utf-8", "replace").split("\0")[:-1]:
                nombre, limite = gpu.rsplit("\t", 1)
                limites.setdefault("auto", int(limite))
                limites.setdefault(nombre, int(limite))
        except (OSError, subprocess.SubprocessError):
            limites = {}
        datos.update(dispositivos=[nombre for nombre in limites if nombre != "auto"], limites_gpu=limites)
    else:
        pedido = leer_peticion()
        if not isinstance(pedido.get("revision"), str):
            raise configuracion.ErrorConfig("invalida", "Falta la revisión de port.toml.")
        datos = configuracion.guardar(archivo, herramienta, inicial, pedido["revision"], pedido.get("cambios"))
    emitir("configuracion", **datos)


def analizar_radio(motor, control):
    pedido = leer_peticion()
    grupo = pedido.get("grupo")
    opciones = pedido.get("opciones")
    if (grupo not in ("local", "estaciones") or not isinstance(opciones, dict) or
            any(not clave.startswith("radio.") for clave in opciones)):
        raise configuracion.ErrorConfig("invalida", "Petición de radio inválida.")
    datos = configuracion.cambios_toml(opciones)
    if os.environ.get("PB3_LANZADOR_STDIN") == "1":
        Thread(target=vigilar_stdin, args=(control,), daemon=True).start()
    control.comprobar()
    try:
        with subprocess.Popen([herramienta_config(motor), f"radio-{grupo}"], stdin=subprocess.PIPE) as proceso:
            try:
                while True:
                    control.comprobar()
                    try:
                        proceso.communicate(datos, timeout=0.15)
                        break
                    except subprocess.TimeoutExpired:
                        datos = None
                control.comprobar()
            finally:
                if proceso.poll() is None:
                    proceso.kill()
            if proceso.returncode:
                raise configuracion.ErrorConfig("radio", "No se pudo analizar la biblioteca de radio.")
    except FileNotFoundError as exc:
        raise configuracion.ErrorConfig("instalacion", "Falta pb3_config. Vuelve a construir o reinstala el port.") from exc


def mantener(motor, ui, accion, pedido):
    import mantenimiento

    control = ui.control
    if accion == "mantenimiento-listar":
        emitir("mantenimiento", respaldos=mantenimiento.listar_respaldos(motor))
    elif accion == "mantenimiento-carpeta":
        ruta = mantenimiento.abrir_carpeta(motor, pedido.get("carpeta"))
        emitir("mantenimiento", ruta=str(ruta))
    elif accion == "mantenimiento-diagnostico":
        emitir("mantenimiento", texto=mantenimiento.diagnostico(motor))
    elif accion == "mantenimiento-respaldar":
        emitir("etapa", id="respaldar", detalle="Copiando y verificando las partidas…")
        emitir("mantenimiento", respaldo=mantenimiento.respaldar(motor, control))
    elif accion == "mantenimiento-restaurar":
        if pedido.get("confirmado") is not True:
            raise configuracion.ErrorConfig("confirmacion", "Confirma la restauración de las partidas.")
        emitir("etapa", id="restaurar", detalle="Verificando el respaldo y guardando las partidas actuales…")
        emitir("mantenimiento", respaldo=mantenimiento.restaurar(motor, control, pedido.get("respaldo")))
    else:
        operacion = pedido.get("operacion")
        if operacion not in ("limpiar", "reconstruir"):
            raise configuracion.ErrorConfig("invalida", "Operación de mantenimiento desconocida.")
        if operacion == "reconstruir":
            version, juego = motor.juego_preparado()
            if not juego:
                raise configuracion.ErrorConfig("sin_juego", "Prepara el juego antes de reconstruirlo.")
            if accion == "mantenimiento-aplicar":
                motor.comprobar_dependencias(ui)
        plan = mantenimiento.plan(motor, operacion)
        if accion == "mantenimiento-plan":
            emitir("mantenimiento", **plan)
            return
        if pedido.get("revision") != plan["revision"]:
            raise configuracion.ErrorConfig("plan_cambio", "Las cachés cambiaron. Vuelve a revisar la lista.")
        ui.etapa("limpiar", "Eliminando los archivos mostrados…")
        mantenimiento.borrar_cache(motor, control, plan["entradas"])
        if operacion == "reconstruir":
            motor.recompilar(ui, version, juego)
        emitir("mantenimiento", completo=True)


MANTENIMIENTO = ("mantenimiento-listar", "mantenimiento-carpeta", "mantenimiento-diagnostico",
                 "mantenimiento-respaldar", "mantenimiento-restaurar", "mantenimiento-plan", "mantenimiento-aplicar")
ACCESOS = ("accesos-estado", "accesos-crear", "accesos-quitar")
CON_PETICION = ("mantenimiento-carpeta", "mantenimiento-restaurar", "mantenimiento-plan", "mantenimiento-aplicar",
                "accesos-crear", "accesos-quitar")
GESTION_LOCAL = (*MANTENIMIENTO, *ACCESOS, "adb-importar", "adb-instalar")


def ejecutar(motor, ui, accion, ruta, pedido):
    if accion == "jugar" and ruta in ("f7-safe", "f7-safe-no-converter"):
        with motor.f7_safe_mode():
            return ejecutar(motor, ui, accion, "sin-conversor" if ruta == "f7-safe-no-converter" else None, pedido)
    if accion in ("config-leer", "config-guardar", "preparar", "jugar", "estado"):
        motor.prepare_f7_directory()
    if accion in ("config-leer", "config-guardar"):
        ajustes(motor, accion)
    elif accion == "radio-analizar":
        analizar_radio(motor, ui.control)
    elif accion in MANTENIMIENTO:
        ruta_config = Path(os.environ.get("PB3_CONFIG") or motor.PORT_TOML)
        with configuracion.bloqueo(ruta_config):
            mantener(motor, ui, accion, pedido)
    elif accion in ACCESOS:
        import accesos
        emitir("accesos", **accesos.gestionar(motor, accion, pedido.get("destino", "")))
    elif accion in ("adb-importar", "adb-instalar"):
        import importar_adb
        if accion == "adb-instalar" and not importar_adb.buscar_adb(motor):
            importar_adb.instalar(motor, ui)
        importar_adb.importar(motor, ui)
    elif accion == "requisitos":
        emitir("estado", **estado(motor))
        requisitos(motor, ui, ruta)
    elif accion == "preparar":
        motor.recuperar_extraccion()
        faltantes = motor.falta_espacio(motor.espacio_preparacion(ruta))
        if faltantes:
            detalle = ", ".join(f"{mib} MiB para {destino}" for destino, mib in faltantes)
            raise motor.Fallo(f"Libera espacio para preparar el juego. Faltan {detalle}.")
        motor.preparar(ui, ruta, persistir=True)
    elif accion == "jugar":
        if motor.estado_instalacion()[0] != "lista":
            raise motor.Fallo("Termina de preparar el juego antes de jugar.")
        version, juego = motor.juego_preparado()
        sha = motor.leer_json(os.path.join(juego, "completo.json"))["so_sha256"]
        motor.crear_port_toml(version)
        lib = motor.ruta_lib(version, sha)
        if ruta == "sin-conversor":
            ui.registro("Se abre el juego sin el conversor de texturas compilado, a petición del usuario.")
        else:
            motor.preparar_conversor(ui, lib)
        motor.jugar(ui, version, juego, lib)


def abrir_registro(motor, escribir):
    if not escribir:
        return nullcontext()
    os.makedirs(motor.ESTADO, exist_ok=True)
    return open(os.path.join(motor.ESTADO, "lanzador.log"), "a", buffering=1)


def vigilar_stdin(control):
    # Un proceso de consola en Windows no recibe SIGTERM desde QProcess.
    try:
        while os.read(sys.stdin.fileno(), 1):
            pass
    except OSError:
        return
    control.cancelada.set()


def error_config_archivo(exc):
    sin_espacio = (errno.ENOSPC, getattr(errno, "EDQUOT", errno.ENOSPC))
    emitir("error", id="espacio" if exc.errno in sin_espacio else "archivo", detalle=str(exc), registro=None)


def iniciar(motor, accion, ruta):
    ui = interfaz(motor)
    escribir = accion in ("preparar", "jugar")
    bloquear = escribir or accion in GESTION_LOCAL or (accion == "config-guardar" and os.name != "nt")
    codigo = 0
    try:
        with abrir_registro(motor, escribir) as ui.log, ui.control.operacion(bloquear=bloquear):
            if padre := os.environ.get("PB3_LANZADOR_PADRE"):
                motor.vigilar_padre(int(padre))
            try:
                pedido = leer_peticion() if accion in CON_PETICION else {}
                if os.environ.get("PB3_LANZADOR_STDIN") == "1" and accion not in ("config-guardar", "radio-analizar"):
                    Thread(target=vigilar_stdin, args=(ui.control,), daemon=True).start()
                ui.control.comprobar()
                ejecutar(motor, ui, accion, ruta, pedido)
            except configuracion.ErrorConfig as e:
                emitir("error", id=e.codigo, detalle=str(e), registro=None)
                codigo = 1
            except motor.FalloJuego as e:
                registrar_fallo(motor, ui, str(e), e.registro)
                codigo = 1
            except motor.Cancelado as e:
                ui.registro(str(e))
                codigo = 130
            except OSError as e:
                if accion.startswith("config-") or accion == "radio-analizar" or accion in GESTION_LOCAL:
                    error_config_archivo(e)
                else:
                    registrar_fallo(motor, ui, motor.error_de_disco(e))
                codigo = 1
            except motor.FalloConversor as e:
                registrar_fallo(motor, ui, str(e), id="conversor")
                codigo = 1
            except motor.Fallo as e:
                registrar_fallo(motor, ui, str(e))
                codigo = 1
            except Exception:
                ui.registro(traceback.format_exc())
                registrar_fallo(motor, ui, "El lanzador falló. Consulta el registro para ver el error.")
                codigo = 1
    except (motor.Fallo, OSError) as e:
        ui.log = None
        if accion == "config-guardar" or accion in GESTION_LOCAL:
            if isinstance(e, OSError):
                error_config_archivo(e)
            else:
                emitir("error", id="ocupada", detalle=str(e), registro=None)
        else:
            registrar_fallo(motor, ui, motor.error_de_disco(e) if isinstance(e, OSError) else str(e))
        codigo = 1
    emitir("fin", codigo=codigo, **estado(motor))
    return codigo


def main(motor, args):
    acciones = ("estado", "requisitos", "preparar", "jugar", "config-leer", "config-guardar",
                "radio-analizar", *GESTION_LOCAL)
    game_option = len(args) == 2 and args[0] == "jugar" and args[1] in ("sin-conversor", "f7-safe", "f7-safe-no-converter")
    if not args or args[0] not in acciones or len(args) > (2 if args[0] in ("preparar", "requisitos") or game_option else 1):
        emitir("error", detalle="Operación desconocida del lanzador.", registro=None)
        emitir("fin", codigo=2, **estado(motor))
        return 2
    try:
        return iniciar(motor, args[0], args[1] if len(args) == 2 else None)
    except BrokenPipeError:
        # Evita un segundo BrokenPipeError al vaciar stdout al salir.
        with open(os.devnull, "w") as destino:
            os.dup2(destino.fileno(), sys.stdout.fileno())
        return 130
