# sonda

An example of a yuno for the ESP32. It reads a temperature probe and sends the readings to a gate. (*Sonda* is Spanish for *probe*.)

Copy it to start a yuno of your own. It has what a yuno of this chip needs: the start up, the network, a default service, a sensor, a client, a link to the control
center, and the update of the firmware from far (OTA).

## Run it without a board

QEMU emulates the chip, its network card and a device in the I2C port of the sensor. You see real messages.

1. Install the QEMU of ESP-IDF, one time only:

   ```bash
   . ~/.espressif/tools/activate_idf_v6.1.1.sh
   python3 $IDF_PATH/tools/idf_tools.py install qemu-xtensa
   ```

2. Start the test gate in one terminal:

   ```bash
   cd /yuneta/development/yunetas/yunos/esp32/sonda
   ./gate.py
   ```

3. Build and run the yuno in another terminal:

   ```bash
   cd /yuneta/development/yunetas/yunos/esp32/sonda
   . ~/.espressif/tools/activate_idf_v6.1.1.sh
   export PATH=$PATH:$(dirname $(find ~/.espressif/tools -name qemu-system-xtensa -type f | head -1))
   idf.py -B build/qemu -DSDKCONFIG=build/qemu/sdkconfig \
       -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.qemu" qemu
   ```

The gate prints a reading each three seconds:

```json
{"id":"ESP32-00-00-00-00-00-00","event":"trace","t":1798889195,"free_mem":155656,"device_type":"esp_sonda","tm":1798889195,"temperature":123.87,"voltage":0.8,"pt":1475.26}
```

The temperature is always the same, because the I2C device of QEMU is not a probe. To end QEMU, press `Ctrl+A` and then `X`.

The yuno waits for the time of the network (NTP) before it connects. If your network does not let NTP out, no reading comes.

## Run it in a board

1. Write the configuration in `sdkconfig.defaults`:

   ```text
   CONFIG_SONDA_URL_GATE="http://192.168.1.10:2035"
   ```

2. Start the gate in that computer, with its address:

   ```bash
   ./gate.py 192.168.1.10
   ```

3. Build the yuno, write it to the board and see its log:

   ```bash
   idf.py -B build/esp32 -DSDKCONFIG=build/esp32/sdkconfig -DIDF_TARGET=esp32 -p /dev/ttyUSB0 flash monitor
   ```

`sdkconfig.defaults.esp32` is for a board whose ESP32 gives the clock of the Ethernet PHY in GPIO17. Change it if your board is different. See
[the README of the port](../../../kernel/c/root-esp32/README.md#ethernet).

With no Ethernet cable the yuno uses WiFi. The first time it does not know your network. Give it the name and the password with the *ESP-Touch* app of Espressif, from a
phone in that network. The yuno keeps them.

## The circuit

The probe is a PT1000, a resistor that changes with the temperature. It is the lower half of a voltage divider, and an ADS1115 (a converter from voltage to number) reads it:

```text
3.3V ---[ 4610 ohms ]---+---[ PT1000 ]--- GND
                        |
                    AIN0 of the ADS1115

ADS1115:  ADDR to GND (address 0x48), SDA to GPIO32, SCL to GPIO13
```

If your circuit is different, change the attributes `divider_ohms`, `i2c_port`, `i2c_sda` and `i2c_scl`.

## Configuration

Each option goes in `sdkconfig.defaults`, or in the menu `Sonda` of `idf.py menuconfig`.

| Option | Example | What it is |
|---|---|---|
| `SONDA_CA_CERT` | `y` | The yuno verifies its servers with the CA of `main/ca.pem` |
| `SONDA_URL_GATE` | `"https://gate.example.com:2035"` | The gate. Empty: the probe is not read |
| `SONDA_JWT_GATE` | `"eyJ..."` | Token for the gate, in the header `Authorization`. Only with a `https` gate |
| `SONDA_TIMEOUT_READING` | `10` | Seconds between readings |
| `SONDA_URL_CONTROLCENTER` | `"tcp4hs://controlcenter.example.com:1994"` | The control center, only `tcp4hs`. Empty: none |
| `SONDA_JWT_CONTROLCENTER` | `"eyJ..."` | Token for the control center |
| `SONDA_URL_UDP_LOG` | `"udp://192.168.1.10:1992"` | The `logcenter` that gets the logs. Empty: only the serial port |

### Security

A gate with `http` is for tests in your network. For a real installation, put the certificate of the CA of your servers in `main/ca.pem`, and then:

```text
CONFIG_SONDA_CA_CERT=y
CONFIG_SONDA_URL_GATE="https://gate.example.com:2035"
```

- The yuno verifies the CA and the name of each server. With no `ca.pem` it refuses every secure connection.
- It never sends a token in clear. With a token and a `http` gate it does not connect, and the log says why.
- Who is in the link with the control center commands the yuno, so that link is only `tcp4hs`.
- The firmware comes only from a `https` url.

These rules do not stop a person who has the key of your CA or of your firmware server. For that, sign the firmware: see
[Secure boot and signed firmware](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/security/security.html) of ESP-IDF.

A token in the configuration is in the firmware, and who has the firmware can read it. Do not commit an `sdkconfig` with a token.

## The messages

Each reading is a `POST` to the gate, and the gate answers `{"status": 0}`. Another answer leaves a warning in the log.

- `tm` is the time of the reading, and `t` the time of the message.
- `pt` is the ohms of the probe.
- `temperature` is in Celsius. It is `null` if the probe is not there, or if it is out of the range from -200 to 179.
- The three values are `null` if the ADS1115 does not answer. The yuno says it one time in the log, tries again at each reading, and says when it works again.

With a control center, the yuno has the commands and the stats of any yuno. The one of its own is `last-reading`.

## A new firmware (OTA)

Send the command from the control center. The name of the file starts with the role of the yuno:

```text
command-agent agent_id=<id of the device> agent_service=ota cmd2agent="download-firmware url_ota=https://firmware.example.com/esp_sonda-2.0.1.bin"
```

If a download fails, wait some seconds before the next one: the yuno says when the last one is still closing.

The yuno writes the file in the partition that it does not use, and starts again with it. The new firmware is valid when it connects to the control center. If it does not
connect in one minute, the chip goes back to the one before.

## How it works

`app_main.c` is the start up. It sets the memory and the logs, registers the GClasses, and creates the yuno and its services. Then it starts them in the loop of the yuno,
with `run_in_yuno_loop()`. In Linux `yuneta_entry_point()` makes this work.

`c_sonda.c` is the GClass of the service. Its states are two:

```text
ST_DISCONNECTED ---EV_ON_OPEN---> ST_SESSION      the gate is connected: a reading each timeout_reading
                <--EV_ON_CLOSE---
```

The yuno, not the service, knows about the network. When there is network and time, it plays the default service, and `mt_play()` opens the connections. When the
network is lost it pauses the service, and `mt_pause()` closes them.

The time between readings is `start_msectimer()` and not the clock. The chip starts in 1970 and jumps to the date of today when NTP answers.

## What was tested

In QEMU, with `esp32`:

- The readings, a gate that stops and starts again, and an ADS1115 that does not answer.
- A `https` gate and a control center by `tcp4hs`, with a token. A server with another name, or with no `ca.pem`, is refused.
- The commands and the stats, from a small program that does the part of a control center. The real `controlcenter` was not used.
- An OTA that fails, and the next one from another server, until the new firmware is valid. QEMU does not start again by itself with its network card: stop it and run it again.

This version was not run in a board, and WiFi was not run.
