"""Accesos directos del usuario conforme al formato Desktop Entry."""
import os
import stat
import tempfile
from pathlib import Path

import configuracion
from mantenimiento import carpeta_usuario


ID = "payback3-up"
MARCA = b"X-Payback3-Up-Managed=true"
MARCA_ICONO = b"<!-- Payback 3 UP launcher -->"


def destinos(motor):
    data = Path(motor.DATOS).parent
    return {"menu": data / "applications" / f"{ID}.desktop",
            "escritorio": carpeta_usuario(motor, "DESKTOP", "Desktop") / f"{ID}.desktop"}


def icono(motor):
    return Path(motor.DATOS).parent / "icons/hicolor/scalable/apps" / f"{ID}.svg"


def contenido(motor):
    exe = str(Path(motor.__file__).absolute())  # keep the public launcher beside F7/
    if any(c in exe for c in "\n\r\t"):
        raise configuracion.ErrorConfig("ruta", "La ruta del lanzador contiene caracteres que el escritorio no admite.")
    # Primero se escapa el argumento de Exec y después el valor de Desktop Entry.
    exe = "".join("\\" + c if c in '\\\\"$' or c == chr(96) else c for c in exe)
    exe = exe.replace("\\", "\\\\").replace("%", "%%")
    return f"""[Desktop Entry]
Type=Application
Name=Payback 3 UP
GenericName=Game launcher
GenericName[es]=Lanzador del juego
Exec="{exe}" --lanzador %f
Icon={ID}
Terminal=false
Categories=Game;ActionGame;
MimeType=application/vnd.android.package-archive;
{MARCA.decode()}
""".encode()


def inspeccionar(ruta, marca, deseado, modo):
    try:
        info = ruta.lstat()
    except FileNotFoundError:
        return "ausente"
    if not stat.S_ISREG(info.st_mode) or info.st_size > 64 * 1024:
        return "ajeno"
    actual = ruta.read_bytes()
    if not any(line.strip() == marca for line in actual.splitlines()):
        return "ajeno"
    return "listo" if actual == deseado and stat.S_IMODE(info.st_mode) == modo else "reparar"


def publicar(motor, ruta, datos, modo):
    ruta.parent.mkdir(parents=True, exist_ok=True)
    nombre = None
    try:
        with tempfile.NamedTemporaryFile(dir=ruta.parent, prefix=".payback3-up.", delete=False) as temporal:
            nombre = Path(temporal.name)
            temporal.write(datos)
            temporal.flush()
            os.fchmod(temporal.fileno(), modo)
            os.fsync(temporal.fileno())
        nombre.replace(ruta)
        motor.sincronizar_carpeta(ruta.parent)
    finally:
        if nombre is not None:
            nombre.unlink(missing_ok=True)


def gestionar(motor, accion, destino):
    accesos = destinos(motor)
    if not isinstance(destino, str) or (accion != "accesos-estado" and destino not in accesos):
        raise configuracion.ErrorConfig("invalida", "Ubicación de acceso directo desconocida.")
    imagen = icono(motor)
    svg = Path(motor.SHARE, ID + ".svg").read_bytes()
    estado_icono = inspeccionar(imagen, MARCA_ICONO, svg, 0o644)
    desktop = contenido(motor)
    modos = {"menu": 0o644, "escritorio": 0o755}
    # Un escritorio configurado como el propio directorio de aplicaciones tiene un solo archivo.
    if accesos["menu"].resolve() == accesos["escritorio"].resolve():
        modos["menu"] = modos["escritorio"]
    estados = {id_: inspeccionar(ruta, MARCA, desktop, modos[id_]) for id_, ruta in accesos.items()}
    if accion != "accesos-estado":
        ruta = accesos[destino]
        estado = estados[destino]
        if estado == "ajeno" or (estado_icono == "ajeno" and accion == "accesos-crear"):
            raise configuracion.ErrorConfig("ajeno", "Ya hay un archivo ajeno al lanzador en esa ubicación.")
        if accion == "accesos-crear":
            if estado_icono != "listo":
                publicar(motor, imagen, svg, 0o644)
            if estado != "listo":
                publicar(motor, ruta, desktop, modos[destino])
        elif estado in ("listo", "reparar"):
            ruta.unlink()
            motor.sincronizar_carpeta(ruta.parent)
            if estado_icono in ("listo", "reparar") and not any(
                    estados[id_] in ("listo", "reparar") and otro.resolve() != ruta.resolve()
                    for id_, otro in accesos.items()):
                imagen.unlink()
                motor.sincronizar_carpeta(imagen.parent)
        return gestionar(motor, "accesos-estado", "")

    return {id_: ("reparar" if estado == "listo" and estado_icono != "listo" else estado)
            for id_, estado in estados.items()}
