# dba_postgres

`dba_postgres` is the PostgreSQL database administrator yuno. It gives connection pooling, query execution, and data-access services to other Yuneta applications that need a relational store.

> Not usable in this version. `C_POSTGRES` does not connect (see
> `modules/c/postgres/README.md`). No configuration builds this yuno. The test
> `tests/c/dba_postgres` builds it, so it compiles and links.

The yuno requires the `postgres` module (`CONFIG_MODULE_POSTGRES=y`) and `libpq` from the external libs.
