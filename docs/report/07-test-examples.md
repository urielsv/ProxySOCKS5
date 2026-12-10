# 7. Ejemplos de prueba

## 7.1 Estrategia de pruebas

Probamos el sistema en cinco niveles:

- **Pruebas unitarias** en C con la biblioteca `check`, en `tests/`, con la misma estructura que `src/`. Cubren los *buffers*, los analizadores de cada mensaje SOCKS (incluso enviados de a un byte), el selector y sus plazos, la máquina de estados, la resolución de nombres, la base de usuarios, SHA-256 contra los vectores del NIST, los ajustes, las métricas y cada comando de administración. Se corren con `make test`.
- **Pruebas de conformidad** en Python (`tools/conformance/`), que levantan el servidor real y le hablan por la red: negociación de métodos, autenticación, cada código de respuesta (incluidos el plazo de conexión vencido y los destinos de loopback), mensajes partidos al azar o enviados todos juntos, el cierre diferido, la contrapresión con un destino que no lee, el límite de clientes, el apagado con `SIGTERM` y todo el protocolo de administración, incluidos los ejemplos de su especificación reproducidos byte a byte. Se corren con `make conformance`.
- **Pruebas de punta a punta** con clientes reales: `curl` descarga un archivo de 1 MiB a través del proxy, por nombre y por dirección, y se compara su SHA-256.
- **Sanitizadores**: las mismas pruebas corren compiladas con AddressSanitizer, UndefinedBehaviorSanitizer y ThreadSanitizer (`make asan`, `make tsan`), y bajo valgrind en Linux.
- **Pruebas de estrés** con un generador de carga propio (sección 7.4).

El entorno de laboratorio de Docker Compose de la figura reúne el proxy, los destinos de prueba, el generador de carga y el monitor.

![Laboratorio de Docker Compose](../diagrams/export/lab-deployment.png){width=95%}

## 7.2 Casos de demostración

La demostración usa un servidor HTTP local y le pide al proxy que resuelva el nombre (`--socks5-hostname`). El proxy se inició con `allow-loopback on` porque el servidor de prueba está en la misma máquina.

El primer pedido se autentica y llega al servidor HTTP:

```{.include as=text}
docs/report/examples/curl-socks5h.txt
```

Con una contraseña incorrecta, el proxy corta el pedido en la autenticación (estado `1` de RFC 1929):

```{.include as=text}
docs/report/examples/curl-bad-password.txt
```

Con credenciales válidas, pero hacia un puerto donde nadie escucha, el proxy responde `0x05` (conexión rechazada):

```{.include as=text}
docs/report/examples/curl-refused.txt
```

Los tres casos quedan en el registro de accesos, como muestra la sección 10.

## 7.3 Casos de borde

Los casos de borde salen de leer RFC 1928, RFC 1929 y el enunciado buscando lo que no dicen o dejan ambiguo, y de los errores que encontramos durante el desarrollo. Cada uno tiene una prueba de conformidad que habla con el servidor real. Las pruebas del protocolo SOCKS corren cuatro veces, con cuatro formas de enviar los mensajes: completos, de a un byte, partidos en lugares al azar y todos juntos en una sola escritura (*pipelined*). La tabla resume los principales; la prueba indicada está en `tools/conformance/`.

| Caso | Qué hace el servidor | Prueba |
|-----------|-------------|--------|
| Saludo con cero métodos, o solo con `0x00` mientras `no-auth` está desactivado | Responde `0x05 0xFF` y cierra | `test_negotiation.py` |
| El cliente cierra a mitad del saludo | Responde `0xFF` y cierra; si cerró sin enviar nada, no escribe nada | `test_negotiation.py` |
| Saludo, autenticación, pedido y datos en un solo paquete | Procesa cada mensaje en orden; los bytes de más quedan para la etapa siguiente y llegan al destino | `test_negotiation.py`, `test_early_data.py` |
| Usuario o contraseña vacíos, o de 255 bytes (el máximo de RFC 1929) con el *buffer* mínimo de 512 bytes | Los vacíos fallan; los de 255 bytes se leen completos sin desbordar y se validan normalmente | `test_auth.py` |
| Contraseña incorrecta | Falla sin demora artificial, deja un registro `auth-fail` y la contraseña nunca aparece en él | `test_auth.py` |
| Versión distinta de 5, o byte reservado distinto de cero | Responde `0x01` y cierra | `test_request.py` |
| Tipo de dirección desconocido; comando `BIND`, `UDP ASSOCIATE` o desconocido | Responde `0x08` o `0x07` | `test_replies.py` |
| Nombre vacío, con bytes de control, espacios, bytes no ASCII o solo `.` | Lo rechaza con `0x01` antes de resolverlo | `test_request.py` |
| Puerto 0 o dirección sin especificar (`0.0.0.0`, `::`) | Lo rechaza con `0x01` | `test_request.py` |
| Nombre que es una dirección literal (`"10.0.0.1"`) o termina en punto | La dirección literal no pasa por DNS; el punto final se respeta | `test_request.py` |
| Destino de loopback escrito como IP, como nombre (`"127.0.0.1"`) o abreviado (`"127.1"`) | Responde `0x02` | `test_replies.py` |
| Nombre que no resuelve, puerto cerrado, host que no contesta | Responde `0x04`, `0x05` o `0x06` respectivamente | `test_replies.py` |
| Respuesta de error con datos del cliente sin leer | La respuesta llega igual (cierre diferido) y el cierre ocurre a lo sumo a los 10 s | `test_close.py` |
| Un extremo cierra su lado de escritura | Se propaga al otro cuando se vació lo pendiente; el otro sentido sigue funcionando | `test_relay.py` |
| El destino no lee nunca | El proxy deja de leer del cliente (contrapresión); la memoria no crece | `test_relay.py` |
| El destino corta con *reset* | La sesión se cierra hacia el cliente sin afectar a otras | `test_relay.py` |
| Cliente que se conecta y no envía nada, o sesión inactiva | Se cierra al vencer el plazo de saludo o de inactividad | `test_timeouts.py` |
| Se alcanza `max-clients` o se agotan los descriptores | Ver sección 3.9; las sesiones abiertas siguen funcionando | `test_limits.py` |
| `SIGTERM` con sesiones a medias, y un segundo `SIGTERM` | El primero cierra las escuchas y vacía el registro con un plazo; el segundo termina enseguida | `test_shutdown.py` |
| Puerto de escucha ocupado | El servidor no arranca e informa el error | `test_shutdown.py` |
| Línea de administración de más de 512 bytes | `-ERR SYNTAX` y la sesión se recupera en la línea siguiente | `test_mgmt_protocol.py` |
| Cliente de administración que pide `LOG` y no lee la respuesta | Las sesiones SOCKS siguen retransmitiendo sin demora | `test_mgmt_protocol.py` |
| Conexión de administración número 33 | Se cierra sin saludo | `test_mgmt_protocol.py` |

## 7.4 Pruebas de estrés

```{.include drop-title=true shift=1}
docs/report/stress/results.md
```
