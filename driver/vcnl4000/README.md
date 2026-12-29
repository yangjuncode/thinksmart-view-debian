# VCNL4200 light / proximity sensor module

The ThinkSmart View has a **Vishay VCNL4200** ambient light and proximity sensor at address 0x51 on the sensor I²C
bus (`/sys/devices/platform/i2c-sensors/i2c-*`, the same bus as the BMA253 accelerometer). The upstream kernel
driver `vcnl4000` supports it, but the postmarketOS kernel is built without it (`# CONFIG_VCNL4000 is not set`) and
the postmarketOS device tree has its node switched off, because of [the infrared LED](#the-infrared-led). So:

- the module is built **out of tree** from the unchanged upstream source of the 7.1.3 kernel
  (`drivers/iio/light/vcnl4000.c`, GPL-2.0, not copied into this repository);
- at boot `thinksmart-light.service` ([`image/rootfs/usr/local/sbin/thinksmart-light`](../../image/rootfs/usr/local/sbin/thinksmart-light))
  loads it and declares the chip with `echo vcnl4200 0x51 > .../new_device`.

The sensor then appears as an IIO device named `vcnl4000`:

```sh
d=$(grep -l '^vcnl4000$' /sys/bus/iio/devices/iio:device*/name | xargs dirname)
cat $d/in_illuminance_raw > /dev/null                # the first one is not good, see below
cat $d/in_illuminance_raw $d/in_illuminance_scale    # lux = raw x scale
```

**After two seconds without a reading, read twice and keep the second value.** The driver switches the sensor on for
the first one and does not give it enough time: it was 0 at seven boots out of eight on our device, also with light in
the room.

## The infrared LED

The proximity part measures with an infrared LED (faintly red to the eye). The driver switches the light and the
proximity part on together, whichever is read, and off two seconds after the last reading: with nobody reading, the LED
is dark; a program that reads the light every second keeps it lit. Because of this LED the sensor is switched off in
the postmarketOS device tree: it gets noticeably warm, and "there's a chance that this can burn out the sensor's IR
LED", says the comment there. We do not know of one that did, nor what current the LED gets on this board.

What can be chosen is the number of pulses. The driver asks for 8 per measurement, and with that many the LED stands
less current ([Vishay's application note](https://www.vishay.com/doc?84327)): `thinksmart-light` sets **one**, an
eighth of the light and of the heat. The light reading does not depend on it.

A program that follows the light all day can leave the LED dark by reading that part of the chip itself over
`/dev/i2c-*` (registers `ALS_CONF` and `ALS_DATA`). Do not lower the driver's `power/autosuspend_delay_ms` for that:
every reading would be a first one, and 0.

## Proximity

With one pulse, or with the driver's own settings, it reads 0 behind the cover glass. These are the most sensitive
values the driver offers, for as long as something needs the proximity (as root, again after every boot):

```sh
echo 0.000864 > $d/in_proximity_integration_time    # 9T
echo 8        > $d/in_proximity_oversampling_ratio  # 8 LED pulses per measurement
echo 0.200000 > $d/in_proximity_calibbias           # LED current 200 mA
cat $d/in_proximity_raw                             # counts / 16 (the driver divides by 16)
echo 1        > $d/in_proximity_oversampling_ratio  # when nothing needs it any longer
```

Measured on our device (counts = raw x 16): ~35 at rest, ~60-100 with a hand at 30 cm, ~100-170 at 10 cm, over 1500
at 2-3 cm.

## Building

Same toolchain, kernel source and `.config` as the speaker driver: follow steps 1-3 of
[driver/tas5782m/README.md](../tas5782m/README.md#building-for-the-postmarketos-713-kernel) (kernel source in
`/tmp/linux-7.1.3`), then, from the root of this repository:

```sh
cp /tmp/linux-7.1.3/drivers/iio/light/vcnl4000.c driver/vcnl4000/
make -C /tmp/linux-7.1.3 -j"$(nproc)" ARCH=arm64 LLVM=1 LLVM_SUFFIX=-22 KBUILD_MODPOST_WARN=1 M="$PWD/driver/vcnl4000" modules
/sbin/modinfo driver/vcnl4000/vcnl4000.ko       # vermagic "7.1.3-msm8953 SMP preempt mod_unload aarch64"
cp driver/vcnl4000/vcnl4000.ko image/parts/
```

`image/build.sh` installs `image/parts/vcnl4000.ko` in `/usr/lib/modules/7.1.3-msm8953/extra/` when it is there; it
is optional (without it the image builds and the service only logs that the module is missing). The CI builds it
too (artifact `vcnl4000-7.1.3-msm8953`).

On a running device: copy the module to `/usr/lib/modules/$(uname -r)/extra/`, `depmod -a`, then
`systemctl restart thinksmart-light`.
