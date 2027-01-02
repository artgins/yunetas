# test_dba_postgres

The yuno `dba_postgres` compiles with no warning, links and starts. No configuration of the SDK builds it, so without this test
nobody sees when it stops to link. That was its state until this test was written.

`run_test.sh` builds it with `-DCONFIG_DBA_POSTGRES=ON` in a directory of its own, and runs `dba_postgres --print-role`. It also
makes sure that the OpenSSL of the SDK, which is inside the yuno, is not seen by the `libpq` of the distribution.

It does not connect to a database.

The test is skipped (exit 77, with the reason) with no module `postgres` in the SDK, or with no headers of libpq (`libpq-dev`,
`libpq-devel`).

```bash
ctest -R test_dba_postgres --output-on-failure --test-dir build
```
