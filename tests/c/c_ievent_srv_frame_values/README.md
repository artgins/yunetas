# c_ievent_srv_frame_values test

Tests what a frame of a peer may cost `C_IEVENT_SRV` to parse: its
`max_frame_values` (`kernel/c/root-linux/src/c_ievent_srv.c`).

A frame is bounded in bytes by its transport (`max_payload_size` of
`C_WEBSOCKET`, the max block of the yuno), and a string costs its bytes. Its
json VALUES are what costs: each one is an allocation, an empty dict 232
bytes for the 3 of its text. Up to 7.33.0 a frame of a session was parsed
whole: 15 MB of lists of `{}` from a peer with no role took 1.16 GB of the
yuno (measured with this test's gate).

One yuno holds both sides: a `C_IEVENT_SRV` gate on `ws://127.0.0.1:7941`, a
`publisher` service and two `C_IEVENT_CLI`, `alice` and `bob`, in session
with no role at all. Their frames are written by hand, as a hostile peer
writes them; the test hears what the gate hands on.

1. `alice`, on a gate with the default (1000000 values):
   - a frame with ONE string of 3 MB (a binary sent as `content64`, in
     small) is delivered: bytes are not what is limited;
   - a frame with a list of 200000 integers is delivered;
   - a frame of 2 MB with a list of 1000001 integers is not parsed:
     *"Frame with more json values than max_frame_values, channel closed"*,
     a WARNING with `peername`, `username`, `size` and `max_frame_values`,
     no dump of the frame and no stack, and her channel is closed.
2. `bob`, on a gate with `max_frame_values` 1000:
   - a frame whose kw holds a string of 300 KB made of `[{},{},"` (150000
     brackets, braces, commas and escaped quotes) is delivered: what is
     inside a string is text;
   - a frame of EXACTLY 1000 values, most of them `{}`, is delivered (the
     test counts the values of the frame it builds);
   - the same with 1001 is refused, and his channel closed.

The expected logs are those two warnings, in that order, and nothing else.

## Run

```bash
ctest -R test_c_ievent_srv_frame_values --output-on-failure --test-dir build
```
