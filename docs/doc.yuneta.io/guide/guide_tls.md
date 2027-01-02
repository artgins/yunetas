(ytls)=
# **TLS**

## **ytls.h**
The **ytls.h** header file defines the interface for the [TLS](https://en.wikipedia.org/wiki/Transport_Layer_Security) (Transport Layer Security) function in the Yuneta framework. It provides function declarations and structures for handling secure communication using TLS. Key features include:

- **Initialization & Cleanup:** Functions to initialize and clean up TLS resources.
- **TLS Context Management:** Creation and management of TLS contexts for secure communication.
- **Certificate Handling:** Functions for setting up and managing SSL certificates and private keys.
- **Secure Data Transmission:** Functions for sending and receiving encrypted data over TLS connections.
- **Error Handling & Debugging:** Utilities for logging and debugging TLS-related issues.

## **Architecture**

The ytls module uses a **backend-agnostic** design. The public API ([`ytls.h`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/ytls.h) / [`ytls.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/ytls.c)) exposes a single `api_tls_t` dispatch table, while the actual crypto is provided by two interchangeable backends configured via Kconfig (one or both can be enabled):

- **OpenSSL** (`CONFIG_HAVE_OPENSSL`) — default, full-featured TLS backend.
- **mbed-TLS** (`CONFIG_HAVE_MBEDTLS`) — lightweight alternative that produces ~3x smaller static binaries.

Both backends can be enabled simultaneously. When both are present, OpenSSL is preferred as the default.

[`ytls.h`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/ytls.h) is the **single source of truth** for the backend names:

- `TLS_LIBRARY_NAME` — preferred backend (`"openssl"` when both are enabled).
- `TLS_LIBRARIES_NAME` — every backend compiled in, joined with `+` (for example `"openssl+mbedtls"`).

At runtime, two matching **yuno global variables** are available — `root-linux`'s [`yunetas_register_c_core()`](#yunetas_register_c_core) publishes them into gobj's global-variable pool via [`gobj_add_global_variable()`](../api/gobj/info.md#gobj_add_global_variable), so `gobj-c` itself stays free of any `CONFIG_HAVE_OPENSSL` / `CONFIG_HAVE_MBEDTLS` checks:

- `__tls_library__` — preferred backend, used for `(^^__tls_library__^^)` substitution in kw configs.
- `__tls_libraries__` — all enabled backends, useful for diagnostics and logging.

### Source files

| File | Purpose |
|------|---------|
| [`ytls.h`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/ytls.h) / [`ytls.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/ytls.c) | Public API and dispatch table |
| [`tls/openssl.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/tls/openssl.c) / [`openssl.h`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/tls/openssl.h) | OpenSSL backend implementation |
| [`tls/mbedtls.c`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/tls/mbedtls.c) / [`mbedtls.h`](https://github.com/artgins/yunetas/blob/7.48.2/kernel/c/ytls/src/tls/mbedtls.h) | mbed-TLS backend implementation |

### Backend implementations

Both backends implement the same function:

- **TLS Context Setup:** Creating, configuring, and destroying TLS contexts.
- **Certificate Loading:** Loading certificates, verifying them, and handling private keys.
- **Connection Handling:** Establishing, reading, writing, and closing TLS-secured connections.
- **Error Reporting:** Logging and handling backend-specific errors.
- **Secure Communication:** Encrypting and decrypting data sent over a TLS connection.
- **Password Hashing:** Both backends use PBKDF2-HMAC (RFC 2898) and produce bit-for-bit identical output, so user/password databases are fully portable between backends.

A client of one backend talks to a server of the other. One case needs care:
a TLS 1.3 server sends session tickets after the handshake (OpenSSL, nginx
and Python send two by default), and an mbedTLS client reports the last one
from its next write as `MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET`. ytls
writes again: it is not an error. In 7.30.20 (since 7.28.0) it was taken for
one, and an mbedTLS client that wrote after the tickets arrived lost the
connection:

```
ERROR: {"function": "encrypt_data", "msgset": "MbedTLS", "msg": "mbedtls_ssl_write() FAILED", "error_code": -31488, ...}
```

Test: `tests/c/ytls/test_session_tickets` (an mbedTLS client against an
OpenSSL server, when both backends are compiled in).

This module makes sure that Yuneta applications can securely transmit data over the network using industry-standard encryption protocols.

## Hot-reloading certificates

`ytls` can swap the certificate material of a running TLS listener **without
dropping the sessions that are already established**. This is how Yuneta
keeps MQTT brokers, intake gates and control-plane channels online while
Let's Encrypt renews a certificate in the background.

### API

[`ytls_reload_certificates()`](../api/ytls/ytls.md#ytls_reload_certificates)
is the only entry point. It rebuilds the per-backend context from the cert
paths already stored in the `ytls` handle, validates it, and atomically
swaps it in. If any step fails, the previous context is kept intact and the
caller sees a negative return — traffic is never interrupted by a bad
reload.

[`ytls_get_cert_info()`](../api/ytls/ytls.md#ytls_get_cert_info) returns
`subject`, `issuer`, `not_before`, `not_after`, `serial` and
`days_remaining` for the currently-active context, so operators can observe
the live cert (not just the file on disk).

### How live sessions survive the swap

```{figure} ../_static/cert_hotswap.svg
:alt: The ytls handle is repointed from old_ctx to new_ctx and frees its own reference to old_ctx; live SSL sessions still hold their own refs, so old_ctx survives until the last in-flight session closes, while new sessions attach to new_ctx.
:width: 100%

The handle drops its ref on `old_ctx`; live sessions keep theirs, so the old
context outlives the swap.
```

The invariant is: **live sessions hold their own reference on the old
context**, so the swap only drops the handle's reference. This is the
easiest thing to break when touching the reload path.

- **OpenSSL backend.** `SSL_new(ctx)` bumps the `SSL_CTX` refcount,
  `SSL_free(ssl)` decrements it. [`ytls_reload_certificates()`](#ytls_reload_certificates) builds
  `new_ctx`, swaps `ytls->ctx = new_ctx` and calls `SSL_CTX_free(old_ctx)`
  to release the handle's ref. In-flight `SSL *` objects keep `old_ctx`
  alive until the last session closes.
- **mbed-TLS backend.** `ytls` maintains an explicit `mbedtls_state_t`
  bundle (`mbedtls_ssl_config` + `mbedtls_x509_crt` + `mbedtls_pk_context`)
  with a refcount. Each `hsskt` takes a ref on creation and releases it on
  [`ytls_free_secure_filter()`](#ytls_free_secure_filter). The swap drops the handle's ref. Live
  sessions keep the old bundle alive on their own.

### Callers

Yuneta ships three layers of defense that all drive
`ytls_reload_certificates()` through the same path — see the
[TLS certificate management guide](guide_cert_management.md) for the full
picture:

1. **Layer 1 — certbot deploy hook.** Pushes the `reload-certs` command
   down the yuno tree the moment certbot succeeds.
2. **Layer 2 — `c_agent` auto-sync timer.** Re-reads the cert files every
   `cert_sync_interval_sec` seconds (default 15 min) and broadcasts
   `reload-certs` when `size+mtime` changes.
3. **Layer 3 — `c_yuno` expiry monitor.** Periodic `view-cert` walk with
   warning / critical thresholds (`cert_warn_days`, `cert_critical_days`).
   It only alerts, and it never reloads.

Each [`C_TCP_S`](#gclass-c-tcp-s) / [`C_UDP_S`](#gclass-c-udp-s) listener also exposes `reload-certs` and
`view-cert` directly, so a single listener can be targeted from
[`ycommand`](#util-ycommand) without touching the rest of the yuno.

## A server without its certificate: the yuno decides

A TLS context that cannot be built is never fatal in ytls. A server whose
certificate, key or trusted certificate cannot be loaded gets `NULL` from
[`ytls_init()`](../api/ytls/ytls.md#ytls_init), with ONE ERROR of the cause,
and its [`C_TCP_S`](#gclass-c-tcp-s) never listens without a context. What
happens then is the yuno's choice, with `exitOnError` of the `C_TCP_S`:

- **the default (`-1`)**: the yuno exits with code 0, *"TLS server without
  its TLS context: exiting"*, and its watcher does not launch it again. A
  yuno whose mission is to serve over TLS stops there, as up to 7.30.17.
- **`exitOnError` `0`**: the port stays closed, the server says so once
  (*"TLS server without its TLS context: not listening, trying again"*), and
  tries again until the files load, from 1 s up to each 60 s, or at once on
  `reload-certs`. The yuno keeps its other listeners and its work.

The agent sets `0`: its listeners are secondary services, its primary role
is managing its realms and yunos, and its 1993 must not take that down. The
agent without its pair keeps answering `ycommand` on 1991, and opens 1993 as
soon as `yuneta-agent-cert ensure` (or cert-sync) puts the pair in place, with
no restart:

```bash
ycommand -c 'stats-agent service=agent_secure_port'
# {"listening": false, "tls_ready": false, ...}
sudo /usr/libexec/yuneta/yuneta-agent-cert ensure
ycommand -c 'command-agent service=agent_secure_port command=reload-certs'
```

Up to 7.30.17 ytls itself exited the yuno with code 0, whatever the yuno
wanted, and 7.30.18 degraded every yuno. Details: [`C_TCP_S`, A TLS server
without its TLS context](#tcp_s_no_tls_context).

## TLS security posture (hardening)

`ytls` is **secure-by-default**: a gate that sets no TLS knobs gets the hardened
behavior, and every deliberate relaxation is an explicit, **logged** downgrade —
the yuneta *"no silent errors"* axiom applied to crypto. The knobs below live in
the gate's `crypto` config. The same key means the same thing on both backends.

### Protocol floor — `ssl_min_version`

Both backends floor at **TLS 1.2** when `ssl_min_version` is unset.

- **OpenSSL** accepts `SSLv3` / `TLS1.0` / `TLS1.1` / `TLS1.2` / `TLS1.3`. A floor
  **below TLS 1.2** is the IoT/legacy escape hatch: it must be paired with
  `ssl_ciphers "@SECLEVEL=0"` for OpenSSL to negotiate the old suite, and
  it logs a warning at context build (*"legacy floor below TLS1.2 / IoT-compat
  downgrade"*) so downgraded gates stay enumerable in the logs.
- **mbed-TLS** accepts only `TLS1.2` / `TLS1.3` — it can raise the floor, never
  lower it. Legacy peers must use the OpenSSL backend.
- A peer offering a version below the floor is rejected, and the rejected
  handshake is logged **by default** (not only under `trace_tls`) in
  [`ytls_do_handshake()`](#ytls_do_handshake).

### Handshake deadline — `timeout_tls_handshake`

A TLS handshake that has not ended in `timeout_tls_handshake` ms (an
attribute of `C_TCP`, default `10000`, `0`: none) drops the connection, on a
server and on a client. A client then reconnects. The drop is said with ONE
warning per 10 s for the whole yuno, whose `suppressed` counts the drops it did
not write. Without
it, a peer that opened a TCP connection and said nothing held a channel of a
TLS server for ever (up to 7.30.16). See *The deadline of the TLS handshake*
in the `C_TCP` section of the transport GClasses page.

```C
'gclass': 'C_TCP',
'kw': {
    'timeout_tls_handshake': 5000
}
```

### Renegotiation — `ssl_disable_renegotiation`

Defaults to **`true`** (renegotiation disabled), closing the renegotiation-based
DoS/abuse surface. TLS 1.3 has no renegotiation at all. Set it to `false` only on
a gate that genuinely needs it — that re-enable is logged as an auditable
downgrade. OpenSSL backend only: the mbed-TLS one never renegotiates, and it
logs a WARNING when the key is `false`.

### Peer verification — `ssl_verify_mode`

When unset, the mode is **computed** from the gate's role and whether a CA is
configured:

| Situation | Computed default |
|---|---|
| **server**, no CA configured | `none` — preserves historical IoT / PSK / self-signed behavior (anonymous clients accepted) |
| **client**, no CA configured | **refused** — see verify-by-default below |
| **server** with a CA | `optional` — request + verify the client cert if presented |
| **client** with a CA | `required` — validate the server cert + hostname |

`ssl_verify_mode` (`required` / `optional` / `none` / `request`) overrides the
computed default. `ssl_use_system_ca` adds the OS trust store to the CA of
`ssl_trusted_certificate`: a certificate of one or of the other is good (up to
7.44.5 mbed-TLS loaded only one of the two). `ssl_verify_depth` bounds
the chain. A verify failure is **never silent**: under `optional` a non-verifying
peer is accepted but logged post-handshake (OpenSSL `SSL_get_verify_result()`,
mbed-TLS `mbedtls_ssl_get_verify_result()`). Under `required` the verify callback
logs the chain error and aborts the handshake. The mbed-TLS verify *default* is
deliberately left IoT-tolerant (`optional`, surfaced) — raise it per gate with
`ssl_verify_mode=required`. A client that sends no certificate to a server in mode `optional` is not a
certificate that does not verify, and no backend logs it (up to 7.48.2 mbed-TLS did).

| Mode | Asks the client's certificate (server) | Chain verified | A peer that does not verify | `verified` in `peer_cert` |
|---|---|---|---|---|
| `none` | no | no | — | always `false` |
| `optional` | yes, can be absent | yes | let in, WARNING | `true` only if it verified |
| `required` | yes, must be present (server) | yes | refused in the handshake | `true` |
| `request` | yes, can be absent | **no** (a CA given is not used) | let in, nothing logged | always `false` |

`optional` is a mode of a **server**. A **client** given it verifies the
certificate of the server and then accepts it whatever the result: it is
open to a man in the middle as much as a client with `none`, and it is
refused as that one is (`ytls_init()` fails, with an ERROR: *"TLS client
refused: ssl_verify_mode 'optional' accepts a server certificate that does
not verify..."*) unless `ssl_allow_insecure_client` is `true`. Then it is
made with ONE warning (*"TLS client with ssl_verify_mode 'optional': a
server certificate that does not verify is ACCEPTED (MITM surface): set
'required'"*), besides the warning of each handshake that tolerates a
failure. Up to 7.33.0 it was made with no opt-in and no warning. Give a
client `required`, the default with a CA:

```json
"crypto": {
    "ssl_trusted_certificate": "/yuneta/store/certs/ca.crt",
    "ssl_verify_mode": "required"
}
```

A server that verifies its clients (`optional`, `required` or `request`)
**resumes no TLS session** (OpenSSL backend): it sends no session
ticket and keeps no session, so every connection is a full handshake and
the certificate of the client is verified in each one. Up to 7.33.0 such a
server sent tickets and then aborted the handshake of the client that came
back with one (*"session id context uninitialized"*, logged as *"TLS
handshake rejected"*): a browser, Python, curl or another OpenSSL client
connected once, and failed for as long as it offered the ticket. `C_TCP`
keeps no session, so a link between yunos never met it. A server that does
not verify resumes as always. The mbed-TLS backend never resumed: it sets
no session cache and no ticket key.

`request` (since 7.30.10) is for a **server** only: a client with it is
refused (`ytls_init()` fails). It takes the client's certificate as it
comes, so that the owner PINS the key of each client by the `spki_sha256`
of its `peer_cert` — a self-signed client certificate is the point. Trust an
identity from a `request` server only through a key you pinned, never
through `verified`. The controlcenter's listeners of the agents use it to
pin the key of each node:

```json
"crypto": {
    "library": "openssl",
    "ssl_certificate": "/yuneta/store/certs/controlcenter.example.com.crt",
    "ssl_certificate_key": "/yuneta/store/certs/private/controlcenter.example.com.key",
    "ssl_verify_mode": "request"
}
```

The key of a certificate, as `spki_sha256` gives it:

```bash
openssl x509 -in client.crt -pubkey -noout | openssl pkey -pubin -outform DER | sha256sum
```

#### Verify-by-default for clients (since 7.6.0)

A TLS **client** with no way to validate the server certificate (effective
authmode `none` — no CA configured, or an explicit `ssl_verify_mode=none`) is a
standing MITM hole, so it is now **refused at ctx/state build time** in both
backends: `ytls_init()` fails and the connection is not made (fail-soft — the
yuno stays up). This is a **breaking change** for clients that previously ran
unverified. To keep running such a client (self-signed / PSK / IoT bring-up) set
`ssl_allow_insecure_client: true` in its `crypto` block to accept the MITM risk
explicitly. The choice is then logged, never silent (the mbed-TLS backend runs
the opted-in client under `optional` so the tolerated verify failure is still
surfaced — OpenSSL parity). **Servers** with no CA legitimately accept anonymous
clients and are unaffected.

### Knob summary

| Knob | Default | Effect |
|---|---|---|
| `ssl_min_version` | TLS 1.2 floor | minimum negotiated protocol version |
| `ssl_disable_renegotiation` | `true` | OpenSSL renegotiation off |
| `ssl_verify_mode` | computed (table above) | `required` / `optional` / `none` / `request` (a server that pins its clients' keys) |
| `ssl_trusted_certificate` | unset | path to a CA bundle (PEM) used to verify the peer |
| `ssl_use_system_ca` | `false` | also trust the OS CA store (both backends: mbed-TLS parses the system bundle) |
| `ssl_verify_depth` | `2` | max certificate chain depth (leaf → intermediate → root) |
| `ssl_allow_insecure_client` | `false` | `true` → run an unverified **client** anyway (accept the MITM risk) |
| `ssl_ciphers` | `HIGH:!aNULL:!kRSA:!PSK:!SRP:!MD5:!RC4` | cipher list of OpenSSL, up to TLS 1.2 (`@SECLEVEL=0` to reach legacy suites) |

The mbed-TLS backend does not apply `ssl_ciphers`, `ssl_verify_depth` and
`ssl_disable_renegotiation`. If one of them is set, it logs one WARNING for the
key each time that it makes a context (7.45.0+).

The OpenSSL backend logs an ERROR for an `ssl_ciphers` that it cannot use
(7.45.0+):

| `ssl_ciphers` | What the context does |
|---|---|
| `"NO-SUCH-CIPHER"` (no cipher of TLS 1.2 is selected) | it speaks TLS 1.3 only |
| `"HIGH:@NOSUCHCOMMAND"` (the list cannot be parsed) | it uses the default list |

If mbed-TLS cannot read some certificates of `ssl_trusted_certificate` (for
example an Ed25519 one), it loads the rest and logs a WARNING with the count.
Up to 7.44.5 it refused the whole file.

Regression coverage:
[`test_tls_floor_openssl.c`](https://github.com/artgins/yunetas/blob/7.48.2/tests/c/ytls/test_tls_floor_openssl.c)
asserts that an explicit sub-TLS1.2 floor is logged and that a real TLS1.0
ClientHello is rejected by the default floor.
[`test_tls_verify_openssl.c`](https://github.com/artgins/yunetas/blob/7.48.2/tests/c/ytls/test_tls_verify_openssl.c)
drives a real client/server handshake and asserts that a trusted cert with a
matching host connects, while a hostname mismatch or an unknown CA is rejected.
`tests/c/ytls/test_verifying_server_resume.c` connects twice, with a client
that keeps its session, to a server that verifies.

### Deployment — gate profiles & rollout

Secure-by-default means **the upgrade itself breaks nothing**: modern peers keep
negotiating on the new TLS 1.2 floor, renegotiation-off is transparent, and peer
verification stays off on any gate until you give it a CA. Hardening a gate is
then just a few keys in its `crypto` config. Two profiles cover almost every
gate.

#### Profile A — high-security gate

For SPA / BFF front ends, host-to-host links and the control plane — gates that
talk to modern peers. Turn verification on. The floor, reneg-off and the
computed `required`/`optional` mode are already the defaults, so the CA is the
only thing you add.

A **client** that dials out (validates the server it connects to):

```json
"crypto": {
    "library": "openssl",
    "ssl_trusted_certificate": "/yuneta/store/.../trusted_ca.pem",
    "ssl_server_name": "api.example.com"
}
```

- `ssl_server_name` is **mandatory** here, in the two backends. A client that
  verifies and has no name to verify is refused. The ERROR is *"TLS client
  refused: it verifies the server, and there is no ssl_server_name to
  verify"*. Up to 7.44.5 OpenSSL only logged a warning, and took any
  certificate of a CA that it trusts. `C_TCP` gives the name for you: it is
  the host of its `url`. The name is also the SNI that the ClientHello has.
- For a public endpoint, drop `ssl_trusted_certificate` and set
  `"ssl_use_system_ca": true` to trust the OS store instead.

The bundled CLI tools (`ycommand`, `ystats`, `ybatch`, `ytests`, `ycli`,
`mqtt_tui`, `emu_device`) already pass `"ssl_use_system_ca": true` on their
outbound TLS, so a `wss://` / `https://` endpoint with a public CA
(for example Let's Encrypt) works by default — including `ycommand`'s OIDC `task-authenticate`
to the issuer. `ycommand`, `ybatch` and `ystats` expose `--ssl-use-system-ca`
(default on), `--ssl-trusted-certificate` (private CA), `--ssl-server-name`
and `--ssl-allow-insecure-client` (bypass) to override per call. `ycli` takes
the same four as parameters of its `connect` command.

A name with an underscore, as `yuneta_agent.yuneta.io`, is not a DNS name for the standard, and mbed-TLS refuses every
certificate for it. In the two backends of ytls it is accepted when the `subjectAltName` of the certificate has the same name. A wildcard does not stand for
it (up to 7.48.2 a client with mbed-TLS alone did not connect to the control center).

Verification checks the **hostname** too, so dial the name the certificate is
issued for, not any DNS alias that resolves to the same host. When you cannot
— a **pinned certificate that carries a name of its own** — give that name in
`--ssl-server-name`. The agent is the case in point: it serves a long-life
certificate named `CN=yuneta_agent.yuneta.io` on every node, so the
name never matches the host dialed. Since 7.30.6 that certificate is the
NODE's own (made on it, see installation, "The agent's own certificate"), so
the client trusts that node's copy, not its own:

```bash
scp yuneta@node.example.com:/yuneta/agent/certs/yuneta_agent.crt /tmp/node.crt
ycommand -u wss://node.example.com:1993 \
    --ssl-trusted-certificate=/tmp/node.crt \
    --ssl-server-name=yuneta_agent.yuneta.io \
    -c 'list-yunos'
```

Nothing is weakened: the chain is still validated against the PEM given, and
`--ssl-server-name` only says which name to check it against. Without it the
handshake is rejected for a hostname mismatch, and the tool **retries in
silence** instead of failing — the flag is the difference between a working
call and a command that seems to hang.

A **server** doing mutual-TLS (validates the client certificate):

```json
"crypto": {
    "library": "openssl",
    "ssl_certificate": "/path/server.pem",
    "ssl_certificate_key": "/path/server.key",
    "ssl_trusted_certificate": "/path/client_ca.pem",
    "ssl_verify_mode": "required"
}
```

A CA-configured server defaults to `optional` (request + verify the client cert
if presented, tolerate absent). Set `required` to reject clients without a valid
certificate.

#### Profile B — IoT / legacy-compat gate

For old devices that cannot do TLS 1.2, or that use PSK / self-signed certs.
Relax **explicitly** — each relaxation is logged and stays greppable.

```json
"crypto": {
    "library": "openssl",
    "ssl_min_version": "TLS1.0",
    "ssl_ciphers": "HIGH:@SECLEVEL=0",
    "ssl_verify_mode": "none"
}
```

- Legacy floors are **OpenSSL only** — mbed-TLS cannot negotiate below TLS 1.2,
  so legacy gates must use the OpenSSL backend.
- `@SECLEVEL=0` is required for OpenSSL to offer the old cipher suites.
  `ssl_min_version` alone is not enough.
- Keep this profile on the narrowest possible set of gates. Everything else
  stays on Profile A / the defaults.

#### Rollout procedure

1. **Upgrade.** Nothing breaks. The reduced-security gates start
   announcing themselves in the log.
2. **Enumerate from the logs.** Every gap is designed to be greppable:

   | Log message | Meaning | Action |
   |---|---|---|
   | `TLS client WITHOUT server-certificate validation` | a client is not validating the server it dials | add a CA → Profile A |
   | `TLS handshake rejected` | a peer was refused (often a legacy device below the floor). One per 10 s for each listener, and one per 10 s for all the clients of the yuno together (for all the clients of one TLS backend: a yuno with clients on both backends has two clients' windows, one per backend): `suppressed` counts the ones of the last window not written, so a peer that fails its handshake in a loop does not write the log at its own rate (up to 7.30.18 each one wrote it), a scanner on one listener does not hide the reject of a legitimate client on another (up to 7.30.19 the window was the whole yuno's), and a client that connects again and again, with a context of its own for each connection, does not write a line per connection (in 7.30.20 it did) | if legitimate, move that gate to Profile B |
   | `TLS handshakes rejected, not said in their window` | the rejects that no line said. Nothing closes a window by time: its count is said at the next reject after the window (in that line, or in this one when the next reject comes more than 10 s after the window), or when a listener ends. The clients' count is also said when a client context ends after the window, or in the shutdown of the yuno, by the first client context that ends in it (up to 7.30.21 the count of the clients' last window was lost when the yuno ended). A window whose client contexts have all ended before the shutdown, with no reject after it (a client that stops after failing), keeps its count unsaid: its first reject was written, the ones after it in those 10 s are counted and never said. `suppressed` is the count, and the line names the gobj (`gobj_full_name`) and the `ssl_server_name` of the context that writes it. For the clients' count that is the client whose reject or end writes the line, which can be another client than the ones that failed (see the second example below) | as above |
   | `TLS handshake not ended in time, connection dropped` | a peer opened a TCP connection and did not end its handshake in `timeout_tls_handshake` (a scanner, a slowloris, a broken client). One per 10 s, and `suppressed` counts the others | if a legitimate peer is slow, raise `timeout_tls_handshake` on that `C_TCP`. A high `suppressed` is a flood of mute connections |
   | `legacy floor below TLS1.2` | a gate is on a relaxed floor | confirm it is an intended IoT gate |
   | `renegotiation explicitly enabled` | a gate re-enabled renegotiation | confirm it is needed |
   | `peer certificate did NOT verify` | an `optional` gate accepted an invalid cert | fix the chain, or raise to `required` |

   For example, a client `C_TCP` that fails 40 handshakes in 10 s against a
   server whose certificate it does not accept (a new TLS context at each
   start), and one more 11 s later, writes two lines in all. The second
   says the 39 not written:

   ```
   WARNING: {"function": "do_handshake", "msg": "TLS handshake rejected", "error": "...certificate verify failed", "suppressed": 0, ...}
   WARNING: {"function": "do_handshake", "msg": "TLS handshake rejected", "error": "...certificate verify failed", "suppressed": 39, ...}
   ```

   The clients' count is one for every client of the backend, so the line
   that says it names the client that writes it. Client X (`ssl_server_name`
   `idp.x`) fails 5 handshakes. Client Y (`other.y`) fails one 11 s later.
   X writes the first line. The line of Y carries the 4 that X did not write:

   ```
   WARNING: {"msg": "TLS handshake rejected", "ssl_server_name": "idp.x", "suppressed": 0, ...}
   WARNING: {"msg": "TLS handshake rejected", "ssl_server_name": "other.y", "suppressed": 4, ...}
   ```

   To tell which client failed, read the `TLS handshake rejected` lines and
   the `disconnect_cause` of each `C_TCP`, not the `suppressed` of a line.

3. **Harden the high-level gates** one at a time: apply Profile A, restart,
   confirm the warning is gone and traffic still flows.
4. **Pin the legacy gates** that showed `TLS handshake rejected` to Profile B.
5. **Validate in staging, then production.** Roll the config to a staging
   environment first and watch the same logs. Only then promote to production.

Goal state: no `WITHOUT server-certificate validation` lines outside known IoT
gates, and every `legacy floor` / `renegotiation enabled` line traceable to a
deliberate Profile-B gate.

## Philosophy of ytls
The **ytls** module is built with the core philosophy of Yuneta in mind:

- **Security as a Priority:** Ensuring that all data transmitted over the network is encrypted and protected from eavesdropping or tampering.
- **Backend Agnosticism:** Abstracting the TLS backend behind a dispatch table so the rest of the codebase never depends on a specific crypto library. Switching between OpenSSL and mbed-TLS requires only a Kconfig change and rebuild.
- **Minimalism and Efficiency:** A small, efficient implementation that integrates with the Yuneta framework. Choose mbed-TLS for smaller binaries on embedded/edge deployments.
- **Reliability & Stability:** Both OpenSSL and mbed-TLS are well-tested, industry-standard cryptographic libraries.
- **Flexibility:** Allowing customization of TLS parameters, certificates, and cipher suites to meet diverse application needs.
- **Ease of Use:** Abstracting complex TLS operations while giving developers a simple and consistent API for secure communication.

By following these principles, **ytls** makes sure that Yuneta-based applications maintain strong security without unnecessary complexity.
