# 4. Limitaciones de la aplicación

- **Escala de `poll()`.** Cada llamada a `poll()` recorre todos los descriptores registrados, así que su costo crece linealmente con las sesiones abiertas. Hasta los miles de sesiones ese costo es de microsegundos; para decenas de miles de sesiones convendría epoll o kqueue (sección 5).
- **Máximo de sesiones medido.** {{MAXIMO}}
- **Estado volátil.** Los usuarios, los ajustes y las métricas viven en memoria. Los cambios hechos con `socks5ctl` se pierden al reiniciar el servidor.
- **Administración en texto plano.** El protocolo de administración no cifra nada, ni siquiera la contraseña de `LOGIN`. Por eso escucha solo en loopback por defecto. Agregar TLS requiere una biblioteca aprobada.
- **Contraseñas SOCKS en claro en la red.** RFC 1929 envía usuario y contraseña sin cifrar entre el cliente y el proxy. El hash con sal protege la base de usuarios, no la conexión.
- **Hash sin estiramiento de clave.** Las contraseñas se guardan con una sola pasada de SHA-256 con sal. Es suficiente para una base en memoria que nunca se escribe en disco, pero no resistiría un ataque de fuerza bruta si alguien obtuviera un volcado de memoria.
- **El cliente solo acepta direcciones numéricas.** `socks5ctl -L` no resuelve nombres; acepta `127.0.0.1`, `::1` u otra dirección numérica. Resolver un nombre podría bloquear.
- **Solo `CONNECT`.** `BIND` y `UDP ASSOCIATE` reciben la respuesta `0x07`.
- **Registro en archivo regular.** Un archivo regular siempre aparece como listo para escribir, así que vaciar el registro de accesos hacia un archivo puede esperar al disco. Las escrituras son chicas y acotadas; para una garantía estricta conviene redirigir la salida a un *pipe* (`socks5d | tee accesos.log`).
- **Opciones de línea de comandos.** Las opciones implementadas siguen la convención de la cátedra, pero solo cubren lo necesario para la primera entrega: no hay archivo de configuración ni opciones para cada ajuste; los ajustes se cambian con `socks5ctl` una vez iniciado el servidor.
