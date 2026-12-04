/*
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include "directory.h"

#if defined(CONFIG_ZMK_BLE) && (!defined(CONFIG_ZMK_SPLIT) || defined(CONFIG_ZMK_SPLIT_ROLE_CENTRAL))
#define OUTPUT_STATUS_SUPPORTED 1
#include <zephyr/bluetooth/conn.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#endif

#if defined(CONFIG_ZMK_SPLIT_ROLE_CENTRAL) && defined(CONFIG_ZMK_SPLIT_BLE) &&                     \
    !defined(CONFIG_ZMK_SPLIT_WIRED)
#define SPLIT_STATUS_SUPPORTED 1
#include <errno.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zmk/ble.h>
#include <zmk/split/transport/central.h>
#endif

#define COMPONENT_KIND nxtkb_hardware_component
#define COMPONENT_COUNT DT_NUM_INST_STATUS_OKAY(COMPONENT_KIND)
#define MAX_SPLIT_SOURCES 16
#define UNSPECIFIED_SOURCE 255

#define COMPONENT_VALIDATE(node)                                                                  \
    BUILD_ASSERT(DT_PROP(node, component_id) > 0 && DT_PROP(node, component_id) <= UINT16_MAX,        \
                 "Hardware component ID must fit in a nonzero uint16");                            \
    BUILD_ASSERT(DT_PROP(node, component_kind) > 0 && DT_PROP(node, component_kind) <= UINT8_MAX,    \
                 "Hardware component type must fit in a nonzero uint8");                          \
    BUILD_ASSERT(DT_PROP(node, side) >= 0 && DT_PROP(node, side) <= UINT8_MAX &&                      \
                     DT_PROP(node, capabilities) >= 0 && DT_PROP(node, capabilities) <= UINT8_MAX, \
                 "Hardware component side and capabilities must fit in uint8");                   \
    BUILD_ASSERT(DT_PROP(node, split_source) == UNSPECIFIED_SOURCE ||                               \
                     (DT_PROP(node, remote) && DT_PROP(node, split_source) >= 0 &&                  \
                      DT_PROP(node, split_source) < MAX_SPLIT_SOURCES),                             \
                 "A split source must be in 0–15 and assigned to a remote component");

DT_FOREACH_STATUS_OKAY(COMPONENT_KIND, COMPONENT_VALIDATE)
BUILD_ASSERT(COMPONENT_COUNT <= MAX_COMPONENTS, "Too many hardware discovery components");

#define COMPONENT_ID_CASE(node) case DT_PROP(node, component_id): break;

/* Duplicate case labels fail the build even if the duplicate IDs use different DT notation. */
static inline void __unused validate_unique_ids(void) {
    switch (0) {
        DT_FOREACH_STATUS_OKAY(COMPONENT_KIND, COMPONENT_ID_CASE)
    default:
        break;
    }
}

#define COMPONENT_RECORD(node)                                                                 \
    (DT_PROP(node, component_id) & 0xff), (DT_PROP(node, component_id) >> 8),                     \
        DT_PROP(node, component_kind), DT_PROP(node, side), DT_PROP(node, remote),               \
        DT_PROP(node, capabilities), DT_PROP(node, split_source),

static const uint8_t hardware_directory[] = {
    DIRECTORY_VERSION, RECORD_SIZE, COMPONENT_COUNT,
    DT_FOREACH_STATUS_OKAY(COMPONENT_KIND, COMPONENT_RECORD)
};

BUILD_ASSERT(sizeof(hardware_directory) == HEADER_SIZE + RECORD_SIZE * COMPONENT_COUNT);

static ssize_t read_directory(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                              uint16_t len, uint16_t offset) {
#ifdef CONFIG_NXTKB_HARDWARE_DISCOVERY_REMOTE
    struct remote_directory remote;
    copy_remote_directory(&remote);
    if (remote.known) {
        uint8_t value[DIRECTORY_SIZE] = {DIRECTORY_VERSION, RECORD_SIZE, 0};
        for (size_t i = HEADER_SIZE; i < sizeof(hardware_directory); i += RECORD_SIZE) {
            const uint8_t *record = hardware_directory + i;
            if (!record[4] || record[6] != REMOTE_SOURCE) {
                memcpy(value + HEADER_SIZE + value[2]++ * RECORD_SIZE, record, RECORD_SIZE);
            }
        }
        for (uint8_t i = 0; i < remote.count && value[2] < MAX_COMPONENTS; i++) {
            const uint8_t *record = remote.records[i];
            bool duplicate = false;
            for (uint8_t j = 0; j < value[2]; j++) {
                duplicate |= memcmp(value + HEADER_SIZE + j * RECORD_SIZE, record, 2) == 0;
            }
            if (!duplicate) {
                memcpy(value + HEADER_SIZE + value[2]++ * RECORD_SIZE, record, RECORD_SIZE);
            }
        }
        return bt_gatt_attr_read(conn, attr, buf, len, offset, value,
                                 HEADER_SIZE + value[2] * RECORD_SIZE);
    }
#endif
    return bt_gatt_attr_read(conn, attr, buf, len, offset, hardware_directory,
                             sizeof(hardware_directory));
}

#ifdef SPLIT_STATUS_SUPPORTED
#define STATUS_UUID BT_UUID_DECLARE_128(DIRECTORY_UUID(0x05227c83))
#define STATUS_SIZE 5
#define STATUS_TX_RETRIES 3

static void encode_split_status(uint8_t status[STATUS_SIZE]) {
    uint16_t known = 0;
    uint16_t connected = 0;
    STRUCT_SECTION_FOREACH(zmk_split_transport_central, transport) {
        const struct zmk_split_transport_central_api *api = transport->api;
        if (!api->get_status || !api->get_available_source_ids) {
            continue;
        }
        struct zmk_split_transport_status transport_status = api->get_status();
        if (!transport_status.available || !transport_status.enabled) {
            continue;
        }
        uint8_t sources[ZMK_SPLIT_BLE_PERIPHERAL_COUNT];
        int count = api->get_available_source_ids(sources);
        if (count < 0 || count > ZMK_SPLIT_BLE_PERIPHERAL_COUNT) {
            break;
        }
        known = BIT_MASK(MIN(ZMK_SPLIT_BLE_PERIPHERAL_COUNT, MAX_SPLIT_SOURCES));
        for (int i = 0; i < count; i++) {
            if (sources[i] < MIN(ZMK_SPLIT_BLE_PERIPHERAL_COUNT, MAX_SPLIT_SOURCES)) {
                connected |= BIT(sources[i]);
            }
        }
        break;
    }

    status[0] = 1;
    sys_put_le16(known, &status[1]);
    sys_put_le16(connected, &status[3]);
}

static ssize_t read_split_status(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                 uint16_t len, uint16_t offset) {
    uint8_t status[STATUS_SIZE];
    encode_split_status(status);
    return bt_gatt_attr_read(conn, attr, buf, len, offset, status, sizeof(status));
}
#endif

#ifdef OUTPUT_STATUS_SUPPORTED
#define OUTPUT_STATUS_UUID BT_UUID_DECLARE_128(DIRECTORY_UUID(0x05227c84))
#define NO_PROFILE UINT8_MAX

BUILD_ASSERT(ZMK_BLE_PROFILE_COUNT <= NO_PROFILE);

static uint8_t encode_profile(int index) {
    return index >= 0 && index < ZMK_BLE_PROFILE_COUNT ? index : NO_PROFILE;
}

static ssize_t read_output_status(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                  uint16_t len, uint16_t offset) {
    struct zmk_endpoint_instance output = zmk_endpoint_get_selected();
    int selected = zmk_ble_active_profile_index();
    int peer = zmk_ble_profile_index(bt_conn_get_dst(conn));
    uint8_t status[] = {
        1, output.transport,
        output.transport == ZMK_TRANSPORT_BLE ? encode_profile(output.ble.profile_index) : NO_PROFILE,
        encode_profile(selected),
        encode_profile(peer),
        ZMK_BLE_PROFILE_COUNT,
    };
    return bt_gatt_attr_read(conn, attr, buf, len, offset, status, sizeof(status));
}
#endif

BT_GATT_SERVICE_DEFINE(
    hardware_discovery_service,
    BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(DIRECTORY_UUID(0x05227c81))),
    BT_GATT_CHARACTERISTIC(COMPONENTS_UUID,
                           BT_GATT_CHRC_READ | (IS_ENABLED(CONFIG_NXTKB_HARDWARE_DISCOVERY_REMOTE)
                                                    ? BT_GATT_CHRC_NOTIFY : 0),
                           BT_GATT_PERM_READ_ENCRYPT, read_directory, NULL, NULL)
#ifdef CONFIG_NXTKB_HARDWARE_DISCOVERY_REMOTE
    , BT_GATT_CCC(NULL, BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT)
#endif
#ifdef SPLIT_STATUS_SUPPORTED
    , BT_GATT_CHARACTERISTIC(STATUS_UUID, BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
                             BT_GATT_PERM_READ_ENCRYPT, read_split_status, NULL, NULL)
    , BT_GATT_CCC(NULL, BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT)
#endif
#ifdef OUTPUT_STATUS_SUPPORTED
    , BT_GATT_CHARACTERISTIC(OUTPUT_STATUS_UUID, BT_GATT_CHRC_READ, BT_GATT_PERM_READ_ENCRYPT,
                             read_output_status, NULL, NULL)
#endif
    );

#ifdef CONFIG_NXTKB_HARDWARE_DISCOVERY_REMOTE
static atomic_t directory_retries;

static void publish_directory_change(struct k_work *work) {
    const uint8_t changed = 1;
    int err = bt_gatt_notify_uuid(NULL, COMPONENTS_UUID, hardware_discovery_service.attrs, &changed,
                                  sizeof(changed));
    if ((err == -ENOMEM || err == -EAGAIN) && atomic_dec(&directory_retries) > 0) {
        k_work_schedule(k_work_delayable_from_work(work), K_MSEC(100));
    }
}

K_WORK_DELAYABLE_DEFINE(directory_work, publish_directory_change);

void hardware_directory_changed(void) {
    atomic_set(&directory_retries, STATUS_TX_RETRIES);
    k_work_reschedule(&directory_work, K_NO_WAIT);
}
#endif

#ifdef SPLIT_STATUS_SUPPORTED
static atomic_t status_retries;

static void publish_split_status(struct k_work *work) {
    uint8_t status[STATUS_SIZE];
    encode_split_status(status);
    int err = bt_gatt_notify_uuid(NULL, STATUS_UUID, hardware_discovery_service.attrs, status,
                                  sizeof(status));
    if ((err == -ENOMEM || err == -EAGAIN) && atomic_dec(&status_retries) > 0) {
        k_work_schedule(k_work_delayable_from_work(work), K_MSEC(100));
    }
}

K_WORK_DELAYABLE_DEFINE(split_status_work, publish_split_status);

static void split_link_changed(struct bt_conn *conn) {
    struct bt_conn_info info;
    if (!bt_conn_get_info(conn, &info) && info.role == BT_CONN_ROLE_CENTRAL) {
        /* Zephyr calls ZMK's registered callbacks before these static callbacks. */
        atomic_set(&status_retries, STATUS_TX_RETRIES);
        k_work_reschedule(&split_status_work, K_NO_WAIT);
    }
}

static void connected(struct bt_conn *conn, uint8_t err) {
    if (!err) {
        split_link_changed(conn);
    }
}

static void disconnected(struct bt_conn *conn, uint8_t reason) { split_link_changed(conn); }

BT_CONN_CB_DEFINE(hardware_discovery_connections) = {
    .connected = connected,
    .disconnected = disconnected,
};
#endif
