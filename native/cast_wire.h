// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_CAST_WIRE_H
#define PEAR_CAST_WIRE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <netinet/in.h>

#define CAST_DEFAULT_APP_ID "CC1AD845"
#define CAST_CIDER_APP_ID   "5D5BBED7"
#define CAST_NS_CIDER       "urn:x-cast:sh.cider.playback"
#define CAST_NS_PEAR        "urn:x-cast:org.pear.playback"
#define CAST_CTRL_MAGIC     0x5043544Cu // "PCTL"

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

// Extended parent->worker JSON control packet (magic = CAST_CTRL_MAGIC).
enum cast_ctrl_kind {
    CAST_CTRL_METADATA = 1,
    CAST_CTRL_LYRICS = 2,
    CAST_CTRL_LYRICS_VIS = 3,
    CAST_CTRL_PRELOAD = 4,
    CAST_CTRL_STATE = 5,
    CAST_CTRL_COMMAND = 6,
    CAST_CTRL_DIRECT_MEDIA = 7
};
struct cast_ctrl_hdr {
    uint32_t magic;
    uint32_t kind;
    uint32_t len;
};

struct cast_config {
    char app_id[24];             // Empty or "CC1AD845" -> Default Media Receiver
    char custom_ns[64];          // Custom namespace (default CAST_NS_PEAR or CAST_NS_CIDER)
    char direct_url[512];        // Optional direct HTTPS audio/HLS URL
    char direct_content_type[64];
    bool direct_hls;             // Allow direct HTTPS/HLS pass-through before MP3 relay
    bool fallback_to_default;    // Fall back to CC1AD845 / MP3 relay on custom failure
};

bool cast_endpoint(const char *, struct sockaddr_in *);
bool cast_service(char *line, struct cast_device *);
bool cast_app_id_valid(const char *app_id);
bool cast_namespace_valid(const char *ns);
bool cast_direct_media_info(const char *url, char *content_type, size_t cap, bool *is_hls);
const char *cast_receiver_html(void);

void cast_worker(int report, const struct sockaddr_in *receiver, const char *sink);
void cast_worker_ex(int report, const struct sockaddr_in *receiver, const char *sink,
                    const struct cast_config *cfg);
void cast_session(int report, int connected, const char *sink);
void cast_session_ex(int report, int connected, const char *sink, const struct cast_config *cfg);

struct cast_frame {
    const char *source, *target, *space, *payload;
};
size_t cast_encode(unsigned char *, size_t, struct cast_frame);
bool cast_decode(unsigned char *, size_t, struct cast_frame *);
#endif
