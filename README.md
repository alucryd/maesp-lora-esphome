# maesp-lora-esphome

ESPHome packages for a [Makerfabs MaESP LoRa](https://www.makerfabs.com/esp32-lora-sx1276.html)
(ESP32-WROVER + two SX1276 radios) used as a receive-only 868 MHz gateway into
Home Assistant.

Compose only what you own: each supported device is a package you add or leave
out, and nothing else in the config refers to it.

Packages come in three kinds: the **board**, a **receiver** per radio, and a
**device** per thing you receive. Receivers hold only radio hardware; devices
attach their protocol to a receiver with `!extend`.

| Package | Kind | What it adds | Include |
| --- | --- | --- | --- |
| `packages/maesp-lora.yaml` | board | ESP32-WROVER, PSRAM, SPI bus | always |
| `packages/fsk-receiver.yaml` | receiver | FSK radio (U4), pins + band | with any FSK device |
| `packages/lora-receiver.yaml` | receiver | LoRa radio (U2), pins + band | with any LoRa device |
| `packages/bresser-station.yaml` | device | Bresser 7-in-1 / 8-in-1 protocol + entities | optional, once |
| `packages/moisture-decoder.yaml` | device | soil-node protocol + routing map | once, if you have any node |
| `packages/moisture-sensor.yaml` | device | one soil-moisture node + ideal-band alerts | once per node |

Bresser decoding is ported from rtl_433's `src/rtl_433/devices/bresser_7in1.c`.
The soil nodes run `moisture-sensor.ino`.

## Use it from your own config

Pull the packages straight from GitHub. The same file can be listed more than
once with different `vars`, which is how you get any number of soil nodes:

```yaml
substitutions:
  name: maesp-gateway
  friendly_name: LoRa Gateway

esphome:
  name: ${name}
  friendly_name: ${friendly_name}

packages:
  maesp:
    url: https://github.com/alucryd/maesp-lora-esphome
    ref: main
    refresh: 1d
    files:
      - packages/maesp-lora.yaml
      # Drop the next two if you have no Bresser
      - packages/fsk-receiver.yaml
      - packages/bresser-station.yaml
      # Drop the next two (and the nodes below) if you have no soil nodes
      - packages/lora-receiver.yaml
      - packages/moisture-decoder.yaml
      - path: packages/moisture-sensor.yaml
        vars:
          node_id: "12345"
          node_name: "Soil Sensor A"
          moisture_min: 30
          moisture_max: 60
      - path: packages/moisture-sensor.yaml
        vars:
          node_id: "23456"
          node_name: "Soil Sensor B"

# Connectivity stays local -- remote packages cannot contain !secret lookups.
logger:
api:
  encryption:
    key: !secret maesp_gateway__api_key
ota:
  - platform: esphome
    password: !secret maesp_gateway__ota_password
wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password
```

Save that as `your-gateway.yaml` wherever you keep your ESPHome configs, then
`esphome run your-gateway.yaml`. This repo intentionally ships no device config
of its own — it is packages only, so nothing here has to be edited or kept in
sync with your fork.

If you would rather clone the repo and work locally, swap the `packages:` block
for plain includes and drop the same lines to leave a device out:

```yaml
packages:
  board: !include packages/maesp-lora.yaml
  fsk_receiver: !include packages/fsk-receiver.yaml
  bresser: !include packages/bresser-station.yaml
  lora_receiver: !include packages/lora-receiver.yaml
  moisture: !include packages/moisture-decoder.yaml
  soil_a: !include
    file: packages/moisture-sensor.yaml
    vars:
      node_id: "12345"
      node_name: "Soil Sensor A"
```

## Soil node vars

Each `moisture-sensor.yaml` instance takes:

| Var | Required | Default | Meaning |
| --- | --- | --- | --- |
| `node_id` | yes | — | must match `NODE_ID` in `arduino/moisture-sensor.ino`; decimal, no leading zeros |
| `node_name` | yes | — | Home Assistant sub-device name |
| `moisture_min` | no | `30` | initial value for the **Minimum Moisture** number |
| `moisture_max` | no | `60` | initial value for the **Maximum Moisture** number |

Each node exposes soil moisture, temperature, humidity, battery voltage and a
derived battery percentage, plus:

- **Minimum Moisture** / **Maximum Moisture** — `number` entities under the
  device's *Configuration* section, adjustable straight from Home Assistant.
- **Too Dry** / **Too Wet** — `problem` binary sensors compared against those
  numbers, so they re-evaluate as soon as you move a slider. Both read
  *unknown* until the node's first packet rather than falsely reporting OK.

### Readings survive a reboot

A node transmits roughly once an hour, so a gateway restart would otherwise
leave its entities blank until the next packet. Each node keeps its last
`{temperature, humidity, moisture, battery}` in a `restore_value` global and
republishes it late in boot, so Home Assistant comes back with the last known
reading instead of *unknown*.

The value is only written to flash when it actually changes (~once an hour per
node), and again on clean shutdown. Slots that have never been filled stay
`NAN` and are skipped, so a node that has never reported still reads *unknown*
rather than a misleading `0`.

Note the restored reading is republished with a *fresh* timestamp — Home
Assistant sees it as reported at boot, not when it was actually measured, so it
can look up to an hour newer than it is.

### Threshold persistence

Because the numbers use `restore_value`, `moisture_min`/`moisture_max` only
seed a node on its **first boot**. After that Home Assistant holds the
authoritative value, and changing the YAML (or re-flashing) will not reset it —
tune from HA instead.

The 30/60 default is a generic placeholder, not horticultural advice: the ideal
range depends on the plant and the substrate, and the probe reports
uncalibrated percent. Watch a node for a while, then set its band.

## Tuning

Every package exposes substitutions with defaults matching the stock MaESP
board. Override any of them from your own config — a substitution in your main
config wins over the package's:

```yaml
substitutions:
  bresser_name: "Weather Station"
  lora_frequency: 915MHz   # e.g. US band, if you reflash the nodes to match
```

Pins are substitutable too (`spi_clk_pin`, `fsk_cs_pin`, `lora_cs_pin`, …) if
your wiring differs. Protocol constants that *define* a device — FSK bitrate,
deviation, sync words, payload length — are deliberately fixed in the device
package.

## Adding a device

Add `packages/<device>.yaml` that attaches to a receiver with `- id: !extend
fsk` (or `lora`), sets the air parameters its protocol needs, and declares its
own `esphome.devices` entry and entities — exactly like `bresser-station.yaml`.

The board has only two SX1276s, so a third protocol must share a radio. That
works only if it agrees on modulation *and* air parameters: a radio is tuned to
one bitrate, sync word and payload length at a time. Two devices that do agree
can share one receiver — their `on_packet` `then:` action lists concatenate on
merge, so both decoders run on every packet and each returns early on frames
that aren't its own.
