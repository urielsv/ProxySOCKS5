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

Una sesión pasa por: lectura del saludo, respuesta del saludo, lectura y respuesta de la autenticación, lectura del pedido, resolución del nombre si hace falta, conexión al destino (probando direcciones de a una), respuesta y retransmisión. Ante una falla con respuesta para enviar, pasa a enviar el error y al cierre diferido. Los plazos por estado son los de la sección 2.2.

En la retransmisión, el servidor lee de un lado solo mientras el *buffer* hacia el otro lado tiene lugar, y escribe mientras tiene datos. Así, un destino lento frena solo a su cliente, nunca al resto del servidor.

![Máquina de estados de una sesión SOCKS5](../diagrams/export/session-state-machine.png){width=95%}

## 11.5 Decisiones de diseño principales

Cada fila resume una decisión, lo que descartamos y por qué. El repositorio guarda cada decisión completa, con sus consecuencias, en un documento propio dentro de la carpeta `docs/adr/`.

| Tema | Decisión | Alternativas descartadas | Motivo |
|--------|----------|------------|--------------------------|
| Multiplexación | `poll()` | `select()`/`pselect()` del material; epoll (Linux) y kqueue (macOS) | `select()` no admite descriptores mayores a 1023 y el servidor no pasaría de unas 510 sesiones. epoll y kqueue no son POSIX y exigen dos implementaciones; su ventaja aparece con decenas de miles de sesiones, y en las mediciones el primer límite fue el sistema operativo (sección 7.4) |
| Resolución de nombres | 16 hilos con una cola de 1024 pedidos | Un hilo por pedido (el material); `getaddrinfo_a()`; un cliente DNS propio; c-ares | Un hilo por pedido no se puede esperar al apagar y causa uso de memoria liberada. `getaddrinfo_a()` solo existe en glibc. Un cliente DNS propio es un proyecto aparte. c-ares requiere aprobación de la cátedra |
| Comandos SOCKS | Solo `CONNECT` | `BIND`; `UDP ASSOCIATE` | Es lo que pide el enunciado; los otros dos son subsistemas aparte (sección 2.2) |
| Protocolo de administración | Texto sobre TCP, solo en loopback | Binario sobre TCP; binario sobre UDP; HTTP con JSON | El texto se prueba a mano con `nc`. UDP obliga a resolver pérdidas, repeticiones y autenticación por datagrama. HTTP y JSON necesitan dos analizadores más |
| Usuarios | Una sola base con roles `user` y `admin` | Credenciales de administración separadas, con su propia opción | Una sola implementación de validación y hash, y el modelo de roles queda explícito |
| Contraseñas | SHA-256 con sal, comparación en tiempo constante | En claro en memoria | Una contraseña en claro se filtra con cualquier volcado o error de impresión; el hash es barato. No hay estiramiento de clave (limitación en la sección 4) |
| Autenticación | Obligatoria por defecto; `no-auth` opcional | Sin autenticación mientras no haya usuarios; ofrecer siempre ambos métodos | Un servidor sin usuarios sería un relé abierto sin aviso. Si se ofrecen ambos, los clientes que prefieren `0x00` nunca se autentican y el registro no sabe quién se conectó |
| Estado | Solo en memoria | Escribir a un archivo en cada cambio; archivo de configuración al iniciar | Escribir un archivo regular puede bloquear y no se puede multiplexar; un corte a mitad de escritura lo corrompe |
| Registro de accesos | *Buffer* circular vaciado por el selector | `fprintf` desde la sesión; `syslog`; un hilo dedicado | Los dos primeros bloquean; un hilo de registro agrega estado compartido |
| Intentos de conexión | Secuenciales, en el orden del sistema | *Happy Eyeballs* (RFC 8305); informar la primera falla | El enunciado pide probar las demás direcciones, no minimizar la latencia. La primera falla suele ser la menos útil |
| Destinos de loopback | Prohibidos por defecto | Permitir todo; listas de redes configurables | Permitir todo deja al puerto de administración a un `CONNECT` de cualquier usuario. Las listas configurables necesitan un lenguaje de reglas |
| Cliente | Usa el mismo selector no bloqueante | E/S bloqueante con `SO_RCVTIMEO` | Ahorraba un día de trabajo, con el riesgo de no cumplir la condición de E/S no bloqueante |
| Compilación | Un único Makefile con perfiles | Un Makefile por directorio; CMake o Meson | Un *make* por directorio ve solo parte de las dependencias y esconde errores. El enunciado pide `make`, y un generador sería una herramienta más para instalar |

## 11.6 Qué guarda el servidor y dónde

El servidor no lee ni escribe archivos propios. Todo su estado vive en memoria y se pierde al reiniciar:

- **Usuarios.** Se cargan al iniciar desde la línea de comandos (`-u` para usuarios, `-a` para administradores) y se cambian en caliente con `socks5ctl`. Las contraseñas se guardan solo como hash con sal. La base admite hasta 256 usuarios; pasado ese número, `USER ADD` responde `-ERR LIMIT`.
- **Ajustes.** Arrancan siempre con los valores por defecto de la sección 2.3 (la línea de comandos solo fija direcciones, puertos, usuarios y `-N`) y se cambian en caliente con `socks5ctl`.
- **Métricas.** Contadores enteros que se reinician con el servidor, como permite el enunciado.
- **Registro de accesos.** Cada línea se escribe por la salida estándar y además queda en un *buffer* circular de los últimos 1024 registros, que responde al comando `LOG`. Si se quiere conservar en disco, es el operador quien redirige la salida (sección 9).
- **Resultados de DNS.** No se guardan (sección 3.3).

Esta decisión evita escrituras a disco, que pueden bloquear, y la posibilidad de un archivo corrupto si el servidor se corta a mitad de escritura. Guardar usuarios y ajustes en disco figura entre las extensiones (sección 5).

## 11.7 Qué es obligatorio, qué es opcional y qué agregamos

El enunciado usa las palabras de RFC 2119: DEBE es obligatorio y PUEDE es opcional. Además, algunas funciones del servidor existen pero vienen desactivadas, y otras las agregamos nosotros. Las tres categorías se mezclan fácilmente, así que las separamos.

**Lo que el enunciado deja como opcional, y lo que hicimos.**

| El enunciado dice que se PUEDE… | Qué hicimos | Por qué |
|---|---|---|
| Perder las métricas al reiniciar | Las métricas son volátiles | Persistirlas obligaría a escribir archivos, que pueden bloquear |
| Permitir cambiar en caliente otros ajustes, como memoria de E/S o plazos | Sí: 12 ajustes, incluidos `io-buffer-size`, `max-clients` y los cinco plazos | Ajustar plazos y límites sin reiniciar es lo que un operador necesita ante una carga inesperada |
| Usar el código publicado por la cátedra | Lo usamos como referencia y lo reescribimos (sección 3.1) | Tenía límites que no se podían corregir sin cambiar su diseño |

RFC 1928 también tiene sus propias opciones y obligaciones. `BIND` y `UDP ASSOCIATE` son parte del protocolo, pero el enunciado pide solo conexiones TCP salientes; GSSAPI es obligatorio en la RFC, pero el enunciado pide solo usuario y contraseña. En los dos casos manda el enunciado (sección 2.2).

**Funciones que existen pero vienen desactivadas.** Las desactivamos porque relajan la seguridad. Cada una se activa con un solo comando cuando hace falta:

| Ajuste | Para qué sirve | Por qué viene desactivado |
|---|---|---|
| `no-auth` | Aceptar clientes sin usuario ni contraseña, por ejemplo en una demostración | Un proxy abierto sirve de relé a cualquiera y el registro no sabe quién se conectó |
| `allow-loopback` | Llegar a servicios de la misma máquina, por ejemplo en pruebas | Cualquier usuario SOCKS llegaría al puerto de administración |
| `keep-sessions-on-delete` | Mantener abiertas las sesiones de un usuario borrado | Borrar a un usuario debe cortar su acceso de inmediato |

**Lo que agregamos sin que el enunciado lo pida.** Entre otras cosas: el rechazo explícito de `BIND` y `UDP ASSOCIATE`, los plazos por etapa, el límite de clientes y la respuesta al agotamiento de descriptores, el cierre diferido, la protección de loopback, los roles de usuario, la demora creciente ante fallas de `LOGIN`, el apagado ordenado con señales, y el objetivo de 1000 sesiones en lugar de 500. El repositorio lista cada agregado con su motivo en `docs/requirements/extras.md`, para que se pueda distinguir lo pedido de lo propio.

## 11.8 Proceso de desarrollo

Trabajamos con desarrollo guiado por especificaciones (*spec-driven development*, SDD): antes de escribir código, cada parte del sistema pasa por requisitos, diseño y tareas escritos en el repositorio.

1. **Requisitos.** Traducimos el enunciado a un catálogo de requisitos numerados en `docs/requirements/`, separados en funcionales, no funcionales, restricciones y requisitos de la entrega. Cada requisito indica de qué parte del enunciado sale, o si lo agregamos nosotros.
2. **Decisiones.** Cada decisión con alternativas reales queda escrita en un documento propio en `docs/adr/`: el contexto, las opciones consideradas, la elegida y sus consecuencias. Hay 24.
3. **Especificaciones.** Cada área del sistema tiene una especificación en `docs/specs/` con requisitos, diseño y una lista de tareas, por ejemplo `0002-event-loop-core` o `0003-socks5-session`. Hay siete, desde la compilación hasta este informe.
4. **Tareas y cambios.** Las tareas se publican como *issues* en GitHub y cada cambio entra por un *pull request* a la rama principal, con mensajes en formato Conventional Commits que citan los requisitos que cubren.
5. **Verificación.** Cada prueba indica en un comentario qué requisito verifica, así que se puede rastrear cada requisito hasta su código y su prueba.

Usamos asistentes de programación (Kiro, Claude Code, Codex) con un conjunto común de instrucciones en `AGENTS.md` y habilidades compartidas en `.agents/skills/`. Una de ellas, `nio-review`, revisa cada cambio buscando llamadas bloqueantes, lecturas y escrituras parciales mal tratadas y descriptores que no se cierran, que es la condición de aprobación del trabajo. Escribir todo en el repositorio, y no en herramientas externas, nos permitió trabajar en paralelo sin perder las razones de cada decisión, y hace que la entrega incluya ese razonamiento.

El repositorio guarda la lista completa de requisitos, con su origen en el enunciado, en `docs/requirements/`.
