/* SPDX-License-Identifier: MIT */

#include <string.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>

#include "directory.h"

struct peer_query {
    struct bt_gatt_discover_params discover;
    struct bt_gatt_read_params read;
    bool pending;
    size_t length;
    uint8_t bytes[DIRECTORY_SIZE];
};

static struct peer_query queries[CONFIG_BT_MAX_CONN];
static struct remote_directory directory;
static bt_addr_le_t directory_owner;
K_MUTEX_DEFINE(directory_lock);

void copy_remote_directory(struct remote_directory *snapshot) {
    k_mutex_lock(&directory_lock, K_FOREVER);
    *snapshot = directory;
    k_mutex_unlock(&directory_lock);
}

static void set_remote_directory(struct bt_conn *conn, const struct remote_directory *next) {
    k_mutex_lock(&directory_lock, K_FOREVER);
    bool changed = directory.known != next->known || directory.count != next->count ||
                   memcmp(directory.records, next->records, next->count * RECORD_SIZE) != 0;
    directory = *next;
    bt_addr_le_copy(&directory_owner, bt_conn_get_dst(conn));
    k_mutex_unlock(&directory_lock);
    if (changed) {
        hardware_directory_changed();
    }
}

static void use_directory(struct bt_conn *conn, const struct peer_query *query) {
    const uint8_t *value = query->bytes;
    struct remote_directory next = {0};
    if (query->length < HEADER_SIZE || value[0] != DIRECTORY_VERSION || value[1] < RECORD_SIZE ||
        value[2] > MAX_COMPONENTS || query->length != HEADER_SIZE + value[2] * value[1]) {
        return;
    }
    for (uint8_t i = 0; i < value[2]; i++) {
        const uint8_t *record = value + HEADER_SIZE + i * value[1];
        if (!sys_get_le16(record) || !record[2] || record[4] != 0) {
            return;
        }
        for (uint8_t j = 0; j < i; j++) {
            if (sys_get_le16(next.records[j]) == sys_get_le16(record)) {
                return;
            }
        }
        memcpy(next.records[i], record, RECORD_SIZE);
        next.records[i][4] = 1;
        next.records[i][6] = REMOTE_SOURCE;
    }
    next.count = value[2];
    next.known = true;
    set_remote_directory(conn, &next);
}

static uint8_t on_read(struct bt_conn *conn, uint8_t err, struct bt_gatt_read_params *params,
                       const void *data, uint16_t length) {
    struct peer_query *query = CONTAINER_OF(params, struct peer_query, read);
    if (err || length > sizeof(query->bytes) - query->length) {
        query->pending = false;
        return BT_GATT_ITER_STOP;
    }
    if (!data) {
        query->pending = false;
        use_directory(conn, query);
        return BT_GATT_ITER_STOP;
    }
    memcpy(query->bytes + query->length, data, length);
    query->length += length;
    return BT_GATT_ITER_CONTINUE;
}

static uint8_t on_discovered(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                             struct bt_gatt_discover_params *params) {
    struct peer_query *query = CONTAINER_OF(params, struct peer_query, discover);
    if (!attr) {
        const struct remote_directory unknown = {0};
        query->pending = false;
        set_remote_directory(conn, &unknown);
        return BT_GATT_ITER_STOP;
    }
    const struct bt_gatt_chrc *characteristic = attr->user_data;
    query->length = 0;
    query->read = (struct bt_gatt_read_params){
        .func = on_read,
        .handle_count = 1,
        .single.handle = characteristic->value_handle,
    };
    if (bt_gatt_read(conn, &query->read)) {
        query->pending = false;
    }
    return BT_GATT_ITER_STOP;
}

static void probe(struct bt_conn *conn) {
    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) || info.role != BT_CONN_ROLE_CENTRAL) {
        return;
    }
    struct peer_query *query = &queries[bt_conn_index(conn)];
    if (query->pending) {
        return;
    }
    k_mutex_lock(&directory_lock, K_FOREVER);
    bool different_peer = directory.known && bt_addr_le_cmp(&directory_owner, bt_conn_get_dst(conn));
    if (different_peer) {
        directory = (struct remote_directory){0};
    }
    k_mutex_unlock(&directory_lock);
    if (different_peer) {
        hardware_directory_changed();
    }
    static struct bt_uuid_128 uuid = BT_UUID_INIT_128(DIRECTORY_UUID(0x05227c82));
    query->discover = (struct bt_gatt_discover_params){
        .uuid = &uuid.uuid,
        .func = on_discovered,
        .start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE,
        .end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE,
        .type = BT_GATT_DISCOVER_CHARACTERISTIC,
    };
    query->pending = bt_gatt_discover(conn, &query->discover) == 0;
}

static void connected(struct bt_conn *conn, uint8_t err) {
    if (!err) {
        queries[bt_conn_index(conn)].pending = false;
        if (bt_conn_get_security(conn) >= BT_SECURITY_L2) {
            probe(conn);
        }
    }
}

static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err) {
    if (!err && level >= BT_SECURITY_L2) {
        probe(conn);
    }
}

BT_CONN_CB_DEFINE(hardware_directory_peer) = {
    .connected = connected,
    .security_changed = security_changed,
};
