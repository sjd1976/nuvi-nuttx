/* Internet for the nuvi: a SLIP interface over the console's USB endpoints,
 * routed (NAPT) to the Wi-Fi.  Packet format: sta206x_usbnet.c in NuttX.
 *
 *   from the nuvi: 'n' len 0 0        + len bytes
 *   to the nuvi:   0xf5 len flags 0x5a + len bytes   (flags bit 0: online)
 *
 * Nothing is sent unless the nuvi announced itself within the last second.
 */
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/lwip_napt.h"
#include "lwip/netif.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"
#include "usbnet.h"

#define MTU       576
#define ALIVE_US  1000000
#define SLIP_END  0xc0
#define SLIP_ESC  0xdb
#define SLIP_EEND 0xdc
#define SLIP_EESC 0xdd

struct frame { uint16_t len; uint8_t d[]; };

static const char *TAG = "usbnet";
static struct netif s_nif;
static QueueHandle_t s_txq;
static volatile int64_t s_seen;
static volatile int64_t s_beat;                  /* tx_task is running */
static volatile bool s_online;
static uint8_t s_in[MTU + 4];
static size_t s_inlen;
static bool s_esc, s_bad;
static volatile uint32_t s_rx_pkts, s_tx_pkts, s_drops;

#ifdef TRACE
static struct { int64_t t; uint32_t seq, ack; uint16_t win, len; char dir; } s_tr[160];
static volatile int s_trn;
static void trace(char dir, const uint8_t *d, int len)
{
  if (len < 40 || d[9] != 6 || s_trn >= 160) return;
  const uint8_t *t = d + (d[0] & 15) * 4;
  int i = s_trn++;
  s_tr[i].t = esp_timer_get_time(); s_tr[i].dir = dir;
  s_tr[i].seq = t[4] << 24 | t[5] << 16 | t[6] << 8 | t[7];
  s_tr[i].ack = t[8] << 24 | t[9] << 16 | t[10] << 8 | t[11];
  s_tr[i].win = t[14] << 8 | t[15];
  s_tr[i].len = len - (d[0] & 15) * 4 - (t[12] >> 4) * 4;
}
void usbnet_trace(void)
{
  uint32_t s0[2] = { 0, 0 };
  for (int i = 0; i < s_trn; i++)
    {
      int o = s_tr[i].dir == '>';
      if (!s0[o]) s0[o] = s_tr[i].seq;
      if (!s0[!o] && s_tr[i].ack) s0[!o] = s_tr[i].ack;
      printf("%7.1f %c seq %lu ack %lu win %u len %u\n", (s_tr[i].t - s_tr[0].t) / 1000.0, s_tr[i].dir,
             (unsigned long)(s_tr[i].seq - s0[o]), (unsigned long)(s_tr[i].ack - s0[!o]), s_tr[i].win, s_tr[i].len);
    }
  s_trn = 0;
}
#else
#define trace(a, b, c)
#endif

static void frame_done(void)
{
  if (s_inlen && !s_bad)
    {
      trace('>', s_in, s_inlen);
      /* PBUF_LINK leaves room for the Wi-Fi header when it is forwarded */
      struct pbuf *p = pbuf_alloc(PBUF_LINK, s_inlen, PBUF_RAM);
      if (p && pbuf_take(p, s_in, s_inlen) == ERR_OK && s_nif.input(p, &s_nif) == ERR_OK)
        s_rx_pkts++;
      else
        {
          s_drops++;
          if (p) pbuf_free(p);
        }
    }
  else if (s_bad) s_drops++;
  s_inlen = 0;
  s_esc = s_bad = false;
}

/* USB driver task */
void usbnet_rx(const uint8_t *pkt, size_t n)
{
  if (n < 4 || pkt[1] != n - 4) return;
  s_seen = esp_timer_get_time();
  for (size_t i = 4; i < n; i++)
    {
      uint8_t c = pkt[i];
      if (c == SLIP_END) { frame_done(); continue; }
      if (c == SLIP_ESC) { s_esc = true; continue; }
      if (s_esc)
        {
          s_esc = false;
          if (c == SLIP_EEND) c = SLIP_END;
          else if (c == SLIP_EESC) c = SLIP_ESC;
          else s_bad = true;
        }
      if (s_inlen < sizeof(s_in)) s_in[s_inlen++] = c;
      else s_bad = true;
    }
}

void usbnet_reset(void) { s_seen = 0; }

/* Seconds since tx_task ran, and since the nuvi sent something (0 = it has
 * not announced itself since it was attached).
 */
void usbnet_age(int *task, int *nuvi)
{
  int64_t t = s_seen, b = s_beat, now = esp_timer_get_time();
  *task = b ? (now - b) / 1000000 : 0;
  *nuvi = t ? (now - t) / 1000000 : 0;
}

bool usbnet_alive(void)
{
  int64_t t = s_seen;
  return t && esp_timer_get_time() - t < ALIVE_US;
}

void usbnet_set_online(bool on) { s_online = on; }

void usbnet_status(void)
{
  printf("internet: %s, %lu packets out, %lu in, %lu dropped\n",
         !usbnet_alive() ? "the nuvi's software does not support it" :
         s_online ? "shared with the nuvi" : "waiting for Wi-Fi",
         (unsigned long)s_rx_pkts, (unsigned long)s_tx_pkts, (unsigned long)s_drops);
#ifdef TRACE
  usbnet_trace();
#endif
}

/* lwIP task */
static err_t nif_output(struct netif *nif, struct pbuf *p, const ip4_addr_t *dst)
{
  if (!usbnet_alive()) return ERR_IF;
  struct frame *f = malloc(sizeof(*f) + 2 * p->tot_len + 2);
  if (!f) { s_drops++; return ERR_MEM; }
  trace('<', p->payload, p->tot_len);
  size_t n = 0;
  f->d[n++] = SLIP_END;
  for (struct pbuf *q = p; q; q = q->next)
    for (size_t i = 0; i < q->len; i++)
      {
        uint8_t c = ((uint8_t *)q->payload)[i];
        if (c == SLIP_END || c == SLIP_ESC)
          {
            f->d[n++] = SLIP_ESC;
            c = c == SLIP_END ? SLIP_EEND : SLIP_EESC;
          }
        f->d[n++] = c;
      }
  f->d[n++] = SLIP_END;
  f->len = n;
  if (xQueueSend(s_txq, &f, 0) != pdTRUE) { free(f); s_drops++; return ERR_MEM; }
  return ERR_OK;
}

static bool send_pkt(const uint8_t *d, size_t n)
{
  uint8_t b[64] = { USBNET_MAGIC, n, s_online ? 1 : 0, 0x5a };
  memcpy(b + 4, d, n);
  return usbnet_alive() && bridge_usb_packet(b, n + 4) == ESP_OK;
}

static void tx_task(void *arg)
{
  int64_t hello = 0;
  while (1)
    {
      struct frame *f = NULL;
      s_beat = esp_timer_get_time();
      xQueueReceive(s_txq, &f, pdMS_TO_TICKS(250));
      if (esp_timer_get_time() - hello > ALIVE_US)
        {
          hello = esp_timer_get_time();
          send_pkt(NULL, 0);
        }
      if (!f) continue;
      size_t off = 0;
      while (off < f->len)
        {
          size_t n = f->len - off > 60 ? 60 : f->len - off;
          s_beat = esp_timer_get_time();
          if (!send_pkt(f->d + off, n)) break;
          off += n;
        }
      if (off < f->len) s_drops++; else s_tx_pkts++;
      free(f);
    }
}

static err_t nif_init(struct netif *nif)
{
  nif->name[0] = 'n';
  nif->name[1] = 'v';
  nif->mtu = MTU;
  nif->output = nif_output;
  return ERR_OK;
}

static void nif_start(void *arg)
{
  ip4_addr_t ip, mask, gw;
  IP4_ADDR(&ip, 10, 0, 1, 1);
  IP4_ADDR(&mask, 255, 255, 255, 0);
  ip4_addr_set_zero(&gw);
  if (!netif_add(&s_nif, &ip, &mask, &gw, NULL, nif_init, tcpip_input))
    {
      ESP_LOGE(TAG, "no interface");
      return;
    }
  netif_set_up(&s_nif);
  netif_set_link_up(&s_nif);
  ip_napt_enable_netif(&s_nif, 1);
}

/* Update for the nuvi: an .nvu written to this chip's flash at NVU_ADDR
 * (esptool write_flash 0x400000 X.nvu) is served to the nuvi, and only to it,
 * as http://10.0.1.1/.  On the nuvi: wget it, then `home fwu check|install`.
 * Also serves the card image of a 350 or 200 (NUTTX.IMG, NUVI200.IMG).
 */
#define NVU_ADDR 0x400000
#define NVU_MAX  0x800000

/* http://10.0.1.1/get?https://...  The nuvi has no TLS: fetch it here and pass
 * the body on.  The connection is kept for the next picture of that server.
 */

struct relay { int fd; bool head, dead; };

static bool send_all(int fd, const void *p, size_t n)
{
  for (size_t done = 0; done < n; )
    {
      int r = send(fd, (const char *)p + done, n - done, 0);
      if (r <= 0) return false;
      done += r;
    }
  return true;
}

static void relay_head(struct relay *r, int status)
{
  char h[96];
  int n = snprintf(h, sizeof(h), "HTTP/1.0 %d Relay\r\nConnection: close\r\n\r\n", status);
  r->head = true;
  if (!send_all(r->fd, h, n)) r->dead = true;
}

static esp_err_t relay_event(esp_http_client_event_t *e)
{
  struct relay *r = e->user_data;
  if (e->event_id != HTTP_EVENT_ON_DATA || !r || r->dead) return r && r->dead ? ESP_FAIL : ESP_OK;
  int st = esp_http_client_get_status_code(e->client);
  if (st >= 300 && st < 400) return ESP_OK;      /* followed by the client */
  if (!r->head) relay_head(r, st);
  if (!r->dead && !send_all(r->fd, e->data, e->data_len)) r->dead = true;
  return r->dead ? ESP_FAIL : ESP_OK;
}

static void relay_send(int fd, char *url)
{
  static esp_http_client_handle_t c;
  struct relay r = { .fd = fd };
  esp_err_t err = ESP_FAIL;
  for (int go = 0; go < 2 && err != ESP_OK && !r.head && !r.dead; go++)
    {
      if (!c)
        {
          esp_http_client_config_t cfg = { .url = url, .event_handler = relay_event, .timeout_ms = 10000,
                                           .crt_bundle_attach = esp_crt_bundle_attach, .keep_alive_enable = true,
                                           .buffer_size = 2048, .buffer_size_tx = 1024 };
          c = esp_http_client_init(&cfg);
          if (!c) break;
        }
      esp_http_client_set_user_data(c, &r);
      err = esp_http_client_set_url(c, url);
      if (err == ESP_OK) err = esp_http_client_perform(c);
      if (err != ESP_OK) { esp_http_client_cleanup(c); c = NULL; }
    }
  if (c) esp_http_client_set_user_data(c, NULL);
  if (!r.head && !r.dead) relay_head(&r, 502);
}

static void nvu_send(int fd)
{
  static uint8_t buf[1024];
  uint8_t h[64] = { 0 };
  uint32_t len = 0;
  if (esp_flash_read(NULL, h, NVU_ADDR, sizeof(h)) == ESP_OK && !memcmp(h, "NUVIUPD1", 8))
    len = (h[16] | h[17] << 8 | h[18] << 16 | (uint32_t)h[19] << 24) + sizeof(h);
  else if (!memcmp(h, "NV200IMG", 8) || !memcmp(h, "NV530IMG", 8))
    len = (h[8] | h[9] << 8 | h[10] << 16 | (uint32_t)h[11] << 24) + 512;
  int got = recv(fd, buf, sizeof(buf) - 1, 0);
  if (got <= 0) return;
  buf[got] = 0;
  if (!strncmp((char *)buf, "GET /get?http", 13))
    {
      static char url[512];
      strlcpy(url, (char *)buf + 9, sizeof(url));
      url[strcspn(url, " \r\n")] = 0;
      relay_send(fd, url);
      return;
    }
  bool ok = len > sizeof(h) && len <= NVU_MAX;
  int n = snprintf((char *)buf, sizeof(buf), "HTTP/1.0 %s\r\nContent-Length: %lu\r\n"
                   "Content-Type: application/octet-stream\r\nConnection: close\r\n\r\n",
                   ok ? "200 OK" : "404 Not Found", ok ? (unsigned long)len : 0ul);
  if (send(fd, buf, n, 0) != n || !ok) return;
  for (uint32_t off = 0; off < len; )
    {
      size_t k = len - off > sizeof(buf) ? sizeof(buf) : len - off;
      if (esp_flash_read(NULL, buf, NVU_ADDR + off, k) != ESP_OK) return;
      for (size_t done = 0; done < k; )
        {
          int r = send(fd, buf + done, k - done, 0);
          if (r <= 0) return;
          done += r;
        }
      off += k;
    }
}

static void nvu_task(void *arg)
{
  struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(80),
                           .sin_addr.s_addr = inet_addr("10.0.1.1") };
  int ls = socket(AF_INET, SOCK_STREAM, 0);
  if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) || listen(ls, 1))
    {
      ESP_LOGE(TAG, "no update server");
      vTaskDelete(NULL);
    }
  while (1)
    {
      struct sockaddr_in from;
      socklen_t sl = sizeof(from);
      struct timeval tv = { .tv_sec = 20 };
      int fd = accept(ls, (struct sockaddr *)&from, &sl);
      if (fd < 0) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
      if (from.sin_addr.s_addr == inet_addr("10.0.1.2")) nvu_send(fd);
      close(fd);
    }
}

void usbnet_start(void)
{
  s_txq = xQueueCreate(48, sizeof(struct frame *));
  assert(s_txq);
  ESP_ERROR_CHECK(tcpip_callback(nif_start, NULL) == ERR_OK ? ESP_OK : ESP_FAIL);
  xTaskCreate(tx_task, "usbnet", 3072, NULL, 7, NULL);
  xTaskCreate(nvu_task, "nvu", 10240, NULL, 4, NULL);
}
