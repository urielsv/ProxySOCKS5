# 11. Documento de diseño del proyecto

## 11.1 Visión general

El servidor corre en un único hilo con un **selector**: un bucle que espera con `poll()` a que alguno de los sockets registrados esté listo para leer o escribir, o a que venza algún plazo, y llama a la función asociada a ese socket. Todos los sockets son no bloqueantes y cada operación de red pasa por el selector; ningún código espera de forma bloqueante. La única excepción es la resolución de nombres, que corre en un conjunto fijo de hilos auxiliares y avisa al selector cuando termina escribiendo un byte en un *pipe* (técnica *self-pipe*).

Cada sesión SOCKS es una **máquina de estados**. Cada estado declara qué le interesa (leer del cliente, escribir al destino, nada) y su plazo. Los analizadores de cada mensaje (saludo, autenticación, pedido) procesan los bytes a medida que llegan, sin necesitar el mensaje completo, y la retransmisión usa dos *buffers* de tamaño fijo, uno por sentido. La memoria por sesión es, por lo tanto, constante.

## 11.2 Capas y módulos

El código está organizado en capas; cada una depende solo de las de abajo, y las de arriba se enganchan mediante estructuras de punteros a función (los *handlers* que registra cada módulo en el selector).

```text
src/
├── common/        buffer, analizador genérico, utilidades de direcciones, opciones, registro
├── core/          selector (poll, self-pipe, plazos), máquina de estados, resolución de nombres
├── server/
│   ├── main.c     arranque: argumentos, sockets de escucha, señales, bucle principal
│   ├── socks5/    saludo, autenticación, pedido, conexión al destino, retransmisión, sesión
│   ├── access/    usuarios y roles, SHA-256, ajustes, métricas, registro de accesos
│   ├── mgmt/      protocolo de administración: lectura de líneas, comandos, sesión
│   └── dissect/   interfaz de analizadores de credenciales (para la segunda entrega)
└── client/        socks5ctl, sobre el mismo selector
tests/             pruebas unitarias, con la misma estructura que src/
```

Las dependencias van en una sola dirección: `main → {socks5, mgmt} → {access, dissect} → core → common`. Los módulos SOCKS y de administración nunca se llaman entre sí; los dos leen y cambian el estado compartido (usuarios, ajustes, métricas) solo a través de `access/`. Los comandos de administración son funciones puras que reciben un comando y el estado y devuelven la respuesta, así que se prueban sin sockets.

![Capas de la arquitectura](../diagrams/export/architecture-layers.png){width=95%}

## 11.3 El bucle de eventos

En cada vuelta, el selector calcula el plazo más cercano, llama a `poll()` con ese tiempo de espera, atiende los sockets listos y luego los plazos vencidos. Los hilos de resolución nunca tocan las sesiones: dejan el resultado en una cola de completados y despiertan al selector, que lo entrega a la sesión en el hilo principal. Si la sesión se cerró mientras esperaba, el pedido queda marcado como cancelado y el resultado se descarta.

![Un hilo de selector y el conjunto de hilos de resolución](../diagrams/export/event-loop.png){width=95%}

![Capas del núcleo de eventos](../diagrams/export/event-loop-layers.png){width=95%}

![Una iteración del selector](../diagrams/export/selector-dispatch.png){width=95%}

![Ciclo de vida de un pedido de resolución](../diagrams/export/resolver-job-lifecycle.png){width=95%}

![Despertar al selector con el self-pipe](../diagrams/export/self-pipe-wake.png){width=95%}

## 11.4 La sesión SOCKS5

Una sesión pasa por: lectura del saludo, respuesta del saludo, lectura y respuesta de la autenticación, lectura del pedido, resolución del nombre si hace falta, conexión al destino (probando direcciones de a una), respuesta y retransmisión. Ante una falla con respuesta para enviar, pasa a enviar el error y al cierre diferido. Los plazos por estado son los de la sección 2.1.

En la retransmisión, el servidor lee de un lado solo mientras el *buffer* hacia el otro lado tiene lugar, y escribe mientras tiene datos. Así, un destino lento frena solo a su cliente, nunca al resto del servidor.

![Máquina de estados de una sesión SOCKS5](../diagrams/export/session-state-machine.png){width=95%}

## 11.5 Decisiones de diseño principales

| Tema | Decisión | Motivo |
|---|---|---|
| Multiplexación | `poll()` | `select()` no soporta descriptores mayores a 1024; epoll y kqueue no son portables y su ventaja aparece mucho más allá de la carga pedida |
| Resolución de nombres | Conjunto fijo de hilos con cola acotada | `getaddrinfo()` bloquea; un cliente DNS propio era un proyecto aparte |
| Comandos SOCKS | Solo `CONNECT` | Es lo que pide el enunciado; el esfuerzo fue a robustez y rendimiento |
| Autenticación | Obligatoria por defecto | Un proxy abierto es un relé para terceros y el registro necesita saber quién se conectó |
| Usuarios | Una sola base con roles `user` y `admin` | Una sola implementación de validación y hash; los administradores también usan el proxy |
| Contraseñas | SHA-256 con sal, comparación en tiempo constante | No se guardan en claro ni aparecen en registros; implementación propia verificada con los vectores de prueba del NIST |
| Protocolo de administración | Texto sobre TCP, solo en loopback | Se prueba a mano con `nc`; viaja en claro, por eso no se expone |
| Destinos de loopback | Prohibidos por defecto | Protegen al puerto de administración de los usuarios SOCKS |
| Estado | Solo en memoria | El enunciado lo permite y escribir archivos puede bloquear |
| Registro de accesos | *Buffer* circular vaciado por el selector | Ninguna sesión llama a `write()` sobre el registro |
| Intentos de conexión | Secuenciales, en el orden del sistema | Cumple con probar todas las direcciones con el estado mínimo |
| Cliente | Usa el mismo selector no bloqueante | La condición de E/S no bloqueante aplica a todo el sistema |
| Compilación | Un único Makefile con perfiles | `make` compila todo; los perfiles agregan sanitizadores y perfilado |

El repositorio guarda cada decisión con sus alternativas en `docs/adr/`, y la lista completa de requisitos, con su origen en el enunciado, en `docs/requirements/`.
