#include "mantenimiento.hpp"
#include "accesos.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QJsonArray>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QUrl>

#include <utility>

Mantenimiento::Mantenimiento(ComandoMotor comando, bool espanol, QWidget *padre)
    : QDialog(padre), motor(comando), espanol(espanol)
{
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(texto("Mantenimiento", "Maintenance"));
    resize(555, 450);

    contenido = new QWidget;
    auto *grupos = new QVBoxLayout(contenido);
    grupos->setContentsMargins(0, 0, 0, 0);
    auto *archivos = new QGroupBox(texto("Archivos del juego", "Game files"));
    auto *acciones = new QGridLayout(archivos);
    auto *reconstruir = new QPushButton(texto("Reconstruir juego…", "Rebuild game…"));
    auto *limpiar = new QPushButton(texto("Limpiar cachés…", "Clear caches…"));
    reconstruir->setObjectName("reconstruir");
    limpiar->setObjectName("limpiarCache");
    acciones->addWidget(reconstruir, 0, 0);
    acciones->addWidget(limpiar, 0, 1);
    for (auto [boton, id] : {std::pair{reconstruir, "reconstruir"}, {limpiar, "limpiar"}}) {
        connect(boton, &QPushButton::clicked, this, [this, id] {
            operacionCache = id;
            iniciar("mantenimiento-plan", {{"operacion", operacionCache}});
        });
    }
    grupos->addWidget(archivos);

    auto *partidas = new QGroupBox(texto("Partidas guardadas", "Saved games"));
    auto *copias = new QVBoxLayout(partidas);
    auto *respaldar = new QPushButton(texto("Respaldar partidas", "Back up saves"));
    respaldar->setObjectName("respaldarPartidas");
    copias->addWidget(respaldar, 0, Qt::AlignLeft);
    auto *fila = new QHBoxLayout;
    versiones = new QComboBox;
    versiones->setObjectName("respaldos");
    versiones->setPlaceholderText(texto("Elige un respaldo", "Choose a backup"));
    versiones->setAccessibleName(texto("Respaldos de partidas", "Save backups"));
    versiones->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    versiones->setMinimumContentsLength(20);
    restaurar = new QPushButton(texto("Restaurar…", "Restore…"));
    restaurar->setObjectName("restaurarPartidas");
    fila->addWidget(versiones, 1);
    fila->addWidget(restaurar);
    copias->addLayout(fila);
    grupos->addWidget(partidas);
    connect(respaldar, &QPushButton::clicked, this, [this] { iniciar("mantenimiento-respaldar"); });
    connect(versiones, &QComboBox::currentIndexChanged, this, &Mantenimiento::actualizar);
    connect(restaurar, &QPushButton::clicked, this, [this] {
        const auto id = versiones->currentData().toString();
        if (id.isEmpty())
            return;
        if (QMessageBox::question(this, texto("Restaurar partidas", "Restore saves"),
                 texto("¿Restaurar el respaldo del %1? Primero se respaldarán tus partidas actuales.",
                       "Restore the backup from %1? Your current saves will be backed up first.")
                     .arg(versiones->currentText()),
                 QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
            iniciar("mantenimiento-restaurar", {{"respaldo", id}, {"confirmado", true}});
    });

    auto *carpetas = new QGroupBox(texto("Abrir carpeta", "Open folder"));
    auto *accesos = new QHBoxLayout(carpetas);
    const auto carpeta = [&](const char *id, const char *es, const char *en) {
        auto *boton = new QPushButton(texto(es, en));
        boton->setObjectName("carpeta-" + QString(id));
        accesos->addWidget(boton);
        connect(boton, &QPushButton::clicked, this, [this, id] {
            iniciar("mantenimiento-carpeta", {{"carpeta", id}});
        });
    };
    carpeta("partidas", "Partidas", "Saves");
    carpeta("fotos", "Fotos", "Photos");
    carpeta("registros", "Registros", "Logs");
    grupos->addWidget(carpetas);
    auto *diagnostico = new QPushButton(texto("Copiar diagnóstico", "Copy diagnostics"));
    diagnostico->setObjectName("copiarDiagnostico");
    auto *herramientas = new QHBoxLayout;
    herramientas->addWidget(diagnostico);
    auto *accesosDirectos = new QPushButton(texto("Accesos directos…", "Shortcuts…"));
    accesosDirectos->setObjectName("abrirAccesos");
#ifdef Q_OS_WIN
    accesosDirectos->hide();   // los crea el instalador
#endif
    herramientas->addWidget(accesosDirectos);
    herramientas->addStretch();
    grupos->addLayout(herramientas);
    connect(accesosDirectos, &QPushButton::clicked, this, [this, comando = std::move(comando)] {
        auto *dialogo = new Accesos(comando, this->espanol, this);
        dialogo->open();
        dialogo->consultar();
    });
    connect(diagnostico, &QPushButton::clicked, this, [this] { iniciar("mantenimiento-diagnostico"); });
    grupos->addStretch();

    auto *scroll = new QScrollArea;
    scroll->setWidget(contenido);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    estado = new QLabel;
    estado->setObjectName("estadoMantenimiento");
    estado->setTextFormat(Qt::PlainText);
    estado->setWordWrap(true);
    auto *botones = new QDialogButtonBox;
    auto *cerrar = botones->addButton(texto("Cerrar", "Close"), QDialogButtonBox::RejectRole);
    detener = botones->addButton(texto("Cancelar operación", "Cancel operation"), QDialogButtonBox::ActionRole);
    connect(cerrar, &QPushButton::clicked, this, &Mantenimiento::reject);
    connect(detener, &QPushButton::clicked, this, [this] {
        detener->setEnabled(false);
        motor.cancelar();
    });
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(scroll, 1);
    layout->addWidget(estado);
    layout->addWidget(botones);
    for (auto *boton : findChildren<QPushButton *>())
        boton->setAutoDefault(false);
    connect(&motor, &Motor::mensaje, this, &Mantenimiento::recibir);
    connect(&motor, &Motor::terminado, this, &Mantenimiento::finalizar);
    actualizar();
}

QString Mantenimiento::texto(const char *es, const char *en) const
{
    return QString::fromUtf8(espanol ? es : en);
}

void Mantenimiento::listar()
{
    iniciar("mantenimiento-listar");
}

void Mantenimiento::actualizar()
{
    contenido->setEnabled(accion.isEmpty());
    restaurar->setEnabled(versiones->currentIndex() >= 0);
    detener->setVisible(!accion.isEmpty());
}

void Mantenimiento::informar(const QString &mensaje)
{
    estado->setText(mensaje);
    estado->setVisible(!mensaje.isEmpty());
}

void Mantenimiento::iniciar(const QString &operacion, QJsonObject peticion)
{
    accion = operacion;
    datos = {};
    error.clear();
    codigo = -1;
    detener->setEnabled(true);
    if (operacion != "mantenimiento-listar")
        informar(texto("En curso…", "Working…"));
    actualizar();
    if (!peticion.isEmpty())
        peticion.insert("v", 1);
    motor.iniciar(accion, {}, peticion);
}

void Mantenimiento::recibir(const QJsonObject &mensaje)
{
    const auto tipo = mensaje.value("tipo");
    if (tipo == "mantenimiento")
        datos = mensaje;
    else if (tipo == "fin")
        codigo = mensaje.value("codigo").toInt();
    else if (tipo == "error") {
        const auto id = mensaje.value("id");
        if (id == "ocupada")
            error = texto("Otro lanzador está usando los datos. Cierra el juego si está abierto.",
                          "Another launcher is using the data. Close the game if it is running.");
        else if (id == "espacio")
            error = texto("No queda espacio libre o se alcanzó la cuota de disco.",
                          "The disk is full or the disk quota has been reached.");
        else
            error = mensaje.value("detalle").toString().section('\n', 0, 0);
    } else if (tipo == "etapa" || tipo == "progreso") {
        const auto detalle = mensaje.value("detalle").toString();
        if (!detalle.isEmpty())
            informar(detalle);
    }
}

void Mantenimiento::finalizar(Motor::Salida salida, const QString &detalle)
{
    const auto operacion = std::exchange(accion, {});
    actualizar();
    if (cerrando) {
        QDialog::reject();
        return;
    }
    if (salida != Motor::Salida::Normal || codigo != 0) {
        informar(codigo == 130 ? texto("Operación cancelada.", "Operation cancelled.") :
            !error.isEmpty() ? error : !detalle.isEmpty() ? detalle :
            texto("No se pudo completar la operación.", "The operation could not be completed."));
        return;
    }
    if (operacion == "mantenimiento-listar") {
        versiones->clear();
        for (const auto &entrada : datos.value("respaldos").toArray()) {
            const auto ficha = entrada.toObject();
            const auto fecha = QDateTime::fromString(ficha.value("fecha").toString(), Qt::ISODate);
            const auto id = ficha.value("id").toString();
            if (fecha.isValid() && !id.isEmpty())
                versiones->addItem((id.startsWith("auto-") ? QStringLiteral("Auto · ") : QString()) +
                                   locale().toString(fecha.toLocalTime(), "yyyy-MM-dd HH:mm:ss"), id);
        }
        versiones->setCurrentIndex(-1);
        if (versiones->count() == 0)
            informar(texto("Todavía no hay respaldos.", "No backups yet."));
    } else if (operacion == "mantenimiento-plan") {
        const auto plan = datos;
        informar({});
        confirmarPlan(plan);
    } else if (operacion == "mantenimiento-aplicar") {
        informar(operacionCache == "limpiar" ? texto("Cachés limpiadas.", "Caches cleared.")
                                             : texto("Juego reconstruido.", "Game rebuilt."));
    } else if (operacion == "mantenimiento-respaldar" || operacion == "mantenimiento-restaurar") {
        informar(operacion == "mantenimiento-respaldar" ?
            texto("Respaldo creado y verificado.", "Backup created and verified.") :
            texto("Partidas restauradas. Se verificó un respaldo de las partidas anteriores.",
                  "Saves restored. A backup of the previous saves was verified."));
        listar();
    } else if (operacion == "mantenimiento-carpeta") {
        const auto ruta = datos.value("ruta").toString();
        const bool abierta = !ruta.isEmpty() && QDesktopServices::openUrl(QUrl::fromLocalFile(ruta));
        informar(abierta ? QString() : texto("No se pudo abrir la carpeta.", "The folder could not be opened."));
    } else {
        QApplication::clipboard()->setText(datos.value("texto").toString());
        informar(texto("Diagnóstico copiado.", "Diagnostics copied."));
    }
}

void Mantenimiento::confirmarPlan(const QJsonObject &plan)
{
    const bool limpia = operacionCache == "limpiar";
    const auto registros = plan.value("entradas").toArray();
    if (limpia && registros.isEmpty()) {
        informar(texto("No hay cachés para limpiar.", "There are no caches to clear."));
        return;
    }
    QStringList entradas;
    qint64 total = 0;
    for (const auto &entrada : registros) {
        const auto ficha = entrada.toObject();
        const auto bytes = ficha.value("bytes").toInteger();
        total += bytes;
        entradas << ficha.value("ruta").toString() + "  (" + locale().formattedDataSize(bytes, 1) + ")";
    }
    QMessageBox confirmar(QMessageBox::Question,
        limpia ? texto("Limpiar cachés", "Clear caches") : texto("Reconstruir el juego", "Rebuild the game"),
        registros.isEmpty() ? texto("El juego se reconstruirá. No hay archivos para borrar.",
                                   "The game will rebuild. There are no files to delete.") :
        texto("Se borrarán los siguientes archivos (%1 en total).", "The following files will be deleted (%1 total).")
            .arg(locale().formattedDataSize(total, 1)) + "\n\n" + entradas.join('\n'),
        QMessageBox::Yes | QMessageBox::Cancel, this);
    confirmar.setTextFormat(Qt::PlainText);
    confirmar.setDefaultButton(QMessageBox::Cancel);
    if (confirmar.exec() == QMessageBox::Yes)
        iniciar("mantenimiento-aplicar", {{"operacion", operacionCache}, {"revision", plan.value("revision")}});
}

void Mantenimiento::reject()
{
    if (accion.isEmpty()) {
        QDialog::reject();
        return;
    }
    cerrando = true;
    motor.cancelar();
}
