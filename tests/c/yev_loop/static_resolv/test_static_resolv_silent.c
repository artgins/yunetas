/****************************************************************************
 *  test_static_resolv_silent.c
 *
 *  A nameserver that does not answer costs its wait ONCE for each
 *  YUNETA_DNS_SILENT_PERIOD, not in each lookup. Up to 7.44.5 the nameservers
 *  were always asked in the order of /etc/resolv.conf, the A and then the AAAA
 *  query: with a dead first one each lookup of a name out of the cache stopped
 *  the event loop 6 seconds.
 *
 *  A child process is two nameservers, 127.0.0.2 and 127.0.0.3, in the order
 *  of a resolv.conf of the test. It counts the queries of each one, and
 *  answers with the ones that are switched on.
 *
 *    1. the first is silent: the lookup resolves with the second, and the
 *       first gets one query (the A, not the AAAA)
 *    2. another name: the first gets no query
 *    3. the period ended: the first is asked again, once, and the warning
 *       is written again
 *    4. the first answers again: it is asked first, and the second gets no
 *       query
 *    5. the two are silent: the lookup fails, and the two were asked
 *    6. the second answers "no such name" and the first is marked: the first
 *       is asked too (it can know names that the second does not)
 *    7. a name that is not one of DNS (a label of 70 bytes, or an empty
 *       one): no nameserver is asked, and none is marked for it
 *    8. a first nameserver that is not an address (fe80::1%eth0): the
 *       warning says that it cannot be asked, not that it did not answer
 *    9. the process has no more files: the lookup answers EAI_SYSTEM with
 *       its errno, as glibc, and not "no such name". So does one that reads
 *       the nameservers and cannot open a socket to ask them, and no
 *       nameserver is marked
 *   10. the first nameserver cannot be asked for a failure of ours, and the
 *       second says "no such name": that is the answer, not EAI_SYSTEM
 *
 *  Self-contained: libc only, no io_uring, no kernel libs, no root.
 *
 *          Copyright (c) 2026-2027, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static char resolv_conf[] = "/tmp/test_static_resolv_silent.XXXXXX";
#define YUNETA_RESOLV_CONF          resolv_conf
#define YUNETA_DNS_QUERY_TIMEOUT    300     /* milliseconds */
#define YUNETA_DNS_SILENT_PERIOD    2       /* seconds */

/* The warnings are counted, and stay out of the syslog of the machine */
#include <syslog.h>
static int warnings = 0;
static char last_warning[2048];
#define syslog(priority, ...) \
    do { \
        if((priority) == LOG_WARNING) { \
            warnings++; \
            snprintf(last_warning, sizeof(last_warning), __VA_ARGS__); \
        } \
    } while(0)

/* The next sockets that fail, with their errno */
static int sockets_that_fail = 0;
static int socket_errno = 0;
static int test_socket(int domain, int type, int protocol)
{
    if(sockets_that_fail > 0) {
        sockets_that_fail--;
        errno = socket_errno;
        return -1;
    }
    return socket(domain, type, protocol);
}
#define socket(domain, type, protocol) test_socket((domain), (type), (protocol))

/* Pull in the unit under test, with the static helpers visible. */
#include "static_resolv.c"

enum {
    SILENT = 0,
    ANSWERS,
    NO_SUCH_NAME,
};

typedef struct {
    volatile int mode[2];
    volatile int queries[2];
} servers_t;

static servers_t *servers;
static int failed = 0;

static int udp_bind(const char *ip)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if(s < 0) {
        return -1;
    }
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(YUNETA_DNS_PORT);
    inet_pton(AF_INET, ip, &sa.sin_addr);
    if(bind(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(s);
        return -1;
    }
    return s;
}

/*
 *  The answer to an A query: 10.0.0.<server + 1>. To another one, or with
 *  NO_SUCH_NAME: no records.
 */
static int build_answer(const uint8_t *query, size_t qlen, uint8_t *out, int server, int mode)
{
    size_t i = 12;
    while(i < qlen && query[i] != 0) {
        i += (size_t)query[i] + 1;
    }
    i += 1 + 4;     /* the root label, QTYPE and QCLASS */
    if(i > qlen) {
        return -1;
    }
    int with_record = (mode == ANSWERS && query[i - 3] == 1);

    memcpy(out, query, i);
    out[2] = 0x81;
    out[3] = (mode == NO_SUCH_NAME)? 0x83 : 0x80;
    out[6] = 0;
    out[7] = (uint8_t)with_record;
    if(with_record) {
        const uint8_t record[16] = {
            0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 10, 0, 0, (uint8_t)(server + 1)
        };
        memcpy(out + i, record, sizeof(record));
        i += sizeof(record);
    }
    return (int)i;
}

static void run_servers(int *fd)
{
    struct pollfd pfd[2] = {{fd[0], POLLIN, 0}, {fd[1], POLLIN, 0}};
    for(;;) {
        if(poll(pfd, 2, -1) < 0) {
            _exit(1);
        }
        for(int i = 0; i < 2; i++) {
            if(!(pfd[i].revents & POLLIN)) {
                continue;
            }
            uint8_t query[512];
            uint8_t answer[600];
            struct sockaddr_in from;
            socklen_t from_len = sizeof(from);
            ssize_t n = recvfrom(fd[i], query, sizeof(query), 0, (struct sockaddr *)&from, &from_len);
            if(n <= 0) {
                continue;
            }
            servers->queries[i]++;
            int mode = servers->mode[i];
            if(mode == SILENT) {
                continue;
            }
            int len = build_answer(query, (size_t)n, answer, i, mode);
            if(len > 0) {
                sendto(fd[i], answer, (size_t)len, 0, (struct sockaddr *)&from, from_len);
            }
        }
    }
}

/*
 *  Look a name up. `expected_server` is who must have given the address
 *  (0 or 1), or -1: the lookup must fail. `first` and `second` are the
 *  queries that each nameserver must get, and `warned` the warnings.
 */
static void look_up(
    const char *what, const char *host, int expected_server, int first, int second, int warned)
{
    warnings = 0;
    servers->queries[0] = 0;
    servers->queries[1] = 0;

    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    uint64_t t0 = monotonic_msec();
    int ret = yuneta_getaddrinfo(host, "80", &hints, &res);
    uint64_t msec = monotonic_msec() - t0;

    int server = -1;
    if(ret == 0 && res && res->ai_family == AF_INET) {
        struct sockaddr_in *sa = (struct sockaddr_in *)res->ai_addr;
        server = (int)(ntohl(sa->sin_addr.s_addr) & 0xFF) - 1;
    }
    if(res) {
        yuneta_freeaddrinfo(res);
    }

    int ok = (server == expected_server &&
        servers->queries[0] == first && servers->queries[1] == second && warnings == warned);
    printf("%s ... %s: server %d (expected %d), queries %d and %d (expected %d and %d), "
        "warnings %d (expected %d), %d ms\n",
        what, ok? "PASS" : "FAIL", server, expected_server,
        servers->queries[0], servers->queries[1], first, second, warnings, warned, (int)msec);
    if(!ok) {
        failed++;
    }
}

/*
 *  A lookup of a process that cannot open one more file: EAI_SYSTEM
 */
static void look_up_with_no_files(const char *what, const char *host)
{
    struct rlimit before;
    getrlimit(RLIMIT_NOFILE, &before);
    int next_fd = dup(0);
    close(next_fd);
    struct rlimit few = {(rlim_t)next_fd, before.rlim_max};
    setrlimit(RLIMIT_NOFILE, &few);

    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    errno = 0;
    int ret = yuneta_getaddrinfo(host, "80", &hints, &res);
    int err = errno;
    setrlimit(RLIMIT_NOFILE, &before);
    if(res) {
        yuneta_freeaddrinfo(res);
    }

    int marked = dns_silent_slot("127.0.0.2") || dns_silent_slot("127.0.0.3");
    int ok = (ret == EAI_SYSTEM && err == EMFILE && !marked);
    printf("%s ... %s: answer %d (expected %d), errno %d (expected %d)%s\n",
        what, ok? "PASS" : "FAIL", ret, EAI_SYSTEM, err, EMFILE,
        marked? ", and a nameserver is marked" : "");
    if(!ok) {
        failed++;
    }
}

/*
 *  A lookup where the next `fail` sockets fail with `err`. `tried`: how many
 *  of them the lookup must ask for
 */
static void look_up_with_no_sockets(
    const char *what, const char *host, int fail, int err, int expected_ret, int tried)
{
    struct addrinfo hints = {0};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    sockets_that_fail = fail;
    socket_errno = err;
    errno = 0;
    int ret = yuneta_getaddrinfo(host, "80", &hints, &res);
    int its_errno = errno;
    int failed_sockets = fail - sockets_that_fail;
    sockets_that_fail = 0;
    if(res) {
        yuneta_freeaddrinfo(res);
    }

    int marked = dns_silent_slot("127.0.0.2") || dns_silent_slot("127.0.0.3");
    int ok = (ret == expected_ret && (ret != EAI_SYSTEM || its_errno == err) && failed_sockets == tried && !marked);
    printf("%s ... %s: answer %d (expected %d), errno %d, sockets %d (expected %d)%s\n",
        what, ok? "PASS" : "FAIL", ret, expected_ret, its_errno, failed_sockets, tried,
        marked? ", and a nameserver is marked" : "");
    if(!ok) {
        failed++;
    }
}

int main(void)
{
    alarm(30);  /* watchdog: never hang the suite */

    int fd_conf = mkstemp(resolv_conf);
    const char *conf = "nameserver 127.0.0.2\nnameserver 127.0.0.3\n";
    if(fd_conf < 0 || write(fd_conf, conf, strlen(conf)) != (ssize_t)strlen(conf)) {
        fprintf(stderr, "FAIL: cannot write %s: %s\n", resolv_conf, strerror(errno));
        return 1;
    }
    close(fd_conf);

    servers = mmap(NULL, sizeof(*servers), PROT_READ|PROT_WRITE, MAP_SHARED|MAP_ANONYMOUS, -1, 0);
    int fd[2] = {udp_bind("127.0.0.2"), udp_bind("127.0.0.3")};
    if(servers == MAP_FAILED || fd[0] < 0 || fd[1] < 0) {
        fprintf(stderr, "FAIL: cannot open the nameservers: %s\n", strerror(errno));
        unlink(resolv_conf);
        return 1;
    }
    servers->mode[0] = SILENT;
    servers->mode[1] = ANSWERS;

    pid_t pid = fork();
    if(pid < 0) {
        perror("fork");
        unlink(resolv_conf);
        return 1;
    }
    if(pid == 0) {
        run_servers(fd);
    }
    close(fd[0]);
    close(fd[1]);

    look_up("1. the first is silent        ", "one.test", 1, 1, 2, 1);
    look_up("2. the next name              ", "two.test", 1, 0, 2, 0);
    sleep(YUNETA_DNS_SILENT_PERIOD + 1);
    look_up("3. the period ended           ", "three.test", 1, 1, 2, 1);
    look_up("3. and the next name          ", "four.test", 1, 0, 2, 0);
    sleep(YUNETA_DNS_SILENT_PERIOD + 1);
    servers->mode[0] = ANSWERS;
    look_up("4. the first answers again    ", "five.test", 0, 2, 0, 0);
    servers->mode[0] = SILENT;
    servers->mode[1] = SILENT;
    look_up("5. the two are silent         ", "six.test", -1, 1, 2, 1);
    servers->mode[0] = ANSWERS;
    servers->mode[1] = NO_SUCH_NAME;
    sleep(YUNETA_DNS_SILENT_PERIOD + 1);
    dns_mark_silent("127.0.0.2");
    look_up("6. only the marked one knows it", "seven.test", 0, 2, 2, 0);
    look_up("6. and it has no mark now     ", "eight.test", 0, 2, 0, 0);

    char long_label[80];
    memset(long_label, 'x', 70);
    snprintf(long_label + 70, sizeof(long_label) - 70, ".test");
    look_up("7. a name with no query       ", long_label, -1, 0, 0, 0);
    look_up("7. and with an empty label    ", "ten..test", -1, 0, 0, 0);
    if(dns_silent_slot("127.0.0.2") || dns_silent_slot("127.0.0.3")) {
        printf("7. ... FAIL: a nameserver that nobody asked is marked\n");
        failed++;
    }

    conf = "nameserver fe80::1%eth0\nnameserver 127.0.0.2\n";
    fd_conf = open(resolv_conf, O_WRONLY|O_TRUNC);
    if(fd_conf < 0 || write(fd_conf, conf, strlen(conf)) != (ssize_t)strlen(conf)) {
        printf("8. ... FAIL: cannot write %s\n", resolv_conf);
        failed++;
    }
    close(fd_conf);
    look_up("8. not an address             ", "nine.test", 0, 2, 0, 1);
    if(!strstr(last_warning, "cannot be asked")) {
        printf("8. ... FAIL: the warning is \"%s\"\n", last_warning);
        failed++;
    }

    conf = "nameserver 127.0.0.2\nnameserver 127.0.0.3\n";
    fd_conf = open(resolv_conf, O_WRONLY|O_TRUNC);
    if(fd_conf < 0 || write(fd_conf, conf, strlen(conf)) != (ssize_t)strlen(conf)) {
        printf("9. ... FAIL: cannot write %s\n", resolv_conf);
        failed++;
    }
    close(fd_conf);
    dns_unmark_silent("127.0.0.2");
    dns_unmark_silent("127.0.0.3");
    look_up_with_no_files("9. no more files              ", "nofiles.test");
    look_up_with_no_sockets("9. no more sockets            ", "nosockets.test", 100, ENOBUFS, EAI_SYSTEM, 3);
    servers->mode[1] = NO_SUCH_NAME;
    look_up_with_no_sockets("10. the second one says no     ", "nobody.test", 1, ENOBUFS, EAI_NONAME, 1);

    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    unlink(resolv_conf);

    printf("test_static_resolv_silent: %s\n", failed? "FAIL" : "PASS");
    return failed? 1 : 0;
}
