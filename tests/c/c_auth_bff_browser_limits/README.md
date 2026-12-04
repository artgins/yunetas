# c_auth_bff_browser_limits test

`C_AUTH_BFF` bounds what a browser can make it hold.

The browser side of a BFF is open to anybody, before any login, and its
channels are a pool: a connection that is held is a channel nobody else logs
in by. Up to 7.33.0 only the defaults of `C_PROT_HTTP_SR` bounded it, and the
batches of `auth_bff` leave its `kw` empty: a body up to half the largest
memory block (100 MB in `auth_bff`), held whole and parsed when json before
the BFF saw the request, and a connection kept for as long as one byte came
every 300 s. The BFF now writes three limits into the `C_PROT_HTTP_SR` below
it at its start: `browser_max_body_size` (16384), `browser_timeout_request`
(10000 ms) and `browser_timeout_inactivity` (75 s).

The yuno has two BFFs, each with ONE channel and a `C_PROT_HTTP_SR` with an
empty `kw`. Their IdP endpoints are explicit and no step asks for a token:
nothing listens on 7913.

| Gate | Port | `kw` of `C_AUTH_BFF` |
|---|---|---|
| `__bff_defaults__` | 7912 | no limit configured |
| `__bff_side__` | 7911 | `browser_timeout_request` 3000, `browser_timeout_inactivity` 2 |

```json
"gclass": "C_AUTH_BFF",
"kw": {
    "token_endpoint": "http://127.0.0.1:7913/token",
    "end_session_endpoint": "http://127.0.0.1:7913/logout",
    "client_id": "test-client",
    "allowed_origin": "http://localhost",
    "browser_timeout_request": 3000,
    "browser_timeout_inactivity": 2
}
```

The peers are raw sockets, read every 100 ms (the tick of the yuno is 100 ms
too). Six steps, each on a connection of its own:

| Step | The peer | Expected |
|---|---|---|
| 1 | on 7912, posts a body of 16385 bytes | the `C_PROT_HTTP_SR` reads `max_body_size` 16384, `timeout_request` 10000, `timeout_inactivity` 75. The peer reads `413 Content Too Large`. ONE warning |
| 2 | on 7912, posts a body of 16384 bytes that is not json | it reaches the BFF, which answers `400`. The warning of the BFF |
| 3 | on 7911, sends the start of a request, then one byte every 500 ms. At 1 s a second peer connects | the second peer is closed at once: the only channel is taken (the WARNING of `C_TCP_S`). The first reads `408 Request Timeout` from 2.9 to 4.5 s after its open. ONE warning |
| 4 | connects and sends nothing | it could connect: the channel of step 3 is free. Dropped from 2.9 to 4.5 s after its open, with no answer. Nothing logged |
| 5 | sends a preflight, reads its `204`, goes silent | dropped from 1.9 to 2.85 s after the answer: the inactivity, not the deadline of a request. Nothing logged |
| 6 | sends a preflight, reads its `204`; the first half of a second one 1.5 s after the open, its second half at 3.2 s | it reads the second `204`: the deadline of a request that is not the first starts at its first byte |

The captured log is checked in strict order: the warning of the body, the
BFF's of step 2, the `C_TCP_S` one of the refused peer, the warning of the
late request.

Against the code of 7.33.0 the test is red: two ERRORs *"GClass Attribute NOT
FOUND"* at the start, the HTTP server has no `timeout_request`, *"a body over
browser_max_body_size was not refused with 413"* (the BFF answered `400`: the
body reached it), *"a peer that drips a request holds its channel past
browser_timeout_request"*, *"a silent connection holds its channel past
browser_timeout_request"* and *"an idle connection holds its channel past
browser_timeout_inactivity"*.

It runs alone under `ctest -j` (`RUN_SERIAL`): its steps time the server. It
takes about 15 s.

Run it:

```bash
ctest -R test_c_auth_bff_browser_limits --output-on-failure --test-dir build
```
