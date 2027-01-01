#include "ventana.hpp"
#include "configuracion.hpp"
#include "mantenimiento.hpp"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QGroupBox>
#include <QJsonArray>
#include <QLabel>
#include <QLibraryInfo>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QStandardPaths>
#include <QStyle>
#include <QThread>
#include <QToolButton>
#include <QUrl>
#include <QtConcurrentRun>

#include <iterator>
#include <optional>
#include <utility>

namespace {
constexpr struct {
    const char *id;
    const char *es;
    const char *en;
} filasRequisitos[] = {
    {"cpu", "Procesador", "Processor"}, {"gpu", "Vulkan", "Vulkan"},
    {"herramientas", "Compilador", "Compiler"}, {"ram", "Memoria", "Memory"}, {"disco", "Disco", "Disk"},
};

QSettings ajustesLanzador()
{
    return QSettings(QSettings::IniFormat, QSettings::UserScope, "payback3", "lanzador-qt");
}

// adb-instalar baja ADB y sigue con la importación.
bool esImportacion(const QString &accion)
{
    return accion == "adb-importar" || accion == "adb-instalar";
}

QToolButton *desplegable(const QString &nombre, QWidget *contenido)
{
    auto *boton = new QToolButton;
    boton->setObjectName(nombre);
    boton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    boton->setArrowType(Qt::RightArrow);
    boton->setCheckable(true);
    boton->setAutoRaise(true);
    boton->setFocusPolicy(Qt::StrongFocus);
    contenido->hide();
    QObject::connect(boton, &QToolButton::toggled, contenido, [boton, contenido](bool abierto) {
        boton->setArrowType(abierto ? Qt::DownArrow : Qt::RightArrow);
        contenido->setVisible(abierto);
    });
    return boton;
}

QLabel *etiqueta(const QString &texto = {})
{
    auto *label = new QLabel(texto);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

void destacar(QLabel *etiqueta, int incremento = 0)
{
    auto fuente = etiqueta->font();
    fuente.setBold(true);
    fuente.setPointSizeF(fuente.pointSizeF() + incremento);
    etiqueta->setFont(fuente);
}

QPalette paletaTema(bool oscura)
{
    QPalette paleta;
    const QColor texto(oscura ? "#f0f1f3" : "#20242b");
    const QColor boton(oscura ? "#363940" : "#eceef1");
    paleta.setColor(QPalette::Window, QColor(oscura ? "#24262b" : "#f6f7f9"));
    paleta.setColor(QPalette::WindowText, texto);
    paleta.setColor(QPalette::Base, QColor(oscura ? "#1c1e22" : "#ffffff"));
    paleta.setColor(QPalette::AlternateBase, QColor(oscura ? "#2b2e34" : "#f1f3f6"));
    paleta.setColor(QPalette::Text, texto);
    paleta.setColor(QPalette::Button, boton);
    paleta.setColor(QPalette::ButtonText, texto);
    paleta.setColor(QPalette::ToolTipBase, boton);
    paleta.setColor(QPalette::ToolTipText, texto);
    paleta.setColor(QPalette::Highlight, QColor("#245db1"));
    paleta.setColor(QPalette::HighlightedText, Qt::white);
    const QColor desactivado(oscura ? "#a4a8b0" : "#646a75");
    for (const auto rol : {QPalette::Text, QPalette::ButtonText, QPalette::WindowText})
        paleta.setColor(QPalette::Disabled, rol, desactivado);
    return paleta;
}

struct ColaRegistro {
    QString datos;
    bool truncado = false;
};

std::optional<ColaRegistro> leerRegistro(const QString &ruta)
{
    if (!QFileInfo(ruta).isFile())
        return std::nullopt;
    QFile fichero(ruta);
    if (!fichero.open(QIODevice::ReadOnly))
        return std::nullopt;

    constexpr qint64 maxBytes = 64 * 1024;
    const auto inicio = qMax(qint64(0), fichero.size() - maxBytes);
    if (!fichero.seek(inicio))
        return std::nullopt;

    auto datos = fichero.read(maxBytes);
    if (fichero.error() != QFile::NoError)
        return std::nullopt;
    return ColaRegistro{QString::fromUtf8(datos).replace(QChar(0), QChar::ReplacementCharacter), inicio != 0};
}
}

Ventana::Ventana(ComandoMotor comando, const QString &ruta, bool espanolSistema)
    : comando(std::move(comando)), motor(this->comando), espanolSistema(espanolSistema), espanol(espanolSistema),
      paletaSistema(QApplication::palette())
{
    setWindowTitle("Payback 3 UP");
    resize(680, 600);
    setMinimumSize(420, 390);
    const auto documentos = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    ultimaCarpeta = documentos.isEmpty() ? QDir::homePath() : documentos;
    if (!ruta.isEmpty())
        rutaNueva = QDir::current().absoluteFilePath(ruta);

    auto *marca = etiqueta(windowTitle());
    destacar(marca, 8);
    afiliacion = etiqueta();
    afiliacion->setObjectName("afiliacion");
    version = etiqueta();
    version->setObjectName("version");
    tema = new QComboBox;
    tema->setObjectName("tema");
    tema->addItems({"", "", ""});
    etiquetaTema = etiqueta();
    etiquetaTema->setBuddy(tema);
    connect(tema, &QComboBox::currentIndexChanged, this, [this](int opcion) {
        QApplication::setPalette(opcion == 0 ? paletaSistema : paletaTema(opcion == 2));
        actualizarRequisitos();
    });

    idioma = new QComboBox;
    idioma->setObjectName("idioma");
    idioma->addItem(QString(), "sistema");
    idioma->addItem("Español", "es");
    idioma->addItem("English", "en");
    etiquetaIdioma = etiqueta();
    etiquetaIdioma->setBuddy(idioma);
    idioma->setCurrentIndex(qMax(0, idioma->findData(ajustesLanzador().value("idioma", "sistema"))));
    auto *preferencias = new QGridLayout;
    preferencias->addWidget(etiquetaTema, 0, 0);
    preferencias->addWidget(tema, 0, 1);
    preferencias->addWidget(etiquetaIdioma, 1, 0);
    preferencias->addWidget(idioma, 1, 1);

    auto *identidad = new QVBoxLayout;
    identidad->setSpacing(2);
    identidad->addWidget(marca);
    identidad->addWidget(afiliacion);
    identidad->addWidget(version);
    auto *cabecera = new QHBoxLayout;
    cabecera->setSpacing(16);
    cabecera->addLayout(identidad, 1);
    cabecera->addLayout(preferencias);

    titulo = etiqueta();
    titulo->setObjectName("titulo");
    destacar(titulo, 4);
    detalle = etiqueta();
    detalle->setObjectName("detalle");
    seleccion = etiqueta();
    seleccion->setObjectName("seleccion");
    seleccion->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    avance = new QProgressBar;
    avance->setObjectName("avance");
    avance->setTextVisible(false);

    archivo = new QPushButton;
    carpeta = new QPushButton;
    telefono = new QPushButton;
    telefono->setObjectName("importarTelefono");
    connect(archivo, &QPushButton::clicked, this, [this] { elegir(false); });
    connect(carpeta, &QPushButton::clicked, this, [this] { elegir(true); });
    connect(telefono, &QPushButton::clicked, this, [this] { iniciar("adb-importar"); });
    cambiarApk = new QToolButton;
    cambiarApk->setObjectName("cambiarApk");
    cambiarApk->setAutoRaise(true);
    cambiarApk->setPopupMode(QToolButton::InstantPopup);
    auto *tiposApk = new QMenu(cambiarApk);
    cambiarArchivo = tiposApk->addAction(QString());
    cambiarCarpeta = tiposApk->addAction(QString());
    cambiarTelefono = tiposApk->addAction(QString());
    connect(cambiarArchivo, &QAction::triggered, this, [this] { elegir(false); });
    connect(cambiarCarpeta, &QAction::triggered, this, [this] { elegir(true); });
    connect(cambiarTelefono, &QAction::triggered, this, [this] { iniciar("adb-importar"); });
    cambiarApk->setMenu(tiposApk);
    auto *importacion = new QHBoxLayout;
    importacion->addWidget(archivo);
    importacion->addWidget(carpeta);
    importacion->addWidget(cambiarApk);
    importacion->addStretch();
    auto *origen = new QVBoxLayout;
    origen->addLayout(importacion);
    origen->addWidget(telefono, 0, Qt::AlignLeft);

    nota = etiqueta();
    nota->setObjectName("aviso");
    error = etiqueta();
    error->setObjectName("error");
    error->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    destacar(error);

    panelFallo = new QWidget;
    auto *contenidoFallo = new QVBoxLayout(panelFallo);
    contenidoFallo->setContentsMargins(12, 0, 0, 0);
    datosFallo = etiqueta();
    datosFallo->setObjectName("datosFallo");
    datosFallo->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    abrirCarpetaRegistro = new QPushButton;
    abrirCarpetaRegistro->setObjectName("abrirCarpetaRegistro");
    connect(abrirCarpetaRegistro, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(registroJuego).absolutePath()));
    });
    contenidoFallo->addWidget(datosFallo);
    contenidoFallo->addWidget(abrirCarpetaRegistro, 0, Qt::AlignLeft);
    detallesFallo = desplegable("detallesFallo", panelFallo);

    grupoRequisitos = new QGroupBox;
    auto *tabla = new QGridLayout(grupoRequisitos);
    tabla->setContentsMargins(14, 14, 14, 14);
    tabla->setHorizontalSpacing(10);
    tabla->setVerticalSpacing(8);
    int fila = 0;
    for (const auto &requisito : filasRequisitos) {
        const auto id = QString::fromLatin1(requisito.id);
        auto *nombre = etiqueta();
        auto *icono = new QLabel;
        auto *detalle = etiqueta();
        icono->setObjectName(id + "Icono");
        detalle->setObjectName(id);
        tabla->addWidget(nombre, fila, 0, Qt::AlignTop);
        tabla->addWidget(icono, fila, 1, Qt::AlignTop);
        tabla->addWidget(detalle, fila++, 2);
        requisitos.insert(id, {nombre, icono, detalle});
    }
    tabla->setColumnStretch(2, 1);
    hilos = new QComboBox;
    hilos->setObjectName("hilos");
    hilos->setFocusPolicy(Qt::StrongFocus);
    hilos->installEventFilter(this);   // la rueda desplaza el panel; no cambia el valor al pasar por encima
    etiquetaHilos = etiqueta();
    etiquetaHilos->setWordWrap(false);
    etiquetaHilos->setBuddy(hilos);
    trabajos = qMax(0, qEnvironmentVariableIntValue("PB3_TRABAJOS"));   // si se abre con PB3_TRABAJOS, manda en esta sesión
    if (!trabajos)
        trabajos = qMax(0, ajustesLanzador().value("hilos", 0).toInt());
    connect(hilos, &QComboBox::activated, this, [this](int opcion) {
        trabajos = opcion;   // 0 es automático
        ajustesLanzador().setValue("hilos", trabajos);
        actualizarHilos();
    });
    auto *filaHilos = new QHBoxLayout;
    filaHilos->setSpacing(10);
    filaHilos->addWidget(etiquetaHilos);
    filaHilos->addWidget(hilos);
    filaHilos->addStretch();
    avisoHilos = etiqueta();
    avisoHilos->setObjectName("avisoHilos");
    calculo = etiqueta();
    calculo->setObjectName("calculo");
    detallesPlan = desplegable("detallesPlan", calculo);
    tabla->setRowMinimumHeight(fila++, 4);
    tabla->addLayout(filaHilos, fila++, 0, 1, 3);
    tabla->addWidget(avisoHilos, fila++, 0, 1, 3);
    tabla->addWidget(detallesPlan, fila++, 0, 1, 3, Qt::AlignLeft);
    tabla->addWidget(calculo, fila++, 0, 1, 3);
    comprobar = new QPushButton;
    comprobar->setObjectName("comprobar");
    connect(comprobar, &QPushButton::clicked, this, [this] { arrancar(); });
    tabla->addWidget(comprobar, fila, 0, 1, 3, Qt::AlignLeft);

    auto *cuerpo = new QWidget;
    auto *contenido = new QVBoxLayout(cuerpo);
    contenido->setContentsMargins(0, 0, 4, 0);
    contenido->setSpacing(10);
    for (auto *widget : {titulo, detalle, seleccion})
        contenido->addWidget(widget);
    contenido->addWidget(avance);
    contenido->addLayout(origen);
    contenido->addWidget(nota);
    contenido->addWidget(error);
    contenido->addWidget(detallesFallo, 0, Qt::AlignLeft);
    contenido->addWidget(panelFallo);
    contenido->addSpacing(6);
    contenido->addWidget(grupoRequisitos);
    contenido->addStretch();
    scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(cuerpo);

    verRegistro = new QPushButton;
    verRegistro->setObjectName("registro");
    connect(verRegistro, &QPushButton::clicked, this, &Ventana::abrirRegistro);
    configuracion = new QPushButton;
    configuracion->setObjectName("abrirConfiguracion");
    connect(configuracion, &QPushButton::clicked, this, [this] {
        auto *dialogo = new Configuracion(this->comando, espanol, this);
        dialogo->setLocale(locale());
        dialogo->open();
    });
    mantenimiento = new QPushButton;
    mantenimiento->setObjectName("abrirMantenimiento");
    connect(mantenimiento, &QPushButton::clicked, this, [this] {
        auto *dialogo = new Mantenimiento(this->comando, espanol, this);
        dialogo->setLocale(locale());
        connect(dialogo, &QDialog::finished, this, [this] { arrancar(); });
        dialogo->open();
        dialogo->listar();
    });
    detener = new QPushButton;
    detener->setObjectName("cancelar");
    connect(detener, &QPushButton::clicked, this, &Ventana::cancelar);
    connect(new QShortcut(QKeySequence(Qt::Key_Escape), this), &QShortcut::activated, detener, &QPushButton::click);
    principal = new QPushButton;
    principal->setObjectName("principal");
    principal->setStyleSheet(
        "QPushButton#principal { padding: 7px 20px; color: palette(highlighted-text); background: palette(highlight);"
        " border: 1px solid #204d8c; border-radius: 4px; font-weight: bold; }"
        "QPushButton#principal:enabled:hover { border-color: palette(highlighted-text); }"
        "QPushButton#principal:enabled:pressed { background: palette(dark); }"
        "QPushButton#principal:focus { border: 2px solid #9cbef3; padding: 6px 19px; }"
        "QPushButton#principal:disabled { background: palette(window); color: palette(mid);"
        " border: 1px solid palette(mid); font-weight: normal; }");
    connect(principal, &QPushButton::clicked, this, &Ventana::activar);
    safeMode = new QPushButton;
    safeMode->setObjectName("f7SafeMode");
    connect(safeMode, &QPushButton::clicked, this, [this] { iniciar("jugar", "f7-safe"); });
    impedimento = etiqueta();
    impedimento->setObjectName("impedimento");
    impedimento->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *pie = new QHBoxLayout;
    auto *herramientas = new QHBoxLayout;
    herramientas->addWidget(configuracion);
    herramientas->addWidget(mantenimiento);
    herramientas->addWidget(verRegistro);
    herramientas->addStretch();
    pie->addWidget(detener);
    pie->addStretch();
    pie->addWidget(impedimento, 1);
    pie->addWidget(safeMode);
    pie->addWidget(principal);

    auto *panel = new QWidget;
    panel->setObjectName("panel");
    panel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    panel->setMaximumWidth(760);
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(16);
    layout->addLayout(cabecera);
    auto *linea = new QWidget;
    linea->setObjectName("separador");
    linea->setAttribute(Qt::WA_StyledBackground);
    linea->setFixedHeight(1);
    const auto colorLinea = [linea] {
        linea->setStyleSheet(QApplication::palette().color(QPalette::Window).lightness() > 128
            ? "background-color: rgba(91, 106, 128, 46);" : "background-color: rgba(189, 198, 212, 58);");
    };
    colorLinea();
    connect(tema, &QComboBox::currentIndexChanged, linea, colorLinea);
    layout->addWidget(linea);
    layout->addWidget(scroll, 1);
    layout->addLayout(herramientas);
    layout->addLayout(pie);
    auto *marco = new QHBoxLayout(this);
    marco->setContentsMargins(24, 20, 24, 18);
    marco->addStretch(0);
    marco->addWidget(panel, 1);
    marco->addStretch(0);

    QWidget *ordenTab[] = {tema, idioma, seleccion, archivo, carpeta, telefono, cambiarApk, error, detallesFallo, datosFallo,
                          abrirCarpetaRegistro, hilos, detallesPlan, comprobar, configuracion, mantenimiento, verRegistro, detener, safeMode, principal};
    for (size_t i = 1; i < std::size(ordenTab); ++i)
        setTabOrder(ordenTab[i - 1], ordenTab[i]);

    connect(&motor, &Motor::mensaje, this, &Ventana::recibir);
    connect(&motor, &Motor::terminado, this, &Ventana::finalizar);
    connect(idioma, &QComboBox::currentIndexChanged, this, [this](int opcion) {
        ajustesLanzador().setValue("idioma", idioma->itemData(opcion));
        cambiarIdioma(opcion);
    });
    cambiarIdioma(idioma->currentIndex());
}

QString Ventana::texto(const char *es, const char *en) const
{
    return QString::fromUtf8(espanol ? es : en);
}

void Ventana::cambiarIdioma(int opcion)
{
    espanol = opcion == 0 ? espanolSistema : idioma->itemData(opcion) == "es";
    qApp->removeTranslator(&controles);
    const auto locale = opcion == 0 ? QLocale::system() : QLocale(espanol ? QLocale::Spanish : QLocale::English);
    setLocale(locale);
    if (espanol && controles.load(locale, "qtbase", "_", QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        qApp->installTranslator(&controles);
    retraducir();
}

void Ventana::retraducir()
{
    afiliacion->setText(texto("Port no oficial. No está afiliado a Apex Designs.",
                             "Unofficial port. Not affiliated with Apex Designs."));
    etiquetaTema->setText(texto("&Tema", "&Theme"));
    etiquetaIdioma->setText(texto("&Idioma", "&Language"));
    idioma->setItemText(0, texto("Sistema", "System"));
    tema->setItemText(0, texto("Sistema", "System"));
    tema->setItemText(1, texto("Claro", "Light"));
    tema->setItemText(2, texto("Oscuro", "Dark"));
    avance->setAccessibleName(texto("Avance de la preparación", "Preparation progress"));
    archivo->setText(texto("Elegir &archivo…", "Choose &file…"));
    carpeta->setText(texto("Elegir ca&rpeta…", "Choose f&older…"));
    telefono->setText(texto("Importar del teléfono…", "Import from phone…"));
    cambiarApk->setText(texto("Cambiar APK…", "Change APK…"));
    cambiarArchivo->setText(texto("Elegir archivo…", "Choose file…"));
    cambiarCarpeta->setText(texto("Elegir carpeta…", "Choose folder…"));
    cambiarTelefono->setText(telefono->text());
    configuracion->setText(texto("Con&figuración…", "&Settings…"));
    mantenimiento->setText(texto("&Mantenimiento…", "&Maintenance…"));
    safeMode->setText(texto("Modo seguro", "Safe mode"));
    safeMode->setToolTip(texto("Juega una vez sin F7 y con ajustes temporales. Usa tus partidas habituales.",
                               "Play once without F7 using temporary settings. Your usual saves are still active."));
    grupoRequisitos->setTitle(texto("Requisitos del equipo", "System requirements"));
    detallesPlan->setText(texto("Detalles", "Details"));
    detallesPlan->setAccessibleName(texto("Detalles del cálculo de hilos", "Thread calculation details"));
    detallesFallo->setText(texto("Detalles", "Details"));
    detallesFallo->setAccessibleName(texto("Detalles del cierre del juego", "Game exit details"));
    abrirCarpetaRegistro->setText(texto("Abrir carpeta del registro", "Open log folder"));
    etiquetaHilos->setText(texto("&Hilos para compilar:", "Compiler &threads:"));
    comprobar->setText(texto("Volver a &comprobar", "&Check again"));
    verRegistro->setText(texto("Ver re&gistro", "View &log"));
    detener->setText(texto("Ca&ncelar", "Ca&ncel"));
    actualizarRequisitos();
    actualizar();
}

void Ventana::actualizarRequisitos()
{
    for (const auto &[id, es, en] : filasRequisitos) {
        const auto &campo = requisitos[id];
        campo.nombre->setText(texto(es, en));
        auto icono = QStyle::SP_MessageBoxInformation;
        auto estado = accion == "requisitos" ? texto("Comprobando…", "Checking…")
                                             : texto("Sin comprobar", "Unchecked");
        switch (campo.estado) {
        case EstadoRequisito::Pendiente:
            break;
        case EstadoRequisito::Listo:
            icono = QStyle::SP_DialogApplyButton;
            estado = texto("Listo", "Ready");
            break;
        case EstadoRequisito::Aviso:
            icono = QStyle::SP_MessageBoxWarning;
            estado = texto("Aviso", "Warning");
            break;
        case EstadoRequisito::Falta:
            icono = QStyle::SP_MessageBoxCritical;
            estado = texto("Falta", "Missing");
            break;
        }
        campo.icono->setPixmap(style()->standardIcon(icono).pixmap(QSize(16, 16), devicePixelRatioF()));
        auto dato = campo.dato;
        if (!espanol) {
            dato.replace("x86-64 con AVX2 y FMA.", "x86-64 with AVX2 and FMA.")
                .replace("clang y lld disponibles.", "clang and lld are available.")
                .replace("Compilador incluido.", "Compiler included.")
                .replace("La instalación está incompleta. Vuelve a instalar Payback 3 UP.",
                         "The installation is incomplete. Reinstall Payback 3 UP.")
                .replace("Vulkan no funciona en esta PC. Instala o actualiza el controlador de tu GPU desde la página de NVIDIA, AMD o Intel.",
                         "Vulkan does not work on this PC. Install or update your GPU driver from the NVIDIA, AMD or Intel website.")
                .replace("Vulkan no encontró una GPU de hardware con compresión BC7. Actualiza el controlador de tu GPU.",
                         "Vulkan found no hardware GPU with BC7 compression. Update your GPU driver.")
                .replace("La instalación del port está incompleta. Vuelve a construirlo o reinstala el paquete.",
                         "The port installation is incomplete. Rebuild it or reinstall the package.")
                .replace("BC7 disponible.", "BC7 available.")
                .replace("GiB instalados. Se recomiendan 8 GiB.", "GiB installed. 8 GiB recommended.")
                .replace("GiB libres para datos y caché", "GiB free for data and cache")
                .replace("GiB libres para datos", "GiB free for data")
                .replace("GiB libres para caché", "GiB free for cache")
                .replace("Se recomiendan 3 GiB libres.", "3 GiB of free space recommended.");
        }
        if (QLatin1StringView(id) == "disco") {
            for (const auto &elemento : faltantesDisco) {
                const auto falta = elemento.toObject();
                auto destino = falta.value("destino").toString();
                if (!espanol)
                    destino.replace("datos y caché", "data and cache").replace("datos", "data").replace("caché", "cache");
                dato += " " + texto("Faltan %1 MiB para %2.", "%1 MiB more required for %2.")
                    .arg(QString::number(falta.value("mib").toInteger()), destino);
            }
        }
        if (QLatin1StringView(id) == "cpu" && campo.estado == EstadoRequisito::Falta)
            campo.detalle->setText(texto("No compatible · Se requiere x86-64 con AVX2 y FMA",
                                        "Unsupported · Requires x86-64 with AVX2 and FMA"));
        else campo.detalle->setText(dato.isEmpty() ? estado : estado + " · " + dato);
        campo.detalle->setAccessibleName(campo.nombre->text() + ": " + campo.detalle->text());
    }

    actualizarHilos();
    auto detallePlan = planMotor.value("detalle").toString();
    detallesPlan->setVisible(!detallePlan.isEmpty());
    if (!espanol) {
        detallePlan.replace("Hay ", "There are ")
            .replace("MiB de RAM disponibles.", "MiB of RAM available.")
            .replace("El valor automático calcula 600 MiB por tarea y un margen de 1024 MiB para el sistema.",
                     "The automatic value allows 600 MiB per job and reserves 1024 MiB for the system.")
            .replace("En equipos de hasta 8 GiB usa como máximo 3 tareas.",
                     "On systems with up to 8 GiB it uses at most 3 jobs.");
    }
    calculo->setText(detallePlan);
    calculo->setVisible(!detallePlan.isEmpty() && detallesPlan->isChecked());
}

void Ventana::actualizarHilos()
{
    // El motor manda: cuenta los hilos que puede usar. Hasta que contesta, los que ve Qt.
    const int total = planMotor.value("hilos").toInt(qMax(QThread::idealThreadCount(), 1));
    const int automatico = planMotor.value("automatico").toInt();
    const int elegidos = qMin(trabajos, total);
    if (trabajos)
        qputenv("PB3_TRABAJOS", QByteArray::number(trabajos));   // lo heredan todas las operaciones, también Mantenimiento
    else
        qunsetenv("PB3_TRABAJOS");

    hilos->clear();
    hilos->addItem(automatico ? texto("Automático (%1 de %2)", "Automatic (%1 of %2)").arg(automatico).arg(total)
                              : texto("Automático", "Automatic"));
    for (int n = 1; n <= total; ++n)
        hilos->addItem(n == total ? texto("%1 (todos)", "%1 (all)").arg(n) : QString::number(n));
    hilos->setCurrentIndex(elegidos);

    const int caben = qMax(planMotor.value("tareas_ram").toInt(), automatico);
    avisoHilos->setText(texto("Con la RAM libre caben unas %1 tareas a la vez. Con %2, el equipo puede ponerse muy lento o quedarse sin memoria.",
                              "The free RAM fits about %1 jobs at once. With %2, the computer may become very slow or run out of memory.")
                            .arg(caben).arg(elegidos));
    avisoHilos->setVisible(caben && elegidos > caben);
}

bool Ventana::eventFilter(QObject *objeto, QEvent *evento)
{
    if (objeto == hilos && evento->type() == QEvent::Wheel) {
        evento->ignore();
        return true;
    }
    return QWidget::eventFilter(objeto, evento);
}

bool Ventana::compilandoGpu() const
{
    return actividad.value("id") == "conversor";
}

QString Ventana::textoActividad() const
{
    if (cancelando && esImportacion(accion))
        return texto("Eliminando la copia temporal…", "Discarding the temporary copy…");
    if (cancelando)
        return texto("Guardando las etapas terminadas…", "Keeping the completed steps…");
    if (actividad.isEmpty())
        return texto("Iniciando…", "Starting…");

    const auto avisoGpu = texto("Compilando el conversor de texturas para tu GPU. Puede tardar varios minutos.",
                                "Compiling the texture converter for your GPU. This can take several minutes.");
    auto detalleMotor = actividad.value("detalle").toString();
    if (actividad.value("tipo") == "progreso") {
        if (!espanol)
            detalleMotor.replace(" de ", " of ").replace(" texturas", " textures");
        return compilandoGpu() ? avisoGpu + " " + detalleMotor : detalleMotor;
    }
    const QHash<QString, QString> etapas{
        {"verificar", texto("Verificando los APK…", "Checking the APKs…")},
        {"requisitos", texto("Comprobando los requisitos…", "Checking requirements…")},
        {"extraer", texto("Extrayendo el juego…", "Extracting the game…")},
        {"generar", texto("Generando el C++…", "Generating C++…")},
        {"compilar", texto("Recompilando el juego…", "Recompiling the game…")},
        {"enlazar", texto("Enlazando el juego…", "Linking the game…")},
        {"texturas", texto("Convirtiendo texturas a BC7…", "Converting textures to BC7…")},
        {"conversor", avisoGpu},
        {"jugar", texto("Abriendo el juego…", "Starting the game…")},
        {"adb-detectar", texto("Buscando el teléfono con ADB…", "Looking for the phone with ADB…")},
        {"adb-descargar", texto("Descargando ADB de Google…", "Downloading ADB from Google…")},
        {"adb-autorizar", texto("Desbloquea el teléfono y acepta la depuración USB…", "Unlock your phone and allow USB debugging…")},
        {"adb-copiar", texto("Copiando y verificando los APK del teléfono…", "Copying and verifying the phone APKs…")},
    };
    return etapas.value(actividad.value("id").toString(), detalleMotor);
}

QString Ventana::textoError() const
{
    if (codigoJuego)
        return texto("El juego se cerró inesperadamente", "The game closed unexpectedly");
    switch (fallo) {
    case Fallo::Motor:
        return texto("No se pudo iniciar el motor. %1", "Could not start the engine. %1").arg(mensajeMotor);
    case Fallo::Protocolo:
        return texto("El motor envió un mensaje inválido o incompleto.", "The engine sent an invalid or incomplete message.");
    case Fallo::Interrupcion:
        return texto("El motor se cerró inesperadamente. Puedes volver a intentarlo.",
                     "The engine exited unexpectedly. You can try again.");
    case Fallo::Operacion:
        return texto("La operación terminó con el código %1.", "The operation ended with code %1.").arg(resultado);
    case Fallo::Ninguno:
        if (!espanol && idError.startsWith("adb_")) {
            static const QHash<QString, QString> mensajes{
                {"adb_sin_adb", "Install ADB for USB import. The package is android-tools on Fedora or adb on Debian and Ubuntu."},
                {"adb_descargable", "USB import needs ADB, a free tool from Google."},
                {"adb_descarga", "Could not download ADB from Google. Check your connection and try again."},
#ifdef Q_OS_WIN
                {"adb_sin_telefono", "Connect your phone by USB and enable USB debugging. If you already did, install the phone maker's USB driver."},
#else
                {"adb_sin_telefono", "Connect your phone by USB and enable USB debugging."},
#endif
                {"adb_varios", "Multiple ADB devices are connected. Leave only the phone you want to use connected."},
                {"adb_sin_autorizar", "Unlock your phone and approve the USB debugging request."},
                {"adb_no_disponible", "ADB found a device that is unavailable. Check the connection and USB permissions."},
                {"adb_sin_juego", "Install Payback 3 on your phone before importing."},
                {"adb_version", "The installed game version is unsupported. If it is older, use Google Play to update it, then import again."},
                {"adb_partes", "The APK set is incomplete or does not match the supported version. Import again."},
                {"adb_desconexion", "Lost communication with the phone or ADB. Check the USB cable and try again."},
                {"adb_servidor", "The local ADB server is unavailable or outdated. Check Android Platform Tools."},
            };
            return mensajes.value(idError, mensajeMotor);
        }
        return mensajeMotor;
    }
    return {};
}

void Ventana::limpiarAvisos()
{
    fallo = Fallo::Ninguno;
    mensajeMotor.clear();
    idError.clear();
    registroJuego.clear();
    codigoJuego.reset();
    cancelada = false;
    importacionCancelada = false;
    detallesFallo->setChecked(false);
}

void Ventana::actualizar()
{
    const auto fase = estado.value("fase").toString();
    const auto ruta = rutaNueva.isEmpty() ? estado.value("ruta").toString() : rutaNueva;
    const bool reposo = accion.isEmpty();
    const bool preparando = accion == "preparar";
    const bool importando = esImportacion(accion);
    const bool preparandoGpu = accion == "jugar" && compilandoGpu();
    const bool operacionCancelable = preparando || importando || preparandoGpu;
    const bool lista = fase == "lista" && rutaNueva.isEmpty();
    const bool continuar = fase == "pendiente" && rutaNueva.isEmpty();
    const bool desdeTelefono = continuar && estado.value("adb").toBool();

    if (preparando || preparandoGpu) {
        titulo->setText(cancelando ? texto("Cancelando preparación…", "Cancelling preparation…")
                                   : texto("Preparando el juego", "Preparing the game"));
    } else if (importando) {
        titulo->setText(cancelando ? texto("Cancelando importación…", "Cancelling import…")
                                   : texto("Importando del teléfono", "Importing from phone"));
    } else if (accion == "requisitos") {
        titulo->setText(texto("Comprobando el equipo…", "Checking your system…"));
    } else if (accion == "jugar") {
        titulo->setText(texto("Juego abierto", "Game running"));
    } else if (reposo) {
        if (lista) {
            titulo->setText(texto("Listo para jugar", "Ready to play"));
            detalle->setText(texto("Payback 3 %1 está preparado en este equipo.", "Payback 3 %1 is ready on this computer.")
                                 .arg(estado.value("version").toString()));
        } else if (desdeTelefono) {
            titulo->setText(texto("APK del teléfono importados", "Phone APKs imported"));
            detalle->setText(texto("Prepara el juego con la copia verificada.", "Prepare the game from the verified copy."));
        } else if (continuar) {
            titulo->setText(texto("Preparación pendiente", "Preparation pending"));
            detalle->setText(texto("Reanuda la preparación desde el último paso guardado.", "Resume preparation from the last saved step."));
        } else if (!rutaNueva.isEmpty()) {
            titulo->setText(texto("APK seleccionado", "APK selected"));
            detalle->setText(texto("Prepara el juego con los archivos seleccionados.", "Prepare the game from the selected files."));
        } else {
            titulo->setText(texto("Importa tus APK", "Import your APKs"));
            detalle->setText(texto("Elige un archivo .apk, .apks o .xapk, o la carpeta que contiene todos los APK.",
                                   "Choose an .apk, .apks or .xapk file, or the folder containing all the APKs."));
        }
    } else {
        titulo->setText(texto("Actualizando el estado…", "Updating status…"));
    }
    if (!reposo)
        detalle->setText(textoActividad());

    QStringList admitidas;
    for (const auto &admitida : estado.value("admitidas").toArray())
        admitidas << admitida.toString();
    version->setText(admitidas.isEmpty() ? QString()
        : texto("Versión de APK admitida: %1", "Supported APK version: %1").arg(admitidas.join(", ")));
    version->setVisible(!admitidas.isEmpty());
    seleccion->setText(ruta);
    seleccion->setVisible(!ruta.isEmpty());
    error->setText(textoError());
    error->setVisible(reposo && !error->text().isEmpty());
    const bool cierreJuego = reposo && codigoJuego.has_value();
    if (cierreJuego) {
        auto datos = texto("Código de salida: %1", "Exit code: %1").arg(*codigoJuego);
        if (!registroJuego.isEmpty())
            datos += texto("\nRegistro: %1", "\nLog: %1").arg(registroJuego);
        datosFallo->setText(datos);
        abrirCarpetaRegistro->setVisible(!registroJuego.isEmpty());
    }
    detallesFallo->setVisible(cierreJuego);
    panelFallo->setVisible(cierreJuego && detallesFallo->isChecked());
    nota->setText(importacionCancelada ? texto("Importación cancelada.", "Import cancelled.") :
        texto("Preparación cancelada. Puedes reanudarla cuando quieras.",
              "Preparation cancelled. You can resume it at any time."));
    nota->setVisible(cancelada || importacionCancelada);
    archivo->setEnabled(reposo);
    carpeta->setEnabled(reposo);
    telefono->setEnabled(reposo);
    telefono->setVisible(!lista);
    archivo->setVisible(!lista);
    carpeta->setVisible(!lista);
    cambiarApk->setVisible(lista);
    cambiarApk->setEnabled(reposo);
    configuracion->setEnabled(reposo);
    mantenimiento->setEnabled(reposo);
    comprobar->setEnabled(reposo);
    hilos->setEnabled(reposo);
    avance->setVisible(operacionCancelable);
    detener->setVisible(operacionCancelable);
    detener->setEnabled(operacionCancelable && !cancelando);
    verRegistro->setVisible(!registro.isEmpty());
    principal->setText(lista ? texto("&Jugar", "&Play") : continuar && !desdeTelefono ? texto("&Reanudar", "&Resume") : texto("&Preparar", "&Prepare"));
    const bool cpuIncompatible = requisitos["cpu"].estado == EstadoRequisito::Falta;
    QStringList faltantes;
    for (const auto &[id, es, en] : filasRequisitos) {
        const auto clave = QString::fromLatin1(id);
        if (lista && clave != "cpu" && clave != "gpu")
            continue;
        const auto estado = requisitos[clave].estado;
        if ((estado == EstadoRequisito::Falta || estado == EstadoRequisito::Pendiente) && (clave != "cpu" || !cpuIncompatible))
            faltantes << texto(es, en);
    }
    const bool faltaRuta = !lista && !continuar && ruta.isEmpty();
    principal->setEnabled(reposo && comprobado && faltantes.isEmpty() && !cpuIncompatible && !faltaRuta);
    safeMode->setVisible(lista);
    safeMode->setEnabled(lista && principal->isEnabled());

    QStringList motivos;
    if (!reposo) {
        motivos << (accion == "requisitos" ? texto("Comprobando los requisitos…", "Checking requirements…")
                                           : texto("Espera a que termine la operación.", "Wait for the operation to finish."));
    } else {
        if (!comprobado)
            motivos << texto("Vuelve a comprobar los requisitos.", "Check the requirements again.");
        if (cpuIncompatible)
            motivos << texto("Procesador no compatible.", "Unsupported processor.");
        if (comprobado && !faltantes.isEmpty() && !cpuIncompatible) {
            if (!lista && !faltantesDisco.isEmpty()) {
                const auto mib = faltantesDisco.first().toObject().value("mib").toInteger();
                motivos << (faltantesDisco.size() == 1 ?
                    texto("Faltan %1 MiB libres.", "%1 MiB more space required.").arg(mib) :
                    texto("Falta espacio en los discos.", "More disk space required."));
                faltantes.removeAll(texto("Disco", "Disk"));
            }
            if (!faltantes.isEmpty())
                motivos << texto("Falta resolver: %1.", "Resolve: %1.").arg(faltantes.join(", "));
        }
        if (faltaRuta)
            motivos << texto("Elige un archivo o una carpeta de APK.", "Choose an APK file or folder.");
    }
    impedimento->setText(motivos.join(' '));
    impedimento->setVisible((!lista || cpuIncompatible) && !principal->isEnabled());
}

void Ventana::elegir(bool esCarpeta)
{
    auto *dialogo = new QFileDialog(this, esCarpeta ? texto("Elige la carpeta de los APK", "Choose the APK folder")
                                                   : texto("Elige el APK", "Choose the APK"), ultimaCarpeta);
    dialogo->setAttribute(Qt::WA_DeleteOnClose);
    dialogo->setOption(QFileDialog::DontUseNativeDialog);
    dialogo->setFileMode(esCarpeta ? QFileDialog::Directory : QFileDialog::ExistingFile);
    dialogo->setOption(QFileDialog::ShowDirsOnly, esCarpeta);
    if (!esCarpeta)
        dialogo->setNameFilter(texto("Archivos APK (*.apk *.apks *.xapk)", "APK files (*.apk *.apks *.xapk)"));
    dialogo->setLabelText(QFileDialog::Accept, texto("Elegir", "Choose"));
    dialogo->setLabelText(QFileDialog::Reject, texto("Cancelar", "Cancel"));
    dialogo->setLabelText(QFileDialog::FileName, esCarpeta ? texto("Carpeta", "Folder") : texto("Archivo", "File"));
    dialogo->setLabelText(QFileDialog::LookIn, texto("Buscar en", "Look in"));
    dialogo->setLabelText(QFileDialog::FileType, texto("Tipo", "File type"));
    connect(dialogo, &QFileDialog::fileSelected, this, [this](const QString &ruta) {
        rutaNueva = ruta;
        ultimaCarpeta = QFileInfo(ruta).absolutePath();
        iniciar("requisitos", rutaNueva);
    });
    dialogo->open();
}

void Ventana::arrancar()
{
    iniciar("requisitos", rutaNueva);
}

void Ventana::activar()
{
    if (estado.value("fase") == "lista" && rutaNueva.isEmpty())
        iniciar("jugar");
    else
        iniciar("preparar", rutaNueva);
}

void Ventana::iniciar(const QString &operacion, const QString &ruta)
{
    if (!accion.isEmpty())
        return;
    accion = operacion;
    safeLaunch = operacion == "jugar" && ruta.startsWith("f7-safe");
    resultado = -1;
    actividad = {};
    if (accion != "estado")
        limpiarAvisos();
    if (accion == "requisitos") {
        comprobado = false;
        for (auto &campo : requisitos) {
            campo.estado = EstadoRequisito::Pendiente;
            campo.dato.clear();
        }
        planMotor = {};
        faltantesDisco = {};
        actualizarRequisitos();
    }
    avance->setRange(0, 0);
    actualizar();
    if (accion == "preparar" || esImportacion(accion)) {
        detener->setFocus();
        scroll->ensureWidgetVisible(titulo, 0, 0);
    }
    motor.iniciar(accion, ruta);
}

void Ventana::recibir(const QJsonObject &datos)
{
    const auto tipo = datos.value("tipo").toString();
    const auto id = datos.value("id").toString();
    const auto textoMotor = datos.value("detalle").toString();
    if (tipo == "estado" || tipo == "fin" || tipo == "error") {
        const auto rutaRegistro = datos.value("registro").toString();
        if (!rutaRegistro.isEmpty())
            registro = rutaRegistro;
    }
    if (tipo == "estado" || tipo == "fin") {
        estado = datos;
        if (tipo == "fin")
            resultado = datos.value("codigo").toInt();
    } else if (tipo == "requisito") {
        if (auto campo = requisitos.find(id); campo != requisitos.end()) {
            campo->dato = textoMotor;
            campo->estado = datos.value("ok").toBool() ? EstadoRequisito::Listo : EstadoRequisito::Falta;
            if (id == "disco") {
                faltantesDisco = datos.value("faltantes").toArray();
                if (campo->estado == EstadoRequisito::Listo && datos.value("aviso").toBool())
                    campo->estado = EstadoRequisito::Aviso;
            }
            if (campo->estado == EstadoRequisito::Listo && id == "ram") {
                // Los valores publicados por v1 están redondeados a una décima de GiB.
                static const QRegularExpression capacidad(R"((\d+\.\d+) GiB (?:instalados|libres))");
                auto valores = capacidad.globalMatch(textoMotor);
                const double recomendado = 8.0;
                while (valores.hasNext()) {
                    if (valores.next().captured(1).toDouble() < recomendado) {
                        campo->estado = EstadoRequisito::Aviso;
                        break;
                    }
                }
            }
            actualizarRequisitos();
        }
    } else if (tipo == "plan") {
        planMotor = datos;
        actualizarRequisitos();
    } else if (tipo == "etapa") {
        if (id == "verificar" && !rutaNueva.isEmpty())
            estado.insert("ruta", std::exchange(rutaNueva, {}));
        if (!cancelando) {
            actividad = datos;
            avance->setRange(0, 0);
        }
    } else if (tipo == "progreso" && !cancelando) {
        const bool sinTotal = datos.value("total").isNull();
        const auto total = datos.value("total").toInteger();
        const auto hecho = datos.value("hecho").toInteger();
        const auto fraccion = total > 0 ? double(qMin(hecho, total)) / double(total) : 1.0;
        avance->setRange(0, sinTotal ? 0 : 100);
        avance->setValue(qRound(100 * fraccion));
        if (!textoMotor.isEmpty())
            actividad = datos;
    } else if (tipo == "error") {
        idError = id;
        mensajeMotor = textoMotor.section('\n', 0, 0);
        if (accion == "jugar") {
            // El código del juego viene en el diagnóstico. El de «fin» corresponde al motor.
            static const QRegularExpression formato(R"(^El juego se ha cerrado con un error \((-?\d+)\)\. Registro: )");
            const auto cierre = formato.match(mensajeMotor);
            if (cierre.hasMatch()) {
                codigoJuego = cierre.captured(1).toInt();
                registroJuego = datos.value("registro").toString();
            }
        }
    }
    actualizar();
}

void Ventana::finalizar(Motor::Salida salida, const QString &detalleMotor)
{
    const auto operacion = std::exchange(accion, {});
    const bool pedido = std::exchange(cancelando, false);
    if (cerrando) {
        close();
        return;
    }

    if (!codigoJuego) {
        if (salida == Motor::Salida::NoInicia) {
            fallo = Fallo::Motor;
            mensajeMotor = detalleMotor;
        } else if (salida == Motor::Salida::Protocolo) {
            fallo = Fallo::Protocolo;
        } else if (salida == Motor::Salida::Interrumpida && mensajeMotor.isEmpty()) {
            fallo = Fallo::Interrupcion;
        } else if (salida == Motor::Salida::Normal && pedido && resultado == 130) {
            importacionCancelada = esImportacion(operacion);
            cancelada = !importacionCancelada;
        } else if (salida == Motor::Salida::Normal && resultado != 0 && mensajeMotor.isEmpty()) {
            fallo = Fallo::Operacion;
        }
    }

    if (operacion == "requisitos") {
        comprobado = salida == Motor::Salida::Normal && resultado == 0;
        actualizarRequisitos();
    }
    if (esImportacion(operacion) && salida == Motor::Salida::Normal && resultado == 0) {
        rutaNueva.clear();
        arrancar();
        return;
    }
    if ((operacion == "preparar" || operacion == "jugar" || esImportacion(operacion)) &&
        (salida == Motor::Salida::Protocolo || salida == Motor::Salida::Interrumpida)) {
        iniciar("estado");
        return;
    }
    actualizar();
    if (principal->isEnabled())
        principal->setFocus();
    else if (archivo->isVisible() && archivo->isEnabled())
        archivo->setFocus();
    if (operacion == "adb-importar" && idError == "adb_descargable")
        ofrecerAdb();
    if (idError == "conversor")
        ofrecerConversor(operacion);
}

void Ventana::ofrecerConversor(const QString &operacion)
{
    auto *dialogo = new QMessageBox(QMessageBox::Warning, texto("Conversor de texturas", "Texture converter"),
        texto("No se pudo compilar el conversor de texturas para tu GPU.", "Could not compile the texture converter for your GPU."),
        QMessageBox::Cancel, this);
    dialogo->setObjectName("ofrecerConversor");
    dialogo->setAttribute(Qt::WA_DeleteOnClose);
    dialogo->setTextFormat(Qt::PlainText);
    dialogo->setInformativeText(mensajeMotor + "\n\n" + texto(
        "Si abres el juego así, puede haber texturas incompletas o una pausa larga al cargar.",
        "If you open the game anyway, textures may be incomplete or loading may pause for a long time."));
    auto *reintentar = dialogo->addButton(texto("&Reintentar", "&Retry"), QMessageBox::AcceptRole);
    auto *abrir = dialogo->addButton(texto("&Abrir de todos modos", "&Open anyway"), QMessageBox::DestructiveRole);
    dialogo->button(QMessageBox::Cancel)->setText(texto("Cancelar", "Cancel"));
    dialogo->setDefaultButton(reintentar);
    connect(reintentar, &QPushButton::clicked, this, [this, operacion] { iniciar(operacion, safeLaunch ? "f7-safe" : ""); });
    connect(abrir, &QPushButton::clicked, this, [this] { iniciar("jugar", safeLaunch ? "f7-safe-no-converter" : "sin-conversor"); });
    dialogo->open();
}

void Ventana::ofrecerAdb()
{
    auto *dialogo = new QMessageBox(QMessageBox::Question, texto("Importar del teléfono", "Import from phone"),
        texto("Para copiar el juego por USB hace falta ADB, una herramienta gratuita de Google. ¿Descargarla ahora? Son 8 MB.",
              "Copying the game over USB needs ADB, a free tool from Google. Download it now? It is 8 MB."),
        QMessageBox::Cancel, this);
    dialogo->setObjectName("ofrecerAdb");
    dialogo->setAttribute(Qt::WA_DeleteOnClose);
    dialogo->setTextFormat(Qt::RichText);
    dialogo->setInformativeText(texto(
        "Se baja de dl.google.com. Al descargarla aceptas la <a href=\"%1\">licencia del SDK de Android</a>.",
        "It comes from dl.google.com. By downloading it you accept the <a href=\"%1\">Android SDK license</a>.")
            .arg("https://developer.android.com/studio/terms"));
    auto *descargar = dialogo->addButton(texto("&Descargar", "&Download"), QMessageBox::AcceptRole);
    dialogo->button(QMessageBox::Cancel)->setText(texto("Cancelar", "Cancel"));
    dialogo->setDefaultButton(descargar);
    connect(descargar, &QPushButton::clicked, this, [this] { iniciar("adb-instalar"); });
    dialogo->open();
}

void Ventana::cancelar()
{
    if (accion.isEmpty() || cancelando)
        return;
    cancelando = true;
    avance->setRange(0, 0);
    actualizar();
    motor.cancelar();
}

void Ventana::closeEvent(QCloseEvent *evento)
{
    if (accion.isEmpty()) {
        evento->accept();
        emit cerrada();
        return;
    }
    evento->ignore();
    cerrando = true;
    if (accion == "jugar" && !compilandoGpu())
        hide();
    else
        cancelar();
}

void Ventana::abrirRegistro()
{
    auto *dialogo = new QDialog(this);
    dialogo->setAttribute(Qt::WA_DeleteOnClose);
    dialogo->setWindowTitle(texto("Registro de fallos", "Failure log"));
    dialogo->resize(640, 440);
    auto *direccion = etiqueta(registro);
    direccion->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    auto *cuerpo = new QPlainTextEdit(texto("Leyendo registro…", "Reading log…"));
    cuerpo->setReadOnly(true);
    cuerpo->setAccessibleName(texto("Contenido del registro", "Log contents"));
    auto *botones = new QDialogButtonBox;
    botones->addButton(texto("&Cerrar", "&Close"), QDialogButtonBox::RejectRole);
    connect(botones, &QDialogButtonBox::rejected, dialogo, &QDialog::close);
    auto *layout = new QVBoxLayout(dialogo);
    layout->addWidget(direccion);
    layout->addWidget(cuerpo, 1);
    layout->addWidget(botones);
    auto *lectura = new QFutureWatcher<std::optional<ColaRegistro>>(dialogo);
    connect(lectura, &QFutureWatcherBase::finished, dialogo, [this, lectura, cuerpo] {
        const auto cola = lectura->result();
        if (!cola)
            cuerpo->setPlainText(texto("No se pudo abrir el registro.", "Could not open the log."));
        else
            cuerpo->setPlainText((cola->truncado ? texto("Últimos 64 KiB del registro.\n\n", "Last 64 KiB of the log.\n\n")
                                               : QString()) + cola->datos);
    });
    lectura->setFuture(QtConcurrent::run(leerRegistro, registro));
    dialogo->open();
}
