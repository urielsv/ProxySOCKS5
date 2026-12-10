# 3. Problemas encontrados durante el diseño y la implementación

Cada problema se describe con lo que probamos y la decisión que tomamos. El repositorio guarda el razonamiento completo de cada decisión, con las alternativas descartadas, en la carpeta `docs/adr/`.

## 3.1 Limitaciones del material de la cátedra

Partimos del código que publicó la cátedra (selector, *buffer*, analizadores y el ejemplo de servidor). Lo conservamos sin cambios en `reference/course-material/` y reescribimos nuestras versiones en `src/`, cada una con un encabezado que indica el archivo original y su autor. Al reescribirlo encontramos estos problemas:

- **El selector usa `pselect()` con `fd_set`.** Un `fd_set` es un mapa de bits fijo de 1024 posiciones; usar un descriptor mayor o igual a 1024 escribe fuera del mapa sin aviso. Cada sesión ocupa dos descriptores, así que el servidor no podría pasar de unas 510 sesiones, y el enunciado pide al menos 500. Reemplazamos el mecanismo por `poll()`, que no tiene ese límite y funciona igual en Linux y macOS.
- **La resolución de nombres crea un hilo por pedido y avisa con una señal.** Con 500 clientes que usan nombres, eso son 500 hilos que no se pueden esperar al apagar el servidor, y un resultado puede llegar para una sesión que ya se liberó. Lo reemplazamos por un conjunto fijo de hilos con una cola acotada (sección 3.3).
- **El ejemplo de servidor escucha solo en IPv4 y con una cola de `listen` de 20.** Nuestro servidor escucha por defecto en IPv4 e IPv6 y usa la cola máxima que permite el sistema (`SOMAXCONN`).
- **El código de argumentos (`args.c`) tiene textos de relleno** y su mensaje de error de puerto dice 1–65536 pero acepta 0. Lo corregimos.
- **Falta uno de los parches de la serie publicada**, y los ayudantes de prueba dependen de la biblioteca `check`. Usamos `check` solo para las pruebas unitarias, nunca en los binarios entregados.

## 3.2 Lecturas y escrituras parciales

Con sockets no bloqueantes, una lectura puede traer medio mensaje y una escritura puede enviar solo una parte. El problema aparece sobre todo en el saludo SOCKS, donde un cliente puede mandar el mensaje de a un byte, y en la retransmisión, cuando un extremo lee más lento que el otro.

Lo resolvimos con analizadores que procesan un flujo de bytes y guardan su estado entre llamadas, de modo que nunca necesitan el mensaje completo en memoria. Si un pedido llega pegado al saludo, lo que sobra queda en el *buffer* para la etapa siguiente. En la retransmisión, cada sentido tiene un *buffer* de tamaño fijo; si el destino no acepta más datos, el servidor deja de leer del otro lado hasta que haya lugar (contrapresión). Así la memoria por sesión queda acotada aunque se transfieran archivos grandes.

## 3.3 La resolución de nombres bloquea

`getaddrinfo()` es la única forma portable de resolver nombres y es bloqueante: si el servidor DNS no responde, puede tardar varios segundos. Llamarla desde el hilo principal congelaría a todas las sesiones a la vez.

Evaluamos escribir nuestro propio cliente DNS no bloqueante, pero implica el formato de mensajes DNS, `/etc/hosts`, dominios de búsqueda, reintentos y respaldo por TCP: un proyecto en sí mismo. Usar una biblioteca como c-ares requería aprobación de la cátedra. Elegimos un conjunto fijo de hilos que solo resuelven nombres. Los pedidos entran a una cola acotada; si está llena, el cliente recibe `0x01`. Los resultados vuelven al hilo principal por una cola y lo despiertan escribiendo en un *pipe*. Cada pedido lleva una marca de cancelación para que una sesión que se cerró mientras esperaba nunca reciba su resultado.

Los números concretos: 16 hilos de resolución y una cola de 1024 pedidos en espera, reservados al iniciar el servidor, así que la memoria del resolvedor no crece con la carga. Si 16 servidores DNS lentos ocupan todos los hilos, los pedidos siguientes esperan en la cola, y cada sesión sigue vigilada por su propio plazo de resolución (5 s), que vence en el hilo principal aunque el hilo de resolución siga bloqueado. Cuando llega el resultado de un pedido cancelado, el hilo principal lo descarta y libera la memoria que devolvió `getaddrinfo()`.

**El servidor no guarda resultados de DNS.** Cada pedido con nombre llama a `getaddrinfo()` de nuevo. Un caché propio obligaría a respetar el TTL de cada registro, que `getaddrinfo()` no informa, y podría mandar clientes a una dirección vieja. El sistema operativo ya mantiene su propio caché (en macOS `mDNSResponder`, en Linux `systemd-resolved` o `nscd` si están activos), que es el lugar correcto para hacerlo. Si un nombre devuelve varias direcciones, la sesión las prueba de a una en el orden del sistema; el orden lo decide la política de RFC 6724, que suele preferir IPv6.

## 3.4 Cerrar sin perder la respuesta de error

Si el servidor cierra el socket inmediatamente después de enviar una respuesta de error y todavía hay datos del cliente sin leer, el sistema envía un *reset* y el cliente puede perder la respuesta. Implementamos un cierre diferido: el servidor envía la respuesta, cierra su lado de escritura, descarta lo que siga llegando y cierra cuando el cliente cierra o a los 10 s.

## 3.5 Cierre a medias durante la retransmisión

Algunos protocolos cierran un sentido de la conexión y siguen leyendo el otro. Si el proxy cerrara toda la sesión al ver el fin de datos de un lado, cortaría la respuesta. El servidor propaga el cierre con `shutdown()` al otro extremo cuando vació lo pendiente, y termina la sesión recién cuando ambos sentidos cerraron.

## 3.6 Plazos por etapa

Un solo plazo para todo el saludo no alcanza: un nombre con varias direcciones caídas consume 5 s por intento y vencería el plazo antes de probarlas todas. Cada estado de la sesión declara su propio plazo (saludo, resolución, cada intento de conexión, inactividad durante la retransmisión), y el selector guarda uno por descriptor. Así ningún cliente puede retener una sesión indefinidamente en ningún estado.

## 3.7 Registros que no bloqueen

El registro de accesos se escribe por la salida estándar. Si las sesiones llamaran a `write()` directamente, un destino lento (una terminal o un *pipe* lleno) frenaría todo el servidor. Los registros se escriben en un *buffer* circular en memoria y el selector lo vacía cuando la salida acepta datos. Si el *buffer* se llena, se descartan los más viejos y se cuentan en una métrica. El mismo *buffer* responde al comando `LOG`.

## 3.8 Medir sin engañarse

Las pruebas de estrés iniciales confundían límites del sistema operativo con límites del proxy. Por ejemplo, en macOS la cola de `listen` por defecto (128) descarta conexiones en ráfaga, y los puertos locales se agotan porque las conexiones cerradas los retienen 30 s. Por eso el generador de carga mide cada punto también sin proxy, marca como inválidos los puntos donde el propio generador o el sistema son el cuello de botella, y anota la causa de cada falla (sección 7).

## 3.9 Muchas conexiones a la vez: colas y límites

El servidor no tiene una cola propia de clientes en espera: o atiende una conexión o la rechaza. La única cola es la del sistema operativo. Las conexiones que completaron el saludo TCP pero que el servidor todavía no aceptó esperan en la cola de `listen`, que pedimos del tamaño máximo que permite el sistema (`SOMAXCONN`; 4096 en Linux moderno, 128 en macOS por defecto). Si esa cola se llena, el sistema descarta o rechaza los intentos nuevos y el cliente reintenta por su cuenta.

Cada vez que el socket de escucha está listo, el servidor acepta hasta 64 conexiones seguidas y vuelve al selector, para que una ráfaga de conexiones nuevas no demore a las sesiones que ya están retransmitiendo. Con cada conexión aceptada pueden pasar tres cosas:

- **Hay lugar.** Si las sesiones abiertas son menos que `max-clients` (1000 por defecto), empieza una sesión nueva.
- **Se alcanzó `max-clients`.** La conexión se acepta y se cierra enseguida, sin responder nada en SOCKS (todavía no se sabe qué pidió el cliente), y se suma a la métrica `sessions_rejected_max_clients`. Aceptarla y cerrarla es mejor que dejarla en la cola de `listen`: el cliente se entera de inmediato en lugar de esperar su propio plazo, y la cola no se llena de conexiones que no se van a atender. Las sesiones abiertas no se ven afectadas; la prueba A1 lo verifica (sección 7.4).
- **No quedan descriptores.** Si `accept()` falla por falta de descriptores (`EMFILE` o `ENFILE`), el servidor deja de escuchar durante un segundo y vuelve a intentar, en vez de girar en el bucle con un socket que siempre está listo. Para que esto no ocurra con la carga configurada, al iniciar sube el límite de descriptores del proceso (`RLIMIT_NOFILE`) a 2 × `max-clients` + 64: dos por sesión (cliente y destino) y un margen para escuchas, *pipes* y administración.

La administración tiene su propio límite de 32 sesiones; la conexión número 33 se cierra sin saludo. Así un cliente SOCKS no puede dejar sin acceso al administrador ni al revés, porque cada uno tiene su propio presupuesto.

La memoria también está acotada: cada sesión SOCKS reserva dos *buffers* de `io-buffer-size` bytes (4096 por defecto), así que 1000 sesiones usan unos 8 MiB de *buffers*. Bajar `max-clients` en caliente no corta sesiones abiertas: solo limita las aceptaciones siguientes.

![Un hilo de selector y el conjunto de hilos de resolución](../diagrams/export/event-loop.png){width=95%}

![Buffer circular del registro operativo y su vaciado](../diagrams/export/log-ring.png){width=95%}
