#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>

namespace {
const QStringList etapas{"verificar", "requisitos", "extraer", "generar", "compilar", "enlazar", "texturas"};

void escribir(const QByteArray &datos)
{
    std::cout.write(datos.constData(), datos.size());
    std::cout.flush();
}

void enviar(const QString &tipo, QJsonObject datos = {})
{
    datos.insert("v", 1);
    datos.insert("tipo", tipo);
    escribir(QJsonDocument(datos).toJson(QJsonDocument::Compact) + '\n');
}

void guardar(const QString &ruta, const QByteArray &datos)
{
    QFile fichero(ruta);
    if (fichero.open(QIODevice::WriteOnly))
        fichero.write(datos);
}

QByteArray cargar(const QString &ruta)
{
    QFile fichero(ruta);
    return fichero.open(QIODevice::ReadOnly) ? fichero.readAll() : QByteArray();
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() < 3 || args.at(1) != "--lanzador-interno")
        return 2;

    const auto operacion = args.at(2);
    const auto home = qEnvironmentVariable("PB3_PRUEBA_HOME");
    const auto modo = qEnvironmentVariable("PB3_PRUEBA_MODO");
    const auto detener = qEnvironmentVariable("PB3_PRUEBA_ETAPA");
    const auto ficheroRuta = home + "/ruta";
    const auto ficheroEtapa = home + "/pasos";
    const auto ficheroLog = home + "/registro á.txt";
    auto ruta = QString::fromUtf8(cargar(ficheroRuta));
    auto hecho = cargar(ficheroEtapa).size();

    const auto estado = [&] {
        const auto fase = hecho == etapas.size() ? "lista" : ruta.isEmpty() ? "sin_apk" : "pendiente";
        return QJsonObject{{"fase", fase}, {"version", "3.0.6"}, {"admitidas", QJsonArray{"3.0.6"}},
                           {"ruta", hecho == etapas.size() ? QString() : ruta},
                           {"adb", QFile::exists(home + "/adb")},
                           {"registro", QFile::exists(ficheroLog) ? ficheroLog : QString()}};
    };
    const auto fin = [&](int codigo) {
        auto datos = estado();
        datos.insert("codigo", codigo);
        enviar("fin", datos);
        return codigo;
    };

    if (operacion == "radio-analizar") {
        std::string linea;
        std::getline(std::cin, linea);
        if (qEnvironmentVariableIsSet("PB3_PRUEBA_RADIO_LENTA")) {
            while (std::getline(std::cin, linea)) {}
            return fin(130);
        }
        const auto pedido = QJsonDocument::fromJson(QByteArray::fromStdString(linea)).object();
        const auto opciones = pedido.value("opciones").toObject();
        if (pedido.value("grupo") == "local") {
            enviar("radio-resultado", {{"indice", -1}, {"nombre", "Música"}, {"cantidad", 6}, {"motivo", ""}});
        } else {
            const auto nombres = opciones.value("radio.nombres_estaciones").toArray();
            for (int i = 0; i < nombres.size(); ++i)
                enviar("radio-resultado", {{"indice", i}, {"nombre", nombres.at(i)}, {"cantidad", 3}, {"motivo", "minimo"}});
        }
        return fin(0);
    }

    if (operacion == "config-leer" || operacion == "config-guardar") {
        QJsonObject cambios;
        if (operacion == "config-guardar") {
            std::string linea;
            std::getline(std::cin, linea);
            const auto peticion = QJsonDocument::fromJson(QByteArray::fromStdString(linea)).object();
            if (peticion.value("v") != 1 || peticion.value("revision") != "prueba")
                return fin(2);
            cambios = peticion.value("cambios").toObject();
            guardar(home + "/cambios", QJsonDocument(cambios).toJson());
            if (modo == "conflicto") {
                enviar("error", {{"id", "conflicto"}, {"detalle", "port.toml cambió."}});
                return fin(1);
            }
        }
        QJsonArray opciones;
        auto opcion = [&](const QString &id, const QString &tab, const QString &ctx, const QString &tipo,
                          const QString &es, const QString &en, const QJsonValue &inicial) {
            opciones.append(QJsonObject{{"id", id}, {"pestana", tab}, {"contexto", ctx}, {"tipo", tipo},
                {"es", es}, {"en", en}, {"descripcion_es", es}, {"descripcion_en", en}, {"defecto", inicial},
                {"valor", cambios.contains(id) ? cambios.value(id) : inicial}, {"min", 500}, {"max", 2400}});
        };
        opcion("ventana.ancho", "ventana", {}, "entero", "Ancho", "Width", 1280);
        opcion("ventana.alto", "ventana", {}, "entero", "Alto", "Height", 720);
        opcion("ventana.render_configurada", "ventana", {}, "booleano", "Usar preset", "Use preset", false);
        opcion("juego.idioma", "juego", {}, "texto", "Idioma", "Language", "xx_YY");
        opcion("gpu.dispositivo", "gpu", {}, "texto", "Dispositivo", "Device", "GPU anterior");
        for (const auto &[id, inicial] : {std::pair{"juego.memoria_mb", 3906}, std::pair{"gpu.limite_mb", 2600}})
            opciones.append(QJsonObject{{"id", id}, {"pestana", QString(id).section('.', 0, 0)}, {"tipo", "entero"}, {"es", id}, {"en", id},
                {"defecto", inicial}, {"valor", cambios.value(id).toInt(inicial)}, {"min", 512}, {"max", 65536}});
        QJsonArray modos;
        for (const auto &v : {"ventana", "sin_bordes"})
            modos.append(QJsonObject{{"valor", v}, {"es", v}, {"en", v}});
        opciones.append(QJsonObject{{"id", "ventana.modo"}, {"pestana", "ventana"}, {"tipo", "seleccion"},
            {"es", "Modo de ventana"}, {"en", "Window mode"}, {"selecciones", modos}, {"defecto", "ventana"},
            {"valor", cambios.value("ventana.modo").toString("ventana")}});
        opciones.append(QJsonObject{{"id", "ventana.escala_render"}, {"pestana", "ventana"}, {"tipo", "decimal"},
            {"es", "Escala"}, {"en", "Scale"}, {"defecto", 1.0}, {"min", 0.5}, {"max", 2.0},
            {"valor", cambios.value("ventana.escala_render").toDouble(1.234567)}});
        QJsonArray presets;
        for (const auto &v : {"1080p", "720p", "personalizada"})
            presets.append(QJsonObject{{"valor", v}, {"es", v}, {"en", v}});
        opciones.append(QJsonObject{{"id", "ventana.resolucion_render"}, {"pestana", "ventana"},
            {"tipo", "seleccion"}, {"es", "Resolución de render"}, {"en", "Render resolution"},
            {"selecciones", presets}, {"defecto", "720p"},
            {"valor", cambios.value("ventana.resolucion_render").toString("1080p")}});
        opcion("interfaz.opcion_nueva", "interfaz", {}, "booleano", "Nueva opción", "New option", false);
        opcion("teclas.a_pie.especial", "teclas", "a_pie", "lista", "Segundo botón", "Second button", QJsonArray{"G"});
        opcion("teclas.a_pie.adelante", "teclas", "a_pie", "lista", "Adelante", "Forward", QJsonArray{"W"});
        opcion("teclas.a_pie.disparar", "teclas", "a_pie", "lista", "Disparar", "Shoot", QJsonArray{"Mouse Left", "Space"});
        opcion("teclas.terrestre.atras", "teclas", "terrestre", "lista", "Atrás", "Back", QJsonArray{"S"});
        opcion("mando.a_pie.adelante", "mando", "a_pie", "lista", "Adelante", "Forward", QJsonArray{"lefty-", "rightshoulder"});
        QJsonObject extras;
        if (modo == "radio") {
            opcion("radio.fuente", "radio", {}, "texto", "Fuente", "Source", "estaciones");
            opcion("radio.volumen", "radio", {}, "booleano", "Volumen", "Volume", true);
            opcion("radio.orden", "radio", {}, "texto", "Orden", "Order", "alfabetico");
            opcion("radio.carpeta", "radio", {}, "texto", "Carpeta", "Folder", "");
            opcion("radio.incluir_subcarpetas", "radio", {}, "booleano", "Subcarpetas", "Subfolders", true);
            opcion("radio.carpetas_estaciones", "radio", {}, "lista", "Carpetas", "Folders", QJsonArray{"Música", "Ñandú"});
            opcion("radio.nombres_estaciones", "radio", {}, "lista", "Nombres", "Names", QJsonArray{"Mi música"});
            extras.insert("radio_minimo", 5);
        }
        extras.insert("revision", "prueba");
        extras.insert("opciones", opciones);
        extras.insert("errores", QJsonObject());
        extras.insert("scancodes", QJsonArray{"G", "W", "S", "Space", "Escape"});
        extras.insert("raton", QJsonArray{"Mouse Left"});
        extras.insert("mando", QJsonArray{"a", "lefty-", "rightshoulder"});
        extras.insert("dispositivos", QJsonArray{"GPU detectada"});
        extras.insert("limites_gpu", QJsonObject{{"auto", 2600}, {"GPU detectada", 6144}});
        enviar("configuracion", extras);
        return fin(0);
    }

    if (operacion == "estado")
        return fin(0);
    if (operacion == "requisitos") {
        enviar("estado", estado());
        const bool cpu = modo != "falta";
        enviar("requisito", {{"id", "cpu"}, {"ok", cpu}, {"detalle", cpu ? "x86-64 con AVX2 y FMA."
                                                                        : "Hace falta una CPU x86-64 con AVX2 y FMA."}});
        enviar("requisito", {{"id", "gpu"}, {"ok", true}, {"detalle", "Vulkan 1.3 · BC7 disponible."}});
        enviar("requisito", {{"id", "herramientas"}, {"ok", true}, {"detalle", "clang y lld disponibles."}});
        enviar("requisito", {{"id", "ram"}, {"ok", true}, {"detalle", "6.5 GiB instalados. Se recomiendan 8 GiB."}});
        const int pedidos = qEnvironmentVariableIntValue("PB3_TRABAJOS");
        enviar("plan", {{"trabajos", pedidos ? qMin(pedidos, 8) : 3}, {"hilos", 8}, {"automatico", 3}, {"tareas_ram", 5},
                        {"detalle", "Hay 4096 MiB de RAM disponibles. "
                                    "El valor automático calcula 600 MiB por tarea y un margen de 1024 MiB para el sistema. "
                                    "En equipos de hasta 8 GiB usa como máximo 3 tareas."}});
        enviar("requisito", {{"id", "disco"}, {"ok", modo != "disco-lleno"}, {"aviso", modo == "disco-justo"},
                            {"faltantes", modo == "disco-lleno" ?
                                QJsonArray{QJsonObject{{"destino", "datos y caché"}, {"mib", 320}}} : QJsonArray()},
                            {"detalle", (modo == "disco-lleno" ? "0.6" : modo == "disco-justo" ? "1.8" : "32.0") +
                                QString(" GiB libres para datos y caché. Se recomiendan 3 GiB libres.")}});
        return fin(0);
    }
    if (operacion == "adb-importar" && modo == "adb-descargable") {
        enviar("error", {{"id", "adb_descargable"}, {"detalle", "Para importar por USB hace falta ADB."}});
        return fin(1);
    }
    if (operacion == "adb-importar" || operacion == "adb-instalar") {
        enviar("etapa", {{"id", "adb-detectar"}, {"detalle", "Buscando el teléfono"}});
        if (modo == "adb-sin-adb") {
            enviar("error", {{"id", "adb_sin_adb"}, {"detalle", "Instala ADB para importar por USB."}});
            return fin(1);
        }
        enviar("progreso", {{"id", "adb-copiar"}, {"detalle", "1 / 3 APK"}, {"hecho", 1}, {"total", 3}});
        if (modo == "adb-cancelar")
            return fin(std::cin.get() == EOF ? 130 : 1);
        ruta = "/datos-de-prueba/APK importados";
        guardar(ficheroRuta, ruta.toUtf8());
        guardar(home + "/adb", "1");
        return fin(0);
    }
    if (operacion == "jugar") {
        guardar(home + "/jugo", "1");
        if (modo == "cierre-juego") {
            guardar(ficheroLog, "Diagnóstico simulado");
            enviar("error", {{"detalle", QString("El juego se ha cerrado con un error (-11). Registro: %1\n\nDiagnóstico simulado")
                                            .arg(ficheroLog)},
                             {"registro", ficheroLog}});
            return fin(1);
        }
        guardar(home + "/argumentos", args.mid(3).join(' ').toUtf8());
        if (modo == "conversor-falla" && args.size() == 3) {
            guardar(home + "/intentos", cargar(home + "/intentos") + "1");
            enviar("error", {{"id", "conversor"}, {"detalle", "El controlador no pudo compilar (MOTIVO)."}, {"registro", ficheroLog}});
            return fin(1);
        }
        if (modo == "conversor") {
            enviar("etapa", {{"id", "conversor"}, {"detalle", "Compilando"}});
            enviar("progreso", {{"id", "conversor"}, {"hecho", 0}, {"total", QJsonValue()}, {"detalle", "Shader 2 de 2 · 1 min 05 s"}});
            return fin(std::cin.get() == EOF ? 130 : 1);
        }
        if (modo == "jugando")
            std::this_thread::sleep_for(std::chrono::milliseconds(600));
        return fin(hecho == etapas.size() ? 0 : 1);
    }
    if (operacion != "preparar")
        return fin(2);

    if (args.size() == 4) {
        ruta = args.at(3);
        guardar(ficheroRuta, ruta.toUtf8());
    }
    if (modo == "error") {
        guardar(ficheroLog, QByteArray(65536, ' ') + "\nDiagnóstico simulado con acentos");
        enviar("error", {{"detalle", "No hay espacio en disco."}, {"registro", ficheroLog}});
        return fin(1);
    }
    if (modo == "incompleto") {
        escribir("{\"v\":1,\"tipo\":\"fin\"");
        return 0;
    }
    if (modo == "salida")
        return 0;

    for (; hecho < etapas.size(); ++hecho) {
        const auto id = etapas.at(hecho);
        enviar("etapa", {{"id", id}, {"detalle", id}});
        if (id == detener) {
            const QJsonObject datos{{"v", 1}, {"tipo", "progreso"}, {"id", id},
                                    {"hecho", 2}, {"total", 5}, {"detalle", "2 de 5"}};
            const auto mensaje = QJsonDocument(datos).toJson(QJsonDocument::Compact);
            escribir(mensaje.left(10));
            escribir(mensaje.mid(10));
            escribir("\n");
            if (std::cin.get() == EOF)
                return fin(130);
            return fin(1);
        }
        guardar(ficheroEtapa, QByteArray(hecho + 1, '1'));
    }
    return fin(0);
}
