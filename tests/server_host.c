// SPDX-License-Identifier: MIT
// Run the same socket engine on loopback with a POSIX clock.
#include "iperf3_protocol.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static atomic_bool stop;
static void finish(int sig) { (void)sig; atomic_store(&stop, true); }
static void ready(void) { puts("ready"); fflush(stdout); }

int64_t iperf3_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void report(const otool_iperf3_report_t *r, void *arg)
{
    (void)arg;
    if (r->final) {
        printf("%d %d %llu %llu %llu %llu\n", r->udp, r->reverse,
               (unsigned long long)r->bytes, (unsigned long long)r->packets,
               (unsigned long long)r->lost, (unsigned long long)r->out_of_order);
        fflush(stdout);
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, finish);
    otool_iperf3_config_t cfg = {.mode = OTOOL_IPERF3_MODE_SERVER,
        .port = atoi(argv[1]), .server_ip = "127.0.0.1", .buffer_len = 16384,
        .report_interval_sec = 1, .report_callback = report};
    iperf3_server_run(&cfg, &stop, ready);
    return stop ? 0 : 1;
}
