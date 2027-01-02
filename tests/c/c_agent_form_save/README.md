# test_c_agent_form_save

A record of a treedb is saved from the form of gobj-ui (`C_YUI_TREEDB_TOPICS`), in a real browser, through a real websocket, to
the real agent. The unit tests of gobj-ui cannot do this: their document draws no table and no form.

`run_test.sh` builds the page `kernel/js/gobj-ui/test-app/form_save.html`, and runs the agent and a Chromium in namespaces of
their own. `client.mjs` is the person who types. The page keeps in `window.qa_sent` each write that leaves by the websocket.

1. A user of the agent is edited. One `update-node` leaves, and the number that was typed goes as a number. The columns that the
   form only shows (`time`) do not go. The table then shows the value that the agent gives.
2. A new role goes with `create_only`, so a record with the same id is not changed. Then the agent stops (`SIGSTOP`) and the role
   is saved again. The form stays open and busy. The agent dies, and the link with it. The form is not busy any more, it keeps what
   was typed, and that write did not arrive. When the agent is back, the same button saves it.
3. The agent restarts, and it has the record.

The console of the browser must have no error. In the log of the agent there is only the one of its secure port, which has no certificate here, and no
*"system memory not free"*.

## What it needs

The test is skipped (exit 77, with the reason) without one of these:

- The binary of the agent in its build directory (`yunetas build`).
- Node.js, the submodule gobj-ui, and its demo installed with its Chromium:

```bash
cd kernel/js/gobj-ui/test-app && npm install && npx playwright install chromium
```

- Unprivileged namespaces.

## Run

```bash
ctest -R test_c_agent_form_save --output-on-failure --test-dir build
```

`SHOT=<file.png>` in the environment keeps a picture of the page when the test fails.
