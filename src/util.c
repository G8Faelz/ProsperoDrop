#include "util.h"
#include "log.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void sleep_ms(int ms)
{
    if (ms > 0) usleep((useconds_t)ms * 1000);
}

static int ip_score(const struct ifaddrs *ifa, uint32_t host_ip)
{
    int score = 0;
    if (ifa->ifa_flags & IFF_RUNNING) score += 100;
    if ((host_ip >> 16) != 0xA9FE) score += 50;
    if ((host_ip >> 16) == 0xC0A8 || (host_ip >> 24) == 10 || (host_ip >= 0xAC100000u && host_ip <= 0xAC1FFFFFu))
        score += 20;
    if (ifa->ifa_name && (!strncmp(ifa->ifa_name, "eth", 3) || !strncmp(ifa->ifa_name, "wlan", 4) ||
                          !strncmp(ifa->ifa_name, "em", 2) || !strncmp(ifa->ifa_name, "re", 2)))
        score += 10;
    return score;
}

static int best_lan_iface(struct in_addr *addr_out, char *name_out, size_t name_n)
{
    struct ifaddrs *list, *ifa;
    int best_score = -1;
    struct in_addr best_addr;
    memset(&best_addr, 0, sizeof(best_addr));
    if (name_out && name_n) name_out[0] = 0;
    if (getifaddrs(&list) != 0) return 0;
    for (ifa = list; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
        struct in_addr addr = ((struct sockaddr_in *)ifa->ifa_addr)->sin_addr;
        uint32_t host_ip = ntohl(addr.s_addr);
        if (host_ip == 0 || (host_ip >> 24) == 127) continue;
        int score = ip_score(ifa, host_ip);
        if (score > best_score) {
            best_score = score;
            best_addr = addr;
            if (name_out && name_n) snprintf(name_out, name_n, "%s", ifa->ifa_name ? ifa->ifa_name : "");
        }
    }
    freeifaddrs(list);
    if (best_score < 0) return 0;
    if (addr_out) *addr_out = best_addr;
    return 1;
}

int local_ipv4(char *out, size_t n)
{
    struct in_addr best_addr;
    if (!best_lan_iface(&best_addr, NULL, 0)) return 0;
    return inet_ntop(AF_INET, &best_addr, out, (socklen_t)n) != NULL;
}

const char *local_net_type(void)
{
    char name[32] = "";
    if (!best_lan_iface(NULL, name, sizeof(name)) || !name[0]) return "unknown";
    if (!strncmp(name, "wlan", 4) || !strncmp(name, "wi", 2) || !strncmp(name, "ath", 3) ||
        !strncmp(name, "iwm", 3) || !strncmp(name, "iwn", 3) || !strncmp(name, "rtw", 3) ||
        !strncmp(name, "wlp", 3))
        return "wifi";
    if (!strncmp(name, "eth", 3) || !strncmp(name, "em", 2) || !strncmp(name, "igb", 3) ||
        !strncmp(name, "re", 2) || !strncmp(name, "enp", 3) || !strncmp(name, "en0", 3))
        return "wired";
    return "unknown";
}

#define THREAD_STACK (512 * 1024)

typedef struct {
    void *(*fn)(void *);
    void *arg;
    const char *name;
} thread_boot_t;

static void *thread_boot(void *p)
{
    thread_boot_t b = *(thread_boot_t *)p;
    free(p);
    log_thread_name(b.name);
    return b.fn(b.arg);
}

int thread_start(pthread_t *t, void *(*fn)(void *), void *arg, const char *name)
{
    thread_boot_t *b = malloc(sizeof(*b));
    if (!b) return 0;
    b->fn = fn;
    b->arg = arg;
    b->name = name;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, THREAD_STACK);
    int err = pthread_create(t, &attr, thread_boot, b);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        free(b);
        log_line("thread: %s not started (error %d)", name, err);
        return 0;
    }
    return 1;
}
