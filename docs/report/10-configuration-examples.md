# 10. Ejemplos de configuración y monitoreo

Los ejemplos siguientes se capturaron contra un servidor de demostración con un administrador `demo-admin`. Las salidas se generan con el script `tools/report/capture-examples.sh`, así que son las respuestas reales del servidor. Antes de los comandos se exportan las credenciales del administrador:

```sh
export S5MP_USER=demo-admin S5MP_PASS=demo-admin-pass
```

Métricas del servidor: contadores históricos, valores actuales y respuestas por código.

```{.include as=text}
docs/report/examples/socks5ctl-metrics.txt
```

Usuarios cargados al iniciar, con su rol y sus sesiones abiertas.

```{.include as=text}
docs/report/examples/socks5ctl-users.txt
```

Alta y baja de un usuario SOCKS.

```{.include as=text}
docs/report/examples/socks5ctl-user-add-del.txt
```

Consulta del límite de sesiones simultáneas y cambio en caliente. El nuevo valor se aplica a las próximas conexiones.

```{.include as=text}
docs/report/examples/socks5ctl-get-set.txt
```

Los tres registros de acceso que dejaron los ejemplos con curl de la sección 7: un acceso exitoso, una autenticación fallida y una conexión rechazada.

```{.include as=text}
docs/report/examples/socks5ctl-log.txt
```

Modo monitor: imprime las métricas una vez por segundo; se detuvo con Ctrl-C después de tres muestras.

```{.include as=text}
docs/report/examples/socks5ctl-watch.txt
```
