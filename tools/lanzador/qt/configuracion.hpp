#pragma once

#include "motor.hpp"

#include <QDialog>
#include <QHash>
#include <QStringList>

class QLabel;
class QPushButton;
class RadioConfig;
class QStackedWidget;
class QTabWidget;
class QVBoxLayout;

class Configuracion : public QDialog {
    Q_OBJECT

public:
    Configuracion(ComandoMotor comando, bool espanol, QWidget *padre);
    void reject() override;

private:
    struct Campo {
        QJsonObject opcion;
        QLabel *aviso;
        QPushButton *restablecer;
        QWidget *editor = nullptr;
    };

    QString texto(const char *es, const char *en) const;
    QString traducir(const QJsonObject &objeto, const char *es = "es", const char *en = "en") const;
    QJsonValue valor(const Campo &campo) const;
    void definir(const Campo &campo, const QJsonValue &valor);
    void cargar();
    void guardar();
    void terminar(Motor::Salida salida);
    void reconstruir();
    void agregarCampo(QVBoxLayout *layout, const QJsonObject &opcion);
    void agregarRadio(QVBoxLayout *layout, const QJsonArray &opciones);
    void actualizarRadioLocal();
    void actualizar();
    void editarLista(const Campo &campo, QWidget *origen);
    QString errorMotor() const;

    ComandoMotor comando;
    Motor motor;
    const bool espanol;
    QJsonObject modelo, pendiente, cambios, error, limitesGpu;
    QHash<QString, Campo> campos;
    QHash<QString, int> contextos;
    QStringList scancodes, raton, mando, dispositivos;
    QString operacion;
    int codigo = -1;
    RadioConfig *radio = nullptr;
    int pestanaRadio = -1;
    QTabWidget *pestanas;
    QLabel *activa, *aviso;
    QPushButton *botonGuardar, *botonRecargar, *botonCerrar;
};
