/* ESP32-S3 companion for the nuvi 52, 1390, 350 and 200: USB host for the unit's NSH
 * console, bridged to a password-protected TCP port over Wi-Fi.
 *
 * The 52 and 1390 are 1209:0002; the 350 and 200 are 1209:0004 and otherwise
 * work like the 1390, including their USB loader.  The 52 (usbdrive build) is a standard CDC/ACM
 * port.  The 1390 console is a vendor interface: 'o',0,0,0 + text per 64-byte
 * packet to the host, raw bytes from it.  The 1390's USB monitor has the same
 * ID and endpoints and takes binary commands, one of which resets the unit, but
 * it ignores packets shorter than 4 bytes.  So text goes to a vendor device
 * at most VENDOR_CHUNK bytes at a time and can never form a command.  Network
 * packets (usbnet.c) are longer, but only go to a NuttX that asked for them,
 * and its monitor ignores them.
 *
 * All settings are typed on the COM-port console and kept in NVS.
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "esp_console.h"
#include "esp_event.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include "led_strip.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "usb/cdc_acm_host.h"
#include "usb/usb_host.h"
#include "usbnet.h"

#define NUVI_VID    0x1209
#define NUVI_PID    0x0002
#define NUVI_PID_350 0x0004              /* also the 200 */
#define USB_PKT     64
#define VENDOR_CHUNK 3
#define NET_IFACE_52 3                   /* after console (0, 1) and drive (2) */
#define TCP_PORT    2323
#define LED_GPIO    48
#define PASS_MIN    8
#define PASS_MAX    64

static const char *TAG = "bridge";

static StreamBufferHandle_t s_rx;         /* 52 -> TCP client / console */
static SemaphoreHandle_t s_dev_lock;      /* protects s_dev */
static SemaphoreHandle_t s_gone;          /* given when the 52 disconnects */
static SemaphoreHandle_t s_sock_lock;     /* protects s_client */
static cdc_acm_dev_hdl_t s_dev;
static cdc_acm_dev_hdl_t s_net;            /* 52: its network interface */
static int s_client = -1;
static volatile bool s_vendor;            /* 1390 console, not CDC/ACM */
static volatile uint16_t s_pid = NUVI_PID; /* of the nuvi seen last */
static volatile bool s_monitor;           /* 1390 is in its USB monitor */
static volatile bool s_tap;               /* copy 52 output to the console */
static volatile bool s_want_wifi;
static volatile uint32_t s_dropped;
static esp_ip4_addr_t s_ip;

/* ---- settings ---- */

static bool cfg_get(const char *key, char *out, size_t len)
{
  nvs_handle_t h;
  out[0] = 0;
  if (nvs_open("bridge", NVS_READONLY, &h) != ESP_OK) return false;
  esp_err_t e = nvs_get_str(h, key, out, &len);
  nvs_close(h);
  return e == ESP_OK;
}

static esp_err_t cfg_set(const char *key, const char *val)
{
  nvs_handle_t h;
  esp_err_t e = nvs_open("bridge", NVS_READWRITE, &h);
  if (e != ESP_OK) return e;
  e = nvs_set_str(h, key, val);
  if (e == ESP_OK) e = nvs_commit(h);
  nvs_close(h);
  return e;
}

/* ---- USB host ---- */

static bool on_rx(const uint8_t *data, size_t len, void *arg)
{
  /* Never block the USB driver: drop if the reader is too slow. */
  if (!s_vendor)
    {
      s_dropped += len - xStreamBufferSend(s_rx, data, len, 0);
      return true;
    }
  while (len)
    {
      size_t n = len > USB_PKT ? USB_PKT : len;
      if (data[0] == 'h') { s_monitor = true; usbnet_reset(); }  /* heartbeat */
      else if (data[0] == 'n') { s_monitor = false; usbnet_rx(data, n); }
      else if (data[0] == 'o' && n > 4)
        {
          s_monitor = false;
          s_dropped += n - 4 - xStreamBufferSend(s_rx, data + 4, n - 4, 0);
        }
      data += n;
      len -= n;
    }
  return true;
}

/* 52: packets of the separate network interface */
static bool on_net_rx(const uint8_t *data, size_t len, void *arg)
{
  if (len && data[0] == 'n') usbnet_rx(data, len);
  return true;
}

static void on_event(const cdc_acm_host_dev_event_data_t *ev, void *arg)
{
  if (ev->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) xSemaphoreGive(s_gone);
  else if (ev->type == CDC_ACM_HOST_ERROR)
    {
      /* The driver does not restart its IN transfer after an error, so the
       * console would go silent while still looking connected: reopen it.
       */
      ESP_LOGW(TAG, "USB error %d, reopening", ev->data.error);
      xSemaphoreGive(s_gone);
    }
}

static void on_new_dev(usb_device_handle_t dev)
{
  const usb_device_desc_t *d;
  if (usb_host_get_device_descriptor(dev, &d) == ESP_OK)
    {
      s_vendor = d->bDeviceClass == USB_CLASS_VENDOR_SPEC;
      if (d->idVendor == NUVI_VID && (d->idProduct == NUVI_PID || d->idProduct == NUVI_PID_350))
        s_pid = d->idProduct;
      s_monitor = false;
      usbnet_reset();
      ESP_LOGI(TAG, "USB device %04x:%04x attached", d->idVendor, d->idProduct);
    }
}

/* The USB host driver has waits without a time limit.  When one of them never
 * ends, the lock on the nuvi stays taken: no network, no shell, no console,
 * while everything still looks connected.  Only a restart helps (4 s).
 */
#define STUCK_S 15
static RTC_NOINIT_ATTR struct { uint32_t magic, count; char why[60]; } s_stuck;
static volatile bool s_wake;                     /* new connection to a 52 */
static volatile int64_t s_held;                  /* since when s_dev_lock is taken, 0 = free */
static const char *volatile s_step = "idle";     /* of the current USB transfer */

static void guard_task(void *arg)
{
  while (1)
    {
      int task, nuvi;
      vTaskDelay(pdMS_TO_TICKS(1000));
      usbnet_age(&task, &nuvi);
      int64_t h = s_held;
      int held = h ? (esp_timer_get_time() - h) / 1000000 : 0;
      if (task < STUCK_S && held < STUCK_S && (!s_dev || nuvi < STUCK_S)) continue;
      snprintf(s_stuck.why, sizeof(s_stuck.why), "%s, step: %s, after %d s",
               task >= STUCK_S || held >= STUCK_S ? "sending stuck" : "nuvi silent", s_step,
               (int)(esp_timer_get_time() / 1000000));
      s_stuck.count++;
      ESP_LOGE(TAG, "USB stuck (%s), restarting", s_stuck.why);
      vTaskDelay(pdMS_TO_TICKS(100));
      esp_restart();
    }
}

static void usb_task(void *arg)
{
  while (1)
    {
      uint32_t flags;
      usb_host_lib_handle_events(portMAX_DELAY, &flags);
      if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

static const char *unit_name(void)
{
  return !s_vendor ? "52" : s_pid == NUVI_PID_350 ? "350/200" : "1390";
}

static void dev_task(void *arg)
{
  const cdc_acm_host_device_config_t cfg =
  {
    .connection_timeout_ms = 2000, .out_buffer_size = 512, .in_buffer_size = USB_PKT,
    .event_cb = on_event, .data_cb = on_rx,
  };
  while (1)
    {
      cdc_acm_dev_hdl_t dev = NULL;
      xSemaphoreTake(s_gone, 0);
      esp_err_t e = cdc_acm_host_open(NUVI_VID, s_pid, 0, &cfg, &dev);
      if (e != ESP_OK)
        {
          if (e != ESP_ERR_NOT_FOUND) ESP_LOGW(TAG, "open: %s", esp_err_to_name(e));
          vTaskDelay(pdMS_TO_TICKS(500));
          continue;
        }
      if (!s_vendor)
        {
          cdc_acm_line_coding_t lc = { .dwDTERate = 115200, .bDataBits = 8 };
          cdc_acm_host_line_coding_set(dev, &lc);
          cdc_acm_host_set_control_line_state(dev, true, true);
        }
      cdc_acm_dev_hdl_t net = NULL;
      if (!s_vendor)
        {
          cdc_acm_host_device_config_t nc = cfg;
          nc.data_cb = on_net_rx;
          nc.connection_timeout_ms = 500;
          e = cdc_acm_host_open(NUVI_VID, NUVI_PID, NET_IFACE_52, &nc, &net);
          if (e != ESP_OK) { net = NULL; ESP_LOGW(TAG, "no network interface: %s", esp_err_to_name(e)); }
        }
      xSemaphoreTake(s_dev_lock, portMAX_DELAY);
      s_dev = dev;
      s_wake = !s_vendor;
      s_net = net;
      xSemaphoreGive(s_dev_lock);
      ESP_LOGI(TAG, "nuvi %s connected", unit_name());

      xSemaphoreTake(s_gone, portMAX_DELAY);
      xSemaphoreTake(s_dev_lock, portMAX_DELAY);
      s_dev = NULL;
      s_net = NULL;
      xSemaphoreGive(s_dev_lock);
      usbnet_reset();
      if (net) cdc_acm_host_close(net);
      cdc_acm_host_close(dev);
      ESP_LOGI(TAG, "nuvi disconnected");
      vTaskDelay(pdMS_TO_TICKS(300));
    }
}

static esp_err_t nuvi_send(const uint8_t *p, size_t len)
{
  esp_err_t e = ESP_OK;
  xSemaphoreTake(s_dev_lock, portMAX_DELAY);
  s_held = esp_timer_get_time();
  if (!s_dev) e = ESP_ERR_INVALID_STATE;
  if (e == ESP_OK && s_wake)
    {
      /* The 52's shell starts after three Enters in a row */
      s_wake = false;
      cdc_acm_host_data_tx_blocking(s_dev, (const uint8_t *)"\n\n\n", 3, 1000);
      vTaskDelay(pdMS_TO_TICKS(200));
    }
  while (e == ESP_OK && len)
    {
      size_t max = s_vendor ? VENDOR_CHUNK : 512;
      size_t n = len > max ? max : len;
      s_step = "shell input";
      e = cdc_acm_host_data_tx_blocking(s_dev, p, n, 1000);
      s_step = "idle";
      p += n;
      len -= n;
    }
  s_held = 0;
  xSemaphoreGive(s_dev_lock);
  return e;
}

esp_err_t bridge_usb_packet(const uint8_t *p, size_t n)
{
  esp_err_t e = ESP_ERR_INVALID_STATE;
  xSemaphoreTake(s_dev_lock, portMAX_DELAY);
  s_held = esp_timer_get_time();
  s_step = "network packet";
  if (s_net) e = cdc_acm_host_data_tx_blocking(s_net, p, n, 1000);
  else if (s_dev && s_vendor && !s_monitor) e = cdc_acm_host_data_tx_blocking(s_dev, p, n, 1000);
  s_step = "idle";
  s_held = 0;
  xSemaphoreGive(s_dev_lock);
  return e;
}

/* ---- TCP ---- */

static bool send_all(int fd, const void *buf, size_t len)
{
  const uint8_t *p = buf;
  while (len)
    {
      int n = send(fd, p, len, 0);
      if (n <= 0) return false;
      p += n;
      len -= n;
    }
  return true;
}

static void out_task(void *arg)
{
  static uint8_t buf[512];
  while (1)
    {
      size_t n = xStreamBufferReceive(s_rx, buf, sizeof(buf), portMAX_DELAY);
      if (s_tap) { fwrite(buf, 1, n, stdout); fflush(stdout); }
      xSemaphoreTake(s_sock_lock, portMAX_DELAY);
      if (s_client >= 0 && !send_all(s_client, buf, n)) shutdown(s_client, SHUT_RDWR);
      xSemaphoreGive(s_sock_lock);
    }
}

static bool check_password(int fd)
{
  char want[PASS_MAX + 1], got[PASS_MAX + 1] = { 0 };
  size_t n = 0;
  if (!cfg_get("pass", want, sizeof(want)) || strlen(want) < PASS_MIN) return false;
  if (!send_all(fd, "password: ", 10)) return false;
  while (1)
    {
      char c;
      if (recv(fd, &c, 1, 0) != 1) return false;
      if (c == '\n') break;
      if (c == '\r') continue;
      if (n >= PASS_MAX) return false;
      got[n++] = c;
    }
  char pad[PASS_MAX + 1] = { 0 };
  strcpy(pad, want);
  uint8_t diff = 0;
  for (size_t i = 0; i < sizeof(pad); i++) diff |= pad[i] ^ got[i];
  return diff == 0;
}

static void serve(int fd)
{
  uint8_t buf[256];
  struct timeval tv = { .tv_sec = 20 };
  int on = 1, idle = 15, intvl = 5, cnt = 3;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));

  if (!check_password(fd))
    {
      vTaskDelay(pdMS_TO_TICKS(2000));
      send_all(fd, "denied\r\n", 8);
      return;
    }
  tv.tv_sec = 0;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  const char *msg = !s_dev ? "no nuvi attached\r\n" :
    s_vendor && s_monitor ? "the nuvi is in its USB monitor: no shell until NuttX runs\r\n" :
    "connected to the nuvi\r\n";
  if (!send_all(fd, msg, strlen(msg))) return;
  xSemaphoreTake(s_sock_lock, portMAX_DELAY);
  s_client = fd;
  xSemaphoreGive(s_sock_lock);
  nuvi_send((const uint8_t *)"\n", 1);          /* show a prompt */

  int n;
  while ((n = recv(fd, buf, sizeof(buf), 0)) > 0)
    if (nuvi_send(buf, n) != ESP_OK)
      {
        xSemaphoreTake(s_sock_lock, portMAX_DELAY);
        send_all(fd, "[no nuvi attached]\r\n", 20);
        xSemaphoreGive(s_sock_lock);
      }

  xSemaphoreTake(s_sock_lock, portMAX_DELAY);
  s_client = -1;
  xSemaphoreGive(s_sock_lock);
}

static void tcp_task(void *arg)
{
  struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(TCP_PORT),
                           .sin_addr.s_addr = htonl(INADDR_ANY) };
  int on = 1, ls = socket(AF_INET, SOCK_STREAM, 0);
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) || listen(ls, 1))
    {
      ESP_LOGE(TAG, "TCP listen failed: errno %d", errno);
      vTaskDelete(NULL);
    }
  while (1)
    {
      int fd = accept(ls, NULL, NULL);
      if (fd < 0) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
      serve(fd);
      close(fd);
    }
}

/* ---- Wi-Fi ---- */

static void on_net(void *arg, esp_event_base_t base, int32_t id, void *data)
{
  if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
      s_ip = ((ip_event_got_ip_t *)data)->ip_info.ip;
      usbnet_set_online(true);
      ESP_LOGI(TAG, "Wi-Fi up");
    }
  else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
      s_ip.addr = 0;
      usbnet_set_online(false);
      if (s_want_wifi)
        {
          ESP_LOGW(TAG, "Wi-Fi down (reason %d), retrying",
                   ((wifi_event_sta_disconnected_t *)data)->reason);
          vTaskDelay(pdMS_TO_TICKS(1000));
          esp_wifi_connect();
        }
    }
}

static void wifi_join(void)
{
  char ssid[33], psk[65];
  wifi_config_t c = { 0 };
  if (!cfg_get("ssid", ssid, sizeof(ssid)) || !ssid[0]) return;
  cfg_get("psk", psk, sizeof(psk));
  memcpy(c.sta.ssid, ssid, strlen(ssid));
  memcpy(c.sta.password, psk, strlen(psk));
  c.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;     /* several access points: */
  c.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL; /* take the strongest */
  c.sta.failure_retry_cnt = 4;                   /* it often refuses the first try after a reset */
  c.sta.threshold.authmode = psk[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  s_want_wifi = false;
  esp_wifi_disconnect();
  vTaskDelay(pdMS_TO_TICKS(200));
  if (esp_wifi_set_config(WIFI_IF_STA, &c) != ESP_OK) { printf("bad Wi-Fi settings\n"); return; }
  s_want_wifi = true;
  esp_wifi_connect();
}

/* ---- console ---- */

static int cmd_wifi(int argc, char **argv)
{
  if (argc < 2 || argc > 3 || strlen(argv[1]) > 32 || (argc == 3 && strlen(argv[2]) > 63))
    {
      printf("usage: wifi \"network name\" [\"password\"]\n");
      return 1;
    }
  if (cfg_set("ssid", argv[1]) != ESP_OK || cfg_set("psk", argc == 3 ? argv[2] : "") != ESP_OK)
    {
      printf("could not save\n");
      return 1;
    }
  printf("saved, connecting\n");
  wifi_join();
  return 0;
}

static int cmd_password(int argc, char **argv)
{
  if (argc != 2 || strlen(argv[1]) < PASS_MIN || strlen(argv[1]) > PASS_MAX)
    {
      printf("usage: password <%d-%d characters>\n", PASS_MIN, PASS_MAX);
      return 1;
    }
  printf("%s\n", cfg_set("pass", argv[1]) == ESP_OK ? "saved" : "could not save");
  return 0;
}

static int cmd_status(int argc, char **argv)
{
  char pass[PASS_MAX + 1], ssid[33];
  if (!s_dev) printf("nuvi:     not connected\n");
  else printf("nuvi:     %s connected%s\n", unit_name(), s_vendor && s_monitor ? " (USB monitor, no shell)" : "");
  printf("wifi:     %s\n", s_ip.addr ? "connected" :
         cfg_get("ssid", ssid, sizeof(ssid)) ? "not connected" : "not set up");
  wifi_ap_record_t ap;
  if (s_ip.addr && esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
    printf("signal:   %d dBm, channel %d\n", ap.rssi, ap.primary);
  if (s_ip.addr) printf("address:  " IPSTR " port %d (nuvi.local)\n", IP2STR(&s_ip), TCP_PORT);
  printf("password: %s\n", cfg_get("pass", pass, sizeof(pass)) ? "set" : "NOT SET (logins refused)");
  if (s_dev) usbnet_status();
  printf("dropped:  %lu bytes\n", (unsigned long)s_dropped);
  if (s_stuck.count) printf("restarts: %lu because USB was stuck, last: %s\n", (unsigned long)s_stuck.count, s_stuck.why);
  return 0;
}

static int cmd_nsh(int argc, char **argv)
{
  char line[200];
  size_t n = 0;
  for (int i = 1; i < argc; i++)
    {
      int r = snprintf(line + n, sizeof(line) - n, "%s%s", i > 1 ? " " : "", argv[i]);
      if (r < 0 || n + r >= sizeof(line) - 1) { printf("too long\n"); return 1; }
      n += r;
    }
  line[n++] = '\n';
  s_tap = true;
  esp_err_t e = nuvi_send((const uint8_t *)line, n);
  if (e == ESP_OK) vTaskDelay(pdMS_TO_TICKS(1500));
  s_tap = false;
  printf("\n%s", e == ESP_OK ? "" : "no nuvi connected\n");
  return e != ESP_OK;
}

static void led_off(void)
{
  led_strip_handle_t s;
  led_strip_config_t c = { .strip_gpio_num = LED_GPIO, .max_leds = 1 };
  led_strip_rmt_config_t r = { .resolution_hz = 10 * 1000 * 1000 };
  if (led_strip_new_rmt_device(&c, &r, &s) == ESP_OK) led_strip_clear(s);
}

void app_main(void)
{
  if (s_stuck.magic != 0x5b0cced1)               /* power-on: no record */
    {
      memset(&s_stuck, 0, sizeof(s_stuck));
      s_stuck.magic = 0x5b0cced1;
    }

  led_off();

  esp_err_t e = nvs_flash_init();
  if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
      ESP_ERROR_CHECK(nvs_flash_erase());
      e = nvs_flash_init();
    }
  ESP_ERROR_CHECK(e);

  s_rx = xStreamBufferCreate(16384, 1);
  s_dev_lock = xSemaphoreCreateMutex();
  s_sock_lock = xSemaphoreCreateMutex();
  s_gone = xSemaphoreCreateBinary();
  assert(s_rx && s_dev_lock && s_sock_lock && s_gone);

  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  usbnet_start();
  esp_netif_t *sta = esp_netif_create_default_wifi_sta();
  esp_netif_set_hostname(sta, "nuvi");
  wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&wc));
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_net, NULL);
  esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_net, NULL);
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  /* 11n from this board loses packets and takes 0.1-1 s even next to the
   * access point; 11b/g is steady and far faster than the USB link.
   */
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G);
  ESP_ERROR_CHECK(esp_wifi_start());
  esp_wifi_set_ps(WIFI_PS_NONE);                 /* mains powered: low latency */
  if (mdns_init() == ESP_OK) mdns_hostname_set("nuvi");
  wifi_join();

  const usb_host_config_t uc = { .intr_flags = ESP_INTR_FLAG_LEVEL1 };
  const cdc_acm_host_driver_config_t cc =
  {
    .driver_task_stack_size = 4096, .driver_task_priority = 10,
    .xCoreID = tskNO_AFFINITY, .new_dev_cb = on_new_dev,
  };
  ESP_ERROR_CHECK(usb_host_install(&uc));
  xTaskCreate(usb_task, "usb", 4096, NULL, 11, NULL);
  ESP_ERROR_CHECK(cdc_acm_host_install(&cc));
  xTaskCreate(out_task, "out", 4096, NULL, 6, NULL);
  xTaskCreate(dev_task, "dev", 4096, NULL, 5, NULL);
  xTaskCreate(tcp_task, "tcp", 4096, NULL, 5, NULL);
  xTaskCreate(guard_task, "guard", 4096, NULL, 12, NULL);

  const esp_console_cmd_t cmds[] =
  {
    { .command = "wifi", .help = "wifi \"name\" [\"password\"]: join a network", .func = cmd_wifi },
    { .command = "password", .help = "set the remote shell password", .func = cmd_password },
    { .command = "status", .help = "show connections", .func = cmd_status },
    { .command = "nsh", .help = "nsh <command>: run a command on the nuvi", .func = cmd_nsh },
  };
  esp_console_repl_t *repl;
  esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
  esp_console_dev_uart_config_t dc = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
  rc.prompt = "bridge>";
  ESP_ERROR_CHECK(esp_console_new_repl_uart(&dc, &rc, &repl));
  esp_console_register_help_command();
  for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++)
    ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
  ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
