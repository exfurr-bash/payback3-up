#include "configuracion.hpp"
#include "captura_teclas.hpp"
#include "radio_config.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QFileDialog>
#include <QGridLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QVBoxLayout>
#include <functional>
#include <utility>

namespace {
constexpr struct Nombre { const char *id, *es, *en; } pestanasConfig[]{
    {"ventana", "Ventana", "Window"}, {"juego", "Juego", "Game"}, {"gpu", "GPU", "GPU"}, {"audio", "Audio", "Audio"},
    {"raton", "Ratón", "Mouse"}, {"teclas", "Teclado", "Keyboard"}, {"mando", "Mando", "Gamepad"}, {"interfaz", "Interfaz", "Interface"},
    {"radio", "Radio", "Radio"},
};
constexpr Nombre contextosConfig[]{
    {"a_pie", "A pie", "On foot"}, {"terrestre", "Vehículo terrestre", "Ground vehicle"},
    {"aeronave", "Aeronave", "Aircraft"}, {"foto", "Modo Foto", "Photo mode"},
};

// Entero de port.toml con un valor que significa automático: en su lugar se lee "Automático (N)".
class EnteroAutomatico : public QSpinBox {
public:
    EnteroAutomatico(int automatico, const QString &nombre) : automatico(automatico), nombre(nombre) {}
    void renombrar(const QString &nuevo)
    {
        nombre = nuevo;
        const QSignalBlocker bloquear(this);
        setValue(value());   // vuelve a escribir el texto
    }

protected:
    QString textFromValue(int v) const override { return v == automatico ? nombre : QSpinBox::textFromValue(v); }
    int valueFromText(const QString &t) const override { return t == nombre ? automatico : QSpinBox::valueFromText(t); }
    QValidator::State validate(QString &t, int &pos) const override
    {
        return t == nombre ? QValidator::Acceptable : QSpinBox::validate(t, pos);
    }

private:
    const int automatico;
    QString nombre;
};

QStringList lista(const QJsonValue &valor)
{
    QStringList items;
    for (const auto &item : valor.toArray())
        items << item.toString();
    return items;
}

QLabel *etiqueta(const QString &texto = {})
{
    auto *label = new QLabel(texto);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QScrollArea *pagina(QWidget *contenido)
{
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(contenido);
    return scroll;
}
}

Configuracion::Configuracion(ComandoMotor comando, bool espanol, QWidget *padre)
    : QDialog(padre), comando(std::move(comando)), motor(this->comando), espanol(espanol)
{
    setObjectName("configuracion");
    setWindowTitle(texto("Configuración de Payback 3 UP", "Payback 3 UP settings"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(810, 690);
    setMinimumSize(540, 460);

    pestanas = new QTabWidget;
    pestanas->setObjectName("pestanasConfig");
    aviso = etiqueta();
    aviso->setObjectName("estadoConfig");
    aviso->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *botones = new QDialogButtonBox;
    botonGuardar = botones->addButton(texto("&Guardar", "&Save"), QDialogButtonBox::AcceptRole);
    botonGuardar->setObjectName("guardarConfig");
    botonGuardar->setAutoDefault(false);
    botonRecargar = botones->addButton(texto("&Recargar", "&Reload"), QDialogButtonBox::ResetRole);
    botonRecargar->setObjectName("recargarConfig");
    botonCerrar = botones->addButton(texto("&Cerrar", "&Close"), QDialogButtonBox::RejectRole);
    botonCerrar->setAutoDefault(false);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 12);
    layout->setSpacing(10);
    layout->addWidget(pestanas, 1);
    auto *pie = new QHBoxLayout;
    pie->addWidget(aviso, 1);
    pie->addWidget(botones);
    layout->addLayout(pie);

    connect(botonGuardar, &QPushButton::clicked, this, &Configuracion::guardar);
    connect(pestanas, &QTabWidget::currentChanged, this, [this](int indice) {
        if (radio)
            radio->activarAnalisis(indice == pestanaRadio);
    });
    connect(botonCerrar, &QPushButton::clicked, this, &Configuracion::reject);
    connect(botonRecargar, &QPushButton::clicked, this, [this] {
        if (!cambios.isEmpty() && QMessageBox::question(this, windowTitle(),
            texto("¿Descartar los cambios sin guardar y volver a leer port.toml?",
                  "Discard unsaved changes and reload port.toml?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        cargar();
    });
    connect(&motor, &Motor::mensaje, this, [this](const QJsonObject &datos) {
        const auto tipo = datos.value("tipo");
        if (tipo == "configuracion")
            pendiente = datos;
        else if (tipo == "error")
            error = datos;
        else if (tipo == "fin")
            codigo = datos.value("codigo").toInt(-1);
    });
    connect(&motor, &Motor::terminado, this, [this](Motor::Salida salida, const QString &) { terminar(salida); });
    cargar();
}

QString Configuracion::texto(const char *es, const char *en) const
{
    return QString::fromUtf8(espanol ? es : en);
}

QString Configuracion::traducir(const QJsonObject &objeto, const char *es, const char *en) const
{
    return objeto.value(QString::fromLatin1(espanol ? es : en)).toString();
}

void Configuracion::reject()
{
    if (!operacion.isEmpty())
        return;
    if (!cambios.isEmpty() && QMessageBox::question(this, windowTitle(),
        texto("¿Cerrar sin guardar los cambios?", "Close without saving changes?"), QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No) != QMessageBox::Yes)
        return;
    QDialog::reject();
}

void Configuracion::cargar()
{
    operacion = "config-leer";
    pendiente = {};
    error = {};
    codigo = -1;
    aviso->setText(texto("Leyendo port.toml…", "Reading port.toml…"));
    actualizar();
    motor.iniciar(operacion);
}

void Configuracion::guardar()
{
    if (cambios.isEmpty())
        return;
    if (radio && radio->listasDesiguales() && QMessageBox::question(this, windowTitle(),
        texto("Las listas de carpetas y nombres de estaciones tienen tamaños distintos. ¿Guardar los cambios y conservar esas listas?",
              "The station folder and name lists have different lengths. Save the changes and keep those lists?"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    operacion = "config-guardar";
    pendiente = {};
    error = {};
    codigo = -1;
    aviso->setText(texto("Guardando…", "Saving…"));
    actualizar();
    motor.iniciar(operacion, {}, {{"v", 1}, {"revision", modelo.value("revision")}, {"cambios", cambios}});
}

QString Configuracion::errorMotor() const
{
    const auto id = error.value("id");
    if (id == "conflicto")
        return texto("port.toml cambió fuera del lanzador. Recárgalo para revisar los cambios.",
                     "port.toml changed outside the launcher. Reload it to review the changes.");
    if (id == "ocupada")
        return texto("Cierra el juego antes de guardar.", "Close the game before saving.");
    if (id == "espacio")
        return texto("No hay espacio para guardar port.toml.", "There is no space to save port.toml.");
    if (id == "archivo")
        return texto("No se pudo acceder a port.toml.", "Unable to open port.toml.");
    if (id == "instalacion")
        return texto("Falta pb3_config. Vuelve a construir o reinstala el port.",
                     "pb3_config is missing. Rebuild or reinstall the port.");
    if (!error.isEmpty())
        return error.value("detalle").toString();
    return texto("El motor no devolvió la configuración.", "The engine did not return the configuration.");
}

void Configuracion::terminar(Motor::Salida salida)
{
    const bool guardando = operacion == "config-guardar";
    operacion.clear();
    if (salida == Motor::Salida::Normal && codigo == 0 && !pendiente.isEmpty()) {
        modelo = std::exchange(pendiente, {});
        if (modelo.contains("dispositivos"))
            dispositivos = lista(modelo.value("dispositivos"));
        if (modelo.contains("limites_gpu"))
            limitesGpu = modelo.value("limites_gpu").toObject();
        cambios = {};
        reconstruir();
        aviso->setText(guardando ? texto("Configuración guardada.", "Settings saved.") : QString());
    } else aviso->setText(errorMotor());

    if (!modelo.value("errores").toObject().isEmpty() && aviso->text().isEmpty())
        aviso->setText(texto("Revisa los valores inválidos marcados.", "Review the marked invalid values."));
    actualizar();
}

QJsonValue Configuracion::valor(const Campo &campo) const
{
    const auto id = campo.opcion.value("id").toString();
    return cambios.contains(id) ? cambios.value(id) : campo.opcion.value("valor");
}

void Configuracion::definir(const Campo &campo, const QJsonValue &nuevo)
{
    const auto id = campo.opcion.value("id").toString();
    if (campo.opcion.value("valor") == nuevo && !modelo.value("errores").toObject().contains(id))
        cambios.remove(id);
    else
        cambios.insert(id, nuevo);
    aviso->setText(cambios.isEmpty() ? QString() : texto("Cambios sin guardar", "Unsaved changes"));
    actualizar();
    if (radio) {
        if (id == "radio.fuente")
            radio->mostrarFuente(nuevo.toString());
        if (id == "radio.carpeta" || id == "radio.incluir_subcarpetas" || id == "radio.orden")
            actualizarRadioLocal();
    }
}

void Configuracion::reconstruir()
{
    const int indice = qMax(pestanas->currentIndex(), 0);
    const QSignalBlocker pausa(pestanas);
    campos.clear();
    radio = nullptr;
    pestanaRadio = -1;
    while (pestanas->count()) {
        auto *pagina = pestanas->widget(0);
        pestanas->removeTab(0);
        delete pagina;
    }
    scancodes = lista(modelo.value("scancodes"));
    raton = lista(modelo.value("raton"));
    mando = lista(modelo.value("mando"));

    activa = etiqueta();
    activa->setObjectName("renderActiva");
    auto fuente = activa->font();
    fuente.setBold(true);
    activa->setFont(fuente);
    const auto opciones = modelo.value("opciones").toArray();
    for (const auto &tab : pestanasConfig) {
        const auto id = QString::fromLatin1(tab.id);
        if (id == "radio" && !modelo.contains("radio_minimo"))
            continue;
        const bool controles = id == "teclas" || id == "mando";
        auto *cuerpo = new QWidget;
        auto *contenido = new QVBoxLayout(cuerpo);
        contenido->setContentsMargins(14, 12, 14, 10);
        contenido->setSpacing(10);
        if (id == "radio") {
            pestanaRadio = pestanas->count();
            agregarRadio(contenido, opciones);
        } else if (controles) {
            auto *fila = new QHBoxLayout;
            auto *contexto = new QComboBox;
            contexto->setObjectName(id + "Contexto");
            auto *nombre = etiqueta(texto("&Contexto", "&Context"));
            nombre->setBuddy(contexto);
            fila->addWidget(nombre);
            fila->addWidget(contexto);
            fila->addStretch();
            contenido->addLayout(fila);
            auto *pila = new QStackedWidget;
            for (const auto &ctx : contextosConfig) {
                contexto->addItem(texto(ctx.es, ctx.en));
                auto *panel = new QWidget;
                auto *filas = new QVBoxLayout(panel);
                filas->setContentsMargins(0, 0, 8, 0);
                filas->setSpacing(7);
                for (const auto &item : opciones) {
                    const auto opcion = item.toObject();
                    if (opcion.value("pestana") == id && opcion.value("contexto") == ctx.id)
                        agregarCampo(filas, opcion);
                }
                filas->addStretch();
                pila->addWidget(pagina(panel));
            }
            const int elegido = contextos.value(id);
            contexto->setCurrentIndex(elegido);
            pila->setCurrentIndex(elegido);
            connect(contexto, &QComboBox::currentIndexChanged, pila, &QStackedWidget::setCurrentIndex);
            connect(contexto, &QComboBox::currentIndexChanged, this, [this, id](int i) { contextos[id] = i; });
            contenido->addWidget(pila, 1);
        } else {
            if (id == "ventana") {
                for (const auto &item : opciones)
                    if (item.toObject().value("id") == "ventana.modo")
                        agregarCampo(contenido, item.toObject());
            }
            for (const auto &item : opciones) {
                const auto opcion = item.toObject();
                if (opcion.value("pestana") == id && opcion.value("id") != "ventana.modo")
                    agregarCampo(contenido, opcion);
                if (id == "ventana" && opcion.value("id") == "ventana.render_configurada")
                    contenido->addWidget(activa);
            }
            contenido->addStretch();
        }
        pestanas->addTab(controles || id == "radio" ? cuerpo : pagina(cuerpo), texto(tab.es, tab.en));
    }
    pestanas->setCurrentIndex(indice);
    if (radio)
        radio->activarAnalisis(indice == pestanaRadio);
}

void Configuracion::agregarRadio(QVBoxLayout *layout, const QJsonArray &opciones)
{
    QHash<QString, QJsonObject> esquema;
    for (const auto &item : opciones) {
        const auto opcion = item.toObject();
        if (opcion.value("pestana") == "radio")
            esquema.insert(opcion.value("id").toString(), opcion);
    }
    for (const auto *id : {"radio.fuente", "radio.volumen"})
        agregarCampo(layout, esquema.value(id));
    const QString carpetas = "radio.carpetas_estaciones", nombres = "radio.nombres_estaciones";
    campos.insert(carpetas, {esquema.value(carpetas), nullptr, nullptr});
    campos.insert(nombres, {esquema.value(nombres), nullptr, nullptr});
    const auto errores = modelo.value("errores").toObject();
    radio = new RadioConfig(comando, espanol, modelo.value("radio_minimo").toInt(),
                            lista(valor(campos.value(carpetas))), lista(valor(campos.value(nombres))),
                            errores.contains(carpetas) || errores.contains(nombres));
    layout->addWidget(radio, 1);
    for (const auto *id : {"radio.orden", "radio.carpeta", "radio.incluir_subcarpetas"})
        agregarCampo(radio->camposLocales(), esquema.value(id));
    radio->camposLocales()->addStretch();
    actualizarRadioLocal();
    radio->mostrarFuente(valor(campos.value("radio.fuente")).toString());
    connect(radio, &RadioConfig::estacionesCambiadas, this, [this, carpetas, nombres](const QStringList &rutas,
                                                                                   const QStringList &titulos) {
        definir(campos.value(carpetas), QJsonArray::fromStringList(rutas));
        definir(campos.value(nombres), QJsonArray::fromStringList(titulos));
    });
}

void Configuracion::actualizarRadioLocal()
{
    QJsonObject opciones;
    for (const auto *id : {"radio.orden", "radio.carpeta", "radio.incluir_subcarpetas"})
        opciones.insert(id, valor(campos.value(id)));
    radio->cambiarOpcionesLocales(opciones);
}

void Configuracion::agregarCampo(QVBoxLayout *layout, const QJsonObject &opcion)
{
    const auto id = opcion.value("id").toString();
    const auto tipo = opcion.value("tipo");
    const auto nombre = traducir(opcion);
    const bool gamepad = opcion.value("pestana") == "mando";
    const auto descripcion = traducir(opcion, "descripcion_es", "descripcion_en");
    auto *row = new QWidget;
    auto *grid = new QGridLayout(row);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setVerticalSpacing(3);
    auto *label = etiqueta(nombre);
    auto *alerta = etiqueta();
    alerta->setObjectName(id + ".aviso");
    alerta->hide();
    auto *reset = new QPushButton(texto("Restablecer", "Reset"));
    reset->setObjectName(id + ".restablecer");
    reset->setAccessibleName(texto("Restablecer %1", "Reset %1").arg(nombre));
    reset->setAutoDefault(false);
    reset->setFlat(true);
    campos.insert(id, {opcion, alerta, reset});
    const auto campo = campos.value(id);
    const auto initial = valor(campo);

    QWidget *editor = nullptr;
    QWidget *grupoEditor = nullptr;
    std::function<void(const QJsonValue &)> mostrar;
    if (tipo == "booleano") {
        auto *check = new QCheckBox;
        editor = check;
        mostrar = [check](const auto &v) { check->setChecked(v.toBool()); };
        connect(check, &QCheckBox::toggled, this, [this, campo](bool v) { definir(campo, v); });
    } else if (tipo == "entero") {
        const int defecto = opcion.value("defecto").toInt();
        const bool automatico = id == "juego.memoria_mb" || id == "gpu.limite_mb";
        auto *spin = automatico ? new EnteroAutomatico(defecto, texto("Automático (%1)", "Automatic (%1)").arg(defecto)) : new QSpinBox;
        spin->setRange(opcion.value("min").toInt(), opcion.value("max").toInt());
        spin->setKeyboardTracking(false);
        if (id == "ventana.dpi")
            spin->setSpecialValueText(texto("Automática", "Automatic"));
        editor = spin;
        mostrar = [spin](const auto &v) { spin->setValue(v.toInt()); };
        connect(spin, &QSpinBox::valueChanged, this, [this, campo](int v) { definir(campo, v); });
    } else if (tipo == "decimal") {
        auto *spin = new QDoubleSpinBox;
        spin->setDecimals(2);
        spin->setSingleStep(0.05);
        spin->setRange(opcion.value("min").toDouble(), opcion.value("max").toDouble());
        spin->setKeyboardTracking(false);
        editor = spin;
        mostrar = [spin](const auto &v) { spin->setValue(v.toDouble()); };
        connect(spin, &QDoubleSpinBox::valueChanged, this, [this, campo](double v) { definir(campo, v); });
    } else if (tipo == "seleccion" || id == "juego.idioma" || id == "gpu.dispositivo") {
        auto *combo = new QComboBox;
        for (const auto &item : opcion.value("selecciones").toArray()) {
            const auto choice = item.toObject();
            combo->addItem(traducir(choice), choice.value("valor").toString());
        }
        if (id == "gpu.dispositivo") {
            combo->addItem(texto("Automática", "Automatic"), "auto");
            for (const auto &gpu : dispositivos)
                combo->addItem(gpu, gpu);
        }
        if (combo->findData(initial.toString()) < 0)
            combo->addItem(texto("%1 (valor guardado)", "%1 (saved value)").arg(initial.toString()), initial.toString());
        editor = combo;
        mostrar = [combo](const auto &v) { combo->setCurrentIndex(combo->findData(v.toString())); };
        connect(combo, &QComboBox::currentIndexChanged, this, [this, campo, combo](int) {
            definir(campo, combo->currentData().toString());
        });
    } else if (tipo == "lista") {
        auto *boton = new QPushButton;
        boton->setAutoDefault(false);
        if (gamepad || opcion.value("pestana") == "teclas")
            boton->setFixedWidth(220);
        editor = boton;
        mostrar = [this, boton, gamepad](const auto &v) {
            auto asignados = lista(v);
            for (auto &id : asignados)
                id = nombreAsignacion(id, gamepad, espanol);
            const auto texto = asignados.isEmpty() ? this->texto("Sin asignar", "Unassigned") : asignados.join(" · ");
            boton->setText(QString(texto).replace("&", "&&"));
            boton->setToolTip(texto);
        };
        connect(boton, &QPushButton::clicked, this, [this, campo, boton, mostrar] {
            editarLista(campo, boton);
            mostrar(valor(campo));
        });
    } else {
        auto *edit = new QLineEdit;
        editor = edit;
        mostrar = [edit](const auto &v) { edit->setText(v.toString()); };
        connect(edit, &QLineEdit::textEdited, this, [this, campo](const QString &v) { definir(campo, v); });
        if (id == "radio.carpeta") {
            auto *elegir = new QPushButton(texto("Elegir…", "Browse…"));
            elegir->setObjectName("elegirCarpetaLocal");
            elegir->setAccessibleName(texto("Elegir carpeta de música", "Choose music folder"));
            elegir->setAutoDefault(false);
            grupoEditor = new QWidget;
            auto *fila = new QHBoxLayout(grupoEditor);
            fila->setContentsMargins(0, 0, 0, 0);
            fila->addWidget(edit);
            fila->addWidget(elegir);
            connect(elegir, &QPushButton::clicked, this, [this, campo, edit] {
                auto inicial = edit->text();
                if (inicial.startsWith("~/") || inicial.startsWith("~\\"))
                    inicial.replace(0, 1, QDir::homePath());
                if (!QDir(inicial).exists() || inicial.isEmpty())
                    inicial = QDir::homePath();
                auto *selector = selectorCarpetaRadio(this, texto("Elegir carpeta de música", "Choose music folder"), inicial, espanol);
                connect(selector, &QFileDialog::fileSelected, edit, [this, campo, edit](const QString &ruta) {
                    edit->setText(ruta);
                    definir(campo, ruta);
                });
                selector->open();
            });
        }
    }

    {
        const QSignalBlocker bloquear(editor);
        mostrar(initial);
    }
    editor->setObjectName(id);
    campos[id].editor = editor;
    editor->setAccessibleName(nombre);
    label->setBuddy(editor);
    if (tipo != "lista")
        editor->setToolTip(descripcion);
    connect(reset, &QPushButton::clicked, this, [this, campo, editor, mostrar] {
        const auto v = campo.opcion.value("defecto");
        const QSignalBlocker bloquear(editor);
        mostrar(v);
        definir(campo, v);
    });
    grid->setColumnStretch(0, 1);
    grid->setColumnMinimumWidth(1, 180);
    grid->addWidget(label, 0, 0);
    grid->addWidget(grupoEditor ? grupoEditor : editor, 0, 1);
    grid->addWidget(reset, 0, 2);
    if (tipo != "lista")
        grid->addWidget(etiqueta(descripcion), 1, 0, 1, 3);
    grid->addWidget(alerta, 2, 0, 1, 3);
    layout->addWidget(row);
}

void Configuracion::actualizar()
{
    const bool ocupado = !operacion.isEmpty();
    pestanas->setEnabled(!ocupado);
    botonCerrar->setEnabled(!ocupado);
    botonGuardar->setEnabled(!ocupado && !cambios.isEmpty());
    botonRecargar->setEnabled(!ocupado);
    if (campos.isEmpty())
        return;

    if (auto *limite = dynamic_cast<EnteroAutomatico *>(campos.value("gpu.limite_mb").editor)) {
        // Sin número si no se sabe qué GPU es, por ejemplo con un UUID.
        const int mb = limitesGpu.value(valor(campos.value("gpu.dispositivo")).toString()).toInt();
        limite->renombrar(mb ? texto("Automático (%1)", "Automatic (%1)").arg(mb) : texto("Automático", "Automatic"));
    }

    const auto errores = modelo.value("errores").toObject();
    QHash<QString, QStringList> duenos;
    const auto esControl = [](const Campo &campo) {
        const auto tab = campo.opcion.value("pestana");
        return tab == "teclas" || tab == "mando";
    };
    for (auto campo = campos.cbegin(); campo != campos.cend(); ++campo) {
        if (!esControl(*campo)) continue;
        const auto grupo = campo.key().section('.', 0, 1);
        auto entradas = lista(valor(*campo));
        entradas.removeDuplicates();
        for (const auto &entrada : entradas)
            duenos[grupo + '.' + entrada] << traducir(campo->opcion);
    }
    const bool sinBordes = valor(campos.value("ventana.modo")) == "sin_bordes";
    const auto preset = campos.value("ventana.resolucion_render");
    const auto eleccion = valor(preset).toString();
    const bool usaPreset = valor(campos.value("ventana.render_configurada")).toBool();
    const double escala = valor(campos.value("ventana.escala_render")).toDouble();
    for (auto campo = campos.cbegin(); campo != campos.cend(); ++campo) {
        if (!campo->editor)
            continue;
        const auto actual = valor(*campo);
        QStringList advertencias;
        const bool dimension = campo.key() == "ventana.ancho" || campo.key() == "ventana.alto";
        const bool usaEscala = eleccion == "personalizada" || campo.key() != "ventana.escala_render";
        const bool editable = !(dimension && sinBordes) && usaEscala;
        if (!usaEscala)
            advertencias << texto("Elige Personalizada en Resolución de render para ajustar la escala.",
                                  "Choose Custom under Render resolution to adjust the scale.");
        else if (!editable)
            advertencias << texto("Sin bordes usa el tamaño del monitor.", "Borderless uses the monitor size.");
        campo->editor->setEnabled(editable);
        if (errores.contains(campo.key()) && !cambios.contains(campo.key()))
            advertencias << errores.value(campo.key()).toString();
        if (esControl(*campo)) {
            const auto grupo = campo.key().section('.', 0, 1);
            for (const auto &entrada : lista(actual)) {
                auto otras = duenos.value(grupo + '.' + entrada);
                otras.removeOne(traducir(campo->opcion));
                otras.sort();
                if (!otras.isEmpty())
                    advertencias << texto("%1 también se usa en %2", "%1 is also used for %2")
                                        .arg(nombreAsignacion(entrada, campo->opcion.value("pestana") == "mando", espanol),
                                             otras.join(", "));
            }
            advertencias.removeDuplicates();
        }
        campo->aviso->setText(advertencias.join("\n"));
        campo->aviso->setVisible(!advertencias.isEmpty());
        campo->restablecer->setEnabled(editable && (actual != campo->opcion.value("defecto") ||
                                     (errores.contains(campo.key()) && !cambios.contains(campo.key()))));
    }

    QString nombrePreset;
    for (const auto &item : preset.opcion.value("selecciones").toArray()) {
        if (item.toObject().value("valor") == eleccion) {
            nombrePreset = traducir(item.toObject());
            break;
        }
    }
    const auto automatica = texto("Automática", "Automatic");
    const bool modoAutomatico = !usaPreset || eleccion == "auto" || (eleccion == "personalizada" && escala == 1.0);
    activa->setText(texto("Resolución al iniciar · %1", "Resolution at launch · %1").arg(modoAutomatico ? automatica : nombrePreset));
}

void Configuracion::editarLista(const Campo &campo, QWidget *origen)
{
    const auto tab = campo.opcion.value("pestana");
    const bool teclado = tab == "teclas", gamepad = tab == "mando";
    QDialog dialogo(origen);
    dialogo.setWindowTitle(traducir(campo.opcion));
    dialogo.resize(420, 260);
    auto *layout = new QVBoxLayout(&dialogo);
    auto *asignados = new QListWidget;
    asignados->setObjectName("asignaciones");
    asignados->setAccessibleName(texto("Asignaciones", "Bindings"));
    const auto mostrarAsignacion = [&](QListWidgetItem *item, const QString &entrada) {
        item->setText(nombreAsignacion(entrada, gamepad, espanol));
        item->setData(Qt::UserRole, entrada);
    };
    for (const auto &entrada : lista(valor(campo)))
        mostrarAsignacion(new QListWidgetItem(asignados), entrada);
    if (asignados->count()) asignados->setCurrentRow(0);
    layout->addWidget(asignados);
    auto *acciones = new QHBoxLayout;
    auto *cambiar = new QPushButton(texto("Cambiar…", "Change…"));
    auto *anadir = new QPushButton(texto("Agregar…", "Add…"));
    auto *quitar = new QPushButton(texto("Quitar", "Remove"));
    cambiar->setObjectName("cambiarAsignacion");
    anadir->setObjectName("anadirAsignacion");
    quitar->setObjectName("quitarAsignacion");
    for (auto *boton : {cambiar, anadir, quitar})
        boton->setAutoDefault(false);
    const int anchoAccion = qMax(cambiar->sizeHint().width(), qMax(anadir->sizeHint().width(), quitar->sizeHint().width()));
    for (auto *boton : {cambiar, anadir, quitar}) {
        boton->setFixedWidth(anchoAccion);
        acciones->addWidget(boton);
    }
    acciones->addStretch();
    layout->addLayout(acciones);

    auto capturar = [&](bool reemplazar) {
        auto *item = reemplazar ? asignados->currentItem() : nullptr;
        if (reemplazar && !item)
            return;
        QString entrada;
        bool aceptada = true;
        if (teclado) {
            entrada = capturarTecla(&dialogo, espanol, scancodes, raton);
            aceptada = !entrada.isEmpty();
        } else if (gamepad) {
            QStringList nombres;
            for (const auto &id : mando)
                nombres << nombreAsignacion(id, true, espanol);
            const int inicial = item ? qMax(0, int(mando.indexOf(item->data(Qt::UserRole).toString()))) : 0;
            const auto elegido = QInputDialog::getItem(&dialogo, texto("Asignar mando", "Assign gamepad input"),
                texto("Botón o eje", "Button or axis"), nombres, inicial, false, &aceptada);
            if (aceptada)
                entrada = mando.value(nombres.indexOf(elegido));
        } else {
            entrada = QInputDialog::getText(&dialogo, dialogo.windowTitle(), texto("Valor", "Value"), QLineEdit::Normal,
                                           item ? item->data(Qt::UserRole).toString() : QString(), &aceptada);
        }
        if (!aceptada)
            return;
        if (teclado || gamepad) {
            for (int i = 0; i < asignados->count(); ++i)
                if (asignados->item(i) != item && asignados->item(i)->data(Qt::UserRole) == entrada)
                    return;
        }
        if (!item)
            item = new QListWidgetItem(asignados);
        mostrarAsignacion(item, entrada);
        asignados->setCurrentItem(item);
    };
    connect(cambiar, &QPushButton::clicked, &dialogo, [&] { capturar(true); });
    connect(anadir, &QPushButton::clicked, &dialogo, [&] { capturar(false); });
    connect(quitar, &QPushButton::clicked, &dialogo, [&] { delete asignados->takeItem(asignados->currentRow()); });
    const auto botonesActivos = [=] {
        cambiar->setEnabled(asignados->currentRow() >= 0);
        quitar->setEnabled(asignados->currentRow() >= 0);
    };
    connect(asignados, &QListWidget::currentRowChanged, &dialogo, botonesActivos);
    botonesActivos();

    auto *botones = new QDialogButtonBox;
    auto *aceptar = botones->addButton(texto("Aceptar", "OK"), QDialogButtonBox::AcceptRole);
    aceptar->setObjectName("aceptarAsignaciones");
    botones->addButton(texto("Cancelar", "Cancel"), QDialogButtonBox::RejectRole);
    layout->addWidget(botones);
    connect(botones, &QDialogButtonBox::accepted, &dialogo, &QDialog::accept);
    connect(botones, &QDialogButtonBox::rejected, &dialogo, &QDialog::reject);
    if (dialogo.exec() != QDialog::Accepted)
        return;
    QJsonArray resultado;
    for (int i = 0; i < asignados->count(); i++)
        resultado.append(asignados->item(i)->data(Qt::UserRole).toString());
    definir(campo, resultado);
}
