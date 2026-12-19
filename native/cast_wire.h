// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_CAST_WIRE_H
#define PEAR_CAST_WIRE_H
#include <stdbool.h>
#include <stddef.h>
#include <netinet/in.h>
struct cast_device {
    char name[128], address[32];
};
enum cast_message { FOUND_DEVICE, SCAN_DONE, CAST_READY, CAST_ERROR, CAST_META };
struct cast_meta {
    char title[128], artist[128], album[128], artwork[256];
};
struct cast_notice {
    enum cast_message code;
    struct cast_device device;
    struct cast_meta meta;
};
bool cast_endpoint(const char *, struct sockaddr_in *);
bool cast_service(char *line, struct cast_device *);
void cast_worker(int report, const struct sockaddr_in *receiver, const char *sink);
void cast_session(int report, int connected, const char *sink);
struct cast_frame {
    const char *source, *target, *space, *payload;
};
size_t cast_encode(unsigned char *, size_t, struct cast_frame);
bool cast_decode(unsigned char *, size_t, struct cast_frame *);
#endif
