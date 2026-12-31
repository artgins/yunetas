# tests/c/c_task_authenticate

Self-contained unit tests for `kernel/c/root-linux/src/c_task_authenticate.c`,
the OIDC ROPC task GClass.

The suite mirrors the structure of `tests/c/c_auth_bff` but is much
slimmer because every assertion reduces to *"did the task
publish `EV_ON_TOKEN` with the expected `result`?"*.  Shared scaffolding
(yuno boilerplate, log-capture handler, mock IdP) lives in
`test_main.c`, `c_mock_idp.c` and `c_test_driver.c`. Each
`main_test*.c` is a few lines that pick the IdP attrs to set, the
expected `EV_ON_TOKEN.result`, and the expected log messages.

## Tests

| Binary | What it covers |
|---|---|
| `test1_discovery` | Happy path with `issuer` only. It exercises `action_discover` + `result_save_discovery` + `action_get_token` + `action_logout`. |
| `test2_explicit_endpoints` | `token_endpoint` + `end_session_endpoint` set explicitly. Discovery is skipped, and the chain runs `action_get_token` + `action_logout` directly. |
| `test4_discovery_failure` | Discovery body omits `token_endpoint`. `result_save_discovery` rejects it with a WARNING, no ERROR, and publishes `EV_ON_TOKEN` with `result=-1`. |
| `test5_form_encoding` | The user `user+1@x.com` with the password `p+a%41&client_id=evil&grant_type=x`. `C_PROT_HTTP_CL` form-urlencodes each key and value, so the mock (`expected_form`) finds ONE `grant_type`, ONE `client_id`, and the credentials as they are. A mismatch is an ERROR of the mock and a 400. Expects `result=0`. |
| `test6_idp_drops` | The mock (`drop_token_requests`) drops the connection of the first `/token` with no answer: `C_TASK` runs the job again on the new connection, and the task does not send the password grant again: `result=-1`, ONE WARNING. |
| `test7_headers_too_large` | The mock (`raw_token_answer` `@bighead`) answers a header of 70 KB: refused by the HTTP client, `result=-1`, ONE WARNING of the task naming it. |
| `test8_protocol_error` | The mock (`raw_token_answer`) answers `HTTP/1.1 200 OK` and a header name with a space: refused (`protocol_error`), `result=-1`, ONE WARNING. |
| `test9_runs` | The task run three times in one yuno (`set_task_runs(3, FALSE)`): after the third, no `C_PROT_HTTP_CL` and no `C_TCP` left under it (each run retires its client). |
| `test10_stop_in_on_token` | The same, the task stopped inside its `EV_ON_TOKEN` (`set_task_runs(3, TRUE)`), as `ycli` does. |
| `test11_logout_idp_drops` | The mock (`drop_logout_requests`) drops the first `/logout`: the end-session is idempotent, so it goes once more, with a WARNING (`expected_logouts` 2, `set_task_end_delay()`: the logout comes after `EV_ON_TOKEN`). |
| `test12_logout_idp_gone` | The mock drops every `/logout`: 2 arrive, not a third, a WARNING for each, and `result=0`: the token was already published. |
| `test13_unknown_status` | The mock answers `/token` with status 298: `result=-1`. `llhttp_status_name()` aborts on a status it has no name for, and a peer chooses it. |
| `test14_long_bearer` | An access_token of 2000 bytes: the `Authorization` of the `/logout` carries it whole (`expected_bearer_len`). |
| `test15_endpoint_not_url` | The discovery answers a `token_endpoint` that is not a URL: `result=-1`, ONE WARNING. The caller is told: the job used to end with no `EV_ON_TOKEN`. |
| `test16_minimal_answer` | `/token` answers only its tokens: `result=0`, no log. |
| `test17_discovery_cut` | The mock (`drop_discovery_requests`) drops every discovery: 2 go, `result=-1`, a WARNING for each. |
| `test18_idp_keycloak` | `C_IDP_KEYCLOAK` on the same mock (and a `user_id` of `.` or `..` refused at once), with its own driver (`c_idp_driver.c`: the service and the channel a command answers to) and config (`main_test18_idp_keycloak.c`), 21 steps: what goes again when a connection is cut and what does not, a token too long, an `expires_in` that is a text, negative, too big or 0 (each a token of 60 s), a search of 600 bytes, and the answer of a client that left before it (its channel closed, or taken by another connection): dropped with a WARNING, never sent (7.32.3+). Step 17: a request whose kw carries a gbuffer keeps it until its answer (up to 7.33.0 it was freed when the command returned, and given back again by the answer: *"BAD gbuf_decref()"*). Step 18: a request that comes while the client of the last one closes waits for that close and goes (up to 7.39.0 its `C_TCP` was started at once: *"Initial wrong tcp state"*). Steps 19 to 21: a 500 to `send-idp-user-actions` (the SMTP server of Keycloak refuses the email) is `email_send_failed`, and a 503 to it, or a 500 to another command, is `kc_unavailable` (up to 7.44.5 the three were `kc_unavailable`). The `set-kc-config` of steps 9, 11 and 13 has no store to save in: it answers -1 and says so (up to 7.45.0 it answered 0). |
| `test19_endpoint_too_long` | The discovery answers a `token_endpoint` of 4096 bytes: `result=-1`, ONE WARNING. |
| `test20_idp_mute` | The mock (`mute_token_requests`) never answers `/token`: when the `C_TASK` times out, `result=-1` and ONE WARNING per run, twice. |
| `test21_idp_unreachable` | Nobody listens at the IdP's port: the wait for the connection ends, `result=-1` and ONE WARNING per run, twice, with no `C_TASK` and no client left. |
| `test22_unreachable_stop` | The same, once, the task stopped inside that `EV_ON_TOKEN`, as `ycli` does. |
| `test23_no_end_session` | A `token_endpoint` with no `end_session_endpoint` and no `issuer`: the run does not start, its ERROR, and `EV_ON_TOKEN` with `result=-1`, in each of two runs. |
| `test24_no_token_endpoint` | The same, an `end_session_endpoint` with no `token_endpoint`. |
| `test25_logout_200` | The mock (`return_status_logout` 200) answers the end-session `200`, not `204`: any 2xx ends the session, `result=0`, no log. Up to 7.30.14 every status but 204 was an ERROR with the answer dumped. |
| `test26_logout_400` | The mock answers the end-session `400 invalid_grant`: `result=0` (the token was published), ONE WARNING *"task_authenticate: the IdP did not end the session"*, no dump. |
| `test27_logout_mute` | The mock (`mute_logout_requests`) takes the end-session and never answers it: `result=0`, and when the `C_TASK` times out (10 s) ONE WARNING *"task_authenticate: the IdP did not answer the end-session"*. Up to 7.30.14 nothing was logged. |
| `test28_stop_while_waiting` | Nobody listens at the IdP's port, and the owner stops the task 1 s after its start (`set_task_stop_after()`): no `EV_ON_TOKEN` and no WARNING at the end of the wait (10 s). |
| `test29_token_not_url` | The discovery answers a `token_endpoint` that is not a URL and an `end_session_endpoint` that is: `result=-1`, ONE WARNING. |
| `test30_end_session_not_url` | The same, the other way round: each endpoint is checked. |
| `test31_end_session_too_long` | The discovery answers an `end_session_endpoint` of 4096 bytes (`discovery_long_key`): `result=-1`, ONE WARNING. |
| `test32_token_not_object` | `/token` answers `200` with the JSON `[1,2]`: `result=-1`, ONE WARNING *"Oauth2 response without body"*. |

`C_TEST_DRIVER` logs an ERROR when it stops unless each run got ONE
`EV_ON_TOKEN` with the expected result, so a task that publishes nothing fails
at the yuno's auto-kill instead of passing. With `set_task_stop_after()` the
owner stops the task while it waits, and the count expected is 0: an
`EV_ON_TOKEN` that comes after the stop fails.

## Mock IdP (`C_MOCK_IDP`)

A trimmed-down sibling of `c_auth_bff/c_mock_keycloak.c`.  Routes by URL
substring:

* `/.well-known/openid-configuration` → synthesizes a discovery JSON
  (issuer/token_endpoint/end_session_endpoint) derived from the request
  Host header.  Tests can override the body verbatim via
  `override_discovery_body`.
* `/token` → when `expected_form` (a dict) is set, each of its keys must be
  in the form once, with that value once decoded, else an ERROR and a 400.
  Then it returns a synthesized token envelope with all the
  `KW_REQUIRED` fields that `result_get_token` reads
  (access_token, refresh_token, expires_in, refresh_expires_in,
  token_type, session_state, scope).  Tokens are plain placeholder
  strings. `c_task_authenticate` does not validate JWT structure or
  signature today, so libjwt is intentionally not a dependency here.
* `/logout` → returns 204.
* `drop_token_requests` drops the connection of that many `/token`
  requests with no answer. `mute_token_requests` leaves `/token` with no
  answer and the connection open. `mute_logout_requests` does the same with
  `/logout`, and `return_status_logout` (204 by default) is the status of its
  answer (`{"error": "invalid_grant"}` when it is not a 2xx).
  `discovery_endpoint_len` makes the `token_endpoint` of the discovery (or
  the endpoint `discovery_long_key` names) that long. `raw_token_answer` answers `/token` with its
  bytes as they are (`@bighead`: a 200 with a header of 70 KB).

## Running

```bash
ctest --test-dir build -R '^c_task_authenticate/' --output-on-failure
```

or one at a time:

```bash
ctest --test-dir build -R '^c_task_authenticate/test1_discovery$' \
    --output-on-failure
```
