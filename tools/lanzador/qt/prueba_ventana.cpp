#include "ventana.hpp"
#include "mantenimiento.hpp"
#include "accesos.hpp"
#include "configuracion.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QtTest>

#include <algorithm>
#include <memory>

namespace {
ComandoMotor comando()
{
    auto ejecutable = QCoreApplication::applicationDirPath() + "/motor_simulado";
#ifdef Q_OS_WIN
    ejecutable += ".exe";
#endif
    return {ejecutable, {}};
}
}

class PruebaVentana : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        home = std::make_unique<QTemporaryDir>();
        QVERIFY(home->isValid());
        qputenv("PB3_PRUEBA_HOME", home->path().toUtf8());
        qputenv("HOME", home->path().toUtf8());
        qputenv("USERPROFILE", home->path().toUtf8());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, home->filePath("ajustes"));
        qunsetenv("PB3_PRUEBA_MODO");
        qunsetenv("PB3_PRUEBA_ETAPA");
        qunsetenv("PB3_PRUEBA_RADIO_LENTA");
        qunsetenv("PB3_TRABAJOS");
    }

    void cleanup()
    {
        QDesktopServices::unsetUrlHandler("file");
    }

    void requisitosYPlan()
    {
        Ventana ventana(comando(), home->filePath("original.apk"), true);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        auto *impedimento = ventana.findChild<QLabel *>("impedimento");
        QCOMPARE(impedimento->text(), "Comprobando los requisitos…");
        QTRY_VERIFY(principal->isEnabled());
        QVERIFY(!impedimento->isVisible());
        for (const auto &id : {"cpu", "gpu", "herramientas", "disco", "ram"}) {
            auto *estado = ventana.findChild<QLabel *>(id);
            const auto estadoEsperado = estado->objectName() == "ram" ? "Aviso · " : "Listo · ";
            QVERIFY(estado->text().startsWith(estadoEsperado));
            QVERIFY(!ventana.findChild<QLabel *>(estado->objectName() + "Icono")->pixmap().isNull());
        }
        QCOMPARE(ventana.findChild<QComboBox *>("hilos")->currentText(), "Automático (3 de 8)");
        auto *detalles = ventana.findChild<QToolButton *>("detallesPlan");
        auto *calculo = ventana.findChild<QLabel *>("calculo");
        QVERIFY(detalles->isVisible());
        QVERIFY(!calculo->isVisible());
        detalles->setFocus();
        QTest::keyClick(detalles, Qt::Key_Space);
        QVERIFY(calculo->isVisible());
        QVERIFY(calculo->text().contains("600 MiB por tarea"));
        QTest::keyClick(detalles, Qt::Key_Space);
        QVERIFY(!calculo->isVisible());

        const auto listo = ventana.findChild<QLabel *>("cpuIcono")->pixmap().toImage();
        const auto aviso = ventana.findChild<QLabel *>("ramIcono")->pixmap().toImage();
        QVERIFY(listo != aviso);
        qputenv("PB3_PRUEBA_MODO", "falta");
        auto *comprobar = ventana.findChild<QPushButton *>("comprobar");
        comprobar->click();
        QTRY_VERIFY(comprobar->isEnabled());
        QVERIFY(!principal->isEnabled());
        QVERIFY(impedimento->isVisible());
        QCOMPARE(impedimento->text(), "Procesador no compatible.");
        QVERIFY(ventana.findChild<QLabel *>("cpu")->text().startsWith("No compatible · "));
        const auto falta = ventana.findChild<QLabel *>("cpuIcono")->pixmap().toImage();
        QVERIFY(falta != listo && falta != aviso);
    }

    void elegirHilos()
    {
        const auto elegir = [](QComboBox *hilos, int opcion) {
            hilos->setFocus();
            QTest::keyClick(hilos, opcion ? Qt::Key_End : Qt::Key_Home);
            while (hilos->currentIndex() > opcion)
                QTest::keyClick(hilos, Qt::Key_Up);
        };
        {
            Ventana ventana(comando(), home->filePath("original.apk"), true);
            ventana.show();
            ventana.arrancar();
            auto *comprobar = ventana.findChild<QPushButton *>("comprobar");
            auto *hilos = ventana.findChild<QComboBox *>("hilos");
            auto *aviso = ventana.findChild<QLabel *>("avisoHilos");
            QVERIFY(!hilos->isEnabled());
            QTRY_VERIFY(comprobar->isEnabled());
            QVERIFY(hilos->isEnabled());
            QCOMPARE(hilos->count(), 9);
            QCOMPARE(hilos->itemText(8), "8 (todos)");
            QVERIFY(!qEnvironmentVariableIsSet("PB3_TRABAJOS"));

            QWheelEvent rueda(QPointF(5, 5), hilos->mapToGlobal(QPointF(5, 5)), {}, {0, -120}, Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            QApplication::sendEvent(hilos, &rueda);
            QCOMPARE(hilos->currentIndex(), 0);

            elegir(hilos, 5);
            QCOMPARE(qgetenv("PB3_TRABAJOS"), "5");
            QVERIFY(!aviso->isVisible());
            elegir(hilos, 8);
            QCOMPARE(qgetenv("PB3_TRABAJOS"), "8");
            QVERIFY(aviso->isVisible());
            QVERIFY(aviso->text().contains("unas 5 tareas"));
            QTRY_VERIFY(aviso->height() >= aviso->heightForWidth(aviso->width()));   // se lee entero
            QVERIFY(ventana.findChild<QPushButton *>("principal")->isEnabled());
            const auto capturas = qEnvironmentVariable("PB3_PRUEBA_CAPTURAS");
            if (!capturas.isEmpty())
                QVERIFY(ventana.grab().save(QDir(capturas).filePath("hilos.png")));   // con el panel ya recolocado
            comprobar->click();
            QTRY_VERIFY(comprobar->isEnabled());
            QCOMPARE(hilos->currentText(), "8 (todos)");
        }
        qunsetenv("PB3_TRABAJOS");
        {
            Ventana ventana(comando(), {}, false);
            QCOMPARE(qgetenv("PB3_TRABAJOS"), "8");
            ventana.show();
            ventana.arrancar();
            auto *hilos = ventana.findChild<QComboBox *>("hilos");
            QTRY_VERIFY(hilos->isEnabled());
            QCOMPARE(hilos->currentText(), "8 (all)");
            elegir(hilos, 0);
            QVERIFY(!qEnvironmentVariableIsSet("PB3_TRABAJOS"));
            QCOMPARE(hilos->currentText(), "Automatic (3 of 8)");
        }
        qputenv("PB3_TRABAJOS", "2");   // abrir la ventana con PB3_TRABAJOS vale solo para esa sesión
        {
            Ventana ventana(comando(), {}, true);
            QCOMPARE(ventana.findChild<QComboBox *>("hilos")->currentIndex(), qMin(2, QThread::idealThreadCount()));
        }
        qunsetenv("PB3_TRABAJOS");
        Ventana ventana(comando(), {}, true);
        QCOMPARE(ventana.findChild<QComboBox *>("hilos")->currentIndex(), 0);
    }

    void espacioEnDisco()
    {
        qputenv("PB3_PRUEBA_MODO", "disco-lleno");
        Ventana ventana(comando(), "/datos-de-prueba/entrada", true);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        ventana.findChild<QComboBox *>("tema")->setCurrentIndex(1);
        auto *disco = ventana.findChild<QLabel *>("disco");
        auto *comprobar = ventana.findChild<QPushButton *>("comprobar");
        QTRY_VERIFY(comprobar->isEnabled());
        QVERIFY(!principal->isEnabled());
        QVERIFY(disco->text().contains("Faltan 320 MiB"));
        const auto capturas = qEnvironmentVariable("PB3_PRUEBA_CAPTURAS");
        if (!capturas.isEmpty())
            QVERIFY(ventana.grab().save(QDir(capturas).filePath("preparar-sin-espacio.png")));
        qputenv("PB3_PRUEBA_MODO", "disco-justo");
        comprobar->click();
        QTRY_VERIFY(principal->isEnabled());
        QVERIFY(disco->text().startsWith("Aviso"));
        if (!capturas.isEmpty())
            QVERIFY(ventana.grab().save(QDir(capturas).filePath("preparar-con-aviso.png")));
    }

    void idiomaPersistente()
    {
        {
            Ventana ventana(comando(), {}, false);
            ventana.show();
            ventana.arrancar();
            auto *comprobar = ventana.findChild<QPushButton *>("comprobar");
            QTRY_VERIFY(comprobar->isEnabled());
            auto *idioma = ventana.findChild<QComboBox *>("idioma");
            auto *version = ventana.findChild<QLabel *>("version");
            auto *afiliacion = ventana.findChild<QLabel *>("afiliacion");
            auto *impedimento = ventana.findChild<QLabel *>("impedimento");
            auto *principal = ventana.findChild<QPushButton *>("principal");
            auto *hilos = ventana.findChild<QComboBox *>("hilos");
            auto *tema = ventana.findChild<QComboBox *>("tema");
            tema->setFocus();
            QTest::keyClick(tema, Qt::Key_Tab);
            QVERIFY(idioma->hasFocus());
            QCOMPARE(idioma->currentText(), "System");
            QCOMPARE(idioma->itemText(1), "Español");
            QCOMPARE(idioma->itemText(2), "English");
            QCOMPARE(version->text(), "Supported APK version: 3.0.6");
            QCOMPARE(afiliacion->text(), "Unofficial port. Not affiliated with Apex Designs.");
            QCOMPARE(hilos->currentText(), "Automatic (3 of 8)");
            QVERIFY(!principal->isEnabled());
            QCOMPARE(impedimento->text(), "Choose an APK file or folder.");

            idioma->setCurrentIndex(1);
            QCOMPARE(version->text(), "Versión de APK admitida: 3.0.6");
            QCOMPARE(afiliacion->text(), "Port no oficial. No está afiliado a Apex Designs.");
            QCOMPARE(impedimento->text(), "Elige un archivo o una carpeta de APK.");
            QCOMPARE(principal->text(), "&Preparar");
        }
        {
            Ventana ventana(comando(), {}, false);
            auto *idioma = ventana.findChild<QComboBox *>("idioma");
            QCOMPARE(idioma->currentText(), "Español");
            QCOMPARE(ventana.findChild<QPushButton *>("principal")->text(), "&Preparar");
            idioma->setCurrentIndex(2);
        }
        {
            Ventana ventana(comando(), {}, true);
            auto *idioma = ventana.findChild<QComboBox *>("idioma");
            QCOMPARE(idioma->currentText(), "English");
            QCOMPARE(ventana.findChild<QPushButton *>("principal")->text(), "&Prepare");
            idioma->setCurrentIndex(0);
            QCOMPARE(idioma->currentText(), "Sistema");
            QCOMPARE(ventana.findChild<QPushButton *>("principal")->text(), "&Preparar");
        }
        Ventana ventana(comando(), {}, false);
        QCOMPARE(ventana.findChild<QComboBox *>("idioma")->currentText(), "System");
    }

    void recibirCarpeta(const QUrl &url)
    {
        carpetaRegistro = url;
    }

    void f7SafeLaunch()
    {
        qputenv("PB3_PRUEBA_MODO", "jugando");
        QFile pasos(home->filePath("pasos"));
        QVERIFY(pasos.open(QIODevice::WriteOnly));
        QCOMPARE(pasos.write("1234567"), 7);
        pasos.close();
        Ventana ventana(comando(), {}, false);
        ventana.show();
        ventana.arrancar();
        auto *safe = ventana.findChild<QPushButton *>("f7SafeMode");
        auto *play = ventana.findChild<QPushButton *>("principal");
        QVERIFY(safe && play);
        QTRY_VERIFY(safe->isVisible() && safe->isEnabled());
        const auto option = [this] {
            QFile f(home->filePath("argumentos"));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("pending");
        };
        safe->click();
        QTRY_COMPARE(option(), QByteArray("f7-safe"));
        QTRY_VERIFY(play->isEnabled());
        play->click();
        QTRY_COMPARE(option(), QByteArray());
        QTRY_VERIFY(play->isEnabled());
    }

    void cierreJuego()
    {
        qputenv("PB3_PRUEBA_MODO", "cierre-juego");
        QFile pasos(home->filePath("pasos"));
        QVERIFY(pasos.open(QIODevice::WriteOnly));
        QCOMPARE(pasos.write("1234567"), 7);
        pasos.close();

        Ventana ventana(comando(), {}, true);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        QTRY_VERIFY(principal->isEnabled());
        QCOMPARE(principal->text(), "&Jugar");
        auto *cambiarApk = ventana.findChild<QToolButton *>("cambiarApk");
        QVERIFY(cambiarApk && cambiarApk->isVisible());
        QCOMPARE(cambiarApk->text(), "Cambiar APK…");
        QCOMPARE(cambiarApk->menu()->actions().size(), 3);
        principal->click();
        auto *error = ventana.findChild<QLabel *>("error");
        auto *datos = ventana.findChild<QLabel *>("datosFallo");
        auto *detalles = ventana.findChild<QToolButton *>("detallesFallo");
        auto *abrirCarpeta = ventana.findChild<QPushButton *>("abrirCarpetaRegistro");
        QTRY_VERIFY(error->isVisible());
        QCOMPARE(error->text(), "El juego se cerró inesperadamente");
        QVERIFY(detalles->isVisible());
        QVERIFY(!datos->isVisible());
        QVERIFY(!abrirCarpeta->isVisible());
        detalles->click();
        QVERIFY(datos->isVisible());
        QCOMPARE(datos->text(), QString("Código de salida: -11\nRegistro: %1").arg(home->filePath("registro á.txt")));
        QVERIFY(abrirCarpeta->isVisible());

        ventana.findChild<QComboBox *>("idioma")->setCurrentIndex(2);
        QCOMPARE(error->text(), "The game closed unexpectedly");
        QCOMPARE(datos->text(), QString("Exit code: -11\nLog: %1").arg(home->filePath("registro á.txt")));
        QDesktopServices::setUrlHandler("file", this, "recibirCarpeta");
        abrirCarpeta->click();
        QCOMPARE(carpetaRegistro, QUrl::fromLocalFile(home->path()));
        detalles->click();
        QVERIFY(!datos->isVisible());
        QTRY_VERIFY(principal->isEnabled());
    }

    void contenidoCentrado()
    {
        Ventana ventana(comando(), {}, true);
        ventana.show();
        ventana.arrancar();
        QTRY_VERIFY(ventana.findChild<QPushButton *>("comprobar")->isEnabled());
        auto *panel = ventana.findChild<QWidget *>("panel");
        ventana.resize(1400, 700);
        QTRY_COMPARE(panel->width(), 760);
        QCOMPARE(panel->x(), (ventana.width() - panel->width()) / 2);
        for (int i : {1, 2}) {
            ventana.findChild<QComboBox *>("idioma")->setCurrentIndex(i);
            ventana.resize(420, 390);
            QTRY_COMPARE(ventana.width(), 420);
            QCOMPARE(panel->width(), 420 - 48);
            QCOMPARE(ventana.findChild<QScrollArea *>()->horizontalScrollBar()->maximum(), 0);
        }
    }

    void cancelarYReanudar_data()
    {
        QTest::addColumn<QString>("etapa");
        QTest::addColumn<qint64>("pasos");
        qint64 pasos = 0;
        for (const auto &id : {"verificar", "requisitos", "extraer", "generar", "compilar", "enlazar", "texturas"})
            QTest::newRow(id) << QString::fromLatin1(id) << pasos++;
    }

    void cancelarYReanudar()
    {
        QFETCH(QString, etapa);
        QFETCH(qint64, pasos);
        qputenv("PB3_PRUEBA_ETAPA", etapa.toUtf8());
        const auto ruta = home->filePath("Carpeta con acéntos");
        {
            Ventana ventana(comando(), ruta, true);
            ventana.show();
            ventana.arrancar();
            auto *principal = ventana.findChild<QPushButton *>("principal");
            auto *avance = ventana.findChild<QProgressBar *>("avance");
            QTRY_VERIFY(principal->isEnabled());
            QTest::keyClick(principal, Qt::Key_Space);
            QTRY_COMPARE(avance->value(), 40);
            QCOMPARE(ventana.findChild<QLabel *>("seleccion")->text(), ruta);
            QTest::keyClick(&ventana, Qt::Key_Escape);
            QTRY_COMPARE(principal->text(), "&Reanudar");
            QVERIFY(ventana.findChild<QLabel *>("aviso")->isVisible());

            QFile origen(home->filePath("ruta"));
            QVERIFY(origen.open(QIODevice::ReadOnly));
            QCOMPARE(QString::fromUtf8(origen.readAll()), ruta);
            QCOMPARE(QFileInfo(home->filePath("pasos")).size(), pasos);
        }

        qunsetenv("PB3_PRUEBA_ETAPA");
        Ventana ventana(comando(), {}, false);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        QTRY_VERIFY(principal->isEnabled());
        QCOMPARE(principal->text(), "&Resume");
        QTest::keyClick(principal, Qt::Key_Space);
        QTRY_COMPARE(principal->text(), "&Play");
        QTest::keyClick(principal, Qt::Key_Space);
        QTRY_VERIFY(QFile::exists(home->filePath("jugo")));
        QTRY_VERIFY(principal->isEnabled());
    }

    void importacionDesdeTelefono()
    {
        Ventana ventana(comando(), {}, true);
        ventana.show();
        ventana.arrancar();
        ventana.findChild<QComboBox *>("tema")->setCurrentIndex(1);
        auto *importar = ventana.findChild<QPushButton *>("importarTelefono");
        auto *error = ventana.findChild<QLabel *>("error");
        auto *avance = ventana.findChild<QProgressBar *>("avance");
        auto *principal = ventana.findChild<QPushButton *>("principal");
        auto *ajustes = ventana.findChild<QPushButton *>("abrirMantenimiento");
        const auto capturas = qEnvironmentVariable("PB3_PRUEBA_CAPTURAS");
        QTRY_VERIFY(importar->isEnabled());

        qputenv("PB3_PRUEBA_MODO", "adb-sin-adb");
        importar->click();
        QTRY_VERIFY(error->text().contains("Instala ADB"));
        QVERIFY(error->isVisible());
        qputenv("PB3_PRUEBA_MODO", "adb-cancelar");
        importar->click();
        QTRY_COMPARE(avance->value(), 33);
        QVERIFY(!principal->isEnabled());
        QVERIFY(!ajustes->isEnabled());
        if (!capturas.isEmpty())
            QVERIFY(ventana.grab().save(QDir(capturas).filePath("importacion-adb-en-curso.png")));
        QTest::keyClick(&ventana, Qt::Key_Escape);
        auto *aviso = ventana.findChild<QLabel *>("aviso");
        QTRY_COMPARE(aviso->text(), "Importación cancelada.");
        QVERIFY(aviso->isVisible());
        QVERIFY(ventana.findChild<QLabel *>("seleccion")->text().isEmpty());

        // En Windows, sin ADB: ofrece bajarlo de Google, y no lo baja sin que el usuario acepte.
        qputenv("PB3_PRUEBA_MODO", "adb-descargable");
        const auto oferta = [&ventana] { return ventana.findChild<QMessageBox *>("ofrecerAdb"); };
        importar->click();
        QTRY_VERIFY(oferta());
        QVERIFY(oferta()->informativeText().contains("https://developer.android.com/studio/terms"));
        QTRY_VERIFY(oferta()->isVisible());
        if (!capturas.isEmpty())
            QVERIFY(oferta()->grab().save(QDir(capturas).filePath("ofrecer-adb.png")));
        oferta()->button(QMessageBox::Cancel)->click();
        QTRY_VERIFY(!oferta());
        QVERIFY(importar->isEnabled());
        QVERIFY(!principal->isEnabled());
        importar->click();
        QTRY_VERIFY(oferta() && oferta()->isVisible());
        oferta()->defaultButton()->click();
        QTRY_VERIFY(principal->isEnabled());
        QCOMPARE(principal->text(), "&Preparar");
        QCOMPARE(ventana.findChild<QLabel *>("seleccion")->text(), "/datos-de-prueba/APK importados");
        if (!capturas.isEmpty())
            QVERIFY(ventana.grab().save(QDir(capturas).filePath("importacion-adb-lista.png")));
    }

    void errorConRegistro()
    {
        qputenv("PB3_PRUEBA_MODO", "error");
        Ventana ventana(comando(), home->filePath("inválido.apk"), false);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        QTRY_VERIFY(principal->isEnabled());
        principal->click();
        auto *error = ventana.findChild<QLabel *>("error");
        QTRY_VERIFY(error->isVisible());
        QCOMPARE(error->text(), "No hay espacio en disco.");
        ventana.findChild<QPushButton *>("registro")->click();
        auto *cuerpo = ventana.findChild<QPlainTextEdit *>();
        QVERIFY(cuerpo);
        QTRY_VERIFY(cuerpo->toPlainText().startsWith("Last 64 KiB"));
        QVERIFY(cuerpo->toPlainText().contains("Diagnóstico simulado con acentos"));
    }

    void mensajeIncompletoOCierre_data()
    {
        QTest::addColumn<QByteArray>("modo");
        QTest::addColumn<QString>("error");
        QTest::newRow("incompleto") << QByteArray("incompleto") << QString("invalid or incomplete");
        QTest::newRow("salida sin fin") << QByteArray("salida") << QString("exited unexpectedly");
    }

    void mensajeIncompletoOCierre()
    {
        QFETCH(QByteArray, modo);
        QFETCH(QString, error);
        qputenv("PB3_PRUEBA_MODO", modo);
        Ventana ventana(comando(), home->filePath("original.apk"), false);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        QTRY_VERIFY(principal->isEnabled());
        principal->click();
        auto *mensaje = ventana.findChild<QLabel *>("error");
        QTRY_VERIFY(mensaje->isVisible());
        QVERIFY(mensaje->text().contains(error));
        QVERIFY(principal->isEnabled());
    }

    void cerrarMientrasJuega()
    {
        qputenv("PB3_PRUEBA_MODO", "jugando");
        QFile pasos(home->filePath("pasos"));
        QVERIFY(pasos.open(QIODevice::WriteOnly));
        QCOMPARE(pasos.write("1234567"), 7);
        pasos.close();

        Ventana ventana(comando(), {}, false);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        QTRY_VERIFY(principal->isEnabled());
        principal->click();
        QTRY_VERIFY(QFile::exists(home->filePath("jugo")));
        QVERIFY(!ventana.findChild<QPushButton *>("abrirConfiguracion")->isEnabled());
        QSignalSpy cerrada(&ventana, &Ventana::cerrada);
        QVERIFY(!ventana.close());
        QVERIFY(!ventana.isVisible());
        QCOMPARE(cerrada.size(), 0);
        QTRY_COMPARE(cerrada.size(), 1);
    }

    void conversorAntesDeJugar()
    {
        qputenv("PB3_PRUEBA_MODO", "conversor");
        QFile pasos(home->filePath("pasos"));
        QVERIFY(pasos.open(QIODevice::WriteOnly));
        QCOMPARE(pasos.write("1234567"), 7);
        pasos.close();

        Ventana ventana(comando(), {}, false);
        ventana.resize(420, 390);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        auto *detener = ventana.findChild<QPushButton *>("cancelar");
        auto *avance = ventana.findChild<QProgressBar *>("avance");
        auto *detalle = ventana.findChild<QLabel *>("detalle");
        QTRY_VERIFY(principal->isEnabled());
        principal->click();
        QTRY_VERIFY(detalle->text().endsWith("This can take several minutes. Shader 2 of 2 · 1 min 05 s"));
        QCOMPARE(ventana.findChild<QLabel *>("titulo")->text(), "Preparing the game");
        QVERIFY(detener->isVisible() && detener->isEnabled());
        QVERIFY(avance->isVisible());
        QCOMPARE(avance->maximum(), 0);
        const auto capturas = qEnvironmentVariable("PB3_PRUEBA_CAPTURAS");
        if (!capturas.isEmpty())
            QVERIFY(ventana.grab().save(QDir(capturas).filePath("conversor.png")));
        QTest::keyClick(&ventana, Qt::Key_Escape);
        QTRY_VERIFY(principal->isEnabled());
        QCOMPARE(principal->text(), "&Play");
        QVERIFY(ventana.findChild<QLabel *>("aviso")->isVisible());

        // Cerrar la ventana mientras compila cancela; no se queda oculta esperando.
        principal->click();
        QTRY_VERIFY(detener->isVisible());
        QSignalSpy cerrada(&ventana, &Ventana::cerrada);
        QVERIFY(!ventana.close());
        QVERIFY(ventana.isVisible());
        QTRY_COMPARE(cerrada.size(), 1);
    }

    void conversorFalla()
    {
        qputenv("PB3_PRUEBA_MODO", "conversor-falla");
        QFile pasos(home->filePath("pasos"));
        QVERIFY(pasos.open(QIODevice::WriteOnly));
        QCOMPARE(pasos.write("1234567"), 7);
        pasos.close();
        const auto intentos = [this] { return QFileInfo(home->filePath("intentos")).size(); };

        Ventana ventana(comando(), {}, true);
        ventana.show();
        ventana.arrancar();
        auto *principal = ventana.findChild<QPushButton *>("principal");
        const auto dialogo = [&ventana] { return ventana.findChild<QMessageBox *>("ofrecerConversor"); };
        const auto boton = [&](const QString &texto) {
            for (auto *b : dialogo()->buttons())
                if (b->text() == texto)
                    return b;
            return static_cast<QAbstractButton *>(nullptr);
        };
        QTRY_VERIFY(principal->isEnabled());
        principal->click();
        QTRY_VERIFY(dialogo() && dialogo()->isVisible());
        QVERIFY(dialogo()->informativeText().contains("(MOTIVO)"));
        QVERIFY(dialogo()->informativeText().contains("texturas incompletas o una pausa"));
        const auto capturas = qEnvironmentVariable("PB3_PRUEBA_CAPTURAS");
        if (!capturas.isEmpty())
            QVERIFY(dialogo()->grab().save(QDir(capturas).filePath("conversor-falla.png")));
        QCOMPARE(dialogo()->defaultButton()->text(), "&Reintentar");
        dialogo()->defaultButton()->click();
        QTRY_COMPARE(intentos(), 2);
        QTRY_VERIFY(dialogo() && dialogo()->isVisible() && principal->isEnabled());
        dialogo()->button(QMessageBox::Cancel)->click();
        QTRY_VERIFY(!dialogo());
        QVERIFY(ventana.findChild<QLabel *>("error")->text().contains("(MOTIVO)"));

        principal->click();
        QTRY_VERIFY(dialogo() && dialogo()->isVisible());
        QVERIFY(boton("&Abrir de todos modos"));
        boton("&Abrir de todos modos")->click();
        const auto argumentos = [this] {
            QFile f(home->filePath("argumentos"));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        QTRY_COMPARE(argumentos(), QByteArray("sin-conversor"));
        QTRY_VERIFY(principal->isEnabled());
        QVERIFY(!dialogo());
        QCOMPARE(intentos(), 3);
    }

    void selectorYTema()
    {
        const auto ruta = home->filePath("Selección con espacios.apk");
        QFile apk(ruta);
        QVERIFY(apk.open(QIODevice::WriteOnly));
        apk.close();
        Ventana ventana(comando(), {}, false);
        ventana.show();
        ventana.arrancar();
        QTRY_VERIFY(ventana.findChild<QPushButton *>("comprobar")->isEnabled());
        auto *tema = ventana.findChild<QComboBox *>("tema");
        tema->setCurrentIndex(1);
        QVERIFY(QApplication::palette().color(QPalette::Window).lightness() > 128);
        tema->setCurrentIndex(2);
        QVERIFY(QApplication::palette().color(QPalette::Window).lightness() < 128);
        tema->setCurrentIndex(0);

        const auto botones = ventana.findChildren<QPushButton *>();
        const auto archivo = std::find_if(botones.begin(), botones.end(), [](const QPushButton *boton) {
            return boton->text() == "Choose &file…";
        });
        QVERIFY(archivo != botones.end());
        (*archivo)->click();
        auto *dialogo = ventana.findChild<QFileDialog *>();
        QVERIFY(dialogo);
        dialogo->selectFile(ruta);
        QTRY_VERIFY(QMetaObject::invokeMethod(dialogo, "accept"));
        QTRY_COMPARE(ventana.findChild<QLabel *>("seleccion")->text(), ruta);
        QTRY_VERIFY(ventana.findChild<QPushButton *>("principal")->isEnabled());
    }

    void configuracion()
    {
        Ventana ventana(comando(), {}, true);
        ventana.show();
        ventana.findChild<QPushButton *>("abrirConfiguracion")->click();
        auto *dialogo = ventana.findChild<Configuracion *>();
        QVERIFY(dialogo);
        auto *guardar = dialogo->findChild<QPushButton *>("guardarConfig");
        auto *tabs = dialogo->findChild<QTabWidget *>("pestanasConfig");
        QTRY_COMPARE(tabs->count(), 8);
        QVERIFY(!guardar->isEnabled());
        auto *ancho = dialogo->findChild<QSpinBox *>("ventana.ancho");
        QVERIFY(ancho);
        ancho->setValue(1500);
        dialogo->findChild<QPushButton *>("ventana.ancho.restablecer")->click();
        QCOMPARE(ancho->value(), 1280);
        QVERIFY(!guardar->isEnabled());
        auto *modo = dialogo->findChild<QComboBox *>("ventana.modo");
        modo->setCurrentIndex(modo->findData("sin_bordes"));
        QVERIFY(!ancho->isEnabled());
        QVERIFY(!dialogo->findChild<QSpinBox *>("ventana.alto")->isEnabled());
        QCOMPARE(dialogo->findChild<QLabel *>("ventana.ancho.aviso")->text(), "Sin bordes usa el tamaño del monitor.");
        modo->setCurrentIndex(modo->findData("ventana"));
        QVERIFY(ancho->isEnabled());
        auto *render = dialogo->findChild<QComboBox *>("ventana.resolucion_render");
        auto *activa = dialogo->findChild<QLabel *>("renderActiva");
        QVERIFY(render && activa);
        QCOMPARE(render->currentData().toString(), "1080p");
        QCOMPARE(activa->text(), "Resolución al iniciar · Automática");
        auto *escala = dialogo->findChild<QDoubleSpinBox *>("ventana.escala_render");
        QVERIFY(!escala->isEnabled());
        QCOMPARE(escala->decimals(), 2);
        QCOMPARE(escala->value(), 1.23);
        render->setCurrentIndex(render->findData("personalizada"));
        QVERIFY(escala->isEnabled());
        auto *activarRender = dialogo->findChild<QCheckBox *>("ventana.render_configurada");
        activarRender->setChecked(true);
        QCOMPARE(activa->text(), "Resolución al iniciar · personalizada");
        activarRender->setChecked(false);
        render->setCurrentIndex(render->findData("720p"));
        QCOMPARE(activa->text(), "Resolución al iniciar · Automática");
        auto *gpu = dialogo->findChild<QComboBox *>("gpu.dispositivo");
        QCOMPARE(gpu->currentData().toString(), "GPU anterior");
        QCOMPARE(gpu->currentText(), "GPU anterior (valor guardado)");
        QVERIFY(gpu->findData("GPU detectada") >= 0);
        QCOMPARE(dialogo->findChild<QSpinBox *>("juego.memoria_mb")->text(), "Automático (3906)");
        auto *limite = dialogo->findChild<QSpinBox *>("gpu.limite_mb");
        QCOMPARE(limite->text(), "Automático");   // la GPU guardada no está en el equipo
        gpu->setCurrentIndex(gpu->findData("GPU detectada"));
        QCOMPARE(limite->text(), "Automático (6144)");
        QCOMPARE(limite->value(), 2600);
        gpu->setCurrentIndex(gpu->findData("auto"));
        QCOMPARE(limite->text(), "Automático (2600)");
        limite->selectAll();
        QTest::keyClicks(limite, "4000");
        limite->interpretText();   // lo que hace al perder el foco
        QCOMPARE(limite->text(), "4000");
        dialogo->findChild<QPushButton *>("gpu.limite_mb.restablecer")->click();
        QCOMPARE(limite->text(), "Automático (2600)");
        gpu->setCurrentIndex(gpu->findData("GPU anterior"));
        QCOMPARE(dialogo->findChild<QComboBox *>("juego.idioma")->currentText(), "xx_YY (valor guardado)");

        auto *nueva = dialogo->findChild<QCheckBox *>("interfaz.opcion_nueva");
        QVERIFY(nueva);
        tabs->setCurrentIndex(7);
        nueva->setChecked(true);

        tabs->setCurrentIndex(5);
        auto *especial = dialogo->findChild<QPushButton *>("teclas.a_pie.especial");
        auto *aviso = dialogo->findChild<QLabel *>("teclas.a_pie.especial.aviso");
        QVERIFY(especial && aviso);
        QCOMPARE(especial->accessibleName(), "Segundo botón");
        asignar(especial, Qt::Key_S);
        QCOMPARE(especial->text(), "S");
        QVERIFY(aviso->text().isEmpty());   // S se usa solo en otro contexto.
        asignar(especial, Qt::Key_W);
        QCOMPARE(especial->text(), "W");
        QVERIFY(aviso->isVisible());
        QVERIFY(aviso->text().contains("Adelante"));

        auto *disparar = dialogo->findChild<QPushButton *>("teclas.a_pie.disparar");
        QCOMPARE(disparar->text(), "Clic izquierdo · Espacio");
        QTimer::singleShot(0, disparar, [] {
            auto *editor = QApplication::activeModalWidget();
            auto *asignaciones = editor->findChild<QListWidget *>("asignaciones");
            const auto capturar = [editor](const char *boton, bool cancelar) {
                QTimer::singleShot(0, editor, [cancelar] {
                    auto *captura = QApplication::activeModalWidget();
                    if (cancelar)
                        captura->findChild<QPushButton *>("cancelarCaptura")->click();
                    else
                        QTest::keyClick(captura->findChild<QLabel *>("capturaTecla"), Qt::Key_Escape);
                });
                editor->findChild<QPushButton *>(boton)->click();
            };
            capturar("cambiarAsignacion", true);
            QCOMPARE(asignaciones->item(0)->text(), "Clic izquierdo");
            capturar("anadirAsignacion", false);
            QCOMPARE(asignaciones->count(), 3);
            QCOMPARE(asignaciones->item(2)->text(), "Escape");
            asignaciones->setCurrentRow(1);
            editor->findChild<QPushButton *>("quitarAsignacion")->click();
            editor->findChild<QPushButton *>("aceptarAsignaciones")->click();
        });
        disparar->click();
        QCOMPARE(disparar->text(), "Clic izquierdo · Escape");
        auto *mando = dialogo->findChild<QPushButton *>("mando.a_pie.adelante");
        QCOMPARE(mando->text(), "Stick izquierdo arriba · RB");
        QCOMPARE(mando->width(), disparar->width());
        QTimer::singleShot(0, dialogo, [] {
            if (auto *pregunta = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                pregunta->button(QMessageBox::No)->click();
        });
        QVERIFY(!dialogo->close());
        QVERIFY(dialogo->isVisible());

        qputenv("PB3_PRUEBA_MODO", "conflicto");
        guardar->click();
        QTRY_VERIFY(guardar->isEnabled());
        QVERIFY(dialogo->findChild<QLabel *>("estadoConfig")->text().contains("cambió fuera"));
        QCOMPARE(especial->text(), "W");
        qunsetenv("PB3_PRUEBA_MODO");
        guardar->click();
        QTRY_COMPARE(dialogo->findChild<QLabel *>("estadoConfig")->text(), "Configuración guardada.");
        QVERIFY(!guardar->isEnabled());
        QFile peticion(home->filePath("cambios"));
        QVERIFY(peticion.open(QIODevice::ReadOnly));
        const auto cambios = QJsonDocument::fromJson(peticion.readAll()).object();
        QCOMPARE(cambios.size(), 4);
        QCOMPARE(cambios.value("ventana.resolucion_render").toString(), "720p");
        QCOMPARE(dialogo->findChild<QLabel *>("renderActiva")->text(),
                 "Resolución al iniciar · Automática");
        QCOMPARE(cambios.value("interfaz.opcion_nueva"), QJsonValue(true));
        QCOMPARE(cambios.value("teclas.a_pie.especial"), QJsonValue(QJsonArray{"W"}));
        QCOMPARE(cambios.value("teclas.a_pie.disparar"), QJsonValue(QJsonArray{"Mouse Left", "Escape"}));
    }

    void memoriaAutomaticaEnIngles()
    {
        Ventana ventana(comando(), {}, false);
        ventana.show();
        ventana.findChild<QPushButton *>("abrirConfiguracion")->click();
        auto *dialogo = ventana.findChild<Configuracion *>();
        QTRY_VERIFY(dialogo->findChild<QSpinBox *>("gpu.limite_mb"));
        auto *gpu = dialogo->findChild<QComboBox *>("gpu.dispositivo");
        gpu->setCurrentIndex(gpu->findData("GPU detectada"));
        QCOMPARE(dialogo->findChild<QSpinBox *>("juego.memoria_mb")->text(), "Automatic (3906)");
        QCOMPARE(dialogo->findChild<QSpinBox *>("gpu.limite_mb")->text(), "Automatic (6144)");
        gpu->setCurrentIndex(gpu->findData("GPU anterior"));   // sin cambios pendientes, cerrar no pregunta
        QVERIFY(dialogo->close());
    }

    void configuracionMotorReal()
    {
        const auto motor = qEnvironmentVariable("PB3_PRUEBA_CONFIG_MOTOR");
        if (motor.isEmpty())
            QSKIP("Motor real opcional; requiere el port empaquetado.");
        const QDir config(home->filePath("data"));
        QVERIFY(config.mkpath("payback3/juego/F7"));
        for (const auto &nombre : {"CONFIG", "DATA", "CACHE", "STATE"})
            qputenv(QByteArray("XDG_") + nombre + "_HOME", home->filePath(QByteArray(nombre).toLower()).toUtf8());
        const auto ruta = config.filePath("payback3/juego/F7/port.toml");
        QVERIFY(QFile::copy(qEnvironmentVariable("PB3_PRUEBA_PORT_TOML"), ruta));

        Ventana ventana({motor, {}}, {}, true);
        ventana.show();
        ventana.findChild<QComboBox *>("tema")->setCurrentIndex(1);
        ventana.findChild<QPushButton *>("abrirConfiguracion")->click();
        auto *dialogo = ventana.findChild<Configuracion *>();
        QVERIFY(dialogo);
        auto *guardar = dialogo->findChild<QPushButton *>("guardarConfig");
        QTRY_VERIFY(dialogo->findChild<QComboBox *>("ventana.resolucion_render"));
        QVERIFY(!guardar->isEnabled());
        QFile original(qEnvironmentVariable("PB3_PRUEBA_PORT_TOML")), copia(ruta);
        QVERIFY(original.open(QIODevice::ReadOnly));
        QVERIFY(copia.open(QIODevice::ReadOnly));
        QCOMPARE(copia.readAll(), original.readAll());
        copia.close();
        QVERIFY(!QFile::exists(ruta + ".bak"));

        auto *tabs = dialogo->findChild<QTabWidget *>("pestanasConfig");
        tabs->setCurrentIndex(0);
        auto *render = dialogo->findChild<QComboBox *>("ventana.resolucion_render");
        QCOMPARE(render->count(), 10);
        render->setCurrentIndex(render->findData("540p"));
        dialogo->findChild<QComboBox *>("ventana.modo")->setCurrentIndex(
            dialogo->findChild<QComboBox *>("ventana.modo")->findData("ventana"));
        dialogo->findChild<QSpinBox *>("ventana.ancho")->setValue(1040);
        tabs->setCurrentIndex(4);
        auto *raton = dialogo->findChild<QCheckBox *>("raton.invertir_y");
        raton->setChecked(!raton->isChecked());
        tabs->setCurrentIndex(5);
        asignar(dialogo->findChild<QPushButton *>("teclas.a_pie.especial"), Qt::Key_J);
        guardar->click();
        QTRY_COMPARE(dialogo->findChild<QLabel *>("estadoConfig")->text(), "Configuración guardada.");
        QVERIFY(!guardar->isEnabled());
        QFile respaldo(ruta + ".bak");
        QVERIFY(respaldo.open(QIODevice::ReadOnly));
        QVERIFY(original.seek(0));
        QCOMPARE(respaldo.readAll(), original.readAll());
        const auto salida = qEnvironmentVariable("PB3_PRUEBA_CONFIG_GUARDADA");
        if (!salida.isEmpty())
            QVERIFY(QFile::copy(ruta, salida));
    }

    void mantenimientoMotorReal()
    {
        const auto motor = qEnvironmentVariable("PB3_PRUEBA_CONFIG_MOTOR");
        if (motor.isEmpty())
            QSKIP("La prueba requiere el motor empaquetado.");
        for (const auto &nombre : {"CONFIG", "DATA", "CACHE", "STATE"})
            qputenv(QByteArray("XDG_") + nombre + "_HOME", home->filePath(QByteArray(nombre).toLower()).toUtf8());

        const auto cache = home->filePath("cache/payback3/bc7");
        QVERIFY(QDir().mkpath(cache));
        QFile fichero(cache + "/entrada");
        QVERIFY(fichero.open(QIODevice::WriteOnly));
        QCOMPARE(fichero.write(QByteArray(8192, 'x')), 8192);
        fichero.close();

        Ventana ventana({motor, {}}, {}, true);
        ventana.show();
        ventana.findChild<QComboBox *>("tema")->setCurrentIndex(1);
        ventana.findChild<QPushButton *>("abrirMantenimiento")->click();
        auto *dialogo = ventana.findChild<Mantenimiento *>();
        QVERIFY(dialogo);
        auto *estado = dialogo->findChild<QLabel *>("estadoMantenimiento");
        QTRY_COMPARE(estado->text(), "Todavía no hay respaldos.");
        auto *restaurar = dialogo->findChild<QPushButton *>("restaurarPartidas");
        QVERIFY(!restaurar->isEnabled());
        dialogo->findChild<QPushButton *>("respaldarPartidas")->click();
        auto *respaldos = dialogo->findChild<QComboBox *>("respaldos");
        QTRY_COMPARE(respaldos->count(), 1);
        respaldos->setCurrentIndex(0);
        QVERIFY(restaurar->isEnabled());
        QDesktopServices::setUrlHandler("file", this, "recibirCarpeta");
        dialogo->findChild<QPushButton *>("carpeta-partidas")->click();
        QTRY_COMPARE(carpetaRegistro, QUrl::fromLocalFile(home->filePath("data/payback3/partidas")));
        dialogo->findChild<QPushButton *>("copiarDiagnostico")->click();
        QTRY_COMPARE(estado->text(), "Diagnóstico copiado.");
        QVERIFY(QApplication::clipboard()->text().startsWith("Payback 3 UP"));
        QVERIFY(!QApplication::clipboard()->text().contains(home->path()));
        const auto capturas = qEnvironmentVariable("PB3_PRUEBA_CAPTURAS");
        if (!capturas.isEmpty())
            QVERIFY(dialogo->grab().save(QDir(capturas).filePath("mantenimiento.png")));

        auto *limpiar = dialogo->findChild<QPushButton *>("limpiarCache");
        const auto responder = [&](QMessageBox::StandardButton respuesta) {
            QTimer espera;
            connect(&espera, &QTimer::timeout, this, [&] {
                if (auto *cuadro = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                    QVERIFY(cuadro->text().contains("8.0") || cuadro->text().contains("8,0"));
                    QVERIFY(cuadro->text().contains("/bc7"));
                    if (respuesta == QMessageBox::Cancel && !capturas.isEmpty())
                        QVERIFY(cuadro->grab().save(QDir(capturas).filePath("limpieza-confirmacion.png")));
                    cuadro->button(respuesta)->click();
                    espera.stop();
                }
            });
            espera.start(20);
            limpiar->click();
            QTRY_VERIFY(!espera.isActive());
            QTRY_VERIFY(limpiar->isEnabled());
        };
        responder(QMessageBox::Cancel);
        QVERIFY(QFile::exists(fichero.fileName()));
        responder(QMessageBox::Yes);
        QCOMPARE(estado->text(), "Cachés limpiadas.");
        QVERIFY(!QFile::exists(fichero.fileName()));
    }

    void accesosMotorReal()
    {
        const auto motor = qEnvironmentVariable("PB3_PRUEBA_CONFIG_MOTOR");
        if (motor.isEmpty())
            QSKIP("La prueba requiere el motor empaquetado.");
        for (const auto &nombre : {"CONFIG", "DATA", "CACHE", "STATE"})
            qputenv(QByteArray("XDG_") + nombre + "_HOME", home->filePath(QByteArray(nombre).toLower()).toUtf8());

        Accesos dialogo({motor, {}}, true, nullptr);
        dialogo.setAttribute(Qt::WA_DeleteOnClose, false);
        dialogo.show();
        dialogo.consultar();
        auto *crear = dialogo.findChild<QPushButton *>("crearAcceso-menu");
        auto *quitar = dialogo.findChild<QPushButton *>("quitarAcceso-menu");
        QTRY_VERIFY(crear->isEnabled());
        QVERIFY(!quitar->isEnabled());
        crear->click();
        QTRY_VERIFY(quitar->isEnabled());
        const auto ruta = home->filePath("data/applications/payback3-up.desktop");
        QVERIFY(QFile::exists(ruta));
        QVERIFY(QFile::setPermissions(ruta, QFile::ReadOwner | QFile::WriteOwner));
        dialogo.consultar();
        QTRY_COMPARE(crear->text(), "Reparar");
        const auto capturas = qEnvironmentVariable("PB3_PRUEBA_CAPTURAS");
        if (!capturas.isEmpty())
            QVERIFY(dialogo.grab().save(QDir(capturas).filePath("accesos-directos.png")));
        crear->click();
        QTRY_VERIFY(quitar->isEnabled());
        QCOMPARE(crear->text(), "Crear");
        quitar->click();
        QTRY_VERIFY(crear->isEnabled());
        QVERIFY(!QFile::exists(ruta));
        dialogo.hide();
    }

    void radioInterfaz()
    {
        qputenv("PB3_PRUEBA_MODO", "radio");
        qputenv("PB3_PRUEBA_RADIO_LENTA", "1");
        Ventana ventana(comando(), {}, true);
        ventana.show();
        ventana.findChild<QPushButton *>("abrirConfiguracion")->click();
        auto *dialogo = ventana.findChild<Configuracion *>();
        auto *tabs = dialogo->findChild<QTabWidget *>("pestanasConfig");
        QTRY_COMPARE(tabs->count(), 9);
        tabs->setCurrentIndex(8);
        auto *estado = dialogo->findChild<QLabel *>("estadoRadio");
        auto *cancelar = dialogo->findChild<QPushButton *>("cancelarRadio");
        QTRY_VERIFY(cancelar->isVisible());
        auto *guardar = dialogo->findChild<QPushButton *>("guardarConfig");
        auto *volumen = dialogo->findChild<QCheckBox *>("radio.volumen");
        volumen->setChecked(false);
        QVERIFY(guardar->isEnabled());
        cancelar->click();
        QCOMPARE(estado->text(), "Análisis cancelado");
        QVERIFY(dialogo->findChild<QLabel *>("avisoListasRadio")->isVisible());
        QVERIFY(!dialogo->findChild<QPushButton *>("anadirEstacion")->isEnabled());
        QTimer::singleShot(0, dialogo, [] {
            if (auto *pregunta = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                pregunta->button(QMessageBox::No)->click();
        });
        guardar->click();
        QVERIFY(!QFile::exists(home->filePath("cambios")));
        qunsetenv("PB3_PRUEBA_RADIO_LENTA");
        dialogo->findChild<QPushButton *>("alinearRadio")->click();
        QVERIFY(!dialogo->findChild<QLabel *>("avisoListasRadio")->isVisible());
        auto *tabla = dialogo->findChild<QTreeWidget *>("estacionesRadio");
        QCOMPARE(tabla->topLevelItem(0)->text(0), "Mi música");
        dialogo->findChild<QPushButton *>("bajarEstacion")->click();
        QCOMPARE(tabla->topLevelItem(0)->text(1), "Ñandú");
        QTRY_COMPARE(tabla->topLevelItem(0)->text(3), "Mínimo 5");
        guardar->click();
        QTRY_COMPARE(dialogo->findChild<QLabel *>("estadoConfig")->text(), "Configuración guardada.");
        QFile peticion(home->filePath("cambios"));
        QVERIFY(peticion.open(QIODevice::ReadOnly));
        const auto cambios = QJsonDocument::fromJson(peticion.readAll()).object();
        QCOMPARE(cambios.value("radio.carpetas_estaciones"), QJsonValue(QJsonArray{"Ñandú", "Música"}));
        QCOMPARE(cambios.value("radio.nombres_estaciones"), QJsonValue(QJsonArray{"", "Mi música"}));
    }

    void radioMotorReal()
    {
        const auto motor = qEnvironmentVariable("PB3_PRUEBA_CONFIG_MOTOR");
        const QDir biblioteca(qEnvironmentVariable("PB3_PRUEBA_BIBLIOTECA"));
        const QDir casos(qEnvironmentVariable("PB3_PRUEBA_CASOS"));
        if (motor.isEmpty() || !qEnvironmentVariableIsSet("PB3_PRUEBA_BIBLIOTECA") ||
            !qEnvironmentVariableIsSet("PB3_PRUEBA_CASOS"))
            QSKIP("La prueba necesita el motor empaquetado y las dos bibliotecas de prueba.");
        for (const auto &nombre : {"CONFIG", "DATA", "CACHE", "STATE"})
            qputenv(QByteArray("XDG_") + nombre + "_HOME", home->filePath(QByteArray(nombre).toLower()).toUtf8());

        const auto rutaConfig = home->filePath("data/payback3/juego/F7/port.toml");
        QVERIFY(QDir().mkpath(QFileInfo(rutaConfig).path()));
        QVERIFY(QFile::copy(qEnvironmentVariable("PB3_PRUEBA_PORT_TOML"), rutaConfig));
        const auto borrada = home->filePath("Carpeta borrada");
        QVERIFY(QDir().mkpath(borrada));
        const auto captura = qEnvironmentVariable("PB3_PRUEBA_CAPTURAS");
        for (const bool es : {true, false}) {
            Ventana ventana({motor, {}}, {}, es);
            ventana.show();
            ventana.arrancar();
            ventana.findChild<QComboBox *>("tema")->setCurrentIndex(1);
            ventana.findChild<QComboBox *>("idioma")->setCurrentIndex(es ? 1 : 2);
            auto *abrir = ventana.findChild<QPushButton *>("abrirConfiguracion");
            QTRY_VERIFY(abrir->isEnabled());
            const auto carpetaCapturas = QDir(captura).filePath(es ? "es" : "en");
            if (!captura.isEmpty()) {
                QVERIFY(QDir().mkpath(carpetaCapturas));
                QVERIFY(ventana.grab().save(QDir(carpetaCapturas).filePath("principal.png")));
            }
            abrir->click();
            auto *dialogo = ventana.findChild<Configuracion *>();
            auto *tabs = dialogo->findChild<QTabWidget *>("pestanasConfig");
            QTRY_COMPARE(tabs->count(), 9);
            dialogo->resize(900, 760);
            tabs->setCurrentIndex(8);
            auto *grupos = dialogo->findChild<QTabWidget *>("gruposRadio");
            auto *fuente = dialogo->findChild<QComboBox *>("radio.fuente");
            auto *tabla = dialogo->findChild<QTreeWidget *>("estacionesRadio");
            if (es) {
                fuente->setCurrentIndex(fuente->findData("local"));
                QCOMPARE(grupos->currentIndex(), 0);
                elegirCarpeta(dialogo->findChild<QPushButton *>("elegirCarpetaLocal"), biblioteca.absolutePath());
                QCOMPARE(dialogo->findChild<QLineEdit *>("radio.carpeta")->text(), biblioteca.absolutePath());
                auto *estado = dialogo->findChild<QLabel *>("estadoRadio");
                QTRY_VERIFY(estado->text().contains("canciones válidas"));
                const auto cantidad = [&](const QString &texto) { return dialogo->locale().toInt(texto.section(' ', 0, 0)); };
                const int total = cantidad(estado->text());
                auto *recursiva = dialogo->findChild<QCheckBox *>("radio.incluir_subcarpetas");
                recursiva->setChecked(false);
                QTRY_VERIFY(estado->text().contains("canciones válidas") && cantidad(estado->text()) < total);
                recursiva->setChecked(true);
                fuente->setCurrentIndex(fuente->findData("estaciones"));
                QCOMPARE(grupos->currentIndex(), 1);
                auto *quitar = dialogo->findChild<QPushButton *>("quitarEstacion");
                while (tabla->topLevelItemCount() && quitar->isEnabled())
                    quitar->click();
                QCOMPARE(tabla->topLevelItemCount(), 0);
                auto *anadir = dialogo->findChild<QPushButton *>("anadirEstacion");
                for (const auto &ruta : {biblioteca.filePath("Metallica FM"), casos.filePath("Ñandú y café"),
                                         casos.filePath("Con errores"), biblioteca.filePath("Muy corta"), borrada})
                    elegirCarpeta(anadir, ruta);
                QCOMPARE(tabla->topLevelItemCount(), 5);
                QCOMPARE(tabla->topLevelItem(1)->text(0), "Ñandú y café");
                tabla->setCurrentItem(tabla->topLevelItem(1));
                auto *renombrar = dialogo->findChild<QPushButton *>("renombrarEstacion");
                QTimer::singleShot(0, renombrar, [] {
                    if (auto *nombre = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
                        nombre->setTextValue("Ñandú FM");
                        nombre->accept();
                    }
                });
                renombrar->click();
                dialogo->findChild<QPushButton *>("subirEstacion")->click();
                QCOMPARE(tabla->topLevelItem(0)->text(0), "Ñandú FM");
                QCOMPARE(tabla->topLevelItem(0)->text(1), QDir::toNativeSeparators(casos.filePath("Ñandú y café")));
                QVERIFY(QDir().rmdir(borrada));
                auto *guardar = dialogo->findChild<QPushButton *>("guardarConfig");
                guardar->click();
                QTRY_COMPARE(dialogo->findChild<QLabel *>("estadoConfig")->text(), "Configuración guardada.");
                tabla = dialogo->findChild<QTreeWidget *>("estacionesRadio");
                const auto salida = qEnvironmentVariable("PB3_PRUEBA_RADIO_GUARDADA");
                if (!salida.isEmpty())
                    QVERIFY(QFile::copy(rutaConfig, salida));
            }
            QCOMPARE(tabla->topLevelItemCount(), 5);
            QTRY_COMPARE(tabla->topLevelItem(0)->text(2), "5");
            QCOMPARE(tabla->topLevelItem(1)->text(0), "Metallica FM");
            QCOMPARE(tabla->topLevelItem(3)->text(3), es ? "Mínimo 5" : "At least 5 required");
            QCOMPARE(tabla->topLevelItem(4)->text(3), es ? "Carpeta no disponible" : "Folder unavailable");
            tabla->setCurrentItem(tabla->topLevelItem(2));
            auto *rechazos = dialogo->findChild<QListView *>("rechazosRadio");
            QVERIFY(rechazos->model()->rowCount() >= 4);
            if (!captura.isEmpty()) {
                for (auto [indice, fichero] : {std::pair{0, "ventana"}, {5, "teclado"}, {6, "mando"}, {8, "radio"}}) {
                    tabs->setCurrentIndex(indice);
                    QApplication::processEvents();
                    QVERIFY(dialogo->grab().save(QDir(carpetaCapturas).filePath(QString(fichero) + ".png")));
                }
            }
            dialogo->reject();
        }
    }

private:
    void elegirCarpeta(QPushButton *boton, const QString &ruta)
    {
        boton->click();
        auto selectores = boton->window()->findChildren<QFileDialog *>();
        auto encontrado = std::ranges::find_if(selectores, [](auto *selector) { return selector->isVisible(); });
        QVERIFY(encontrado != selectores.end());
        QPointer<QFileDialog> selector(*encontrado);
        selector->setDirectory(QFileInfo(ruta).absolutePath());
        selector->selectFile(ruta);
        QVERIFY(QMetaObject::invokeMethod(selector, "accept"));
        QTRY_VERIFY(!selector || !selector->isVisible());
    }

    void asignar(QPushButton *especial, Qt::Key tecla)
    {
        QTimer::singleShot(0, especial, [tecla] {
            auto *dialogo = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            auto *editar = dialogo ? dialogo->findChild<QPushButton *>("cambiarAsignacion") : nullptr;
            if (!editar) {
                if (dialogo) dialogo->reject();
                QFAIL("Falta el selector de asignaciones.");
            }
            QTimer::singleShot(0, dialogo, [tecla] {
                auto *captura = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                auto *area = captura ? captura->findChild<QLabel *>("capturaTecla") : nullptr;
                if (!area) {
                    if (captura) captura->reject();
                    QFAIL("Falta la captura de teclas.");
                }
                QTest::keyClick(area, tecla);
                if (captura->isVisible()) captura->reject();
            });
            editar->click();
            dialogo->findChild<QPushButton *>("aceptarAsignaciones")->click();
        });
        especial->click();
    }

    std::unique_ptr<QTemporaryDir> home;
    QUrl carpetaRegistro;
};

QTEST_MAIN(PruebaVentana)
#include "prueba_ventana.moc"
