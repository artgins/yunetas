# mqtt_tui_broker_text test

Runs `mqtt_tui` (its build dir: `utils/c/mqtt_tui/build/mqtt_tui`) in a pty
against a broker written in python (`fake_broker.py`) on `127.0.0.1:1810`, in
namespaces of its own (user, mount, network: a loopback nobody else sees, a
passwd where uid 0 is `yuneta`), with `HOME` in a work dir.

## What it pins

`mqtt_tui` prints what the broker sends (a message with its payload, an ack)
as json, on the operator's terminal. A json dump writes the C0 control
characters as `\u00XX`, and leaves as they are DEL and the C1 controls
`U+0080..U+009F`, which a terminal can take as ESC + a letter (xterm:
`U+009B` is `ESC [`, `U+009D` is `ESC ]`). A payload is published by any
client of the broker: up to 7.33.0 it could move the cursor, clear the screen
or write the title of the terminal of whoever watched the topic.

The broker accepts the CONNECT and publishes one message whose payload is

```json
{"a": "x<U+009B>2Jy<DEL>", "title": "<U+009D>0;pwned<U+009C>", "accent": "año"}
```

`mqtt_tui` must print it with each of those characters as its `\u00XX`
(`"a": "x\u009B2Jy\u007F"`: the same json), none of them raw, and the rest of
the text as the broker sent it (`año`).

## Run

```bash
ctest -R test_mqtt_tui_broker_text --output-on-failure --test-dir build
```

It builds nothing: `yunetas build` makes `mqtt_tui`. Skipped (77) when
`mqtt_tui` is not built or unprivileged namespaces are not allowed.
