# 5. Posibles extensiones

Estas funcionalidades se consideraron y se dejaron para más adelante. Para cada una se indica por qué quedó afuera y qué haría falta para construirla. La lista se mantiene en el archivo `docs/extensions.md` del repositorio.

| Extensión | Por qué quedó afuera | Qué haría falta |
|---|---|---|
| Comando `BIND` | No lo pide el enunciado y los clientes habituales (curl, navegadores) no lo usan | Un segundo socket de escucha por pedido, dos respuestas y aceptar solo al par esperado |
| Comando `UDP ASSOCIATE` | No lo pide el enunciado; es un subsistema de retransmisión UDP aparte | Un socket UDP por asociación, el encabezado de encapsulamiento, una política de fragmentación y una vida atada a la sesión TCP |
| Selector con epoll (Linux) y kqueue (macOS) | `poll()` no es el cuello de botella a la escala pedida: en las mediciones el límite lo puso el sistema operativo (sección 7) | Dos implementaciones detrás de la misma interfaz del selector, elegidas al compilar |
| Guardar usuarios y ajustes en disco | Se permite que el estado sea volátil, y escribir archivos puede bloquear | Escribir a un archivo temporal protegido y renombrarlo, fuera del hilo principal |
| Archivo de configuración al iniciar | El documento de argumentos de la cátedra todavía no estaba publicado | Un formato chico y validado, documentado junto a las opciones |
| TLS para el protocolo de administración | Requiere una biblioteca aprobada por la cátedra | Aprobación de OpenSSL o mbedTLS y opciones para los certificados |
| Autenticación GSSAPI (RFC 1961) | No la pide el enunciado y es una dependencia pesada | Una biblioteca GSS-API y un entorno de pruebas con Kerberos |
| Cliente DNS propio no bloqueante | El conjunto acotado de hilos cumple con mucho menos riesgo | Formato de mensajes DNS, `resolv.conf`, reintentos y respaldo por TCP |
| Reglas de acceso por usuario (destinos permitidos y prohibidos) | No lo pide el enunciado | Una sintaxis de reglas en el protocolo de administración, con respuesta `0x02` al denegar |
| Cuotas de ancho de banda o de sesiones por usuario | No lo pide el enunciado | Un *token bucket* por usuario en la retransmisión |
| Analizadores de credenciales además de POP3 (FTP, HTTP Basic, SMTP AUTH) | El enunciado pide al menos POP3 | Un analizador por protocolo detrás de la interfaz de la segunda entrega |
| Exportar métricas en formato Prometheus | El protocolo de administración ya cubre el monitoreo | Un punto HTTP de solo lectura, o un comando que emita ese formato |
| Conexiones en paralelo al estilo *Happy Eyeballs* (RFC 8305) | Los intentos secuenciales cumplen con el enunciado con un estado más simple | Intentos escalonados en paralelo con cancelación, intercalando IPv6 e IPv4 |
| Reglas de destino configurables además de loopback | En la primera entrega solo hacía falta proteger el puerto de administración | Listas de redes permitidas y prohibidas por rol, administradas en caliente |
