# Built-in Yunos

Deployable services (daemons) shipped with the Yuneta kernel.
Binaries are installed into `$YUNETAS_OUTPUTS/yunos/` by `yunetas build`.

**Source:** `yunos/c/`

Each yuno has its own page (see the navigation sidebar). Grouped by area:

## Node Core

The baseline services every node runs.

- [`yuneta_agent`](yunos/yuneta_agent.md)
- [`yuneta_agent22`](yunos/yuneta_agent22.md)
- [`logcenter`](yunos/logcenter.md)
- [`emailsender`](yunos/emailsender.md)
- [`webstats`](yunos/webstats.md)

## Remote Control

- [`controlcenter`](yunos/controlcenter.md)

## Messaging & Protocol

- [`mqtt_broker`](yunos/mqtt_broker.md)
- [`sgateway`](yunos/sgateway.md)

## Authentication

- [`auth_bff`](yunos/auth_bff.md)

## Data & Infrastructure

- [`dba_postgres`](yunos/dba_postgres.md)
- [`archive_sender`](yunos/archive_sender.md)
- [`archive_keeper`](yunos/archive_keeper.md)
- [`doccenter`](yunos/doccenter.md)

## Development & Testing

- [`watchfs`](yunos/watchfs.md)
- [`program_runner`](yunos/program_runner.md)
