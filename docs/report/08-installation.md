# 8. Guía de instalación detallada

La plataforma de referencia es Linux x86_64; el proyecto también compila y corre en macOS. No hace falta un instalador: se compila con `make` desde la raíz del repositorio y los binarios quedan en `bin/`.

## 8.1 Requisitos

Para compilar alcanza con un compilador de C11 y GNU make. Las pruebas unitarias necesitan además `pkg-config` y la biblioteca `check`, que se usa solo en los binarios de prueba y nunca en `socks5d` ni en `socks5ctl`. Python 3 corre el validador de la entrega.

En Ubuntu:

```sh
sudo apt-get update
sudo apt-get install build-essential pkg-config check libsubunit-dev python3
```

En macOS:

```sh
xcode-select --install
brew install pkg-config check python
```

## 8.2 Compilación

```sh
make          # compila socks5d y socks5ctl en modo release
make test     # compila y corre las pruebas unitarias
```

`make` sin argumentos usa el perfil `release`. Hay otros perfiles para desarrollo: `make debug` (sin optimizaciones y con símbolos), `make asan` (con AddressSanitizer y UndefinedBehaviorSanitizer), `make tsan` (con ThreadSanitizer) y `make profile` (para perfilado). `make asan` y `make tsan` también corren las pruebas unitarias. En Linux, `make test PROFILE=debug WRAPPER="valgrind --error-exitcode=99 --leak-check=full"` corre cada prueba bajo valgrind. `make clean` borra todo lo generado.

## 8.3 Qué genera la compilación

| Ubicación | Contenido |
|---|---|
| `bin/` | Copias de `socks5d` y `socks5ctl` del último perfil compilado |
| `build/<perfil>/` | Objetos, dependencias, binarios y resultados de pruebas de cada perfil |
| `dist/` | Archivos de la entrega (fuentes y binarios) con sus sumas SHA-256 |
| `docs/report/report.pdf` | Este informe |

## 8.4 Verificar un archivo de la entrega

Antes de descomprimir un archivo de la entrega, verificar su suma SHA-256 desde la carpeta que lo contiene:

```sh
sha256sum -c ARCHIVO.tar.gz.sha256          # Linux
shasum -a 256 -c ARCHIVO.tar.gz.sha256      # macOS
```

Luego, dentro de la carpeta descomprimida, `make` y `make test`.

## 8.5 Entorno de laboratorio opcional

`make lab` levanta con Docker Compose un entorno aislado con el proxy, destinos de prueba (eco, sumidero y fuente de datos), un DNS de prueba, un generador de carga y un monitor que corre `socks5ctl -w`. `make lab-down` lo apaga y borra todo lo que creó. La guía está en `tools/stress/README.md`.
