# c_prot_http_cl test

Tests `C_PROT_HTTP_CL`, the HTTP client protocol.

`test1` (`main_test1.c` + `c_test1.c`) is about a GET with parameters. A GET
carries them in the query of its resource, and `C_PROT_HTTP_CL` builds that
query from `data` (a dict) or from `query` (a text) when the `Content-Type` is
`application/x-www-form-urlencoded`. A raw server (`C_PROT_RAW`) collects the
bytes of four GETs and checks each request line:

| The client sends | The request line |
|---|---|
| `data` `{"a": "1", "b": "xyz"}` | `GET /path?a=1&b=xyz HTTP/1.1` |
| `query` `"q=hello"` | `GET /search?q=hello HTTP/1.1` |
| neither | `GET /plain HTTP/1.1` (no `?`) |
| `data` `{"user": "user+1@x.com", "pass": "p a%41&b=c~-._*"}` | `GET /form?user=user%2B1%40x.com&pass=p+a%2541%26b%3Dc~-._%2A HTTP/1.1` |

Up to 7.26.9 the buffer of the new resource had no room for the `?`, and the
query lost its last character with no log (red: *"The request did not carry
its query whole"*, `GET /path?a=1&b=xy`).

Each key and each value of `data` is form-urlencoded: the unreserved bytes of
RFC 3986 (`A-Z a-z 0-9 - . _ ~`) as they are, a space as `+`, every other byte
as `%XX`. Up to 7.29.3 they went as they are, so a `+` was a space for the
server and a `&` began another field (red: *"The request did not carry its
query whole"*, `GET /form?user=user+1@x.com&pass=p a%41&b=c~-._* HTTP/1.1`).

A fifth request, a POST whose `data` is a json string (`"hello"`), must carry
the body `"hello"` (with its quotes). Up to 7.26.9 `json_dumps()` refused a
json that is not a dict or a list, and the client crashed on the `NULL` it
answered (red: the test dies with SIGSEGV).

```c
json_t *kw = json_pack("{s:s, s:s, s:{s:s}, s:{s:s, s:s}}",
    "method", "GET",
    "resource", "/path",
    "headers",
        "Content-Type", "application/x-www-form-urlencoded",
    "data",
        "a", "1",
        "b", "xyz"
);
gobj_send_event(gobj_http_cl, EV_SEND_MESSAGE, kw, gobj);   // GET /path?a=1&b=xyz
```

`test2` (`main_test2.c` + `c_test2.c`) is about forms and the responses the
client refuses. The raw server answers with bytes the test writes. Fifteen
steps, a client each:

| Step | The client | Expected |
|---|---|---|
| 1 | POSTs `data` `{"empty": "", "n": 5, "r": 1.5, "t": true, "nul": "a\0b", "big": <6 MB>}` | the body `empty=&n=5&r=1.5&t=true&nul=a%00b&big=xx...`, its `Content-Length` exact |
| 1 | POSTs `data` `{}` | `Content-Length: 0`, no error |
| 1 | POSTs `data` `{"bad": null}` | not sent, the action answers `-1`, ONE error |
| 1 | sends four requests with a line break: in the method, in the resource, in the value and in the name of a header | not sent, the action answers `-1`, ONE error each |
| 2 | gets a response whose head is 70 KB | `EV_ON_MESSAGE` with `headers_too_large` 65536, no body and its repeated headers joined, ONE warning, the connection dropped |
| 3 | gets a response with a CR alone in a header | `EV_ON_MESSAGE` with `protocol_error`, its repeated headers joined, ONE warning, the connection dropped, the request sent once |
| 4 | sends to a socket that listens and never accepts, `max_tx_queue` 3, `timeout_tx_stall` 500: a POST of 8 MB that never leaves, two short ones, and one more each second | the 6th refused (`-1`): the 4th found 2 waiting, the 5th found 3 and started the wait, the 6th found it over. ONE warning, the connection dropped. Two requests after the drop are refused (`-1`), with ONE warning of their own |
| 5 | sends 100 requests in one turn to a server that reads | all answered, nothing logged |
| 6 | gets a whole response and then garbage | ONE `EV_ON_MESSAGE`, the good one, ONE warning, the connection dropped |
| 7 | gets garbage alone | no `EV_ON_MESSAGE`, ONE warning, the connection dropped |
| 8 | gets a chunked `text/plain` response whose trailers repeat `X-A` and say `Content-Type: application/json` | `X-A` is a string with its three values, `CONTENT-TYPE` stays `text/plain`, the body comes in a `gbuffer`, not read as json. ONE warning |
| 9 | `raw_body_data`, gets two responses on one connection | `CONTENT-LENGTH` is `2` and then `4`, never `2, 4` |
| 10 | `raw_body_data`, gets a head of 70 KB | no `EV_ON_MESSAGE`, ONE warning, the connection dropped |
| 11 | sends a POST of 8 MB, gets three responses in one read, and drops at the first with the write in flight | the other two are not published |
| 12 | sends four POSTs of 4 MB to a server that reads 6 MB/s, `max_tx_queue` 1, `timeout_tx_stall` 500, and one more each second | none refused, all read, nothing logged |
| 13 | sends a POST of 8 MB and gets a response whose head is 70 KB while the body is still in flight, and sends one more request before the connection closes | `EV_ON_MESSAGE` with `headers_too_large`, ONE warning. The request is refused (`-1`), ONE warning of its own |
| 14 | gets a response, and is stopped and started twice in one turn | `connected` is false from the stop on. The second connection opens when the first one has closed, and its request is answered. Nothing logged |
| 15 | as 14, with half read of a response with no `Content-Length` | the half is not published. ONE `EV_ON_MESSAGE`, the response of the second request |

Up to 7.29.3 an empty value was left out with an ERROR (the client was unable
to send an empty password), a NUL cut its value, a value of 6 MB was refused (the form
was sized for three times its bytes), a form with no fields logged *"len is
ZERO"* with a stack, a head had no limit, a broken response answered nothing,
and the requests waiting for a server that does not read had no limit.
With a limit of the queue that counted the requests of the turn, step 5 is red
(*"A request to a server that reads was refused"* at the 66th).
Up to 7.30.14 a refused response did not stop the parser, so step 13 is red
(*"A request sent after a refused response was not refused"*: it went to the
transport, which threw it away, *"tcp data sent while the connection closes,
dropped"*). Up to 7.39.0 steps 14 and 15 are
red (*"Initial wrong tcp state"*, *"The client got a response it is not due"*).

```c
json_t *kw = json_pack("{s:s, s:s, s:{s:s}, s:{s:s, s:i}}",
    "method", "POST",
    "resource", "/token",
    "headers",
        "Content-Type", "application/x-www-form-urlencoded",
    "data",
        "password", "",     // goes as password=
        "n", 5              // goes as n=5
);
gobj_send_event(gobj_http_cl, EV_SEND_MESSAGE, kw, gobj);
```

## Run

```bash
ctest -R '^c_prot_http_cl/' --output-on-failure --test-dir build
```
