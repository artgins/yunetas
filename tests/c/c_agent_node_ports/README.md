# c_agent_node_ports test

Tests the ports of the node, on the agent's own source
(`yunos/c/yuno_agent/src/node_ports.c`, compiled into the test). The agent
uses it for the public services that `create-yuno` registers and for the
command `list-listening-ports` (7.34.45+).

## What it pins

1. `check_range_ports()` takes a list of ports and of `[first, last]` pairs
   (`[[11100, 11199]]`, `[11100, [11200, 11210]]`), an empty list too, and
   refuses the rest with the reason: not a list, a port outside 1 to 65535,
   a pair whose first port is above its last, a list of three, a port that
   is a string.
2. `first_free_port()` gives the first port of the range, in its order,
   that is not used, and 0 when every port is used or the range is empty or
   bad.
3. `parse_proc_net_line()` takes a tcp socket in state LISTEN (IPv4 and
   IPv6) and a udp socket bound to a port below the ephemeral range that is
   connected to nobody. It leaves out an established tcp socket, a udp socket
   on an ephemeral port, a connected udp socket and the line of the titles,
   and answers -1 for a line that cannot be read.
4. A socket that the test listens on (`127.0.0.1`, a port the kernel
   chooses) is in `node_listening_sockets()`, with its port and `tcp`, and
   its inode is in `socket_inodes_of_pid()` of the test.

## Run

```bash
ctest -R test_c_agent_node_ports --output-on-failure --test-dir build
```
