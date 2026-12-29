#ifndef PSN_NET_LOG_H
#define PSN_NET_LOG_H

#include <stddef.h>
#include <stdint.h>

/**
 * Inicializa el logger UDP no bloqueante.
 * Si target_ip es NULL o vacío, usa broadcast 255.255.255.255.
 * Devuelve 0 en éxito o -1 si falla la creación del socket (el logger seguirá
 * escribiendo por stdout para elfldr).
 */
int net_log_init(const char *target_ip, uint16_t port);

/**
 * Envía una línea formateada por UDP (si el socket está activo), ring buffer en RAM y stdout.
 */
void net_log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/**
 * Copia el historial reciente de logs en RAM (orden cronológico) a out.
 * Devuelve el número de bytes copiados (sin contar el terminador nulo).
 */
size_t net_log_copy_recent(char *out, size_t cap);

/**
 * Cierra el socket UDP del logger si estaba abierto.
 */
void net_log_close(void);

#endif /* PSN_NET_LOG_H */
