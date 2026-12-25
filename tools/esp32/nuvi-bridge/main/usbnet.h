#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define USBNET_MAGIC 0xf5

void usbnet_start(void);                 /* after esp_netif_init() */
void usbnet_rx(const uint8_t *pkt, size_t n);
void usbnet_reset(void);
void usbnet_age(int *task, int *nuvi);                 /* nuvi gone or in its monitor */
void usbnet_set_online(bool on);
void usbnet_status(void);

/* main.c: send one USB packet (at most 64 bytes) to the nuvi's network side */
esp_err_t bridge_usb_packet(const uint8_t *p, size_t n);
