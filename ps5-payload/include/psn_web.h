#ifndef PSN_WEB_H
#define PSN_WEB_H

#include <stdint.h>

typedef void (*psn_stop_cb_t)(void);

int psn_web_start(uint16_t port, psn_stop_cb_t on_stop);
void psn_web_stop(void);
void ps5_tv_notify(const char *text);
void ps5_tv_notify_action(int kind, const char *text, const char *action, const char *target);

#endif /* PSN_WEB_H */
