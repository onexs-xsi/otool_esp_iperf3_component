// SPDX-License-Identifier: MIT
// Single-owner, persistent IPv4 iperf3 listener. Control and data sockets
// are nonblocking, including during handshake and results exchange.
#include "iperf3_protocol.h"
#include "cJSON.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

enum { POLL_US = 100000, SETUP_US = 5000000, MAX_SECONDS = 300, TCP_CHUNK = 16384 };

typedef struct {
    const otool_iperf3_config_t *cfg;
    const atomic_bool *stop;
    struct sockaddr_in local, peer;
    int listener, ctrl, data;
    int64_t deadline;
    char cookie[IPERF3_COOKIE_SIZE];
    char json[IPERF3_JSON_BUF_SIZE];
    int seconds, length;
    unsigned rate;
    bool wide;
    uint8_t *buffer;
    int64_t transit;
    uint64_t seen;
    otool_iperf3_report_t report;
} test_t;

static bool retryable(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

static bool nonblocking(int fd)
{
    return fcntl(fd, F_SETFL, O_NONBLOCK) == 0;
}

static int bound_socket(const struct sockaddr_in *addr, int type)
{
    int fd = socket(AF_INET, type, 0);
    if (fd < 0) return -1;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (!nonblocking(fd) || bind(fd, (const struct sockaddr *)addr, sizeof(*addr)) ||
        (type == SOCK_STREAM && listen(fd, 2))) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool wait_for(test_t *t, int fd, bool writing)
{
    while (!atomic_load(t->stop) && iperf3_time_us() < t->deadline) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        struct timeval tv = {0, POLL_US};
        int rc = select(fd + 1, writing ? NULL : &set, writing ? &set : NULL, NULL, &tv);
        if (rc > 0) return true;
        if (rc < 0 && errno != EINTR) break;
    }
    return false;
}

static bool exact(test_t *t, int fd, void *data, size_t len, bool writing)
{
    uint8_t *p = data;
    while (len && wait_for(t, fd, writing)) {
        int n = writing ? send(fd, p, len, 0) : recv(fd, p, len, 0);
        if (n < 0 && retryable()) continue;
        if (n <= 0) return false;
        p += n;
        len -= n;
    }
    return !len;
}

static bool state(test_t *t, int8_t code)
{
    return exact(t, t->ctrl, &code, 1, true);
}

static cJSON *read_json(test_t *t)
{
    uint32_t size;
    if (!exact(t, t->ctrl, &size, 4, false)) return NULL;
    size = ntohl(size);
    if (!size || size >= sizeof(t->json) || !exact(t, t->ctrl, t->json, size, false)) return NULL;
    t->json[size] = 0;
    // Limit recursion independently of the application's cJSON build settings.
    int depth = 0;
    bool quoted = false;
    for (unsigned i = 0; i < size; ++i) {
        char c = t->json[i];
        if (!c) return NULL;
        if (quoted && c == '\\') { ++i; continue; }
        if (c == '"') quoted = !quoted;
        if (quoted) continue;
        if ((c == '[' || c == '{') && ++depth > 6) return NULL;
        if (c == ']' || c == '}') --depth;
    }
    if (quoted || depth) return NULL;
    cJSON *j = cJSON_ParseWithOpts(t->json, NULL, 1);
    if (cJSON_IsObject(j)) return j;
    cJSON_Delete(j);
    return NULL;
}

static int number(const cJSON *j, const char *key, int fallback)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);
    if (!v) return fallback;
    return cJSON_IsNumber(v) && v->valuedouble == v->valueint ? v->valueint : -1;
}

static bool parameters(test_t *t, cJSON *j)
{
    if (!j) return false;
    bool tcp = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "tcp"));
    bool udp = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "udp"));
    t->report.udp = udp;
    t->report.reverse = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "reverse"));
    t->wide = number(j, "udp_counters_64bit", 0) == 1;
    t->seconds = number(j, "time", 0);
    t->length = number(j, "len", udp ? 1460 : TCP_CHUNK);
    int rate = number(j, "bandwidth", udp ? 1048576 : 0);
    if (tcp == udp || (udp && t->cfg->mode == OTOOL_IPERF3_MODE_TCP_SERVER) ||
        (tcp && t->cfg->mode == OTOOL_IPERF3_MODE_UDP_SERVER) ||
        number(j, "parallel", 1) != 1 || number(j, "omit", 0) || number(j, "num", 0) ||
        number(j, "blockcount", 0) || cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "bidirectional")) ||
        t->seconds < 1 || t->seconds > MAX_SECONDS || rate < 0 ||
        t->length < (udp ? (t->wide ? 16 : 12) : 1) || t->length > (udp ? 65507 : 1048576))
        return false;
    if (tcp) {
        if (t->length > TCP_CHUNK) t->length = TCP_CHUNK;
        if ((unsigned)t->length > t->cfg->buffer_len) t->length = t->cfg->buffer_len;
    }
    t->rate = rate;
    t->buffer = calloc(1, t->length);
    return t->buffer != NULL;
}

static void deny(int fd)
{
    int8_t code = IPERF3_ACCESS_DENIED;
    send(fd, &code, 1, 0);
    close(fd);
}

static bool open_stream(test_t *t)
{
    if (t->report.udp) {
        t->data = bound_socket(&t->local, SOCK_DGRAM);
        if (t->data < 0) return false;
    }
    if (!state(t, IPERF3_CREATE_STREAMS)) return false;
    int fd = t->report.udp ? t->data : t->listener;
    while (wait_for(t, fd, false)) {
        struct sockaddr_in peer = {0};
        socklen_t size = sizeof(peer);
        if (t->report.udp) {
            uint8_t msg[5];
            int n = recvfrom(fd, msg, sizeof(msg), 0, (struct sockaddr *)&peer, &size);
            uint32_t hello, reply = IPERF3_UDP_CONNECT_REPLY;
            if (n != 4 || peer.sin_addr.s_addr != t->peer.sin_addr.s_addr) continue;
            memcpy(&hello, msg, 4);
            if (hello != IPERF3_UDP_CONNECT_MSG && hello != 123456789u) continue;
            if (hello == 123456789u) reply = IPERF3_UDP_CONNECT_REPLY_LEGACY;
            return !connect(fd, (struct sockaddr *)&peer, size) && send(fd, &reply, 4, 0) == 4;
        }
        int stream = accept(fd, (struct sockaddr *)&peer, &size);
        if (stream < 0) continue;
        char cookie[IPERF3_COOKIE_SIZE];
        if (!nonblocking(stream) || peer.sin_addr.s_addr != t->peer.sin_addr.s_addr ||
            !exact(t, stream, cookie, sizeof(cookie), false) || memcmp(cookie, t->cookie, sizeof(cookie))) {
            deny(stream);
            continue;
        }
        t->data = stream;
        return true;
    }
    return false;
}

static void udp_header(test_t *t, int64_t now)
{
    uint64_t id = t->report.packets + 1;
    uint32_t words[] = {htonl(now / 1000000), htonl(now % 1000000),
                         htonl(t->wide ? id >> 32 : id), htonl(id)};
    memcpy(t->buffer, words, t->wide ? 16 : 12);
}

static bool udp_receive(test_t *t, int n, int64_t now)
{
    uint32_t words[4] = {0};
    int header = t->wide ? 16 : 12;
    if (n < header) return false;
    memcpy(words, t->buffer, header);
    uint64_t seq = ntohl(words[2]);
    if (t->wide) seq = (seq << 32) | ntohl(words[3]);
    if (!seq || seq > INT64_MAX || ntohl(words[1]) >= 1000000) return false;
    otool_iperf3_report_t *r = &t->report;
    if (seq > r->packets) {
        uint64_t gap = seq - r->packets;
        t->seen = gap >= 64 ? 1 : (t->seen << gap) | 1;
        r->lost += gap - 1;
        r->packets = seq;
    } else {
        uint64_t back = r->packets - seq;
        if (back >= 64 || (t->seen & (UINT64_C(1) << back))) return false;
        t->seen |= UINT64_C(1) << back;
        ++r->out_of_order;
        if (r->lost) --r->lost;
    }
    int64_t transit = now - ((int64_t)ntohl(words[0]) * 1000000 + ntohl(words[1]));
    if (r->bytes) r->jitter_ms += (fabs((double)(transit - t->transit)) / 1000 - r->jitter_ms) / 16;
    t->transit = transit;
    return true;
}

static void report(test_t *t, int64_t elapsed, bool final)
{
    t->report.elapsed_us = elapsed;
    t->report.final = final;
    if (t->cfg->report_callback) t->cfg->report_callback(&t->report, t->cfg->user_ctx);
}

static bool transfer(test_t *t)
{
    const bool tx = t->report.reverse;
    int high = t->listener > t->ctrl ? t->listener : t->ctrl;
    if (t->data > high) high = t->data;
    int64_t start = iperf3_time_us(), due = start;
    const int64_t interval = (int64_t)t->cfg->report_interval_sec * 1000000;
    int64_t next_report = start + interval;
    t->deadline = start + (int64_t)(t->seconds + 5) * 1000000;
#ifdef ESP_PLATFORM
    int64_t yield_at = start + 10000;
#endif
    while (!atomic_load(t->stop)) {
        int64_t now = iperf3_time_us();
        if (now >= t->deadline) break;
#ifdef ESP_PLATFORM
        // A saturated stream should not starve the idle task or button handling.
        if (now >= yield_at) {
            vTaskDelay(1);
            yield_at = iperf3_time_us() + 10000;
            continue;
        }
#endif
        if (now >= next_report) {
            report(t, now - start, false);
            next_report = now + interval;
        }
        fd_set rd, wr;
        FD_ZERO(&rd);
        FD_ZERO(&wr);
        FD_SET(t->listener, &rd);
        FD_SET(t->ctrl, &rd);
        struct timeval tv = {0, POLL_US};
        if (!tx) FD_SET(t->data, &rd);
        else if (now >= due) FD_SET(t->data, &wr);
        else if (due - now < POLL_US) tv.tv_usec = due - now;
        int count = select(high + 1, &rd, &wr, NULL, &tv);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return false;
        if (!count) continue;
        if (FD_ISSET(t->ctrl, &rd)) {
            int8_t code;
            if (recv(t->ctrl, &code, 1, 0) != 1 || code != IPERF3_TEST_END) return false;
            t->report.elapsed_us = iperf3_time_us() - start;
            return true;
        }
        if (FD_ISSET(t->listener, &rd)) {
            int extra = accept(t->listener, NULL, NULL);
            if (extra >= 0) deny(extra);
        }
        if (!FD_ISSET(t->data, tx ? &wr : &rd)) continue;
        now = iperf3_time_us();
        if (tx && t->report.udp) udp_header(t, now);
        int n = tx ? send(t->data, t->buffer, t->length, 0) : recv(t->data, t->buffer, t->length, 0);
        if (n < 0 && (retryable() || errno == ENOBUFS || errno == ENOMEM)) continue;
        if (n <= 0) return false;
        if (t->report.udp) {
            if (tx) ++t->report.packets;
            else if (!udp_receive(t, n, now)) continue;
        }
        t->report.bytes += n;
        if (tx && t->rate) {
            // Carry fractional packet times, bounding catch-up after long stalls.
            due = start + (int64_t)(t->report.bytes * 8000000.0 / t->rate);
            if (due < now - 100000) due = now;
        }
    }
    return false;
}

static bool results(test_t *t)
{
    t->deadline = iperf3_time_us() + SETUP_US;
    if (!state(t, IPERF3_EXCHANGE_RESULTS)) return false;
    cJSON *client = read_json(t);
    const cJSON *streams = cJSON_GetObjectItemCaseSensitive(client, "streams");
    bool valid = cJSON_IsArray(streams) && cJSON_GetArraySize(streams) == 1 &&
                 number(cJSON_GetArrayItem(streams, 0), "id", 0) == 1;
    cJSON_Delete(client);
    if (!valid) return false;
    const otool_iperf3_report_t *r = &t->report;
    int n = snprintf(t->json, sizeof(t->json),
        "{\"cpu_util_total\":0,\"cpu_util_user\":0,\"cpu_util_system\":0,"
        "\"sender_has_retransmits\":%d,\"streams\":[{\"id\":1,\"bytes\":%" PRIu64
        ",\"retransmits\":-1,\"jitter\":%.9f,\"errors\":%" PRIu64
        ",\"packets\":%" PRIu64 ",\"omitted_packets\":0,\"omitted_errors\":0,\"start_time\":0,\"end_time\":%.6f}]}",
        r->reverse ? 0 : -1, r->bytes, r->jitter_ms / 1000, r->lost,
        r->packets, r->elapsed_us / 1000000.0);
    if (n <= 0 || n >= (int)sizeof(t->json)) return false;
    uint32_t len = htonl(n);
    int8_t done;
    return exact(t, t->ctrl, &len, 4, true) && exact(t, t->ctrl, t->json, n, true) &&
           state(t, IPERF3_DISPLAY_RESULTS) && exact(t, t->ctrl, &done, 1, false) &&
           done == IPERF3_IPERF_DONE;
}

static void serve(test_t *t)
{
    int one = 1;
    setsockopt(t->ctrl, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    t->deadline = iperf3_time_us() + SETUP_US;
    if (!nonblocking(t->ctrl) || !exact(t, t->ctrl, t->cookie, sizeof(t->cookie), false) ||
        t->cookie[IPERF3_COOKIE_SIZE - 1] || !state(t, IPERF3_PARAM_EXCHANGE)) return;
    cJSON *params = read_json(t);
    bool ok = parameters(t, params);
    cJSON_Delete(params);
    if (!ok) {
        state(t, IPERF3_SERVER_TERMINATE);
        return;
    }
    t->deadline = iperf3_time_us() + SETUP_US;
    if (!open_stream(t) || !state(t, IPERF3_TEST_START) || !state(t, IPERF3_TEST_RUNNING)) return;
    if (transfer(t) && results(t)) report(t, t->report.elapsed_us, true);
}

void iperf3_server_run(const otool_iperf3_config_t *config, const atomic_bool *stop,
                       void (*ready)(void))
{
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(config->port)};
    if (config->server_ip && inet_pton(AF_INET, config->server_ip, &local.sin_addr) != 1) return;
    int listener = bound_socket(&local, SOCK_STREAM);
    if (listener < 0) return;
    test_t *t = malloc(sizeof(*t));
    if (t) {
        ready();
        while (!atomic_load(stop)) {
            memset(t, 0, sizeof(*t));
            t->cfg = config;
            t->stop = stop;
            t->local = local;
            t->listener = listener;
            t->data = -1;
            t->deadline = INT64_MAX;
            if (!wait_for(t, listener, false)) break;
            socklen_t len = sizeof(t->peer);
            t->ctrl = accept(listener, (struct sockaddr *)&t->peer, &len);
            if (t->ctrl < 0) {
                if (retryable()) continue;
                break;
            }
            serve(t);
            if (t->data >= 0) close(t->data);
            close(t->ctrl);
            free(t->buffer);
        }
        free(t);
    }
    close(listener);
}
