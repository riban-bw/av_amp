// WiFi station management, a small HTTP/1.0 server (lwIP raw API) and mDNS.
//
// Routes:
//   GET /                     web UI
//   GET /api/state            mixer state (JSON)
//   GET /api/meters           meters (JSON)
//   GET /api/cmd?c=<command>  run a command, reply {"ok":..,"reply":".."}

#include "net.h"
#include "control.h"
#include "settings.h"
#include "board_config.h"
#include "web_ui.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "lwip/tcp.h"
#include "lwip/netif.h"
#include "lwip/apps/mdns.h"

// ---------------------------------------------------------------------------
// WiFi
// ---------------------------------------------------------------------------
static bool inited;
static bool connecting;
static bool mdns_started;
static uint32_t retry_ms = 5000;
static absolute_time_t next_try;

static struct netif *sta_netif(void) {
    return &cyw43_state.netif[CYW43_ITF_STA];
}

bool net_present(void) { return true; }

const char *net_state_str(void) {
    if (!inited) return "starting";
    if (!settings.wifi_enabled) return "off";
    switch (cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA)) {
    case CYW43_LINK_UP: return "connected";
    case CYW43_LINK_JOIN:
    case CYW43_LINK_NOIP: return "connecting";
    case CYW43_LINK_BADAUTH: return "bad-password";
    case CYW43_LINK_NONET: return "no-network";
    case CYW43_LINK_FAIL: return "failed";
    default: return connecting ? "connecting" : "down";
    }
}

void net_ip_str(char *buf, size_t cap) {
    if (inited && cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA) == CYW43_LINK_UP)
        snprintf(buf, cap, "%s", ip4addr_ntoa(netif_ip4_addr(sta_netif())));
    else
        snprintf(buf, cap, "-");
}

static void start_connect(void) {
    if (!settings.wifi_enabled || !settings.wifi_ssid[0]) return;
    uint32_t auth = settings.wifi_pass[0] ? CYW43_AUTH_WPA2_AES_PSK : CYW43_AUTH_OPEN;
    printf("wifi: connecting to \"%s\"\n", settings.wifi_ssid);
    int rc = cyw43_arch_wifi_connect_async(settings.wifi_ssid, settings.wifi_pass[0] ? settings.wifi_pass : NULL, auth);
    connecting = rc == 0;
    next_try = make_timeout_time_ms(retry_ms);
}

void net_apply_settings(void) {
    if (!inited) return;
    cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    connecting = false;
    retry_ms = 5000;
    if (settings.wifi_enabled) start_connect();
}

void net_task(void) {
    if (!inited || !settings.wifi_enabled) return;
    int st = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    if (st == CYW43_LINK_UP) {
        if (connecting) {
            char ip[20];
            net_ip_str(ip, sizeof ip);
            printf("wifi: connected, http://%s/ or http://%s.local/\n", ip, DEVICE_HOSTNAME);
            connecting = false;
            retry_ms = 5000;
            if (!mdns_started) {
                mdns_resp_add_netif(sta_netif(), DEVICE_HOSTNAME);
                mdns_resp_add_service(sta_netif(), DEVICE_NAME, "_http", DNSSD_PROTO_TCP, 80, NULL, NULL);
                mdns_started = true;
            } else {
                mdns_resp_announce(sta_netif());
            }
        }
        return;
    }
    bool failed = st == CYW43_LINK_FAIL || st == CYW43_LINK_NONET || st == CYW43_LINK_BADAUTH ||
                  st == CYW43_LINK_DOWN;
    if (failed && time_reached(next_try)) {
        cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
        start_connect();
        if (retry_ms < 60000) retry_ms *= 2;
    }
}

// ---------------------------------------------------------------------------
// HTTP server
// ---------------------------------------------------------------------------
#define MAX_CONN     4
#define REQ_MAX      512
#define DYN_MAX      12288
#define HDR_MAX      256

typedef struct {
    bool used;
    struct tcp_pcb *pcb;
    char req[REQ_MAX];
    size_t req_len;
    char hdr[HDR_MAX];
    size_t hdr_len, hdr_off;
    const uint8_t *body;
    size_t body_len, body_off;
    int dyn;                      // index of dynamic buffer in use, or -1
    uint8_t idle_polls;
} conn_t;

static conn_t conns[MAX_CONN];
static char dyn_buf[2][DYN_MAX];
static bool dyn_used[2];

static void conn_free(conn_t *c) {
    if (c->dyn >= 0) dyn_used[c->dyn] = false;
    memset(c, 0, sizeof *c);
    c->dyn = -1;
}

static void conn_close(conn_t *c) {
    struct tcp_pcb *pcb = c->pcb;
    if (pcb) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        if (tcp_close(pcb) != ERR_OK) tcp_abort(pcb);
    }
    conn_free(c);
}

// Push as much of the response as lwIP will take. Close once everything is queued.
static void conn_send(conn_t *c) {
    struct tcp_pcb *pcb = c->pcb;
    while (c->hdr_off < c->hdr_len || c->body_off < c->body_len) {
        const void *p;
        size_t left;
        bool hdr = c->hdr_off < c->hdr_len;
        if (hdr) { p = c->hdr + c->hdr_off; left = c->hdr_len - c->hdr_off; }
        else { p = c->body + c->body_off; left = c->body_len - c->body_off; }
        size_t room = tcp_sndbuf(pcb);
        if (room == 0) break;
        size_t n = left < room ? left : room;
        if (n > 0xFFFF) n = 0xFFFF;
        if (tcp_write(pcb, p, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) break;
        if (hdr) c->hdr_off += n; else c->body_off += n;
    }
    tcp_output(pcb);
    if (c->hdr_off >= c->hdr_len && c->body_off >= c->body_len) conn_close(c);
}

static int url_decode(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (const char *p = in; *p && *p != '&' && *p != ' ' && o + 1 < cap; p++) {
        if (*p == '+') out[o++] = ' ';
        else if (*p == '%' && p[1] && p[2]) {
            char hex[3] = { p[1], p[2], 0 };
            out[o++] = (char)strtol(hex, NULL, 16);
            p += 2;
        } else out[o++] = *p;
    }
    out[o] = 0;
    return (int)o;
}

static int alloc_dyn(void) {
    for (int i = 0; i < 2; i++) if (!dyn_used[i]) { dyn_used[i] = true; return i; }
    return -1;
}

static void respond(conn_t *c, int status, const char *ctype, const uint8_t *body, size_t len) {
    const char *reason = status == 200 ? "OK" : status == 404 ? "Not Found" :
                         status == 503 ? "Service Unavailable" : "Bad Request";
    c->hdr_len = (size_t)snprintf(c->hdr, sizeof c->hdr,
        "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
        "Cache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
        status, reason, ctype, (unsigned)len);
    c->hdr_off = 0;
    c->body = body;
    c->body_len = len;
    c->body_off = 0;
    conn_send(c);
}

static void json_escape_into(char *dst, size_t cap, const char *src) {
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p && o + 7 < cap; p++) {
        if (*p == '"' || *p == '\\') { dst[o++] = '\\'; dst[o++] = (char)*p; }
        else if (*p == '\n') { dst[o++] = '\\'; dst[o++] = 'n'; }
        else if (*p < 0x20) o += (size_t)snprintf(dst + o, cap - o, "\\u%04x", *p);
        else dst[o++] = (char)*p;
    }
    dst[o] = 0;
}

static void handle_request(conn_t *c) {
    static const char json[] = "application/json";
    char *line_end = strstr(c->req, "\r\n");
    if (!line_end || strncmp(c->req, "GET ", 4) != 0) {
        respond(c, 400, "text/plain", (const uint8_t *)"bad request", 11);
        return;
    }
    *line_end = 0;
    char *path = c->req + 4;
    char *sp = strchr(path, ' ');
    if (sp) *sp = 0;

    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        respond(c, 200, "text/html; charset=utf-8", web_ui_html, web_ui_html_len);
        return;
    }
    if (strncmp(path, "/api/", 5) != 0) {
        respond(c, 404, "text/plain", (const uint8_t *)"not found", 9);
        return;
    }
    int d = alloc_dyn();
    if (d < 0) {
        respond(c, 503, "text/plain", (const uint8_t *)"busy", 4);
        return;
    }
    c->dyn = d;
    char *out = dyn_buf[d];
    size_t len;
    if (strcmp(path, "/api/state") == 0) {
        len = control_state_json(out, DYN_MAX);
    } else if (strcmp(path, "/api/meters") == 0) {
        len = control_meters_json(out, DYN_MAX);
    } else if (strncmp(path, "/api/cmd?c=", 11) == 0) {
        char cmd[192];
        static char reply[2048];
        static char esc[4096];
        url_decode(path + 11, cmd, sizeof cmd);
        control_exec(cmd, reply, sizeof reply);
        json_escape_into(esc, sizeof esc, reply);
        bool ok = strncmp(reply, "err", 3) != 0;
        len = (size_t)snprintf(out, DYN_MAX, "{\"ok\":%s,\"reply\":\"%s\"}", ok ? "true" : "false", esc);
        if (len >= DYN_MAX) len = DYN_MAX - 1;
    } else {
        respond(c, 404, "text/plain", (const uint8_t *)"not found", 9);
        return;
    }
    respond(c, 200, json, (const uint8_t *)out, len);
}

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    conn_t *c = (conn_t *)arg;
    if (!c) { if (p) pbuf_free(p); return ERR_OK; }
    if (!p || err != ERR_OK) {          // remote closed
        if (p) pbuf_free(p);
        conn_close(c);
        return ERR_OK;
    }
    bool already_responding = c->hdr_len != 0;
    if (!already_responding) {
        size_t room = REQ_MAX - 1 - c->req_len;
        size_t n = p->tot_len < room ? p->tot_len : room;
        pbuf_copy_partial(p, c->req + c->req_len, (u16_t)n, 0);
        c->req_len += n;
        c->req[c->req_len] = 0;
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    c->idle_polls = 0;
    if (!already_responding && (strstr(c->req, "\r\n\r\n") || c->req_len >= REQ_MAX - 1))
        handle_request(c);
    return ERR_OK;
}

static err_t on_sent(void *arg, struct tcp_pcb *pcb, u16_t len) {
    (void)pcb; (void)len;
    conn_t *c = (conn_t *)arg;
    if (c) { c->idle_polls = 0; conn_send(c); }
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    (void)err;
    conn_t *c = (conn_t *)arg;
    if (c) { c->pcb = NULL; conn_free(c); }   // pcb already freed by lwIP
}

static err_t on_poll(void *arg, struct tcp_pcb *pcb) {
    conn_t *c = (conn_t *)arg;
    if (!c) { tcp_abort(pcb); return ERR_ABRT; }
    if (++c->idle_polls > 20) {            // ~10 s idle
        tcp_arg(pcb, NULL);
        c->pcb = NULL;
        conn_free(c);
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    return ERR_OK;
}

static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err) {
    (void)arg;
    if (err != ERR_OK || !pcb) return ERR_VAL;
    conn_t *c = NULL;
    for (int i = 0; i < MAX_CONN; i++) if (!conns[i].used) { c = &conns[i]; break; }
    if (!c) { tcp_abort(pcb); return ERR_ABRT; }
    conn_free(c);
    c->used = true;
    c->pcb = pcb;
    tcp_arg(pcb, c);
    tcp_recv(pcb, on_recv);
    tcp_sent(pcb, on_sent);
    tcp_err(pcb, on_err);
    tcp_poll(pcb, on_poll, 1);   // every ~0.5 s
    return ERR_OK;
}

static void http_start(void) {
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!pcb || tcp_bind(pcb, IP_ANY_TYPE, 80) != ERR_OK) {
        printf("http: bind failed\n");
        return;
    }
    pcb = tcp_listen_with_backlog(pcb, MAX_CONN);
    tcp_accept(pcb, on_accept);
}

void net_init(void) {
    for (int i = 0; i < MAX_CONN; i++) conn_free(&conns[i]);
    cyw43_arch_enable_sta_mode();
    netif_set_hostname(sta_netif(), DEVICE_HOSTNAME);
    mdns_resp_init();
    http_start();
    inited = true;
    if (settings.wifi_enabled) start_connect();
    else printf("wifi: not configured (use: wifi <ssid> <password>)\n");
}
