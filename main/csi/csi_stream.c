#include "csi.h"
#include <string.h>
#include <errno.h>
#include "esp_log.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"

static const char *TAG = "csi_stream";

static int                s_fd = -1;
static struct sockaddr_in s_dest;

void csi_stream_init(const char *ip, uint16_t port)
{
    if (s_fd >= 0) {
        close(s_fd);
        s_fd = -1;
    }
    s_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_fd < 0) {
        ESP_LOGE(TAG, "socket: %d", errno);
        return;
    }
    memset(&s_dest, 0, sizeof(s_dest));
    s_dest.sin_family = AF_INET;
    s_dest.sin_port = htons(port);
    if (inet_aton(ip, &s_dest.sin_addr) == 0) {
        ESP_LOGE(TAG, "bad ip: %s", ip);
        close(s_fd);
        s_fd = -1;
        return;
    }
    ESP_LOGI(TAG, "stream destination: %s:%u", ip, (unsigned)port);
}

void csi_stream_send(const csi_sample_t *s)
{
    if (s_fd < 0 || !s) return;
    /* Header (12 bytes) + payload. Magic 0xC5 0x01, version, len lo/hi,
     * rssi (int8), 32-bit timestamp LE, 2 pad bytes. */
    uint8_t buf[12 + CSI_MAX_LEN];
    buf[0] = 0xC5;
    buf[1] = 0x01;
    buf[2] = 1;
    buf[3] = (uint8_t)(s->len & 0xFF);
    buf[4] = (uint8_t)((s->len >> 8) & 0xFF);
    int8_t r = (int8_t)s->rssi;
    buf[5] = (uint8_t)r;
    buf[6] =  s->timestamp        & 0xFF;
    buf[7] = (s->timestamp >> 8)  & 0xFF;
    buf[8] = (s->timestamp >> 16) & 0xFF;
    buf[9] = (s->timestamp >> 24) & 0xFF;
    buf[10] = 0;
    buf[11] = 0;
    int payload_len = s->len;
    if (payload_len > (int)sizeof(buf) - 12) payload_len = (int)sizeof(buf) - 12;
    if (payload_len < 0) payload_len = 0;
    if (payload_len > 0) memcpy(buf + 12, s->data, payload_len);

    int total = 12 + payload_len;
    ssize_t n = sendto(s_fd, buf, total, 0,
                       (struct sockaddr *)&s_dest, sizeof(s_dest));
    if (n > 0) csi_stream_count();
}
