# wattwatch-relay

**Reads a WattSeek hybrid inverter over Bluetooth and hands every register to [wattwatch](https://github.com/ahbanavi/wattwatch)
over Wi-Fi.** Firmware for a plain ESP32 board. It keeps its readings in flash while wattwatch or the network is down,
so nothing is missing afterwards. It can only read: there is no write request in the code.

```
 inverter's Wi-Fi module ··· Bluetooth LE ··· ESP32 ─── Wi-Fi, HTTP ───► wattwatch ([relay])
      service 00FF, Modbus reads               │ every reading goes to flash first,
      in AES frames                            │ and is deleted once wattwatch has stored it
```

## What it does

| | |
|---|---|
| **Readings** | Every live value every 30 s, settings every 5 min, versions every hour; what and how often comes from wattwatch, so new registers need no new firmware |
| **On request** | A reading at once when someone asks for one in wattwatch (0.9.0 or later). The board keeps a request open for that, so it takes no commands from the network |
| **Queue** | 1.3 MB of flash: about 17 hours at 30 s. Survives power cuts, also in the middle of a write. Oldest go first when full |
| **Delivery** | One post per reading; the backlog in batches, oldest first, each with its age. Repeats are recognised by wattwatch |
| **Careful** | One read at a time, never more than one a second on average, and at least 10 s between the starts of two readings, however often someone asks. A block the inverter does not answer is tried less and less often, one it refuses only every ten minutes |
| **Recovery** | Reconnects Bluetooth and Wi-Fi by itself; watchdog; restarts after 30 minutes without the inverter |
| **Updates** | From wattwatch over Wi-Fi, into a second slot, undone if the new version cannot reach wattwatch |
| **LED** | Shows the state, to find a good place without a computer |

## Hardware

Any ESP32 board (the original chip, revision 3 or newer) with 4 MB of flash and Bluetooth, such as an
ESP32-WROOM-32E DevKit with a CP2102. It needs USB power near the inverter, from an outlet the inverter feeds.

## Set up

You need [ESP-IDF 5.5](https://docs.espressif.com/projects/esp-idf/en/v5.5.7/esp32/get-started/) and a wattwatch
that has `[relay]`, switched on (wattwatch's `docs/relay.md`).

```bash
. ~/esp/esp-idf-v5.5.7/export.sh
idf.py -p /dev/cu.usbserial-0001 flash            # build and flash
cp config.env.example config.env                  # then fill in Wi-Fi, wattwatch's address and token
scripts/provision.py --port /dev/cu.usbserial-0001
scripts/monitor.py --reset                        # watch it start
```

The settings go into the board's own storage, not into the firmware, so the `.bin` can be shared.

The inverter's module takes one Bluetooth connection. Close the vendor app and any other logger, or the relay will not
find it.

| Blinks, every 2 s | Meaning |
|---|---|
| 1 | All well |
| 2 | Linked to the inverter, but wattwatch does not answer; readings are queued |
| 3 | wattwatch answers, but there is no link to the inverter: too far, or its Bluetooth is taken |
| flicker | Neither |

Later versions: point wattwatch's `relay.firmware` at the new `build/wattwatch-relay.bin`; the board fetches it.

## Why not ESPHome?

ESPHome's Bluetooth proxy passes Bluetooth on live and stores nothing, so an outage would leave a gap. Its
`ble_client` would need the AES framing, the queue and the delivery as custom C++ anyway, plus the register map a
second time in YAML. Plain ESP-IDF does the same with less in between.

## Code

| File | |
|---|---|
| [main/main.c](main/main.c) | Start-up and the task that takes the readings |
| [main/inverter_ble.c](main/inverter_ble.c) | The Bluetooth link (NimBLE) |
| [main/frame.c](main/frame.c) | The module's frames: AES, CRC, reassembly |
| [main/store.c](main/store.c), [main/queue.c](main/queue.c) | The queue in flash |
| [main/uplink.c](main/uplink.c), [main/plan.c](main/plan.c) | Posts and wattwatch's answers |
| [main/ask.c](main/ask.c) | The open request: readings when someone asks |
| [main/update.c](main/update.c) | Firmware updates |
| [main/net.c](main/net.c), [main/settings.c](main/settings.c), [main/led.c](main/led.c) | Wi-Fi, settings, LED |

`frame.c`, `store.c` and `plan.c` do not touch the hardware. Their tests run on the computer, the queue's with
thousands of simulated power cuts:

```bash
test/run.sh
```

To try the network side without an inverter, build with made-up readings and point it at a test wattwatch:

```bash
idf.py -B build-sim -DSDKCONFIG=build-sim/sdkconfig "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;test/simulate.defaults" build
```

Cores: Wi-Fi and delivery on the first, Bluetooth and readings on the second. The CPU's clock is fixed: with frequency
scaling the chip's timers ran some percent off, and the readings' times with them.

## Credits

The module's Bluetooth protocol: [dimagord/wattseek-ble](https://github.com/dimagord/wattseek-ble) (MIT). Not
affiliated with WattSeek or any inverter brand.

## License

MIT, © 2026 SamadiPour. See [LICENSE](LICENSE).
