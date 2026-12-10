# Resultados de las pruebas de estrés

## Qué se midió y cómo

El enunciado pregunta cuál es la máxima cantidad de conexiones simultáneas que soporta el servidor y cómo se degrada el *throughput*. Para responderlo escribimos un generador de carga propio en Go (`tools/loadgen`) y destinos de prueba (`tools/mocks`: un servidor de eco, un sumidero que descarta lo que recibe y una fuente que envía datos sin parar). El generador abre sesiones SOCKS5 reales contra `socks5d`, con autenticación, y mide cada etapa del saludo, la latencia de eco y el *goodput* (bytes útiles por segundo).

Cada punto de carga se mide dos veces: primero **sin proxy**, conectando el generador directo al destino (la *referencia*), y después **a través del proxy**. Así se distingue lo que cuesta el proxy de lo que cuesta la máquina. Un punto se **aprueba** solo si no hubo ninguna falla de conexión, de autenticación o de respuesta, ningún cierre inesperado, el p99 del saludo SOCKS fue de 1 s o menos y el p99 del eco de 100 ms o menos. Un punto es **válido** solo si el generador y los destinos no fueron el cuello de botella (CPU por debajo del 80 %, retraso de planificación acotado y estadísticas de los destinos disponibles) y su referencia también fue válida; los puntos inválidos se registran pero no cuentan como resultado.

Las pruebas fueron:

| Prueba | Qué mide |
|---|---|
| A0 | Tasa sostenible de apertura de sesiones (sesiones nuevas por segundo que se abren y cierran sin fallas) |
| A1 | Comportamiento con la configuración por defecto: escalones de 200 sesiones hasta 1200, con el límite `max-clients` en 1000 |
| A2 | Techo de la implementación: `max-clients` en 65 535 y escalones de 2000 sesiones hasta que uno falla; el último escalón aprobado se confirma manteniéndolo 15 s |
| B-bulk-down, B-bulk-up | *Goodput* total y por sesión con N sesiones descargando (destino → cliente) o subiendo (cliente → destino) datos a máxima velocidad |
| B-rr | Latencia de pedido-respuesta con mensajes de 16 KiB y una carga ofrecida del 50 %, 80 % y 100 % de 1000 MiB/s (el *goodput* de B-bulk-down a través del proxy) |

Las pruebas A1 y A2 tienen dos variantes: **inactiva** (cada sesión envía un eco de 64 B cada 10 s, como una conexión abierta que casi no transmite) y **activa** (1 KiB cada 62,5 ms, unos 16 KiB/s por sesión). Cada punto se repitió **3 veces**.

## Entorno y desviaciones

Las corridas se hicieron el 10 de diciembre de 2026 en una sola máquina de desarrollo: una Mac con Apple M5 (10 núcleos, 24 GiB de RAM) y macOS 26.3. El proxy se compiló en modo `release`. Generador, proxy y destinos corrieron en la misma máquina y se comunicaron por loopback (`127.0.0.1`), sin fijar cada proceso a núcleos propios (macOS no ofrece una herramienta para hacerlo). El proxy se configuró solo con lo que cada prueba necesita: `log-level warn`, `allow-loopback on` (los destinos de prueba están en loopback) y el `max-clients` de cada prueba; el resto quedó en sus valores por defecto, incluido el *buffer* de 4096 bytes por sentido.

Estas condiciones se apartan del método previsto en cuatro puntos, y conviene leer los números con eso en mente:

- **Plataforma.** La plataforma de referencia del proyecto es Linux x86_64 con núcleos dedicados para cada proceso. Estas corridas son de **desarrollo** (macOS, sin núcleos dedicados) y así figuran en el `env.json` de cada corrida. Generador, destinos y proxy compiten por los mismos núcleos.
- **Límites del sistema sin ajustar.** No se pudieron cambiar los parámetros del sistema operativo (hace falta `sudo`). macOS reserva 16 384 puertos locales (49152–65535) para conexiones salientes, y cada puerto queda retenido 30 s después de cerrar la conexión (`TIME_WAIT`). Una sesión a través del proxy usa dos puertos de ese rango: uno del generador hacia el proxy y otro del proxy hacia el destino. La cola de conexiones pendientes (`kern.ipc.somaxconn`) quedó en 128.
- **Duración.** Para que todas las pruebas entraran en una hora se acortaron los tiempos: escalones de 3 s en vez de 30 s, confirmación de 15 s en vez de 60 s, ventanas de medición de 4–5 s en vez de 60 s, y grillas de carga más chicas. Se mantuvieron las 3 repeticiones. Los valores exactos están en `tools/stress/timeboxed.sh` y en el `params.json` de cada corrida.
- **Validez en las pruebas B.** Con transferencias a máxima velocidad en una sola máquina, el retraso de planificación del generador llega a 10–30 ms. Se subió ese límite de validez de 10 ms a 50 ms para las pruebas B.

## Máximo de sesiones simultáneas

**Apertura de sesiones (A0).** Las tasas de 100, 200, 500 y 1000 sesiones nuevas por segundo se aprobaron en las 3 repeticiones, a través del proxy, con un p99 del saludo SOCKS completo (conexión, método, autenticación y pedido) de entre 1,6 y 2,3 ms. La tasa sostenible es por lo tanto **al menos 1000 sesiones por segundo**; no se probaron tasas mayores porque abrir y cerrar más conexiones por segundo agota los puertos locales de macOS antes que el proxy (en una prueba previa, 5000 sesiones por segundo fallaron por ese motivo incluso sin proxy). Las pruebas A1 y A2 abren sesiones a la mitad de esa tasa, 500 por segundo.

**Configuración por defecto (A1).** Con `max-clients` en 1000, todos los escalones de 200 a 1000 sesiones se aprobaron en las 3 repeticiones y en las dos variantes. En el escalón de 1200 el proxy aceptó exactamente 1000 sesiones y rechazó las 200 restantes en cada repetición, como indica el ajuste: el límite funciona y las sesiones ya abiertas no se ven afectadas.

| Sesiones (A1, a través del proxy) | 200 | 400 | 600 | 800 | 1000 |
|---|---|---|---|---|---|
| Saludo p99, inactiva (ms) | 2,8 | 2,8 | 3,5 | 2,7 | 6,7 |
| Eco p99, inactiva (ms) | 7,9 | 6,5 | 9,3 | 11,3 | 16,7 |
| Saludo p99, activa (ms) | 2,6 | 1,5 | 2,6 | 4,6 | 17,3 |
| Eco p99, activa (ms) | 1,1 | 1,5 | 3,4 | 5,3 | 7,6 |

Los valores son la mediana de las 3 repeticiones. Sin proxy, el eco p99 de los mismos puntos estuvo entre 0,3 y 3,1 ms. El proxy agrega entonces unos pocos milisegundos y queda muy lejos de los límites de aprobación (1 s para el saludo y 100 ms para el eco).

**Techo de la implementación (A2).** Con `max-clients` en 65 535, la carga creció en escalones de 2000 sesiones hasta que uno falló:

| Variante | Último escalón aprobado y confirmado | Primer escalón fallido | Causa de la falla |
|---|---|---|---|
| Inactiva | **4000 sesiones** (confirmado 3 de 3 veces, saludo p99 ≤ 44 ms, eco p99 ≤ 32 ms) | 6000 | Se agotaron los puertos locales de la máquina: el punto quedó inválido |
| Activa | **2000 sesiones** (confirmado 3 de 3 veces, saludo p99 ≤ 56 ms, eco p99 ≤ 38 ms) | 4000 | Eco p99 de 230 ms y saludo p99 de 297 ms: se superó el límite de 100 ms del eco |

En la variante inactiva el límite no lo puso el proxy. En el escalón de 6000, 3825 sesiones recibieron la respuesta `0x01` porque el proxy no pudo abrir la conexión hacia el destino: cada sesión usa dos puertos locales y los del escalón anterior seguían retenidos en `TIME_WAIT`, de modo que se superaron los 16 384 disponibles. La referencia sin proxy, que usa un solo puerto por sesión, falló por el mismo motivo entre 6400 y 7000 sesiones. En una máquina con más direcciones de origen o un rango de puertos más grande el techo sería mayor; con 4000 sesiones el proxy mantuvo 8000 conexiones abiertas con latencias de decenas de milisegundos.

En la variante activa sí es un límite de rendimiento del servidor en esta máquina. Con 4000 sesiones activas el proxy retransmite unos 64 000 ecos por segundo en cada sentido (alrededor de 62 MiB/s) desde un único hilo, compartiendo la CPU con el generador y los destinos, y la latencia sube de unos 12 ms a 230 ms. macOS no permite medir la CPU del proxy desde el generador, así que no podemos separar cuánto de ese tiempo es `poll()` recorriendo 8000 descriptores y cuánto es el resto del procesamiento; `poll()` es un candidato razonable, porque su costo crece con la cantidad de descriptores abiertos y no con la de descriptores activos.

**Respuesta a la pregunta del enunciado.** En esta máquina, el servidor soporta **al menos 4000 conexiones SOCKS simultáneas casi inactivas** (8000 descriptores), limitado por los puertos del sistema y no por el proxy, y **2000 conexiones simultáneas activas** con 16 KiB/s cada una antes de que la latencia del eco supere los 100 ms. Ambos valores superan el mínimo de 500 que pide el enunciado y el objetivo de 1000 que se fijó el equipo. La granularidad de 2000 sesiones por escalón es gruesa: el máximo real está entre el último escalón aprobado y el primero fallido.

El gráfico incluye también el escalón inválido de 6000 sesiones de la variante inactiva, marcado como primera falla; la nota que lo acompaña en el gráfico indica que hubo fallas de conexión sin una causa que el generador pudiera clasificar y que los destinos de prueba dejaron de responder sus estadísticas, ambas consecuencias de quedarse sin puertos.

![Máximo de sesiones simultáneas (prueba A2)](max-sessions.png){width=100%}

## Degradación del throughput

Las pruebas B abren N sesiones que transfieren datos a máxima velocidad durante 4 s (después de 1 s de calentamiento) y miden el *goodput* total, el de cada sesión y qué tan parejo se reparte (índice de Jain: 1 es perfectamente parejo, 1/N es que una sola sesión se lleva todo). Valores en MiB/s, mediana de 3 repeticiones:

| Sesiones N | 1 | 10 | 100 | 1000 | 3000 |
|---|---|---|---|---|---|
| Descarga (destino → cliente), por el proxy | 593 | 1139 | 1046 | 943 | 1012 |
| Descarga, sin proxy | 1552 | 3550 | 3430 | 3386 | 3342 |
| Subida (cliente → destino), por el proxy | 508 | 1238 | 960 | 904 | 912 |
| Subida, sin proxy | 5731 | 5409 | 4841 | 4302 | 3977 |
| Índice de Jain, descarga por el proxy | 1,00 | 1,00 | 1,00 | 0,30 | 0,06 |
| Índice de Jain, subida por el proxy | 1,00 | 1,00 | 0,61 | 0,24 | 0,08 |

**Cómo se degrada.** El *goodput* total a través del proxy sube de unos 0,5–0,6 GiB/s con una sesión a unos 1,1–1,2 GiB/s con 10, y a partir de ahí se mantiene casi constante, entre 0,9 y 1,0 GiB/s, hasta 3000 sesiones. No hay un colapso: al agregar sesiones, el total que el proxy mueve no cae más de un 30 % respecto de su pico. Ese techo de alrededor de 1 GiB/s es lo que un único hilo puede copiar entre sockets con *buffers* de 4 KiB por sentido en esta máquina; la referencia sin proxy mueve entre 3 y 5 veces más en los mismos puntos. Lo que sí se degrada es el reparto: con hasta 100 sesiones de descarga cada una recibe lo mismo (Jain = 1,00, unos 10 MiB/s por sesión con 100), pero con 1000 y 3000 sesiones la mayoría de las sesiones recibe muy poco o nada en la ventana de 4 s.

**Qué parte de esto es el proxy.** Con 1000 y 3000 sesiones, la mayoría de las sesiones se cerraron antes de tiempo también **sin proxy** (entre 516 y 891 de 1000, y entre 2466 y 2778 de 3000), así que ese reparto desparejo y esos cierres vienen del generador y los destinos de prueba compitiendo por la misma CPU, no del servidor. Por la misma razón casi todos los puntos de descarga y los de 1000 y 3000 sesiones quedaron inválidos: la referencia sin proxy saturó la CPU del generador (más del 80 %) o los destinos dejaron de responder sus estadísticas. Los puntos que sí quedaron válidos son la descarga con 1 sesión (593 contra 1552 MiB/s sin proxy) y la subida con 1, 10 y 100 sesiones (508, 1238 y 960 contra 5731, 5409 y 4841 MiB/s). Durante todas las transferencias, la latencia del eco de una sesión de control que se abre en paralelo se mantuvo por debajo de 5 ms a través del proxy, es decir que las sesiones de transferencia masiva no frenaron a una sesión liviana.

El gráfico incluye todos los puntos, también los inválidos, para mostrar la forma completa de la curva; la leyenda inferior indica cuántos son. Las líneas punteadas son la referencia sin proxy.

![Goodput total, goodput por sesión e índice de Jain (pruebas B-bulk-down y B-bulk-up)](throughput.png){width=100%}

**Latencia de pedido-respuesta (B-rr).** Cada sesión envía mensajes de 16 KiB al ritmo justo para que el total sea el 50 %, 80 % o 100 % de 1000 MiB/s, y mide cuánto tarda en volver cada eco. Sin proxy, la mediana fue de unos 0,06 ms en todos los casos. A través del proxy, en milisegundos (mediana de las repeticiones):

| Carga ofrecida | N = 100, p50 | N = 100, p99 | N = 1000, p50 | N = 1000, p99 |
|---|---|---|---|---|
| 50 % (500 MiB/s) | 66 | 118 | 578 | 998 |
| 80 % (800 MiB/s) | 137 | 376 | 684 | 2840 |
| 100 % (1000 MiB/s) | 960 | 1768 | 765 | 2730 |

Con transacciones de pedido-respuesta el proxy satura antes que con transferencias continuas: ya al 50 % de la capacidad medida en B-bulk-down la mediana sube de 0,06 ms a decenas de milisegundos con 100 sesiones, y a más de medio segundo con 1000. La causa es que en este modo cada eco recorre el proxy dos veces (ida y vuelta), así que 500 MiB/s de pedidos son 1000 MiB/s de retransmisión, y el generador y el servidor de eco compiten con el proxy por la CPU. Varios de estos puntos quedaron inválidos porque el propio generador se retrasó, lo que confirma que la máquina entera estaba saturada. Ningún punto a través del proxy se aprobó: el eco p99 superó los 100 ms en todos. Salvo con 100 sesiones al 50 %, casi todas las sesiones terminaron la ventana con un eco pendiente de más de 100 ms, que el generador cuenta como sesión trabada aunque la conexión siga abierta. En ningún punto hubo datos corruptos. Estas mediciones no muestran a qué carga empieza a subir la latencia, porque la más baja ya equivalía a 1 GiB/s retransmitido; para eso hace falta repetir B-rr con fracciones del 10 al 40 %, en Linux y con procesos en núcleos separados.

**Conclusión de estas mediciones.** En esta máquina el servidor sostiene unos 1 GiB/s de *goodput* total con cualquier cantidad de sesiones entre 10 y 3000 y no pierde datos (cero errores de contenido en todas las descargas verificadas). Para medir con precisión cuánto del costo es del proxy hace falta repetir las pruebas B en Linux, con generador, destinos y proxy en núcleos separados.

## Cómo reproducirlo

Desde una copia limpia del repositorio, con Go y Python 3:

```sh
sh tools/stress/timeboxed.sh
python3 -m venv .venv && .venv/bin/pip install -r tools/stress/requirements.txt
.venv/bin/python tools/stress/plot.py --include-invalid docs/report/stress/<A2> docs/report/stress/<B-bulk-down> docs/report/stress/<B-bulk-up>
```

Cada corrida queda en `docs/report/stress/<fecha>-<prueba>-<commit>/` con sus parámetros (`params.json`), el entorno (`env.json`), los ajustes del proxy (`settings.txt`), una fila por punto y repetición (`summary.csv`) y la serie temporal (`timeseries.csv`). Cada corrida también genera los histogramas completos de latencia (`hist/`), que no se incluyen en la entrega por su tamaño (unos 40 MB en total); los percentiles que usa este informe ya están en `summary.csv`. Las corridas de esta entrega son:

| Prueba | Corrida | Duración |
|---|---|---|
| A0 | `20261210T153416Z-A0-61fdba3` | 5 min |
| A1 | `20261210T154251Z-A1-c368a98` | 7 min |
| A2 | `20261210T154950Z-A2-2ef1a38` | 14 min |
| B-bulk-down | `20261210T160728Z-B-bulk-down-09b7ccc` | 8 min |
| B-bulk-up | `20261210T161528Z-B-bulk-up-09b7ccc` | 8 min |
| B-rr | `20261210T162419Z-B-rr-1be73cb` | 13 min |

Las corridas se hicieron con distintos *commits* de la misma rama porque entre una y otra se ajustó el script de la secuencia; ninguno de esos cambios tocó el código del servidor. El campo `dirty` de `env.json` vale `true` porque las carpetas de las corridas anteriores todavía no estaban versionadas; el código sí lo estaba.

El gráfico de capacidad y el de *throughput* se generaron con `tools/stress/plot.py --include-invalid`, una opción que solo se acepta para corridas de desarrollo.
