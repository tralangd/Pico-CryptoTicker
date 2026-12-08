#include <stdio.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "lwip/dns.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"
#include "EPD_2in9_V2.h"
#include "GUI_Paint.h"

#define NTP_SERVER      "pool.ntp.org"
#define NTP_PORT        123
#define NTP_MSG_LEN     48
#define NTP_DELTA       2208988800u // seconds from 1900-01-01 (NTP epoch) to 1970-01-01 (Unix epoch)
#define NTP_TIMEOUT_MS  10000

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
static bool ntp_wait(volatile bool *flag, absolute_time_t deadline)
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
    if (!ntp_wait(&ntp_state.dns_done, deadline) || !ntp_state.dns_ok) {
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

    bool ok = ntp_wait(&ntp_state.done, deadline);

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
    Paint_DrawString_EN(4*Font12.Width, EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, "-24h", &Font12, BLACK, WHITE);
    Paint_DrawString_EN(4*Font12.Width + 1*round(delta_x), EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, "-18h", &Font12, BLACK, WHITE);
    Paint_DrawString_EN(4*Font12.Width + 2*round(delta_x), EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, "-12h", &Font12, BLACK, WHITE);
    Paint_DrawString_EN(4*Font12.Width + 3*round(delta_x), EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, " -6h", &Font12, BLACK, WHITE);
    Paint_DrawString_EN(EPD_2IN9_V2_HEIGHT - 4*Font12.Width, EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height, " -0h", &Font12, BLACK, WHITE);
    Paint_DrawRectangle(1 + 4*Font12.Width, EPD_2IN9_V2_WIDTH - Font16.Height - Font12.Height - 1, EPD_2IN9_V2_HEIGHT, 25, BLACK, 1, false);

    // Push the frame buffer to the panel, then put it to sleep to save power
    EPD_2IN9_V2_Display(image);
    EPD_2IN9_V2_Sleep();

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
    // Shift UTC to local time using UTC_OFFSET (hours, from .env)
    time_t local = now + (time_t)(UTC_OFFSET * 3600);
    char date[11];
    char time[6];
    strftime(date, sizeof date, "%Y-%m-%d", gmtime(&local));
    strftime(time, sizeof time, "%H:%M", gmtime(&local));
    printf("Local time (UTC%+g): %s %s\n", (double)UTC_OFFSET, date, time);

    // Wake the display (Init brings it out of deep sleep)
    // date in the bottom-left corner of the existing frame buffer
    // time in the bottom-right corner
    EPD_2IN9_V2_Init();
    Paint_DrawString_EN(0, EPD_2IN9_V2_WIDTH - Font16.Height, date, &Font16, BLACK, WHITE);
    Paint_DrawString_EN(EPD_2IN9_V2_HEIGHT - 5*Font16.Width, EPD_2IN9_V2_WIDTH - Font16.Height, time, &Font16, BLACK, WHITE);
    EPD_2IN9_V2_Display(image);
    EPD_2IN9_V2_Sleep();

    while (true) {
        sleep_ms(1000);
    }

}
