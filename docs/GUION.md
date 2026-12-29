# Guion de entrada (`PB3_INPUT_PLAY`, `PB3_INPUT_REC`)

Una línea por evento: `SEGUNDOS EVENTO ARGUMENTOS`. `#` empieza un comentario. El tiempo se cuenta desde el primer
frame o desde el último `espera` cumplido, así que un guion no depende de lo que tarde la carga.

| Evento | Qué hace |
|---|---|
| `toque abajo\|mueve\|arriba DEDO X Y` | Puntero sobre un menú; X e Y de 0 a 1 (fracción de la ventana). `mueve` sin haber pulsado es pasar por encima. En vez de X e Y, `@ACCIÓN` es el centro del botón del HUD de esa acción (`@entrar`, `@asiento`...) tal como se dibujó la última vez, y `@minimapa`, el del minimapa |
| `tecla abajo\|arriba NOMBRE` | Tecla física, con los nombres de SDL (`W`, `Left Ctrl`); pasa por el mapa de `port.toml`. También `Mouse Left`, `Mouse Right`, `Wheel Up`... |
| `boton abajo\|arriba NOMBRE` | Botón del mando (`a`, `start`, `leftshoulder`...) |
| `eje NOMBRE V` | Eje del mando, de -1 a 1 (`leftx`, `righttrigger`...) |
| `raton DX DY` | Mueve el ratón capturado (gira la cámara), en puntos |
| `texto ...` | Texto para el teclado del juego |
| `atras` | Botón Atrás de Android |
| `espera u8\|i32\|f32 DIR OP VALOR S` | Espera a que una variable del juego cumpla `==`, `!=`, `>` o `<`. `DIR` es un nombre de `[datos]` en `targets/<versión>.toml` (`kMenu`, `kRunning`...), que vale en cualquier versión, o una posición en el `.so`, en hexadecimal. Si pasan S segundos, cierra el juego con un error |
| `foto NOMBRE` | Guarda `OUT/foto_NOMBRE.png` |
| `marca NOMBRE` | Apunta frame y milisegundos en `OUT/marcas.tsv`, para medir un tramo |
| `foco si\|no` | Simula ganar o perder el foco de la ventana |
| `lee u8\|i32\|f32 DIR...`, `hud` | Imprimen variables del juego, o los controles que hay en pantalla y la munición de los 12 huecos |
| `pon DIR VALOR` | Escribe un `i32` en la memoria del juego (solo para provocar situaciones en pruebas) |
| `interfaz hud\|ayuda\|minimapa\|minimo VALOR` | Cambia en marcha los tamaños (en %) y el HUD mínimo (0 o 1) de `[interfaz]` |
| `render normal\|configurada` | Pide el mismo cambio que Opciones > Gráficos, también durante una partida o en modo Foto |
| `menu`, `textos` | Vuelcan la tabla del menú abierto (a stderr) y todas las frases del juego (a `OUT/textos.tsv`) |
| `fin` | Cierra el juego en orden |

Una línea mal escrita cierra el juego: un guion roto no debe dar una medida.

- **Reproducir:** `scripts/m4_run.sh SALIDA 400 PB3_INPUT_PLAY=scripts/guiones/mision1.txt`.
- **Grabar:** `PB3_INPUT_REC=archivo` apunta lo que se haga con ratón, teclado y mando, en segundos desde el primer frame. Al
  grabar no hay `espera`: si la carga tarda distinto, hay que añadirlos a mano. Con un guion a la vez, lo vuelve a grabar.
- **En vivo:** si `PB3_INPUT_PLAY` es una FIFO (`mkfifo`), cada línea se ejecuta al llegar.

`scripts/guiones/mision1.txt` va del menú a la primera misión de la campaña y juega un minuto. `guardar.txt`
cambia un ajuste, pierde el foco y cierra; `cargar.txt` (con `PB3_KEEP=1`, que conserva los datos de la prueba) comprueba
que la partida, el ajuste y los árboles siguen ahí. `avisos.txt` comprueba que el aviso de la tienda no sale y que los demás avisos
responden al mando y al teclado: ha ido bien si `stderr.txt` acaba con la marca `avisos_bien`. Los guiones no contienen datos del juego.

Con la ventana oculta, Niri baja el refresco a 1 fps: `PB3_PRESENT=mailbox` lo evita en las pruebas.
