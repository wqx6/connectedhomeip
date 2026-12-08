# Matter ESP32 Thread Border Router with an NCP

The ESP32-S3 on the ESP Thread Border Router Board v1.2 runs Matter over
Wi-Fi and the OpenThread NCP Host. The board's ESP32-H2 runs OpenThread and
communicates with the S3 over Spinel on UART1. The S3 verifies the H2
firmware at startup and reflashes it over the board's UART if the image
version differs.

## Build and flash

Use ESP-IDF based on commit `26ab0c1cc7f` with the companion Matter NCP
management and shared updater changes applied. Set `NCP_IDF` to its path.
Start in the Matter checkout with the
[Matter and ESP-IDF prerequisites](../../../docs/platforms/esp32/setup_idf_chip.md)
installed. Connect the ESP32-S3 USB Serial/JTAG port and set `S3_PORT` to
its device path.

Use the Wi-Fi library revision recorded by the ESP-IDF checkout. The NCP BR
library uses the lwIP interface layout of `ot_br_ncp_host`, including eight
IPv6 address slots.

```sh
MATTER_ROOT=$PWD
source scripts/activate.sh
MATTER_PYTHON=$(command -v python3)
source "$NCP_IDF/export.sh"

H2_BUILD="$IDF_PATH/examples/openthread/ot_ncp/build"
S3_BUILD="$MATTER_ROOT/out/matter-thread-ncp-s3"

cd "$IDF_PATH/examples/openthread/ot_ncp"
idf.py -B "$H2_BUILD" -D "SDKCONFIG=$H2_BUILD/sdkconfig.tbr_board" -D IDF_TARGET=esp32h2 \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.ci.tbr_board' build

cd "$MATTER_ROOT/examples/thread-br-ncp-app/esp32"
idf.py -B "$S3_BUILD" -D "SDKCONFIG=$S3_BUILD/sdkconfig" -D IDF_TARGET=esp32s3 \
  -D "Python3_EXECUTABLE=$MATTER_PYTHON" build
idf.py -B "$S3_BUILD" -p "$S3_PORT" flash monitor
```

The S3 build packages the H2 firmware from `$IDF_PATH/examples/openthread/ot_ncp/build`
in SPIFFS. The H2 build must enable `CONFIG_OPENTHREAD_NCP_BR`. Supplying
`sdkconfig.ci.tbr_board` in `SDKCONFIG_DEFAULTS` enables it when IDF creates
the H2 `SDKCONFIG`. If your existing H2 config has the option disabled, use
a fresh `SDKCONFIG` path as shown above or enable the option in `menuconfig`.

If you build the H2 firmware elsewhere, pass
`-D NCP_BUILD_DIR=/absolute/path/to/h2-build` to the S3 build. To pick up the
default after setting an override, use a fresh `S3_BUILD` directory.

Keep the H2 build directory with its binaries, `flash_args`, `rcp_version`, and
`config/sdkconfig.h`.
The S3 console prints `Verified NCP slot 0` after successful verification. Use
`matter otcli ncp status` to compare the stored and running versions.

## Commission and verify

Use `chip-tool` from the same Matter revision. Use the onboarding code and
discriminator printed in the S3 log. Generate a test Active Operational
Dataset on a separate OpenThread CLI device with `ot dataset init new`,
`ot dataset commit active`, and `ot dataset active -x`. Start that device
with `ot ifconfig up` and `ot thread start` so the NCP has a partition to join.

```sh
chip-tool pairing ble-wifi 1 "$WIFI_SSID" "$WIFI_PASSWORD" 20202021 3840
chip-tool threadnetworkdiagnostics read routing-role 1 1
chip-tool threadnetworkdiagnostics read channel 1 1
chip-tool generalcommissioning arm-fail-safe 180 1 1 0
chip-tool threadborderroutermanagement set-active-dataset-request "hex:$DATASET_TLVS" 1 1 \
  --Breadcrumb 1 --timedInteractionTimeoutMs 1000
chip-tool generalcommissioning commissioning-complete 1 0
chip-tool threadborderroutermanagement get-active-dataset-request 1 1
chip-tool threadnetworkdiagnostics read routing-role 1 1
chip-tool threadnetworkdiagnostics read channel 1 1
chip-tool threadnetworkdiagnostics read network-name 1 1
chip-tool threadnetworkdiagnostics read pan-id 1 1
```

Before Thread attaches, the role reports Disabled (Unspecified) or Detached
(Unassigned), and the channel is null. After attachment, compare the
diagnostic attributes with `matter otcli state`, `matter otcli channel`,
`matter otcli networkname`, and `matter otcli panid`. Reboot the board and
confirm the committed Dataset and Thread attachment recover. To exercise
rollback, start with a fresh Matter installation, set an Active Dataset
under a fail-safe, then let it expire or reboot before sending
`CommissioningComplete`. Verify that the interface is disabled and the
Active Dataset is absent.

With the Thread CLI device on the same Dataset, use `matter otcli br
omrprefix` to find the routable prefix. Check that the infrastructure host
learned an IPv6 route via the S3, then ping the second Thread device's OMR
address from the infrastructure LAN and ping back from the Thread device.
