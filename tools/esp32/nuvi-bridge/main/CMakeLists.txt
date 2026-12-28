idf_component_register(SRCS "main.c" "usbnet.c"
                       PRIV_REQUIRES usb nvs_flash esp_wifi esp_netif esp_event console lwip esp_timer spi_flash
                                     esp_http_client mbedtls esp-tls)
