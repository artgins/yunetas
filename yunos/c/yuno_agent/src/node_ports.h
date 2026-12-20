/****************************************************************************
 *          node_ports.h
 *
 *          The ports of the node: the range of ports of a realm, the first
 *          free port of a range, and the sockets that the processes of the
 *          node listen on, read from /proc. For the public services that
 *          create-yuno registers and for the list-listening-ports command.
 *
 *          Copyright (c) 2026, ArtGins.
 *          All Rights Reserved.
 ****************************************************************************/
#pragma once

#include <sys/types.h>
#include <yunetas.h>

#ifdef __cplusplus
extern "C"{
#endif

/***************************************************************
 *              Prototypes
 ***************************************************************/
/*
 *  Is `jn_range` a range of ports? A list whose items are a port (an
 *  integer from 1 to 65535) or a pair [first, last] of ports with
 *  first <= last, as the agent's `range_ports`: [[11100, 11199]],
 *  [11100, [11200, 11210]]. An empty list is no range: it is valid, and a
 *  realm with it uses the agent's range.
 *
 *  Returns 0 when it is a range, or -1 with the reason in `why`, to be
 *  said in the answer of a command. Nothing is logged: a bad range is the
 *  data of a peer.
 */
PUBLIC int check_range_ports(json_t *jn_range, char *why, size_t why_size);

/*
 *  The first port of `jn_range`, in its order, that is not a key of
 *  `jn_used` (a dict whose keys are ports written as text). 0 when every
 *  port of the range is used, or when `jn_range` is not a range.
 */
PUBLIC unsigned first_free_port(json_t *jn_range, json_t *jn_used);

/*
 *  One line of /proc/net/tcp, tcp6, udp or udp6. Returns 1 when it is a
 *  socket that listens, with its address in `ip`, its port and its inode:
 *  for tcp a socket in state LISTEN, for udp a socket bound to a port
 *  below `ephemeral_low` (the first port of ip_local_port_range) that is
 *  connected to nobody, so the ephemeral ports of the clients are left
 *  out. Returns 0 for another socket and for the line of the titles, -1
 *  for a line that cannot be read.
 */
PUBLIC int parse_proc_net_line(
    const char *line,
    BOOL ipv6,
    BOOL udp,
    unsigned ephemeral_low,
    char *ip,
    size_t ip_size,
    unsigned *port,
    unsigned long *inode
);

/*
 *  The sockets that listen on the node, a dict: the inode, as text ->
 *  {"proto", "ip", "port"}, proto being "tcp", "tcp6", "udp" or "udp6".
 *  The four files of /proc/net are read; one that is not there (no IPv6)
 *  adds nothing. NULL when /proc/net/tcp cannot be read (logged).
 */
PUBLIC json_t *node_listening_sockets(hgobj gobj);

/*
 *  The inodes of the sockets that the process `pid` holds, a list of
 *  inodes written as text, from the links of /proc/<pid>/fd. An empty
 *  list when the process is gone, or when its fds cannot be read (another
 *  user): nothing is logged, the caller says that the owner is unknown.
 */
PUBLIC json_t *socket_inodes_of_pid(pid_t pid);

#ifdef __cplusplus
}
#endif
