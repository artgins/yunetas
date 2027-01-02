# c_logcenter_low_disk

Three attributes of `C_LOGCENTER` that said more, or less, than they did.

| Attribute | What the test makes sure of |
|---|---|
| `send_summary_disabled` | The summary of each day does not go. The email of a disk that is low goes |
| `subject` | It is the subject of the email, after the name of the node |
| `timeout_restart_yuneta`, `queue_restart_limit` | A value below the minimum (3600, 10000) is the minimum, with a WARNING. 0 is no restart |

The gclass is compiled into the test. The driver is the service `emailsender` of the yuno, so the email arrives to it.
The disk is always low (`min_free_disk` 101), and `logcenter` looks at it 10 seconds after its start.

```bash
ctest --test-dir build -R test_logcenter_low_disk --output-on-failure
```
