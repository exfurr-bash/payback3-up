#include "motor.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>

#include <utility>

namespace {
constexpr qsizetype maxLinea = 256 * 1024;

bool esEstado(const QJsonObject &datos)
{
    const auto fase = datos.value("fase");
    return fase == "sin_apk" || fase == "pendiente" || fase == "lista";
}

bool valido(const QJsonObject &datos)
{
    if (datos.value("v").toInt() != 1)
        return false;

    const auto tipo = datos.value("tipo");
    if (tipo == "estado" || tipo == "fin")
        return esEstado(datos) && (tipo == "estado" || datos.value("codigo").toInt(-1) >= 0);
    if (tipo == "accesos")
        return datos.value("menu").isString() && datos.value("escritorio").isString();
    if (tipo == "mantenimiento")
        return true;
    if (tipo == "configuracion")
        return datos.value("revision").isString() && datos.value("opciones").isArray() &&
               datos.value("errores").isObject() && datos.value("scancodes").isArray() &&
               datos.value("raton").isArray() && datos.value("mando").isArray();
    if (tipo == "radio-rechazo" || tipo == "radio-resultado") {
        if (datos.value("indice").toInt(-2) < -1 || !datos.value("motivo").isString())
            return false;
        return tipo == "radio-rechazo" ? datos.value("ruta").isString() :
            datos.value("nombre").isString() && datos.value("cantidad").toInteger(-1) >= 0;
    }
    if (tipo == "requisito")
        return datos.value("id").isString() && datos.value("ok").isBool() && datos.value("detalle").isString();
    if (tipo == "etapa" || tipo == "progreso") {
        if (!datos.value("id").isString() || !datos.value("detalle").isString())
            return false;
        return tipo == "etapa" ||
               (datos.value("hecho").toInteger(-1) >= 0 &&
                (datos.value("total").isNull() || datos.value("total").toInteger(-1) >= 0));
    }
    if (tipo == "plan") {
        for (const auto *campo : {"trabajos", "hilos", "automatico", "tareas_ram"}) {
            if (datos.value(QLatin1StringView(campo)).toInt() < 1)
                return false;
        }
    }
    return (tipo == "plan" || tipo == "error") && datos.value("detalle").isString();
}
}

Motor::Motor(ComandoMotor comando, QObject *padre)
    : QObject(padre), comando(std::move(comando))
{
#ifdef Q_OS_WIN   // una ventana no tiene stderr que heredar; los fallos quedan en lanzador.log
    proceso.setStandardErrorFile(QProcess::nullDevice());
#else
    proceso.setProcessChannelMode(QProcess::ForwardedErrorChannel);
#endif
    limiteCancelacion.setSingleShot(true);
    limiteCancelacion.setInterval(8000);
    connect(&limiteCancelacion, &QTimer::timeout, &proceso, &QProcess::kill);
    connect(&proceso, &QProcess::readyReadStandardOutput, this, &Motor::leer);
    connect(&proceso, &QProcess::finished, this, &Motor::finalizar);
    connect(&proceso, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            limiteCancelacion.stop();
            emit terminado(Salida::NoInicia, proceso.errorString());
        }
    });
}

void Motor::iniciar(const QString &accion, const QString &ruta, const QJsonObject &peticion)
{
    pendiente.clear();
    protocoloInvalido = false;
    codigoFin = -1;
    auto entorno = QProcessEnvironment::systemEnvironment();
    entorno.insert("PB3_LANZADOR_PADRE", QString::number(QCoreApplication::applicationPid()));
    entorno.insert("PB3_LANZADOR_STDIN", "1");
    proceso.setProcessEnvironment(entorno);
    auto argumentos = comando.argumentos;
    argumentos << "--lanzador-interno" << accion;
    if (!ruta.isEmpty())
        argumentos << ruta;
    proceso.start(comando.ejecutable, argumentos);
    if (!peticion.isEmpty())
        proceso.write(QJsonDocument(peticion).toJson(QJsonDocument::Compact) + '\n');
}

void Motor::cancelar()
{
    proceso.closeWriteChannel();
    limiteCancelacion.start();
}

void Motor::leer()
{
    pendiente += proceso.readAllStandardOutput();
    qsizetype inicio = 0;
    while (!protocoloInvalido) {
        const auto fin = pendiente.indexOf('\n', inicio);
        if (fin < 0)
            break;
        if (fin - inicio > maxLinea || codigoFin != -1) {
            protocoloInvalido = true;
            break;
        }
        const auto datos = QJsonDocument::fromJson(pendiente.mid(inicio, fin - inicio)).object();
        if (!valido(datos)) {
            protocoloInvalido = true;
            break;
        }
        if (datos.value("tipo") == "fin")
            codigoFin = datos.value("codigo").toInt();
        emit mensaje(datos);
        inicio = fin + 1;
    }
    pendiente.remove(0, inicio);
    protocoloInvalido = protocoloInvalido || pendiente.size() > maxLinea;
    if (protocoloInvalido) {
        pendiente.clear();
        if (proceso.state() != QProcess::NotRunning && !limiteCancelacion.isActive())
            cancelar();
    }
}

void Motor::finalizar(int codigo, QProcess::ExitStatus salida)
{
    leer();
    limiteCancelacion.stop();
    if (protocoloInvalido || !pendiente.isEmpty()) {
        emit terminado(Salida::Protocolo, {});
    } else if (salida != QProcess::NormalExit || codigoFin != codigo) {
        emit terminado(Salida::Interrumpida, {});
    } else {
        emit terminado(Salida::Normal, {});
    }
}
