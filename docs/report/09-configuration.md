# 9. Instrucciones de configuración

## 9.1 Iniciar el servidor

El servidor se configura con opciones de línea de comandos al iniciar y con el protocolo de administración mientras corre. Los usuarios, los ajustes y las métricas viven solo en memoria: al reiniciar el servidor se vuelve a los valores por defecto y solo existen los usuarios indicados al iniciar.

```text
Usage: socks5d [OPTION]...
  -h             Show this help
  -v             Show the server version
  -l ADDRESS     Numeric SOCKS listen address
  -p PORT        SOCKS port (default 1080)
  -L ADDRESS     Numeric management listen address (default 127.0.0.1)
  -P PORT        Management port (default 8080)
  -u NAME:PASS   Seed a SOCKS user
  -a NAME:PASS   Seed an administrator
  -N             Disable dissectors
```

| Opción | Significado |
|---|---|
| `-l DIRECCIÓN` | Dirección numérica donde escucha SOCKS (por defecto, todas las de IPv4 e IPv6) |
| `-p PUERTO` | Puerto SOCKS (por defecto 1080) |
| `-L DIRECCIÓN` | Dirección numérica de administración (por defecto `127.0.0.1`) |
| `-P PUERTO` | Puerto de administración (por defecto 8080) |
| `-u NOMBRE:CLAVE` | Crea un usuario SOCKS (rol `user`); se puede repetir |
| `-a NOMBRE:CLAVE` | Crea un administrador (rol `admin`), que también puede usar el proxy |
| `-N` | Desactiva los analizadores de credenciales |
| `-h`, `-v` | Ayuda y versión |

Las letras de las opciones siguen el documento de argumentos de la cátedra. El servidor borra de su lista de argumentos las contraseñas recibidas para que no se vean con `ps`.

Ejemplo: un administrador y un usuario.

```sh
bin/socks5d -a admin:clave-admin -u alice:clave-alice
```

## 9.2 Roles y valores por defecto

- El rol `user` solo puede autenticarse en SOCKS. El rol `admin` además puede usar el protocolo de administración.
- La autenticación SOCKS con usuario y contraseña es obligatoria por defecto. Un servidor sin usuarios rechaza todas las sesiones y lo avisa en el registro.
- La administración escucha solo en loopback por defecto porque el protocolo viaja en texto plano. Si se elige otra dirección, el servidor emite una advertencia.
- Los destinos de loopback están prohibidos por defecto (ver sección 2.1).
- Se aceptan hasta 1000 sesiones SOCKS simultáneas por defecto (ajuste `max-clients`). Las conexiones que superan el límite se cierran y se cuentan en una métrica.

## 9.3 Cambiar la configuración en caliente

Con `socks5ctl` se leen y cambian los ajustes de la tabla de la sección 2.2 sin reiniciar. `SETTINGS` muestra todos, `GET <nombre>` uno, y `SET <nombre> <valor>` lo cambia. Cada ajuste se aplica a lo que empieza después del cambio: por ejemplo, un `max-clients` más bajo no corta sesiones abiertas, sino que limita las próximas aceptaciones.

```sh
export S5MP_USER=admin S5MP_PASS=clave-admin
bin/socks5ctl SETTINGS
bin/socks5ctl GET max-clients
bin/socks5ctl SET max-clients 256
bin/socks5ctl USER ADD bob user clave-bob
```

Opciones del cliente:

```text
Usage: socks5ctl [-L address] [-P port] [-u user:pass] [-w seconds] [command [arg...]]
  -h             Show this help
  -v             Show version
  -L address     Numeric management address (default 127.0.0.1)
  -P port        Management port, 1..65535 (default 8080)
  -u user:pass   Administrator credentials, overriding S5MP_USER/S5MP_PASS
  -w seconds     Print METRICS every 1..3600 seconds until SIGINT
Commands: HELP, QUIT, METRICS [USERS], USERS, USER ADD/DEL/PASSWD/ROLE,
          SETTINGS, GET, SET, LOG [count], CREDS [count]
Exit codes: 0 success, 1 server error, 2 usage error, 3 connection/protocol error
```

`-L` y `-P` tienen el mismo significado que en el servidor. Las credenciales se toman de `S5MP_USER` y `S5MP_PASS`, o de `-u`, que tiene prioridad. `-w N` muestra las métricas cada `N` segundos hasta Ctrl-C.

El registro de accesos sale por la salida estándar y el registro operativo por la salida de error. Para guardar los accesos en un archivo sin riesgo de bloquear, conviene usar un *pipe*: `bin/socks5d -a admin:clave | tee accesos.log`.
