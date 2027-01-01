#pragma once

#include "motor.hpp"

#include <QHash>
#include <QJsonArray>
#include <QPalette>
#include <QTranslator>
#include <QWidget>

#include <optional>

class QCloseEvent;
class QComboBox;
class QGroupBox;
class QLabel;
class QAction;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QToolButton;

class Ventana : public QWidget {
    Q_OBJECT

public:
    Ventana(ComandoMotor comando, const QString &ruta, bool espanolSistema);
    void arrancar();

signals:
    void cerrada();

protected:
    void closeEvent(QCloseEvent *evento) override;
    bool eventFilter(QObject *objeto, QEvent *evento) override;

private:
    enum class EstadoRequisito { Pendiente, Listo, Aviso, Falta };
    enum class Fallo { Ninguno, Motor, Protocolo, Interrupcion, Operacion };

    struct Requisito {
        QLabel *nombre;
        QLabel *icono;
        QLabel *detalle;
        EstadoRequisito estado = EstadoRequisito::Pendiente;
        QString dato;
    };

    QString texto(const char *es, const char *en) const;
    QString textoActividad() const;
    bool compilandoGpu() const;
    QString textoError() const;
    void cambiarIdioma(int opcion);
    void retraducir();
    void limpiarAvisos();
    void actualizarRequisitos();
    void actualizarHilos();
    void actualizar();
    void elegir(bool carpeta);
    void activar();
    void iniciar(const QString &operacion, const QString &ruta = {});
    void recibir(const QJsonObject &datos);
    void finalizar(Motor::Salida salida, const QString &detalle);
    void cancelar();
    void abrirRegistro();
    void ofrecerAdb();
    void ofrecerConversor(const QString &operacion);

    const ComandoMotor comando;
    Motor motor;
    const bool espanolSistema;
    bool espanol;
    QTranslator controles;
    const QPalette paletaSistema;
    QJsonObject estado;
    QJsonObject actividad;
    QJsonArray faltantesDisco;
    QHash<QString, Requisito> requisitos;
    QString accion;
    QString rutaNueva;
    QString ultimaCarpeta;
    Fallo fallo = Fallo::Ninguno;
    QString mensajeMotor;
    QString idError;
    QJsonObject planMotor;
    int trabajos = 0;
    QString registro;
    QString registroJuego;
    std::optional<int> codigoJuego;
    int resultado = -1;
    bool cancelada = false;
    bool importacionCancelada = false;
    bool comprobado = false;
    bool cancelando = false;
    bool cerrando = false;

    QLabel *afiliacion;
    QLabel *version;
    QLabel *etiquetaTema;
    QLabel *etiquetaIdioma;
    QComboBox *tema;
    QComboBox *idioma;
    QLabel *titulo;
    QLabel *detalle;
    QLabel *seleccion;
    QLabel *error;
    QWidget *panelFallo;
    QLabel *datosFallo;
    QToolButton *detallesFallo;
    QPushButton *abrirCarpetaRegistro;
    QLabel *nota;
    QGroupBox *grupoRequisitos;
    QComboBox *hilos;
    QLabel *etiquetaHilos;
    QLabel *avisoHilos;
    QLabel *calculo;
    QToolButton *detallesPlan;
    QLabel *impedimento;
    QProgressBar *avance;
    QScrollArea *scroll;
    QPushButton *archivo;
    QPushButton *carpeta;
    QPushButton *telefono;
    QToolButton *cambiarApk;
    QAction *cambiarArchivo;
    QAction *cambiarCarpeta;
    QAction *cambiarTelefono;
    QPushButton *configuracion;
    QPushButton *mantenimiento;
    QPushButton *comprobar;
    QPushButton *verRegistro;
    QPushButton *detener;
    QPushButton *safeMode;
    bool safeLaunch = false;
    QPushButton *principal;
};
