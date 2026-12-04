# ZMK Hardware Discovery

An optional ZMK module that publishes a read-only directory of hardware components over BLE. It uses Zephyr's GATT and devicetree APIs. The directory works without ZMK Studio and requires an encrypted connection. It provides metadata for clients to find the existing settings interfaces.

## Integration

Include this directory as a Zephyr module and enable `CONFIG_NXTKB_HARDWARE_DISCOVERY=y` on the central controller. For a standalone keyboard, enable it on the only controller.

The module declares its read-only sources, config symbols, and metadata in `zephyr/studio-sensors-neutral.json` so Studio Sensors can keep saved bindings compatible when discovery changes.

```dts
#include <dt-bindings/nxtkb/hardware-discovery.h>

/ {
    display_component {
        compatible = "nxtkb,hardware-component";
        component-id = <1>;
        component-kind = <NXTKB_HW_DISPLAY>;
        side = <NXTKB_HW_SIDE_LEFT>;
    };
};
```

Assign each component a distinct nonzero ID and retain it across compatible firmware. Add `remote;` for a component declared on another controller. On BLE split keyboards, optionally set its `split-source` to the ZMK peripheral source ID (0–15). Use the same source for components on the same controller and verify the mapping against the assigned split slots. Set capability bits only for operations the firmware provides through its existing interfaces.

## BLE directory v1

Read characteristic `05227c82-d38c-4eb0-9ca1-cfdbc0b33151` in service `05227c81-d38c-4eb0-9ca1-cfdbc0b33151`. The characteristic supports ATT read offsets and has no write operation.

The first three bytes are protocol version (1), record size (6 in early builds, 7 with split source IDs), and record count (0–24). Each record has the following fields in wire order.

| Field | Encoding |
| --- | --- |
| Component ID | Unsigned 16-bit little-endian |
| Kind | 1 display, 2 trackpad, 3 encoder |
| Physical side | 0 unspecified, 1 left, 2 right |
| Placement | 0 declared on this controller, 1 declared on another controller |
| Capabilities | Bit 0 configuration, bit 1 firmware preview |
| Split source (optional) | 0–15 for a remote component, 255 if unspecified |

Clients can skip extra bytes at the end of records with the same protocol version. Treat unknown field values as unspecified and ignore unknown capability bits. Legacy firmware may omit the service.

## BLE split link status

On a BLE-only split central, the module adds encrypted read and notifications to characteristic `05227c83-d38c-4eb0-9ca1-cfdbc0b33151` in the same service. Subscribe before reading the initial value. Updates follow BLE split link changes and require no polling from the client.

Split status uses the ZMK central transport API and Zephyr connection callbacks. It was verified against official ZMK `4de313367288aad5aeaa1243890e40dc813f7008` without patches. Wired and mixed split builds expose the directory.

The value is five bytes. Byte 0 is status version 1. Bytes 1–2 are a little-endian bitmask of sources with known state, and bytes 3–4 are a little-endian bitmask of connected sources. Bit numbers match `split-source`. A known source with its connected bit clear is offline. A missing source, an unknown state, or an absent characteristic leaves the component as firmware declared. Link state describes the remote controller. Hardware presence and individual component health require separate checks.

## Remote inventory for a single BLE peripheral

Enable `CONFIG_NXTKB_HARDWARE_DISCOVERY` on both controllers and enable `CONFIG_NXTKB_HARDWARE_DISCOVERY_REMOTE` on the BLE central. Define local components on the controller where they are installed. Keep component IDs unique across both controllers.

After the split link is encrypted, the central reads the peripheral directory and assigns its local records to split source 0. A valid directory replaces any compile-time declarations for source 0. Those declarations serve as a fallback with older peripheral firmware. The central retains the last verified records in RAM while the peripheral is disconnected, so clients can display them as offline.

With remote inventory enabled, the directory characteristic also supports notifications. A notification carries one byte (`1`) and tells subscribed clients to read the directory again. The directory read format remains v1. Subscribe before the first read to receive late discovery or inventory changes without reconnecting.

## Keyboard output status

On a standalone keyboard or split central with ZMK Bluetooth enabled, characteristic
`05227c84-d38c-4eb0-9ca1-cfdbc0b33151` provides an encrypted, read-only snapshot.
It is available when the hardware directory has no components.

| Byte | Field |
| --- | --- |
| 0 | Protocol version (1) |
| 1 | Active HID output (0 none, 1 USB, 2 Bluetooth) |
| 2 | Active HID Bluetooth profile |
| 3 | Selected Bluetooth profile, also available during USB output |
| 4 | Bluetooth profile bound to the management client making this read |
| 5 | Number of supported Bluetooth profiles |

Profile indices are zero-based. `255` indicates an unavailable profile. The
response contains profile indices only. Clients can keep display names locally
per keyboard and profile. Read the status again to check for changes.
