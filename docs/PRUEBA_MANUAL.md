# Prueba manual (M8 0b; sección 6 desde pre-M9)

Lo que las pruebas con guion no pueden comprobar, porque el guion mete los eventos por dentro y se salta el sistema real
(ratón capturado por el sistema de ventanas, teclado físico, mando físico). Hazla con el juego abierto como lo abriría
cualquiera: `payback3-up` (o desde el menú de aplicaciones), sin variables de prueba.

Cómo apuntar el resultado: copia la tabla del final en `$ANALYSIS/evidencia/<hito>/prueba_manual.md`, pon la fecha,
la versión (`payback3-up --version`) y en cada fila **bien**, **mal** (y qué pasó) o **no probado** (y por qué). Si algo sale
mal, adjunta `payback3-up --diagnostico` (lleva el final del último registro).

## 1. Captura real del ratón

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 1.1 | Empieza una misión a pie. Mueve el ratón hacia los lados sin parar durante 10 s. | La cámara gira todo lo que quieras sin que el puntero llegue al borde ni salga de la ventana; el puntero no se ve. |
| 1.2 | En la misma misión pulsa Esc. | Se abre la pausa, el puntero aparece y está libre (puedes sacarlo de la ventana). |
| 1.3 | Vuelve al juego con el botón de seguir (con el ratón). | El puntero desaparece y la cámara vuelve a seguir al ratón. |
| 1.4 | En la misión pulsa Alt+Tab (o Super) para ir a otra ventana y vuelve con un clic en el juego. | Al irte, el ratón queda libre para la otra ventana; al volver, el juego vuelve a capturarlo sin saltos grandes de cámara. |
| 1.5 | Sube a un coche y conduce. Luego a una aeronave si la misión la tiene. | En el coche el ratón no hace girar el volante (dirige la cámara o nada); en la aeronave apunta. |

## 2. Teclas cambiadas desde el menú

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 2.1 | Ve a Opciones > Controles > Teclado y ratón > A pie. Cambia "disparar" a F y "saltar" a J. Confirma los cambios. | El aviso muestra las asignaciones que se quitarán. Tras confirmar, el menú muestra F y J. |
| 2.2 | Juega una misión a pie: pulsa F y J. | F dispara y J salta; el clic izquierdo y la barra espaciadora ya no lo hacen. |
| 2.3 | Cierra el juego del todo y vuelve a abrirlo. | Las teclas siguen siendo F y J (se guardaron en `F7/port.toml`). |
| 2.4 | En Opciones > Controles, elige restaurar los valores por defecto y confirma. | Funcionan otra vez las de antes. |
| 2.5 | Asigna Espacio a Frenar en Vehículo terrestre. Consulta F1 a pie, en un vehículo terrestre y en una aeronave. | Espacio figura en Saltar, Frenar o Subir según el contexto. |
| 2.6 | Entra en el vehículo con Espacio sostenido. Suelta y vuelve a pulsar Espacio. Sal del vehículo sin soltarlo. | El pedal queda libre al entrar. Al volver a pulsar se aplica el freno. Al salir, la tecla no provoca otro salto hasta pulsarla de nuevo. |

## 3. Mando real

Si no tienes mando, marca toda la sección como **no probado (sin mando)**.

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 3.1 | Conecta el mando (USB o Bluetooth) con el juego ya abierto. | El juego lo reconoce sin reiniciar: los menús responden a la cruceta/stick y a la A. |
| 3.2 | En una misión: sticks, gatillos, A/B/X/Y. | Moverse, cámara, disparar, saltar, cambiar de arma, según el esquema del menú de controles. |
| 3.3 | Al empezar un evento sale el panel "How to play". Pulsa A dos veces. | La primera pulsación termina de escribir el texto y la segunda cierra el panel y empieza el evento. Con Enter igual. |
| 3.4 | Desconecta el mando en mitad de una misión. | El juego no se cierra; el teclado sigue funcionando. |

## 4. Panel de intercambio de munición con el ratón

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 4.1 | En una misión con armas, abre el panel de intercambio de munición (desde la tienda de armas o el botón del HUD que lo abre). | El panel se ve entero y el puntero está libre. |
| 4.2 | Arrastra con el ratón los controles del panel y pulsa los botones de cambiar. | Cada clic hace una sola cosa (no dobles); la munición cambia lo que dice el panel. |
| 4.3 | Cierra el panel. | Vuelves al juego y el ratón vuelve a estar capturado (como en 1.3). |

## 5. Deslizadores de la interfaz

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 5.1 | Menú > Opciones: mueve con el ratón los deslizadores del juego (volumen, sensibilidad del ratón...) arrastrando y con clics sueltos. | El valor sigue al ratón; al soltar se queda; el sonido cambia en el momento. |
| 5.2 | Lo mismo con el teclado (flechas) y, si hay, con el mando. | El deslizador elegido se mueve paso a paso. |
| 5.3 | Opciones > Controles: tamaño del HUD, de la ayuda (F1) y del minimapa, y "HUD mínimo". Ponlos al mínimo y al máximo, con el ratón arrastrando y con clics. | El HUD, la ayuda y el minimapa cambian de tamaño en una misión; al cerrar y abrir el juego se mantienen. |
| 5.4 | Pulsa F1 en una misión. | Sale la ayuda de teclas con el tamaño elegido; F1 otra vez la quita. |
| 5.5 | En una zona donde aparezca el indicador de aire, míralo con el HUD a 20, 70, 100 y 250 %. | El indicador sigue visible y legible cuando cambia la escala y refleja el aire disponible. |

## 6. Paneles encima de la pausa y del juego (pre-M9)

Hazla en una partida (campaña o libre) con la pausa abierta (Esc). Los iconos de arriba a la izquierda de la pausa son, por
orden: monedas, chat, AIR DROP y munición. Se abren con el ratón (no tienen tecla). La rueda avanza `[raton] rueda` puntos
(40 por defecto, unos 80 píxeles a 720p).

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 6.1 | Abre AIR DROP. Sin mover el ratón de donde estaba, gira la rueda hacia abajo y hacia arriba. | La lista de vehículos baja y sube; RESUME sigue marcado a la derecha y el menú de la pausa no se mueve. |
| 6.2 | Pon el puntero sobre la lista y gira la rueda; luego ponlo fuera de la lista (sobre el mapa) y gírala. | Las dos veces se desplaza la lista; no se elige ningún vehículo. |
| 6.3 | Con la lista abierta, pulsa Abajo varias veces y luego Arriba. | Una fila queda marcada (más clara); la lista se desplaza para que la marcada se vea entera. La pausa no cambia de opción. |
| 6.4 | Pulsa Esc. | Se cierra solo la lista; la pausa sigue abierta. Otro Esc cierra la pausa. |
| 6.5 | Abre AIR DROP, marca un vehículo con las flechas y pulsa Enter. | La pausa se cierra y sale el holograma con el panel AIR DROP / CANCEL. Al lado de cada botón se ve su tecla (E y Esc). Alt (soltar el ratón) sale solo en la ayuda de F1. |
| 6.6 | Con el ratón capturado (sin pulsar Alt), pulsa Esc. | Se cancela: desaparecen el holograma y el panel, y **no** se abre la pausa. |
| 6.7 | Repite 6.5 y cancela con el clic derecho. | Igual que 6.6; el arma no apunta. |
| 6.8 | Repite 6.5, mueve el ratón hasta que el holograma esté en un sitio libre (AIR DROP activo) y pulsa E. Repite y pide con el clic izquierdo. | Se pide el vehículo (humo y aviso de llegada); con el clic izquierdo no se dispara. Si había un coche cerca, E no te sube a él. |
| 6.9 | Repite 6.5 y mantén Alt: haz clic en CANCEL con el puntero. | Funciona como antes (ratón libre). |
| 6.10 | Abre el icono de munición (BUY AMMO): rueda, flechas, Enter sobre un arma y Esc. | Igual que AIR DROP: la rueda desplaza, Enter compra la fila marcada (su munición sube) y Esc cierra solo la lista. |
| 6.11 | Abre el chat y pulsa Esc. | Se cierra el chat y la pausa sigue abierta. |
| 6.12 | Con mando: en la pausa abre AIR DROP con el ratón; cruceta, A, y en el panel de colocación B; luego A en un sitio libre. | Cruceta marca, A elige, B cancela sin abrir la pausa, A pide. En el panel se ven A y B en vez de E y Esc. |
| 6.13 | En una misión con un aliado, abre el intercambio de munición y pulsa Esc (o B). | Se cierra el panel; no se abre la pausa. |
| 6.14 | Alcanza el límite de vehículos solicitados y vuelve a abrir AIR DROP. Repite la selección con clic, flechas y Enter, y cruceta y A. Prueba Esc y B para cancelar. | Las opciones de retirar el más antiguo y de retirar todos reciben sus propias selecciones. Tras retirar vehículos vuelve a haber espacio para pedir otro. Cancelar conserva los vehículos y deja abierta la pausa. |

## 7. Solo el mapa (pausa)

En una partida, con la pausa abierta (Esc). El botón MAPA de la pausa lleva al lado su tecla (Tab; con mando, Y).

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 7.1 | Haz clic en el botón MAPA. Luego pulsa Tab. | Desaparecen el menú (RESUME…), los iconos, la hora y el contador; queda el mapa con una línea de controles abajo. Tab vuelve a la pausa. |
| 7.2 | Abre la lista AIR DROP y pulsa Tab; después Esc. | La lista se oculta y el mapa se puede mover; con Esc vuelve la pausa con la lista abierta y la misma opción marcada. |
| 7.3 | En el modo, mantén D, W, las flechas; arrastra con el clic izquierdo. | El mapa se mueve mientras se pulsa, a la misma velocidad en pantalla aunque cambie el zoom; al arrastrar, el mapa sigue al ratón. |
| 7.4 | Pon el puntero sobre un icono del mapa y gira la rueda con Ctrl; prueba Ctrl y + -, y + - del teclado numérico. | Acerca y aleja; con la rueda, el icono se queda bajo el puntero. Gira mucho: se para en el zoom máximo y en el mínimo del juego, y al girar al revés responde en seguida. |
| 7.5 | Haz clic corto en un icono; luego en un botón de su ficha (ruta). Mantén el clic en un sitio vacío. | Se abre su ficha y la ruta se marca; mantener deja un DROPPED PIN con su ficha. |
| 7.6 | Con mando: Y entra; stick izquierdo, gatillos, stick derecho; A corta en un icono y A mantenida; B. | Mueve, acerca (RT, stick arriba) y aleja (LT); A elige lo del centro y mantenida marca un destino; B vuelve. La línea de abajo cambia a los botones del mando. |
| 7.7 | Cambia en Opciones > Controles la tecla de "Solo mapa (pausa)" y el tamaño del HUD y de la ayuda. | El botón muestra la tecla nueva y cambia de tamaño con el HUD; la línea de controles, con la ayuda. F1 enseña la tecla nueva. |

## 8. Escala de render

Cierra el juego antes de cambiar `[ventana] escala_render` en `port.toml`. Para comparar, usa la misma escena y conserva `[interfaz]`.

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 8.1 | Compara `0.75` y `1.0` en una persecución. | A `0.75` la escena se renderiza con menos píxeles y el HUD conserva su nitidez. |
| 8.2 | Abre una ventana de 1366×768 con `1.4`. En la casa inicial revisa los bordes al mover la cámara. | El registro indica el tamaño de render, cerca de 1080p, y el de la ventana. La imagen ocupa toda la ventana. |
| 8.3 | Con `0.75` y `1.4`, cambia el tamaño de ventana, entra y sal de pantalla completa, minimiza y restaura. | La imagen vuelve a ocupar toda la ventana. Los clics físicos siguen acertando al HUD, al mapa y al menú tras cada cambio. |
| 8.4 | Prueba `2.0` con una ventana de 640×360 antes de aumentar el tamaño. | Si Vulkan rechaza las imágenes escaladas, el registro indica el motivo y el juego sigue con escala `1.0`. |
| 8.5 | Con `resolucion_render = "1080p"` y una ventana de 960×540, alterna **Resolución de render** en Opciones > Gráficos. Cierra y vuelve a abrir. | Alterna entre Normal y 1080p (1920x1080). Resolución (%) dice «Controlada por el port» con el preset activo. Se conserva la última elección y el preset en `port.toml`. |
| 8.6 | Con `PB3_VK_VALIDATION=1 PB3_VK_SYNC=1`, alterna varias veces con el comando `render` de los guiones en partida, pausa y modo Foto. Repite con un preset inferior al tamaño de la ventana. | La escena cambia de tamaño, la interfaz sigue respondiendo y la validación no registra errores nuevos. |
| 8.7 | En un perfil de pruebas, parte de Normal con un preset de 2160p y limita la VRAM con `PB3_VRAM_MB` (p. ej. 1100 a 960×540). Prueba a activarlo dos veces. | Se mantiene la resolución anterior, aparece un aviso de memoria y el registro explica el rechazo. |

## 9. Radio de usuario

Usa un perfil temporal para `HOME` y las cuatro rutas `XDG_*` de la guía de desarrollo. Genera los tonos fuera del árbol de git.
FFmpeg puede crear seis WAV de frecuencia distinta con este comando:

```sh
radio_prueba=$(mktemp -d)
for i in 1 2 3 4 5 6; do
  ffmpeg -v error -f lavfi -i "sine=frequency=$((400+100*i)):duration=3" \
    -metadata artist=Prueba -metadata "title=Tono $i" "$radio_prueba/0$i - Tono.wav"
done
```

- Configura esa carpeta como Música local. En el camión, comprueba los cambios con R y cruceta abajo, F1, apagar y encender, el punto al
  que vuelve al salir y al reiniciar, y los efectos del vehículo mientras suena un tono.
- Repite en modo Continuo. Sal del vehículo, pausa y cambia el foco con `pausa_sin_foco = false`. El tono debe callarse en los tres casos.
- Crea dos estaciones con al menos cinco tonos y una con tres. Comprueba el ciclo con radio apagada, el estado «3 de 5» y que, al volver a la
  primera estación, el punto de sintonía corresponda al tiempo transcurrido.
- En copias de prueba, añade una carpeta vacía, un enlace a un directorio padre y archivos con nombres largos y acentos. Borra o trunca una
  copia mientras el juego está abierto. Comprueba que las pistas ilegibles se saltan y que una estación con menos de cinco queda desactivada.
- Compara el tramo `conducir` a `a_pie` de `scripts/guiones/mision1.txt` contra `main` con la misma resolución, caché de texturas y modo de
  presentación. Cuenta los huecos de SDL con `PB3_AUDIO_REC=1` y usa `tools/py/frame_stats.py` con los tiempos de `marcas.tsv`. Se puede incorporar
  una carpeta temporal con muchos tonos durante la conducción para medir el siguiente indexado, delimitado por los mensajes `[radio]`.

## 10. Memoria automática con GPU dedicada

Hace falta un equipo con GPU dedicada y más de 8 GB de RAM. Deja `limite_mb = 2600` y `memoria_mb = 3906` en `port.toml`.

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 10.1 | Abre Configuración > GPU y mira el límite de memoria. En un equipo con dos GPU, cambia de dispositivo (Linux). | Dice «Automático (N)», con el 75 % de la VRAM de la GPU elegida, entre 2600 y 12288. Con la integrada, N es 2600. |
| 10.2 | Juega la primera misión y busca «límite de memoria de GPU automático» en el registro. | Nombra la GPU en uso y da el mismo N que la ventana. No aparece ninguna línea `TOPE`. |
| 10.3 | Escribe `limite_mb = 4000` y vuelve a jugar. | La ventana muestra 4000 y el registro ya no menciona el límite automático. |

## 11. Límite de 60 FPS

Hace falta un monitor de más de 60 Hz; 11.3 se hace también a 60 Hz. Ten a mano un cronómetro.

| # | Qué hacer | Qué debe pasar |
|---|-----------|----------------|
| 11.1 | Con el monitor a su frecuencia máxima, juega con la opción del juego en 60 y compara un minuto de un contador de misión con el cronómetro. | Coinciden. El juego no va acelerado. |
| 11.2 | Repite 11.1 con la opción del juego en 30. | Coinciden y se ve a 30 FPS. |
| 11.3 | Gira la cámara despacio durante un minuto en una zona tranquila. | El giro es uniforme, sin un tirón cada pocos segundos. |
| 11.4 | Con dos monitores de distinta frecuencia, pasa la ventana de uno a otro y repite 11.1 en cada uno. | Coinciden en los dos. |

## Tabla para apuntar

```
Fecha:            Versión (payback3-up --version):            GPU:
Mando (modelo o "ninguno"):

| #   | resultado | notas |
|-----|-----------|-------|
| 1.1 |           |       |
| 1.2 |           |       |
| 1.3 |           |       |
| 1.4 |           |       |
| 1.5 |           |       |
| 2.1 |           |       |
| 2.2 |           |       |
| 2.3 |           |       |
| 2.4 |           |       |
| 3.1 |           |       |
| 3.2 |           |       |
| 3.3 |           |       |
| 3.4 |           |       |
| 4.1 |           |       |
| 4.2 |           |       |
| 4.3 |           |       |
| 5.1 |           |       |
| 5.2 |           |       |
| 5.3 |           |       |
| 5.4 |           |       |
| 5.5 |           |       |
| 6.1 |           |       |
| 6.2 |           |       |
| 6.3 |           |       |
| 6.4 |           |       |
| 6.5 |           |       |
| 6.6 |           |       |
| 6.7 |           |       |
| 6.8 |           |       |
| 6.9 |           |       |
| 6.10|           |       |
| 6.11|           |       |
| 6.12|           |       |
| 6.13|           |       |
| 6.14|           |       |
| 7.1 |           |       |
| 7.2 |           |       |
| 7.3 |           |       |
| 7.4 |           |       |
| 7.5 |           |       |
| 7.6 |           |       |
| 7.7 |           |       |
| 8.1 |           |       |
| 8.2 |           |       |
| 8.3 |           |       |
| 8.4 |           |       |
| 10.1|           |       |
| 10.2|           |       |
| 10.3|           |       |
| 11.1|           |       |
| 11.2|           |       |
| 11.3|           |       |
| 11.4|           |       |
```
