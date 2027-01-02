# root-esp32

The ESP32 port of the Yuneta runtime. It has the GClasses of the chip (WiFi, Ethernet, UART, transport, timer, yuno), and it takes the core and the protocols
from `gobj-c` and `root-linux`. It builds with **ESP-IDF 6.1** (the SDK of Espressif), not with `yunetas build`.

## Make sure that the port builds

1. Activate the environment of ESP-IDF:

   ```bash
   . ~/.espressif/tools/activate_idf_v6.1.1.sh
   ```

2. Run the check:

   ```bash
   kernel/c/root-esp32/build_check/check.sh                # esp32 and esp32c3
   kernel/c/root-esp32/build_check/check.sh esp32s3        # other chip
   ```

   ```text
   esp32: OK, esp_build_check.bin binary size 0x15c3f0 bytes. Smallest app partition is 0x1db000 bytes. 0x7ec10 bytes (27%) free.
   sonda: OK, esp_sonda.bin binary size 0x153a50 bytes. Smallest app partition is 0x1db000 bytes. 0x875b0 bytes (29%) free.
   ```

Run it after a change in `gobj-c`, in the protocols of `root-linux` that the port uses, or in `tools/cmake/project.cmake`. Nothing else compiles the code of the port for
the chip. The check makes a firmware that registers every GClass of the port, and the example [`sonda`](../../../yunos/esp32/sonda/README.md). It does not run them.

A port that builds can still fail when it runs. To run it you do not need a board: `sonda` runs in QEMU. See
[Run it without a board](../../../yunos/esp32/sonda/README.md#run-it-without-a-board).

The check needs access to GitHub, because ESP-IDF 6 does not include the Ethernet drivers.

## Use the port in a firmware

Add the components to the `CMakeLists.txt` of the project, before `project.cmake`:

```cmake
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS
    /yuneta/development/yunetas/kernel/c/root-esp32/components
    /yuneta/development/yunetas/kernel/c/root-esp32/common_components
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(my_firmware)
```

Two lines are necessary in `sdkconfig.defaults`. Without them the build stops and says so:

```text
CONFIG_ESP_SYSTEM_EVENT_TASK_STACK_SIZE=8192
CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192
```

The example of a complete yuno is [`yunos/esp32/sonda`](../../../yunos/esp32/sonda/README.md). Copy it to start yours.

### Ethernet

Select the device in `sdkconfig.defaults`. ESP-IDF fetches the driver of that device only, from
[esp-eth-drivers](https://github.com/espressif/esp-eth-drivers):

```text
CONFIG_YUNETA_ETH_PHY_LAN87XX=y
```

If the ESP32 gives the clock of the Ethernet PHY, say it with the options of Yuneta:

```text
CONFIG_YUNETA_ETH_RMII_CLK_OUTPUT=y
CONFIG_YUNETA_ETH_RMII_CLK_OUT_GPIO=17
```

Up to ESP-IDF 5 these were `CONFIG_ETH_RMII_CLK_OUTPUT` and `CONFIG_ETH_RMII_CLK_OUT_GPIO`. ESP-IDF 6 ignores the old names and only prints a note. The firmware then
builds, and it waits for a clock on GPIO0.

For a firmware with no Ethernet:

```text
CONFIG_INCLUDE_YUNETA_ETHERNET=n
```

### Modbus

```text
CONFIG_YUNETA_MODBUS_MASTER=y
```

The GClass is `C_PROT_MODBUS_M`, the one of `modules/c/modbus`.

## Layout

- `components/esp_gobj/`: the core, `kernel/c/gobj-c`.
- `components/esp_jansson/`: the JSON library.
- `components/esp_yuneta/`: the GClasses of the chip.
- `components/esp_c_prot/`: the protocols of `kernel/c/root-linux` that the port uses.
- `common_components/`: drivers that an application can use (I2C, ADS111x).
- `build_check/`: the firmware that makes sure that the port builds.
- `CMakeLists.txt`: a build of some of these GClasses for Linux, without the code of the chip.

## What is different from Linux

- `gobj_post_event()` is the one of `c_esp_yuno.c`. It posts to an event loop of ESP-IDF, because `yev_loop` is not in the port.
- Yuneta has no threads, but in the chip more than one task runs its code: the loop of the yuno, the network events of ESP-IDF, `esp_timer` and the transports. The
  actions of the gobjs run only in the loop. The other tasks post events to it with `gobj_post_event()`, and log. Do the same in your code: never call an action, or write an
  attribute, from another task.
- A log takes 5 KB of stack. A task that can log needs a stack of 8 KB, for example `YUNETA_TASK_STACK_SIZE` of `c_esp_yuno.h`.
- `app_main()` creates the yuno and its services, and starts them with `run_in_yuno_loop()`, inside the loop of the yuno. Do not call `gobj_start()` in `app_main()`:
  the loop already works in the other core. The log says it if you do.

  ```c
  static void start_yuno(void *arg)
  {
      gobj_start(gobj_yuno());
      gobj_start(gobj_default_service());
      gobj_play(gobj_yuno());
  }

  run_in_yuno_loop(start_yuno, NULL);     // the last line of app_main()
  ```

- No service starts by itself: start each one there. The yuno plays the default service when it has network and time.
- `cert_pem`, the certificate of the CA, verifies the server of a secure connection, and its name. With no `cert_pem` there is no connection. The attribute `crypto` is not
  used.
- The memory is not tracked, because the tracking takes 32 bytes for each block. To find a leak, put `CONFIG_YUNETA_TRACK_MEMORY=y`.
- Each secure connection keeps 20 KB of buffers. With more than one, put `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`.
- There is no `C_AUTHZ`. If `verify_operator` of `C_IEVENT_CLI` is on, each request with an assertion of its operator is refused.
