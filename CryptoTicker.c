#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/rtc.h"
#include "lwip/altcp.h"
#include "lwip/altcp_tls.h"
#include "lwip/dns.h"
#include "mbedtls/ssl.h"
#include "mbedtls/aes.h"
#include "mbedtls/bignum.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/md5.h"
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"
#include "mbedtls/sha512.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"
#include "EPD_2in9_V2.h"
#include "GUI_Paint.h"

#define NTP_SERVER      "pool.ntp.org"
#define NTP_PORT        123
#define NTP_MSG_LEN     48
#define NTP_DELTA       2208988800u // seconds from 1900-01-01 (NTP epoch) to 1970-01-01 (Unix epoch)
#define NTP_TIMEOUT_MS  10000

#define HTTPS_PORT          443
#define HTTP_BUF_SIZE       8192    // headers + body; responses beyond this are truncated
#define HTTP_TIMEOUT_MS     15000

#define PRICE_HOST          "query1.finance.yahoo.com"
#define PRICE_PATH_FMT      "/v8/finance/chart/%s?range=0m"

#define PRICE_INTERVAL_MS   (326 * 1000)    // time between price history points

// Shared between ntp_get_time() and the lwIP callbacks. Static so a late
// callback after a timeout never writes to a dead stack frame.
static struct {
    ip_addr_t server;
    volatile bool dns_done;
    volatile bool dns_ok;
    volatile bool done;
    time_t utc;
} ntp_state;

static void ntp_dns_found(const char *name, const ip_addr_t *ipaddr, void *arg)
{
    (void)name; (void)arg;
    if (ipaddr) {
        ntp_state.server = *ipaddr;
        ntp_state.dns_ok = true;
    }
    ntp_state.dns_done = true;
}

static void ntp_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                     const ip_addr_t *addr, u16_t port)
{
    (void)arg; (void)pcb;
    uint8_t mode    = pbuf_get_at(p, 0) & 0x07;
    uint8_t stratum = pbuf_get_at(p, 1);

    // Accept only a valid server-mode (4) reply from the server we asked
    if (ip_addr_cmp(addr, &ntp_state.server) && port == NTP_PORT &&
        p->tot_len == NTP_MSG_LEN && mode == 4 && stratum != 0) {
        // Transmit timestamp (seconds part) lives at byte offset 40
        uint8_t s[4];
        pbuf_copy_partial(p, s, sizeof s, 40);
        uint32_t ntp_secs = ((uint32_t)s[0] << 24) | ((uint32_t)s[1] << 16) |
                            ((uint32_t)s[2] << 8)  |  (uint32_t)s[3];
        ntp_state.utc  = (time_t)(ntp_secs - NTP_DELTA);
        ntp_state.done = true;
    }
    pbuf_free(p);
}

// Poll the Wi-Fi driver until *flag is set or the deadline passes
static bool net_wait(volatile bool *flag, absolute_time_t deadline)
{
    while (!*flag && !time_reached(deadline)) {
        cyw43_arch_poll();
        cyw43_arch_wait_for_work_until(deadline);
    }
    return *flag;
}

// Query NTP_SERVER once. Returns true and sets *out (UTC, Unix time) on success.
static bool ntp_get_time(time_t *out)
{
    memset(&ntp_state, 0, sizeof ntp_state);
    absolute_time_t deadline = make_timeout_time_ms(NTP_TIMEOUT_MS);

    // Resolve the server name
    cyw43_arch_lwip_begin();
    err_t err = dns_gethostbyname(NTP_SERVER, &ntp_state.server, ntp_dns_found, NULL);
    cyw43_arch_lwip_end();
    if (err == ERR_OK) {
        ntp_state.dns_ok = ntp_state.dns_done = true;   // answered from cache
    } else if (err != ERR_INPROGRESS) {
        printf("NTP: DNS request failed (%d)\n", err);
        return false;
    }
    if (!net_wait(&ntp_state.dns_done, deadline) || !ntp_state.dns_ok) {
        printf("NTP: could not resolve %s\n", NTP_SERVER);
        return false;
    }

    // Send a 48-byte client request: LI = 0, version = 3, mode = 3 (client)
    cyw43_arch_lwip_begin();
    struct udp_pcb *pcb = udp_new();
    struct pbuf *p = pcb ? pbuf_alloc(PBUF_TRANSPORT, NTP_MSG_LEN, PBUF_RAM) : NULL;
    if (!p) {
        if (pcb) udp_remove(pcb);
        cyw43_arch_lwip_end();
        printf("NTP: out of memory\n");
        return false;
    }
    udp_recv(pcb, ntp_recv, NULL);
    uint8_t *req = (uint8_t *)p->payload;
    memset(req, 0, NTP_MSG_LEN);
    req[0] = 0x1b;
    udp_sendto(pcb, p, &ntp_state.server, NTP_PORT);
    pbuf_free(p);
    cyw43_arch_lwip_end();

    bool ok = net_wait(&ntp_state.done, deadline);

    cyw43_arch_lwip_begin();
    udp_remove(pcb);
    cyw43_arch_lwip_end();

    if (!ok) {
        printf("NTP: no reply from %s\n", NTP_SERVER);
        return false;
    }
    *out = ntp_state.utc;
    return true;
}

// Set the hardware RTC to local time (UTC + UTC_OFFSET hours)
static void rtc_set_local(time_t utc)
{
    time_t local = utc + (time_t)(UTC_OFFSET * 3600);
    struct tm tm;
    gmtime_r(&local, &tm);
    datetime_t dt = {
        .year  = (int16_t)(tm.tm_year + 1900),
        .month = (int8_t)(tm.tm_mon + 1),
        .day   = (int8_t)tm.tm_mday,
        .dotw  = (int8_t)tm.tm_wday,
        .hour  = (int8_t)tm.tm_hour,
        .min   = (int8_t)tm.tm_min,
        .sec   = (int8_t)tm.tm_sec,
    };
    rtc_set_datetime(&dt);
    // A new value takes up to 3 RTC clock cycles (~64 us) to become readable
    sleep_us(64);
}

// Format an RTC reading as "YYYY-MM-DD" and "hh:mm"
static void format_datetime(const datetime_t *dt, char *date, size_t date_len,
                            char *time, size_t time_len)
{
    snprintf(date, date_len, "%04d-%02d-%02d", dt->year, dt->month, dt->day);
    snprintf(time, time_len, "%02d:%02d", dt->hour, dt->min);
}

/* ------------------------------------------------------------------------ */
/* Minimal HTTPS GET client (lwIP altcp + mbedTLS, HTTP/1.0)                */
/* ------------------------------------------------------------------------ */

static char http_buf[HTTP_BUF_SIZE];

// Shared between https_get() and the lwIP callbacks (static for the same
// reason as ntp_state)
static struct {
    struct altcp_pcb *pcb;
    ip_addr_t server;
    volatile bool dns_done;
    volatile bool dns_ok;
    volatile bool done;
    volatile bool ok;
    size_t len;
    char request[256];
} http_state;

static struct altcp_tls_config *tls_config;

// Detach callbacks and close the connection (call with the lwIP lock held)
static void http_close(void)
{
    struct altcp_pcb *pcb = http_state.pcb;
    if (!pcb) return;
    http_state.pcb = NULL;
    altcp_arg(pcb, NULL);
    altcp_recv(pcb, NULL);
    altcp_err(pcb, NULL);
    if (altcp_close(pcb) != ERR_OK) {
        altcp_abort(pcb);
    }
}

static void http_dns_found(const char *name, const ip_addr_t *ipaddr, void *arg)
{
    (void)name; (void)arg;
    if (ipaddr) {
        http_state.server = *ipaddr;
        http_state.dns_ok = true;
    }
    http_state.dns_done = true;
}

// Called once the TCP connection and TLS handshake are complete
static err_t http_connected(void *arg, struct altcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK) {
        http_state.done = true;
        return err;
    }
    err = altcp_write(pcb, http_state.request, strlen(http_state.request), TCP_WRITE_FLAG_COPY);
    if (err == ERR_OK) {
        err = altcp_output(pcb);
    }
    if (err != ERR_OK) {
        printf("HTTP: failed to send request (%d)\n", err);
        http_close();
        http_state.done = true;
    }
    return ERR_OK;
}

static err_t http_recv(void *arg, struct altcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg; (void)err;
    if (!p) {
        // Server closed the connection: with HTTP/1.0 that marks the end of the response
        http_close();
        http_state.ok = true;
        http_state.done = true;
        return ERR_OK;
    }
    size_t space = HTTP_BUF_SIZE - 1 - http_state.len;
    size_t n = p->tot_len < space ? p->tot_len : space;
    pbuf_copy_partial(p, http_buf + http_state.len, n, 0);
    http_state.len += n;
    http_buf[http_state.len] = '\0';
    altcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

// Connection failed or was reset. For ERR_CLSD (TLS handshake failure) the
// TLS context is still alive at this point; lwIP frees it right afterwards.
static void http_err(void *arg, err_t err)
{
    (void)arg;
    printf("HTTP: connection error (%d)\n", err);
    if (err == ERR_CLSD && http_state.pcb) {
        // If the server sent a TLS alert, show which one
        // (RFC 5246 sec. 7.2: 40 = handshake_failure, 47 = illegal_parameter,
        // 50 = decode_error, 51 = decrypt_error, 70 = protocol_version, ...)
        mbedtls_ssl_context *ssl = (mbedtls_ssl_context *)altcp_tls_context(http_state.pcb);
        if (ssl && ssl->in_msg && ssl->in_msgtype == MBEDTLS_SSL_MSG_ALERT) {
            printf("HTTP: TLS alert from server: level %u, description %u\n",
                   ssl->in_msg[0], ssl->in_msg[1]);
        }
    }
    http_state.pcb = NULL;
    http_state.done = true;
}

// Perform an HTTPS GET. On success returns a pointer to the NUL-terminated
// response body (inside http_buf) and stores the HTTP status in *status.
// Returns NULL on any network/TLS failure.
static const char *https_get(const char *host, const char *path, int *status)
{
    memset(&http_state, 0, sizeof http_state);
    http_buf[0] = '\0';
    absolute_time_t deadline = make_timeout_time_ms(HTTP_TIMEOUT_MS);

    // HTTP/1.0 + Connection: close avoids chunked encoding and lets us treat
    // the server closing the connection as end-of-response. Yahoo rejects
    // requests without a browser-like User-Agent.
    snprintf(http_state.request, sizeof http_state.request,
             "GET %s HTTP/1.0\r\n"
             "Host: %s\r\n"
             "User-Agent: Mozilla/5.0\r\n"
             "Accept: application/json\r\n"
             "Connection: close\r\n"
             "\r\n",
             path, host);

    // Resolve the host name
    cyw43_arch_lwip_begin();
    err_t err = dns_gethostbyname(host, &http_state.server, http_dns_found, NULL);
    cyw43_arch_lwip_end();
    if (err == ERR_OK) {
        http_state.dns_ok = http_state.dns_done = true;
    } else if (err != ERR_INPROGRESS) {
        printf("HTTP: DNS request failed (%d)\n", err);
        return NULL;
    }
    if (!net_wait(&http_state.dns_done, deadline) || !http_state.dns_ok) {
        printf("HTTP: could not resolve %s\n", host);
        return NULL;
    }

    // Open a TLS connection. No CA certificate is configured, so the server
    // certificate is NOT verified (encrypted, but not authenticated).
    cyw43_arch_lwip_begin();
    if (!tls_config) {
        tls_config = altcp_tls_create_config_client(NULL, 0);
    }
    http_state.pcb = tls_config ? altcp_tls_new(tls_config, IPADDR_TYPE_ANY) : NULL;
    if (!http_state.pcb) {
        cyw43_arch_lwip_end();
        printf("HTTP: failed to create TLS connection\n");
        return NULL;
    }
    // Server Name Indication: required by most HTTPS hosts behind CDNs
    mbedtls_ssl_set_hostname((mbedtls_ssl_context *)altcp_tls_context(http_state.pcb), host);
    altcp_recv(http_state.pcb, http_recv);
    altcp_err(http_state.pcb, http_err);
    err = altcp_connect(http_state.pcb, &http_state.server, HTTPS_PORT, http_connected);
    if (err != ERR_OK) {
        http_close();
    }
    cyw43_arch_lwip_end();
    if (err != ERR_OK) {
        printf("HTTP: connect failed (%d)\n", err);
        return NULL;
    }

    if (!net_wait(&http_state.done, deadline)) {
        cyw43_arch_lwip_begin();
        http_close();
        cyw43_arch_lwip_end();
        printf("HTTP: request to %s timed out\n", host);
        return NULL;
    }
    if (!http_state.ok) {
        return NULL;
    }

    // Status line: "HTTP/1.x NNN ..."
    *status = 0;
    sscanf(http_buf, "HTTP/%*s %d", status);

    char *body = strstr(http_buf, "\r\n\r\n");
    return body ? body + 4 : NULL;
}

// Fetch the current price of `symbol` from Yahoo Finance. Returns true and
// stores the value of "regularMarketPrice" in *price on success.
static bool fetch_price(const char *symbol, double *price)
{
    char path[96];
    snprintf(path, sizeof path, PRICE_PATH_FMT, symbol);

    int status = 0;
    const char *body = https_get(PRICE_HOST, path, &status);
    if (!body) {
        return false;
    }
    if (status != 200) {
        printf("Price: HTTP status %d\n", status);
        return false;
    }

    static const char key[] = "\"regularMarketPrice\":";
    const char *field = strstr(body, key);
    if (!field) {
        printf("Price: regularMarketPrice not found in response\n");
        return false;
    }
    char *end;
    double value = strtod(field + strlen(key), &end);
    if (end == field + strlen(key)) {
        printf("Price: regularMarketPrice is not a number\n");
        return false;
    }
    *price = value;
    return true;
}

static void draw_time(uint8_t *image, const char *date, const char *time)
{
    // date in the bottom-left corner
    // time in the bottom-right corner
    Paint_ClearWindows(0, EPD_2IN9_V2_WIDTH - Font16.Height, EPD_2IN9_V2_HEIGHT - 1, EPD_2IN9_V2_WIDTH - 1 , WHITE);
    Paint_DrawString_EN(0, EPD_2IN9_V2_WIDTH - Font16.Height, date, &Font16, BLACK, WHITE);
    Paint_DrawString_EN(EPD_2IN9_V2_HEIGHT - 5*Font16.Width, EPD_2IN9_V2_WIDTH - Font16.Height, time, &Font16, BLACK, WHITE);
    EPD_2IN9_V2_Display_Partial(image);
    return;
}

static char* axis_str(double price)
{
    char buf[6];
    static char result[5];
    if (price < 1.0) {
        snprintf(buf, sizeof buf, "%.3f", price);
        result[0] = buf[1];
        result[1] = buf[2];
        result[2] = buf[3];
        result[3] = buf[4];
    } else if (price < 10.0) {
        snprintf(buf, sizeof buf, "%.2f", price);
        result[0] = buf[0];
        result[1] = buf[1];
        result[2] = buf[2];
        result[3] = buf[3];
    } else if (price < 100.0) {
        snprintf(buf, sizeof buf, "%.1f", price);
        result[0] = buf[0];
        result[1] = buf[1];
        result[2] = buf[2];
        result[3] = buf[3];
    } else if (price < 1000.0) {
        snprintf(buf, sizeof buf, "%.0f", price);
        result[0] = ' ';
        result[1] = buf[0];
        result[2] = buf[1];
        result[3] = buf[2];
    } else if (price < 10000.0) {
        snprintf(buf, sizeof buf, "%.0f", price);
        result[0] = buf[0];
        result[1] = buf[1];
        result[2] = buf[2];
        result[3] = buf[3];
    } else if (price < 100000.0) {
        snprintf(buf, sizeof buf, "%.0f", price);
        result[0] = buf[0];
        result[1] = buf[1];
        result[2] = '.';
        result[3] = buf[2]; // 'k' is not printed, must be implied from context
    } else if (price < 1000000.0) {
        snprintf(buf, sizeof buf, "%.0f", price);
        result[0] = buf[0];
        result[1] = buf[1];
        result[2] = buf[2];
        result[3] = 'k';
    } else {
        result[0] = '-';
        result[1] = '-';
        result[2] = '-';
        result[3] = ' ';
    }
    result[4] = '\0';
    return result;
}

static void draw_price(uint8_t *image, const double *history, const bool *valid, const int num_points)
{
    if (num_points <= 0) {
        return;
    }

    // Draw current (newest = last) price in the top-right corner in 24px font,
    // right-aligned. Clear the old price first, in case the new one is shorter.
    char price_str[12];
    snprintf(price_str, sizeof price_str, "$%.*f", (int)FRAC_DIGITS, history[num_points - 1]);
    Paint_ClearWindows(EPD_2IN9_V2_HEIGHT - 11*Font24.Width, 0, EPD_2IN9_V2_HEIGHT, Font24.Height - 1, WHITE);
    Paint_DrawString_EN(EPD_2IN9_V2_HEIGHT - (strlen(price_str) * Font24.Width), 0, price_str, &Font24, BLACK, WHITE);

    // Get chart range and label y-axis
    double min_price = history[num_points - 1];
    double max_price = history[num_points - 1];
    for (int ii = 0; ii < num_points - 1; ii++) {
        if (valid[ii] && (history[ii] < min_price)) min_price = history[ii];
        if (valid[ii] && (history[ii] > max_price)) max_price = history[ii];
    }
    max_price = 1.005*max_price;
    min_price = 0.995*min_price;
    double range = max_price - min_price;
    char max_str[5];
    char min_str[5];
    snprintf(max_str, sizeof max_str, "%s", axis_str(max_price));
    snprintf(min_str, sizeof min_str, "%s", axis_str(min_price));
    Paint_ClearWindows(0, Font24.Height, 4*Font12.Width - 1, Font24.Height + Font12.Height - 1, WHITE);
    Paint_ClearWindows(0, EPD_2IN9_V2_WIDTH - Font16.Height - 2*Font12.Height, 4*Font12.Width - 1, EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height - 1, WHITE);
    Paint_DrawString_EN(0, Font24.Height, max_str, &Font12, BLACK, WHITE);
    Paint_DrawString_EN(0, EPD_2IN9_V2_WIDTH - Font16.Height - 2*Font12.Height, min_str, &Font12, BLACK, WHITE);

    // graph window interior
    // x from (4*Font12.Width + 1) to (EPD_2IN9_V2_HEIGHT - 2)
    // y from (Font24.Height + 1) to (EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height - 2)
    int x0 = 4*Font12.Width + 1;
    int x1 = EPD_2IN9_V2_HEIGHT - 2;
    int y0 = Font24.Height + 1;
    int y1 = EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height - 2;
    Paint_ClearWindows(x0, y0, x1, y1, WHITE);
    for (int ii = 0; ii < num_points - 1; ii++) {
        int x_start = x0 + ii;
        int x_end   = x0 + ii;
        int y_start = y1 - (int)((history[ii] - min_price) / range * (y1 - y0));
        int y_end   = y1 - (int)((history[ii+1] - min_price) / range * (y1 - y0));
        if (valid[ii] && valid[ii+1]) Paint_DrawLine(x_start, y_start, x_end, y_end, BLACK, DOT_PIXEL_1X1, DRAW_FILL_EMPTY);
    }
    if (valid[num_points - 1]) Paint_DrawPoint(x1, y1 - (int)((history[num_points - 1] - min_price) / range * (y1 - y0)), BLACK, DOT_PIXEL_1X1, DRAW_FILL_EMPTY);

    // update screen without refresh
    EPD_2IN9_V2_Display_Partial(image);
}

int main()
{
    // Initialize USB/UART stdio
    stdio_init_all();

    // Initialise the e-paper display (GPIO + SPI)
    if (DEV_Module_Init() != 0) {
        printf("Failed to initialize e-paper module.\n");
        return -1;
    }
    EPD_2IN9_V2_Init();
    EPD_2IN9_V2_Clear();

    // Frame buffer: 1 bit per pixel, native portrait orientation (128 x 296)
    static UBYTE image[(EPD_2IN9_V2_WIDTH / 8) * EPD_2IN9_V2_HEIGHT];

    // Rotate 90 degrees so drawing coordinates are landscape (296 x 128)
    Paint_NewImage(image, EPD_2IN9_V2_WIDTH, EPD_2IN9_V2_HEIGHT, ROTATE_90, WHITE);
    Paint_SelectImage(image);
    Paint_Clear(WHITE);

    // Draw the ticker's display name in the 24px font at the top-left corner
    Paint_DrawString_EN(0, 0, DISP_NAME, &Font24, BLACK, WHITE);

    // rectangular border for price graph
    // with static time-delay labels beneath
    float delta_x = (EPD_2IN9_V2_HEIGHT - 8*Font12.Width)/4.0  ;
    Paint_DrawString_EN(4*Font12.Width                   , EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, "-24h", &Font12, BLACK, WHITE);
    Paint_DrawString_EN(4*Font12.Width + 1*round(delta_x), EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, "-18h", &Font12, BLACK, WHITE);
    Paint_DrawString_EN(4*Font12.Width + 2*round(delta_x), EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, "-12h", &Font12, BLACK, WHITE);
    Paint_DrawString_EN(4*Font12.Width + 3*round(delta_x), EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, " -6h", &Font12, BLACK, WHITE);
    Paint_DrawString_EN(EPD_2IN9_V2_HEIGHT - 4*Font12.Width, EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, " -0h", &Font12, BLACK, WHITE);
    Paint_DrawRectangle(4*Font12.Width + 1, Font24.Height, EPD_2IN9_V2_HEIGHT - 1, EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height - 1, BLACK, 1, false);

    // Push the frame buffer to the panel
    EPD_2IN9_V2_Display(image);

    // Initialise the wifi chip
    if (cyw43_arch_init()) {
        printf("Failed to initialize Wi-Fi.\n");
        return -1;
    }

    // Enable wifi station
    cyw43_arch_enable_sta_mode();
    if (netif_default && netif_is_up(netif_default)) {
        printf("MAC address is %02x:%02x:%02x:%02x:%02x:%02x\n",
               netif_default->hwaddr[0], netif_default->hwaddr[1],
               netif_default->hwaddr[2], netif_default->hwaddr[3],
               netif_default->hwaddr[4], netif_default->hwaddr[5]);
    } else {
        printf("Network interface not available.\n");
        return -1;
    }

    // Connect to wifi first time
    printf("Attempting to join network \"%s\"\n", WIFI_SSID);
    int ret = cyw43_arch_wifi_connect_timeout_ms(WIFI_SSID, WIFI_PASS, CYW43_AUTH_WPA2_AES_PSK, 5000);
    while (ret != 0) {
        printf("failed to connect, code %i\n", ret);
        ret = cyw43_arch_wifi_connect_timeout_ms(WIFI_SSID, WIFI_PASS, CYW43_AUTH_WPA2_AES_PSK, 5000);
    }
    printf("Connected.\n");
    // Read the ip address in a human readable way
    uint8_t *ip_address = (uint8_t*)&(cyw43_state.netif[0].ip_addr.addr);
    printf("IP address is %d.%d.%d.%d\n", ip_address[0], ip_address[1], ip_address[2], ip_address[3]);

    // Get the current time (UTC) from NTP, retrying until it succeeds
    time_t now;
    while (!ntp_get_time(&now)) {
        sleep_ms(5000);
    }
    // Start the hardware RTC and set it to local time (UTC + UTC_OFFSET)
    rtc_init();
    rtc_set_local(now);
    datetime_t dt;
    rtc_get_datetime(&dt);
    char date[20];  // sized for the widest int16/int8 values, avoiding truncation warnings
    char time[12];
    format_datetime(&dt, date, sizeof date, time, sizeof time);
    printf("Local time (UTC%+g): %s %s\n", (double)UTC_OFFSET, date, time);

    // Draw initial date and time
    draw_time(image, date, time);

    // Get the current price of TICKER, retrying until it succeeds
    double price;
    while (!fetch_price(TICKER, &price)) {
        sleep_ms(5000);
    }
    printf("%s price: %.2f\n", TICKER, price);

    // Initialize 24-hour price array
    const int num_points = EPD_2IN9_V2_HEIGHT - 4*Font12.Width - 2;
    double history[num_points];
    bool valid[num_points];
    for (int ii = 0; ii < num_points; ii++) {
        history[ii] = price;
        valid[ii] = false;
    }
    valid[num_points - 1] = true; // last price point is valid because we retried until success

    // Draw the initial price graph
    draw_price(image, history, valid, num_points);

    // Main loop: check the RTC about once a second
    int8_t last_min = dt.min;
    int8_t last_day = dt.day;
    absolute_time_t next_price_time = make_timeout_time_ms(PRICE_INTERVAL_MS);

    while (true) {
        rtc_get_datetime(&dt);

        // Midnight: recalibrate the RTC from NTP, then do a full refresh
        // to clear partial-refresh ghosting. The hour check stops this from
        // running again if the resync moves the clock back to 23:59.
        if (dt.hour == 0 && dt.day != last_day) {
            last_day = dt.day;
            bool synced = false;
            for (int attempt = 0; attempt < 3 && !synced; attempt++) {
                synced = ntp_get_time(&now);
            }
            if (synced) {
                rtc_set_local(now);
                rtc_get_datetime(&dt);
                printf("RTC recalibrated from NTP\n");
            } else {
                printf("NTP failed; keeping RTC time\n");
            }
            format_datetime(&dt, date, sizeof date, time, sizeof time);
            draw_time(image, date, time);
            EPD_2IN9_V2_Init(); // full refresh
            EPD_2IN9_V2_Display_Base(image);
            last_min = dt.min;
        }

        // New minute: update the date/time text
        if (dt.min != last_min) {
            last_min = dt.min;
            format_datetime(&dt, date, sizeof date, time, sizeof time);
            draw_time(image, date, time);
        }

        // Every PRICE_INTERVAL_MS: append the latest price (newest at the
        // end) and redraw the chart. Scheduling from the previous deadline
        // keeps the interval from drifting by the time each fetch takes.
        if (time_reached(next_price_time)) {
            next_price_time = delayed_by_ms(next_price_time, PRICE_INTERVAL_MS);
            memmove(history, history + 1, (num_points - 1) * sizeof history[0]);
            memmove(valid, valid + 1, (num_points - 1) * sizeof valid[0]);
            if (fetch_price(TICKER, &price)) {
                printf("%s price: %.2f\n", TICKER, price);
                history[num_points - 1] = price;
                valid[num_points - 1] = true;
            } else {
                // Repeat the last price so each point still stands for one interval
                printf("Price fetch failed; repeating last price\n");
                history[num_points - 1] = history[num_points - 2];
                valid[num_points - 1] = false;
            }
            draw_price(image, history, valid, num_points);
        }

        // Service the Wi-Fi driver and lwIP (poll mode) until the next check
        cyw43_arch_poll();
        cyw43_arch_wait_for_work_until(make_timeout_time_ms(1000));
    }
}
