# c_udp_s_rx test

Tests the receive side of `C_UDP_S` (`kernel/c/root-linux/src/c_udp_s.c`).

A driver gclass (`C_TEST_UDP_RX`) creates two children:

1. A `C_GSS_UDP_S` (a `C_UDP_S` and the frames it joins until a NUL, as
   logcenter receives the logs of every yuno). Two peers send the pieces of
   two frames, interleaved: A `a1`, B `b1`, A `a2\0`, B `b2\0`. It must
   publish `a1a2` and `b1b2`, from two channels. `C_GSS_UDP_S` keys its
   channels by the label of the `EV_RX_DATA` gbuffer, the peer. Up to 7.25.4
   `C_UDP_S` wrote that label only when tracing, every peer was the channel
   `""`, and the frames came out as `a1b1a2` and `b2`.
2. A `C_UDP_S` with `only_allowed_ips`: the yuno's ip lists, as `C_TCP_S`
   asks them at accept. Peers bound to `127.0.1.5` (not allowed),
   `127.0.1.6` (in the yuno's `allowed_ips`), `127.0.0.1` (the loopback,
   always heard) and `127.0.1.8` (in `allowed_ips` AND in `denied_ips`)
   send one datagram each: it must hear `allowed local`, and drop the first
   (*"UDP_S: Ip not allowed, datagram dropped"*) and the last (*"UDP_S: Ip
   denied, datagram dropped"*: denied wins) with a warning. Up to 7.25.4 the
   attribute was documented and never read, and the deny-list not asked.
3. The refused peers send two more datagrams each: still ONE warning per cause
   (said on the transition, then at most once a minute with the count of the
   drops: the source of a datagram can be forged), and the stat
   `rxRefusedMsgs` counts the six drops.

4. What a peer holds in a `C_GSS_UDP_S` is capped. A second one, with
   `max_channels` 3, `max_frame_size` 32 and `max_pending_bytes` 40, gets
   one-byte datagrams from five source ports (the fourth and fifth are
   dropped, *"Too many peers, ..."* once), 40 bytes with no NUL from the
   first (delivered cut at 32, *"Frame without end within max_frame_size,
   ..."*), and 30 from the second, one more than fit in the 40 pending bytes
   of all the peers, 11 held by then (its frame is dropped, *"Too many bytes
   in unfinished frames, ..."*). The frames that come out are `x`+31 `a`, `B`, `x` and 9 `a`, and
   the memory grows by far less than 1 MB per source port (a frame buffer
   starts at 4 KB, and up to 7.25.4 every peer shared one channel with a fixed
   1 MB buffer).

5. A host answers the peers of the frames of the first `C_GSS_UDP_S` with
   `EV_SEND_MESSAGE`: `to-a` with the LABEL of A's frame and no address,
   `to-b` with the ADDRESS of B's frame and no label, and `to-nobody` with
   neither. A and B must get their answer. The third is refused
   (*"EV_SEND_MESSAGE without a peer: no address, and its label names no known
   peer; dropped"*). Up to 7.25.4 a frame carried neither its peer's label nor
   its address, a send by address logged *"UDP channel NOT FOUND"*, and a send
   by label had no address: the kernel refused it (`EINVAL`) and `C_UDP_S`
   stopped.

The loopback is `127.0.0.0/8` on Linux, so the peers need no interface of
their own.

## Run

```bash
ctest -R test_c_udp_s_rx --output-on-failure --test-dir build
```
