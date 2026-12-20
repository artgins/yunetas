/****************************************************************************
 *          node_ports.c
 *
 *          The ports of the node. See node_ports.h.
 *
 *          It lives out of c_agent.c, which no test compiles, so that
 *          tests/c/c_agent_node_ports can check the ranges, the choice of a
 *          free port and the lines of /proc/net.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <arpa/inet.h>

#include "node_ports.h"

/***************************************************************************
 *              Constants
 ***************************************************************************/
#define TCP_LISTEN      0x0A    // the state of a tcp socket that listens
#define EPHEMERAL_LOW   32768   // when ip_local_port_range cannot be read

/***************************************************************************
 *  Is `jn` a port: an integer from 1 to 65535?
 ***************************************************************************/
PRIVATE BOOL is_a_port(json_t *jn)
{
    if(!json_is_integer(jn)) {
        return FALSE;
    }
    json_int_t port = json_integer_value(jn);
    return port >= 1 && port <= 65535;
}

/***************************************************************************
 *  See node_ports.h
 ***************************************************************************/
PUBLIC int check_range_ports(json_t *jn_range, char *why, size_t why_size)
{
    if(!json_is_array(jn_range)) {
        snprintf(why, why_size, "%s", "range_ports must be a list of ports and of [first, last] pairs");
        return -1;
    }
    size_t idx; json_t *jn_item;
    json_array_foreach(jn_range, idx, jn_item) {
        if(json_is_array(jn_item)) {
            json_t *jn_first = json_array_get(jn_item, 0);
            json_t *jn_last = json_array_get(jn_item, 1);
            if(json_array_size(jn_item) != 2 || !is_a_port(jn_first) || !is_a_port(jn_last)) {
                snprintf(why, why_size,
                    "item %d of range_ports is not a pair [first, last] of ports from 1 to 65535",
                    (int)idx
                );
                return -1;
            }
            if(json_integer_value(jn_first) > json_integer_value(jn_last)) {
                snprintf(why, why_size,
                    "item %d of range_ports has its first port above its last",
                    (int)idx
                );
                return -1;
            }
        } else if(!is_a_port(jn_item)) {
            snprintf(why, why_size,
                "item %d of range_ports is not a port from 1 to 65535",
                (int)idx
            );
            return -1;
        }
    }
    return 0;
}

/***************************************************************************
 *  See node_ports.h
 ***************************************************************************/
PUBLIC unsigned first_free_port(json_t *jn_range, json_t *jn_used)
{
    char why[128];
    if(check_range_ports(jn_range, why, sizeof(why)) < 0) {
        return 0;
    }

    size_t idx; json_t *jn_item;
    json_array_foreach(jn_range, idx, jn_item) {
        json_int_t first;
        json_int_t last;
        if(json_is_array(jn_item)) {
            first = json_integer_value(json_array_get(jn_item, 0));
            last = json_integer_value(json_array_get(jn_item, 1));
        } else {
            first = json_integer_value(jn_item);
            last = first;
        }
        for(json_int_t port = first; port <= last; port++) {
            char key[16];
            snprintf(key, sizeof(key), "%d", (int)port);
            if(!json_object_get(jn_used, key)) {
                return (unsigned)port;
            }
        }
    }
    return 0;
}

/***************************************************************************
 *  An address of /proc/net, the hex of its 32-bit words as the kernel
 *  prints them (each in the order of the host), as text.
 ***************************************************************************/
PRIVATE int proc_net_address(const char *hex, BOOL ipv6, char *ip, size_t ip_size)
{
    size_t words = ipv6? 4 : 1;
    if(strlen(hex) != words * 8) {
        return -1;
    }
    uint32_t addr[4] = {0};
    for(size_t i = 0; i < words; i++) {
        char word[9];
        memcpy(word, hex + i*8, 8);
        word[8] = 0;
        char *end;
        unsigned long v = strtoul(word, &end, 16);
        if(*end != 0) {
            return -1;
        }
        addr[i] = (uint32_t)v;
    }
    if(!inet_ntop(ipv6? AF_INET6 : AF_INET, addr, ip, (socklen_t)ip_size)) {
        return -1;
    }
    return 0;
}

/***************************************************************************
 *  See node_ports.h
 ***************************************************************************/
PUBLIC int parse_proc_net_line(
    const char *line,
    BOOL ipv6,
    BOOL udp,
    unsigned ephemeral_low,
    char *ip,
    size_t ip_size,
    unsigned *port,
    unsigned long *inode
)
{
    char local_hex[40];
    char remote_hex[40];
    unsigned local_port;
    unsigned remote_port;
    unsigned state;
    unsigned long ino;

    const char *p = line;
    while(*p == ' ') {
        p++;
    }
    if(strncmp(p, "sl", 2) == 0) {
        return 0;   // the line of the titles
    }

    /*
     *  sl local_address rem_address st tx_queue:rx_queue tr:tm->when
     *  retrnsmt uid timeout inode
     */
    int n = sscanf(p, "%*u: %39[0-9A-Fa-f]:%X %39[0-9A-Fa-f]:%X %X %*s %*s %*s %*u %*u %lu",
        local_hex, &local_port, remote_hex, &remote_port, &state, &ino
    );
    if(n != 6) {
        return -1;
    }
    if(proc_net_address(local_hex, ipv6, ip, ip_size) < 0) {
        return -1;
    }

    if(udp) {
        if(local_port == 0 || local_port >= ephemeral_low || remote_port != 0) {
            return 0;
        }
    } else if(state != TCP_LISTEN) {
        return 0;
    }

    *port = local_port;
    *inode = ino;
    return 1;
}

/***************************************************************************
 *  The first port of ip_local_port_range, where the ephemeral ports start.
 ***************************************************************************/
PRIVATE unsigned ephemeral_low_port(hgobj gobj)
{
    FILE *file = fopen("/proc/sys/net/ipv4/ip_local_port_range", "r");
    if(!file) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read ip_local_port_range: the ephemeral ports are taken from 32768",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        return EPHEMERAL_LOW;
    }
    unsigned low = 0;
    unsigned high = 0;
    int n = fscanf(file, "%u %u", &low, &high);
    fclose(file);
    if(n != 2 || low == 0) {
        gobj_log_warning(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read ip_local_port_range: the ephemeral ports are taken from 32768",
            NULL
        );
        return EPHEMERAL_LOW;
    }
    return low;
}

/***************************************************************************
 *  The listening sockets of one file of /proc/net, into `jn_sockets`.
 *  -1 when the file cannot be opened.
 ***************************************************************************/
PRIVATE int add_listening_sockets(
    hgobj gobj,
    json_t *jn_sockets,
    const char *proto,
    BOOL ipv6,
    BOOL udp,
    unsigned ephemeral_low
)
{
    char path[PATH_MAX];
    if(!build_path(path, sizeof(path), "/proc/net", proto, NULL)) {
        return -1;  // Error already logged
    }
    FILE *file = fopen(path, "r");
    if(!file) {
        return -1;
    }
    char line[512];
    while(fgets(line, sizeof(line), file)) {
        char ip[INET6_ADDRSTRLEN];
        unsigned port;
        unsigned long inode;
        int r = parse_proc_net_line(line, ipv6, udp, ephemeral_low, ip, sizeof(ip), &port, &inode);
        if(r < 0) {
            gobj_log_warning(gobj, 0,
                "function",     "%s", __FUNCTION__,
                "msgset",       "%s", MSGSET_SYSTEM,
                "msg",          "%s", "A line of /proc/net cannot be read: its socket is left out",
                "path",         "%s", path,
                "line",         "%.120s", line,
                NULL
            );
            continue;
        }
        if(r == 0 || inode == 0) {
            continue;
        }
        char key[32];
        snprintf(key, sizeof(key), "%lu", inode);
        json_object_set_new(jn_sockets, key, json_pack("{s:s, s:s, s:i}",
            "proto", proto,
            "ip", ip,
            "port", (int)port
        ));
    }
    fclose(file);
    return 0;
}

/***************************************************************************
 *  See node_ports.h
 ***************************************************************************/
PUBLIC json_t *node_listening_sockets(hgobj gobj)
{
    unsigned ephemeral_low = ephemeral_low_port(gobj);
    json_t *jn_sockets = json_object();

    if(add_listening_sockets(gobj, jn_sockets, "tcp", FALSE, FALSE, ephemeral_low) < 0) {
        gobj_log_error(gobj, 0,
            "function",     "%s", __FUNCTION__,
            "msgset",       "%s", MSGSET_SYSTEM,
            "msg",          "%s", "Cannot read /proc/net/tcp: the listening sockets of the node are unknown",
            "errno",        "%d", errno,
            "serrno",       "%s", strerror(errno),
            NULL
        );
        JSON_DECREF(jn_sockets)
        return NULL;
    }
    /*  A node with no IPv6 has no tcp6 nor udp6: nothing to add  */
    add_listening_sockets(gobj, jn_sockets, "tcp6", TRUE, FALSE, ephemeral_low);
    add_listening_sockets(gobj, jn_sockets, "udp", FALSE, TRUE, ephemeral_low);
    add_listening_sockets(gobj, jn_sockets, "udp6", TRUE, TRUE, ephemeral_low);
    return jn_sockets;
}

/***************************************************************************
 *  See node_ports.h
 ***************************************************************************/
PUBLIC json_t *socket_inodes_of_pid(pid_t pid)
{
    json_t *jn_inodes = json_array();

    char spid[32];
    snprintf(spid, sizeof(spid), "%d", (int)pid);
    char path_fd[PATH_MAX];
    if(!build_path(path_fd, sizeof(path_fd), "/proc", spid, "fd", NULL)) {
        return jn_inodes;   // Error already logged
    }
    DIR *dir = opendir(path_fd);
    if(!dir) {
        return jn_inodes;   // gone, or another user's: the caller says the owner is unknown
    }
    struct dirent *de;
    while((de = readdir(dir)) != NULL) {
        if(de->d_name[0] == '.') {
            continue;
        }
        char path_link[PATH_MAX];
        if(!build_path(path_link, sizeof(path_link), path_fd, de->d_name, NULL)) {
            continue;   // Error already logged
        }
        char target[64];
        ssize_t len = readlink(path_link, target, sizeof(target) - 1);
        if(len <= 0) {
            continue;   // closed meanwhile
        }
        target[len] = 0;
        unsigned long inode;
        if(sscanf(target, "socket:[%lu]", &inode) == 1) {
            char key[32];
            snprintf(key, sizeof(key), "%lu", inode);
            json_array_append_new(jn_inodes, json_string(key));
        }
    }
    closedir(dir);
    return jn_inodes;
}
