# 6. Conclusiones

La primera entrega cumple con lo que pide el enunciado para el servidor y el protocolo de administración. `socks5d` atiende `CONNECT` hacia direcciones IPv4, IPv6 y nombres de dominio, autentica con usuario y contraseña, prueba cada dirección resuelta hasta que una funciona, informa cada falla con el código SOCKS5 más específico y deja un registro de cada acceso. Todo el tráfico pasa por un único selector no bloqueante, con lecturas y escrituras parciales tratadas como el caso normal y memoria acotada por sesión.

El protocolo S5MP y el cliente `socks5ctl` permiten, sin reiniciar el servidor, consultar las métricas pedidas (conexiones históricas, concurrentes y bytes transferidos), administrar usuarios y cambiar los ajustes. El protocolo está documentado como una especificación propia y sus ejemplos se verifican automáticamente contra el servidor.

{{CONCLUSION_STRESS}}

Lo que más nos enseñó el trabajo fue que la parte difícil de un servidor no bloqueante no es el camino feliz sino los bordes: mensajes que llegan de a un byte, clientes que no leen, nombres que no resuelven, cierres a medias y respuestas que se pierden si se cierra antes de tiempo. Escribir las decisiones con sus alternativas y probar cada borde por separado, en pruebas unitarias y contra el servidor real, fue lo que nos permitió cambiar el diseño sin romper lo que ya funcionaba.

Para la segunda entrega quedan los analizadores de credenciales (POP3), que ya tienen su interfaz y su punto de enganche en la retransmisión, y las extensiones de la sección 5 que el equipo decida priorizar.
