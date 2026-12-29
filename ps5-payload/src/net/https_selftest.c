#include "net_log.h"
#include "psn_http.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>

static int test_host(const char *host, const char *url) {
    uint32_t ip_be = 0;
    char src[32] = {0};
    int drc = psn_dns_resolve_ipv4(host, &ip_be, src, sizeof(src));
    struct in_addr ia;
    ia.s_addr = ip_be;
    net_log_printf("[https_selftest] DNS %s -> rc=%d ip=%s via=%s",
                   host, drc, (drc == 0) ? inet_ntoa(ia) : "0.0.0.0", src);
    if (drc != 0) {
        return -1;
    }

    psn_http_response_t resp;
    int hrc = psn_http_request("GET", url,
                               "Accept: application/json\r\n"
                               "User-Agent: Mozilla/5.0 (Linux; Android 13) PSApp-PS5/0.1\r\n",
                               NULL, 0, &resp);
    net_log_printf("[https_selftest] HTTPS %s -> rc=%d status=%d body_len=%zu err='%s'",
                   url, hrc, resp.status_code, resp.body_len, resp.error);
    psn_http_free_response(&resp);
    return (hrc == 0 && resp.status_code > 0) ? 0 : -1;
}

int main(void) {
    const char *log_host = getenv("PSN_LOG_HOST");
    (void)net_log_init(log_host, 9099);

    net_log_printf("[https_selftest] Iniciando prueba TLS/HTTPS en PS5...");
    int r1 = test_host("ca.account.sony.com",
                       "https://ca.account.sony.com/api/authz/v3/oauth/authorize");
    int r2 = test_host("m.np.playstation.com",
                       "https://m.np.playstation.com/api/sessionManager/v2/users/me/partySessions");

    net_log_printf("[https_selftest] RESULT: %s (r1=%d r2=%d)",
                   (r1 == 0 && r2 == 0) ? "PASS" : "FAIL", r1, r2);
    net_log_close();
    return (r1 == 0 && r2 == 0) ? 0 : 1;
}
