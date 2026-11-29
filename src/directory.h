/* SPDX-License-Identifier: MIT */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/bluetooth/uuid.h>

#define DIRECTORY_UUID(id) BT_UUID_128_ENCODE(id, 0xd38c, 0x4eb0, 0x9ca1, 0xcfdbc0b33151)
#define COMPONENTS_UUID BT_UUID_DECLARE_128(DIRECTORY_UUID(0x05227c82))
#define DIRECTORY_VERSION 1
#define HEADER_SIZE 3
#define RECORD_SIZE 7
#define MAX_COMPONENTS 24
#define DIRECTORY_SIZE (HEADER_SIZE + RECORD_SIZE * MAX_COMPONENTS)
#define REMOTE_SOURCE 0

struct remote_directory {
    bool known;
    uint8_t count;
    uint8_t records[MAX_COMPONENTS][RECORD_SIZE];
};

void copy_remote_directory(struct remote_directory *snapshot);
void hardware_directory_changed(void);
