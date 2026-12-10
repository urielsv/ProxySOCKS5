# 2. Descripción detallada de los protocolos y aplicaciones

El trabajo entrega dos programas escritos en C11:

- `socks5d`, un servidor proxy SOCKS versión 5 (RFC 1928) con autenticación por usuario y contraseña (RFC 1929). Un cliente se conecta al proxy, se autentica y le pide que abra una conexión TCP hacia un destino; a partir de ahí el proxy copia los bytes en ambos sentidos.
- `socks5ctl`, un cliente de línea de comandos para administrar y monitorear el servidor mientras corre, mediante un protocolo propio llamado S5MP (*SOCKS5 Proxy Management Protocol*).

Ambos programas usan un único hilo con sockets no bloqueantes multiplexados: ninguna lectura, escritura, conexión o aceptación espera de forma bloqueante. La única excepción es la resolución de nombres, que corre en un conjunto acotado de hilos auxiliares (ver sección 3).

## 2.1 Contexto: qué definen las RFC

Un proxy SOCKS es un intermediario genérico de conexiones: el cliente no se conecta directamente al destino, sino que le pide al proxy que lo haga por él, y a partir de ahí el proxy copia bytes sin interpretarlos. A diferencia de un proxy HTTP, no entiende el protocolo de la aplicación, así que sirve para cualquier servicio TCP (web, correo, SSH). Se usa para salir de una red cerrada por un único punto controlado, para centralizar la autenticación y el registro de quién se conectó a dónde, o para ocultar la dirección del cliente.

El trabajo se apoya en tres documentos de la IETF:

- **RFC 1928 (SOCKS versión 5)** define el protocolo: el saludo en el que cliente y servidor eligen un método de autenticación, el formato del pedido con sus tres comandos (`CONNECT` para abrir una conexión TCP saliente, `BIND` para recibir una conexión entrante y `UDP ASSOCIATE` para retransmitir datagramas UDP), los tres tipos de dirección (IPv4, IPv6 y nombre de dominio) y los códigos de respuesta. No define ningún método de autenticación concreto; los deja a otros documentos.
- **RFC 1929 (autenticación usuario/contraseña para SOCKS5)** define el método `0x02`: un mensaje con el usuario y la contraseña, cada uno de hasta 255 bytes y en texto plano, y una respuesta de éxito o falla.
- **RFC 2119** fija el significado de las palabras DEBE, NO DEBE, DEBERÍA y PUEDE, que usan tanto las RFC como el enunciado. Lo que el enunciado marca con PUEDE es opcional; la sección 11.7 explica qué hicimos con cada opción.

El protocolo de administración no tiene una RFC: lo diseñamos nosotros y lo documentamos con el mismo formato (sección 2.3).

## 2.2 SOCKS5 tal como lo implementa `socks5d`

Una sesión SOCKS5 tiene tres etapas antes de empezar a retransmitir datos:

1. **Negociación del método.** El cliente envía la lista de métodos de autenticación que soporta. El servidor elige `0x02` (usuario y contraseña). Solo elige `0x00` (sin autenticación) si un administrador activó la opción `no-auth`, que viene desactivada. Si ningún método ofrecido es aceptable responde `0xFF` y cierra.
2. **Autenticación (RFC 1929).** El cliente envía usuario y contraseña. El servidor los compara contra su base de usuarios, donde las contraseñas se guardan con un hash SHA-256 con sal y se comparan en tiempo constante.
3. **Pedido.** El cliente pide un destino. Se soporta solo el comando `CONNECT` (conexión TCP saliente), que es lo que pide el enunciado. `BIND` y `UDP ASSOCIATE` reciben la respuesta `0x07` (comando no soportado). El destino puede ser una dirección IPv4 (`0x01`), un nombre de dominio (`0x03`) o una dirección IPv6 (`0x04`).

**Por qué no `BIND` ni `UDP ASSOCIATE`.** `BIND` sirve para que el destino se conecte de vuelta al cliente, como en FTP activo: el proxy abre un segundo socket de escucha, responde dos veces (una al empezar a escuchar y otra cuando llega la conexión) y debe aceptar solo al par esperado. `UDP ASSOCIATE` retransmite datagramas UDP (DNS, QUIC, juegos) con un encabezado propio por datagrama y una asociación que vive mientras dure la conexión TCP de control; es un segundo motor de retransmisión, con su propia política de fragmentación y sus propias pruebas. El enunciado pide "de mínima" conexiones TCP salientes, que es exactamente `CONNECT`, y los clientes habituales (curl, navegadores) nunca envían los otros dos. Preferimos invertir ese esfuerzo en robustez y rendimiento. Responder `0x07` es la forma que define RFC 1928 para rechazarlos, y el analizador reconoce los tres comandos, de modo que agregarlos más adelante es sumar estados a la máquina de la sesión (sección 5).

**Por qué no GSSAPI.** RFC 1928 dice que una implementación DEBE soportar el método GSSAPI (`0x01`, RFC 1961). El enunciado, que manda sobre la RFC en este trabajo, solo pide usuario y contraseña, y GSSAPI requiere una biblioteca externa (Kerberos) que la cátedra tendría que aprobar. Un cliente que ofrece solo GSSAPI recibe `0xFF` (ningún método aceptable).

Cuando el destino es un nombre, el servidor lo resuelve y prueba las direcciones obtenidas de a una, en el orden que devuelve el sistema, con un plazo de 5 segundos por intento. Si alguna funciona usa esa; si fallan todas, informa la falla más útil (por ejemplo `0x05`, conexión rechazada, si algún host contestó).

El servidor también rechaza por defecto los destinos de *loopback* (`127.0.0.0/8`, `::1` y sus equivalentes) con la respuesta `0x02` (no permitido por las reglas). Sin esa regla, cualquier usuario SOCKS podría llegar a través del proxy al puerto de administración, que escucha solo en loopback. La opción `allow-loopback` la desactiva para pruebas locales.

La tabla resume las respuestas que puede recibir un cliente:

| Código | Significado | Cuándo lo envía `socks5d` |
|---|---|---|
| `0x00` | Éxito | La conexión al destino se estableció |
| `0x01` | Falla general | Error interno, o la cola de resolución de nombres está llena |
| `0x02` | No permitido | Destino de loopback con `allow-loopback` desactivado |
| `0x03` | Red inalcanzable | El sistema informa que no hay ruta a la red |
| `0x04` | Host inalcanzable | El nombre no resuelve o no hay ruta al host |
| `0x05` | Conexión rechazada | El destino respondió con un rechazo |
| `0x06` | TTL expirado | Se venció el plazo del intento de conexión |
| `0x07` | Comando no soportado | `BIND` o `UDP ASSOCIATE` |
| `0x08` | Tipo de dirección no soportado | Tipo de dirección desconocido |

Después de una respuesta de error, el servidor no cierra de golpe: envía la respuesta, cierra su lado de escritura y descarta lo que siga mandando el cliente hasta que este cierre (cierre diferido). Así el cliente siempre llega a leer la respuesta en vez de recibir un *reset*.

Durante la retransmisión, si un extremo cierra su lado de escritura, el servidor lo propaga al otro extremo cuando terminó de enviarle lo pendiente (*half-close*). Cada etapa de la sesión tiene su propio plazo: 10 s para el saludo y la autenticación, 5 s para resolver el nombre, 5 s por intento de conexión y 300 s de inactividad durante la retransmisión.

Cada sesión que llega a la etapa de pedido deja un registro de acceso, y cada autenticación fallida deja otro. Un registro ocupa una línea con la fecha de inicio en UTC, el usuario, la dirección del cliente, el destino pedido, la dirección a la que se conectó, el resultado, los bytes en cada sentido y la duración:

```text
2026-12-04T15:02:11Z alice 192.0.2.7:51544 example.org:443 93.184.215.14:443 0x00 1532 48211 2.413
```

## 2.3 Protocolo de administración S5MP/1

S5MP es un protocolo de texto sobre TCP al estilo de POP3. Elegimos texto porque se puede probar a mano con `nc` o `telnet`, lo que también ayuda en la demostración. La definición completa, con la gramática y todos los casos de borde, está en el archivo `docs/rfc/s5mp-v1.md` del repositorio; aquí se describe lo necesario para usarlo.

**Transporte y formato.** El servidor escucha por defecto en `127.0.0.1:8080`. Cada pedido es una línea ASCII terminada en CRLF (también se acepta LF solo) de a lo sumo 512 bytes. Las palabras clave no distinguen mayúsculas de minúsculas; los usuarios, roles y valores sí. Hay dos formas de respuesta:

```text
una línea:      "+OK" [SP texto] CRLF
                "-ERR" SP código [SP texto] CRLF
varias líneas:  "+OK" [SP texto] CRLF *( línea CRLF ) "." CRLF
```

En las respuestas de varias líneas, una línea que empieza con `.` se envía con un punto extra adelante y el cliente lo quita (*dot-stuffing*). Cada línea recibida tiene exactamente una respuesta, en orden, aunque el cliente envíe varias juntas.

**Códigos de error.** El cliente decide en base al código, nunca al texto:

| Código | Significado |
|---|---|
| `AUTH` | Autenticación fallida, el usuario no es administrador o la sesión fue revocada |
| `STATE` | Comando no permitido en el estado actual, o se venció el tiempo de inactividad |
| `SYNTAX` | Línea mal formada, cantidad de argumentos incorrecta o línea demasiado larga |
| `UNKNOWN` | Comando, subcomando o ajuste desconocido |
| `INVALID` | Argumento fuera de rango o con caracteres inválidos |
| `NOTFOUND` | El usuario no existe |
| `EXISTS` | El usuario ya existe |
| `DENIED` | El cambio dejaría al sistema sin administradores, o el administrador se borraría a sí mismo |
| `LIMIT` | Se alcanzó un límite de capacidad |
| `INTERNAL` | Falla del servidor no causada por el pedido |

**Ciclo de vida de una sesión.** Al conectarse, el servidor saluda con `+OK S5MP/1 <versión> ready`; el cliente verifica que la versión del protocolo sea `S5MP/1`. Antes de autenticarse solo se aceptan `LOGIN`, `HELP` y `QUIT`. `LOGIN <usuario> <contraseña>` solo funciona con usuarios de rol `admin`. Cada falla demora la siguiente respuesta un segundo más por cada falla anterior de la misma dirección en el último minuto (hasta 10 s), y la tercera falla en la misma sesión la cierra. Si un administrador conectado es borrado o pierde el rol, su sesión se revoca. Una sesión sin actividad durante 300 s se cierra. El servidor atiende hasta 32 sesiones de administración a la vez.

**Comandos.**

| Comando | Respuesta |
|---|---|
| `HELP` | Lista de comandos |
| `QUIT` | `+OK bye` y cierre |
| `METRICS` | Una línea `<nombre> <valor>` por métrica |
| `METRICS USERS` | Por usuario: bytes subidos, bytes bajados y sesiones totales |
| `USERS` | Por usuario: rol y sesiones abiertas (nunca la contraseña) |
| `USER ADD <usuario> <rol> <contraseña>` | Crea un usuario |
| `USER DEL <usuario>` | Borra un usuario y cierra sus sesiones abiertas |
| `USER PASSWD <usuario> <contraseña>` | Cambia la contraseña |
| `USER ROLE <usuario> <rol>` | Cambia el rol (`user` o `admin`) |
| `SETTINGS` | Todos los ajustes con su valor |
| `GET <nombre>` / `SET <nombre> <valor>` | Lee o cambia un ajuste en caliente |
| `LOG [<n>]` | Los últimos `n` registros de acceso (20 por defecto, hasta 1000) |

**Métricas.** Todas son enteros y se reinician al reiniciar el servidor. Las principales son las conexiones históricas (`sessions_total`), las concurrentes (`sessions_current`) y su pico (`sessions_peak`), los bytes transferidos en cada sentido, las conexiones rechazadas por el límite de clientes, los éxitos y fallas de autenticación, la cantidad de respuestas por código SOCKS, los intentos de conexión y los reintentos con otra dirección, las resoluciones de nombres con su latencia promedio y máxima, y los descriptores de archivo en uso.

**Ajustes modificables en caliente.**

| Ajuste | Valor por defecto | Rango | Efecto |
|---|---|---|---|
| `no-auth` | `off` | `on`/`off` | Permite sesiones SOCKS sin autenticación |
| `allow-loopback` | `off` | `on`/`off` | Permite destinos de loopback |
| `max-clients` | 1000 | 1–65535 | Máximo de sesiones SOCKS simultáneas |
| `io-buffer-size` | 4096 | 512–65536 bytes | Tamaño del buffer de cada sentido de una sesión |
| `handshake-timeout` | 10 | 1–600 s | Plazo del saludo y la autenticación |
| `resolve-timeout` | 5 | 1–60 s | Plazo de resolución de nombres |
| `connect-timeout` | 5 | 1–60 s | Plazo de cada intento de conexión |
| `idle-timeout` | 300 | 1–86400 s | Inactividad máxima de una sesión SOCKS |
| `mgmt-idle-timeout` | 300 | 10–86400 s | Inactividad máxima de una sesión de administración |
| `log-level` | `info` | `error`, `warn`, `info`, `debug` | Detalle del registro operativo |
| `keep-sessions-on-delete` | `off` | `on`/`off` | Mantiene abiertas las sesiones de un usuario borrado |
| `dissectors` | `on` | `on`/`off` | Analizadores de credenciales (segunda entrega) |

**Ejemplo de una sesión completa.**

```text
S: +OK S5MP/1 1.0.0 ready
C: LOGIN root s3cret pass
S: +OK welcome root
C: LOG 2
S: +OK 2 records
S: 2026-12-04T15:02:11Z alice 192.0.2.7:51544 example.org:443 93.184.215.14:443 0x00 1532 48211 2.413
S: 2026-12-04T15:02:15Z mallory 192.0.2.9:40112 - - auth-fail 0 0 0.000
S: .
C: USER ADD bob user hunter2
S: +OK
C: SET connect-timeout 3
S: +OK connect-timeout 3
C: QUIT
S: +OK bye
```

**Seguridad.** Todo viaja en texto plano, incluida la contraseña de `LOGIN`. Por eso el servidor escucha solo en loopback por defecto y avisa en el registro si se lo configura en otra dirección. Las entradas se validan antes de aplicar cualquier cambio, de modo que no se pueden inyectar saltos de línea en los registros ni en las respuestas.

## 2.4 Cliente `socks5ctl`

`socks5ctl` une sus argumentos en una línea de comando, se conecta, se autentica, envía el comando, imprime la respuesta y cierra. Las credenciales se toman de las variables de entorno `S5MP_USER` y `S5MP_PASS`, para que no queden en el historial de la terminal, o de `-u usuario:contraseña`. Con `-w <segundos>` queda en modo monitor e imprime `METRICS` periódicamente hasta recibir Ctrl-C. El cliente usa el mismo motor no bloqueante que el servidor y cada paso de red tiene un plazo de 10 s. Termina con código 0 si la respuesta fue `+OK`, 1 si fue `-ERR`, 2 ante un error de uso y 3 ante un error de conexión o de protocolo.

## 2.5 Diagramas

Los diagramas siguientes muestran los mismos flujos de forma gráfica. Sus etiquetas están en inglés, igual que el código fuente.

![Pedido SOCKS5 CONNECT con un nombre de dominio](../diagrams/export/connect-request-sequence.png){width=95%}

![Máquina de estados de una sesión SOCKS5](../diagrams/export/session-state-machine.png){width=95%}

![Ciclo de vida de una sesión de administración](../diagrams/export/mgmt-session-lifecycle.png){width=95%}

![Comandos y respuestas de S5MP](../diagrams/export/s5mp-message-examples.png){width=95%}

![Recorrido completo de un pedido SOCKS5 CONNECT](../diagrams/export/life-of-a-request.png){width=95%}
