# 7. Ejemplos de prueba

## 7.1 Estrategia de pruebas

Probamos el sistema en cinco niveles:

- **Pruebas unitarias** en C con la biblioteca `check`, en `tests/`, con la misma estructura que `src/`. Cubren los *buffers*, los analizadores de cada mensaje SOCKS (incluso enviados de a un byte), el selector y sus plazos, la máquina de estados, la resolución de nombres, la base de usuarios, SHA-256 contra los vectores del NIST, los ajustes, las métricas y cada comando de administración. Se corren con `make test`.
- **Pruebas de conformidad** en Python (`tools/conformance/`), que levantan el servidor real y le hablan por la red: negociación de métodos, autenticación, cada código de respuesta (incluidos el plazo de conexión vencido y los destinos de loopback), mensajes partidos al azar o enviados todos juntos, el cierre diferido, la contrapresión con un destino que no lee, el límite de clientes, el apagado con `SIGTERM` y todo el protocolo de administración, incluidos los ejemplos de su especificación reproducidos byte a byte. Se corren con `make conformance`.
- **Pruebas de punta a punta** con clientes reales: `curl` descarga un archivo de 1 MiB a través del proxy, por nombre y por dirección, y se compara su SHA-256.
- **Sanitizadores**: las mismas pruebas corren compiladas con AddressSanitizer, UndefinedBehaviorSanitizer y ThreadSanitizer (`make asan`, `make tsan`), y bajo valgrind en Linux.
- **Pruebas de estrés** con un generador de carga propio (sección 7.3).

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

## 7.3 Pruebas de estrés

```{.include drop-title=true shift=1}
docs/report/stress/results.md
```
