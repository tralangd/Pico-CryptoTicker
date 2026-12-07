#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "EPD_2in9_V2.h"
#include "GUI_Paint.h"

int main()
{
    // Initialize USB/UART stdio
    stdio_init_all();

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

    // Draw the display name in the 24px font at the top-left corner
    Paint_DrawString_EN(0, 0, DISP_NAME, &Font24, BLACK, WHITE);

    // Push the frame buffer to the panel, then put it to sleep to save power
    EPD_2IN9_V2_Display(image);
    EPD_2IN9_V2_Sleep();

    while (true) {
        sleep_ms(1000);
    }
}
