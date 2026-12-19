// SPDX-License-Identifier: GPL-3.0-only
// Native AirPlay 2 (HAP / PTPv2 / RTSP) sender for Pear Music.
#ifndef PEAR_AIRPLAY2_H
#define PEAR_AIRPLAY2_H
#include "app.h"
#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Disjoint io_uring tag range assigned to AirPlay 2: 16000..16199.
enum {
    AIRPLAY2_START = 16000,
    AIRPLAY2_MSG = 16001,
    AIRPLAY2_TIMEOUT = 16002,
    AIRPLAY2_ROUTE = 16003,
    AIRPLAY2_END = 16199
};

enum ap2_timing_mode {
    AP2_TIMING_AUTO = 0,
    AP2_TIMING_PTP = 1,
    AP2_TIMING_NTP = 2,
    AP2_TIMING_PTP_FOLLOW = 3
};

enum ap2_codec {
    AP2_CODEC_ALAC_UNCOMPRESSED = 0,
    AP2_CODEC_PCM_L16 = 1
};

// HAP TLV8 types (HomeKit Accessory Protocol Specification).
enum ap2_tlv_type {
    AP2_TLV_METHOD = 0x00,
    AP2_TLV_IDENTIFIER = 0x01,
    AP2_TLV_SALT = 0x02,
    AP2_TLV_PUBLIC_KEY = 0x03,
    AP2_TLV_PROOF = 0x04,
    AP2_TLV_ENCRYPTED_DATA = 0x05,
    AP2_TLV_STATE = 0x06,
    AP2_TLV_ERROR = 0x07,
    AP2_TLV_RETRY_DELAY = 0x08,
    AP2_TLV_CERTIFICATE = 0x09,
    AP2_TLV_SIGNATURE = 0x0A,
    AP2_TLV_PERMISSIONS = 0x0B,
    AP2_TLV_FRAGMENT_DATA = 0x0C,
    AP2_TLV_FRAGMENT_LAST = 0x0D,
    AP2_TLV_FLAGS = 0x13,
    AP2_TLV_SEPARATOR = 0xFF
};

enum ap2_hap_error {
    AP2_HAP_ERR_NONE = 0x00,
    AP2_HAP_ERR_UNKNOWN = 0x01,
    AP2_HAP_ERR_AUTH = 0x02,
    AP2_HAP_ERR_BACKOFF = 0x03,
    AP2_HAP_ERR_MAX_PEERS = 0x04,
    AP2_HAP_ERR_MAX_TRIES = 0x05,
    AP2_HAP_ERR_UNAVAILABLE = 0x06,
    AP2_HAP_ERR_BUSY = 0x07
};

// AirPlay 2 mDNS (_airplay._tcp) discovered speaker metadata.
struct ap2_device {
    char name[128];
    char address[32];    // "ip:port" (default 7000)
    char host[64];
    uint16_t port;
    char model[64];
    char device_id[32];  // e.g. "AA:BB:CC:DD:EE:FF"
    char pk_hex[80];     // Ed25519 public key hex from TXT "pk="
    char srcvers[32];
    char pi_uuid[64];
    uint64_t features;   // Combined 64-bit AirPlay features mask
    uint32_t flags;      // TXT "flags=" bitmask
    bool supports_ap2;   // AirPlay 2 / buffered audio / PTP capable
    bool requires_pin;   // Requires PIN / transient pairing fallback
    bool has_password;   // TXT "pw=true"
    bool paired;         // Local encrypted credential exists
};

// Persisted HAP pairing credential for an AirPlay 2 receiver.
struct ap2_credential {
    char device_id[32];
    char controller_id[64];
    char name[128];
    char model[64];
    char address[32];
    uint8_t controller_sk[32]; // Ed25519 seed (private key)
    uint8_t controller_pk[32]; // Ed25519 public key
    uint8_t accessory_pk[32];  // Accessory Ed25519 long-term public key
};

// Connection parameters mirroring Cider's libairplay_ffi ap_connect_params.
struct ap2_connect_params {
    const char *host;
    uint16_t port;
    const char *password;
    const char *client_name;
    const struct ap2_credential *credential;
    enum ap2_codec codec;
    uint32_t lead_ms;
    uint32_t headroom_ms;
    uint32_t ring_ms;
    float initial_volume_db;
    bool allow_no_ptp;
    enum ap2_timing_mode timing;
    bool transient;
};

// Now Playing metadata + optional JPEG artwork.
struct ap2_now_playing {
    char title[128];
    char artist[128];
    char album[128];
    double duration_secs;
    double elapsed_secs;
    bool playing;
    bool new_track;
    const uint8_t *artwork;
    size_t artwork_len;
};

// Playback & audio buffer telemetry.
struct ap2_stats {
    uint64_t frames_written;
    uint64_t frames_sent;
    uint64_t packets_sent;
    uint64_t underruns;
    uint64_t flushes;
    uint32_t buffer_frames;
    uint32_t buffer_capacity_frames;
    uint32_t lead_ms;
    uint32_t headroom_ms;
    float volume_db;
    bool connected;
    bool playing;
};

// Timing telemetry (IEEE 1588 PTPv2 + NTP fallback).
struct ap2_timing_info {
    enum ap2_timing_mode requested_mode;
    enum ap2_timing_mode active_mode;
    int64_t offset_ns;
    int64_t mean_delay_ns;
    int64_t jitter_ns;
    double rtt_ms;
    double drift_ppm;
    uint64_t samples;
    bool locked;
    bool ptp_fallback_ntp;
};

// --- Discovery & endpoint parsing ---
bool airplay2_endpoint(const char *s, struct sockaddr_in *out);
bool airplay2_parse_service(char *avahi_line, struct ap2_device *out);
const char *airplay2_hap_error_str(uint8_t code);
const char *airplay2_timing_name(enum ap2_timing_mode mode);

// --- HAP TLV8 framing ---
struct ap2_tlv_item {
    uint8_t type;
    const uint8_t *data;
    size_t len;
};
size_t airplay2_tlv_append(uint8_t *buf, size_t cap, size_t offset, uint8_t type,
                           const uint8_t *data, size_t len);
size_t airplay2_tlv_append_u8(uint8_t *buf, size_t cap, size_t offset, uint8_t type, uint8_t value);
bool airplay2_tlv_find(const uint8_t *buf, size_t len, uint8_t type,
                       uint8_t *out, size_t out_cap, size_t *out_len);

// --- HAP cryptographic primitives (OpenSSL EVP) ---
bool airplay2_x25519_keygen(uint8_t sk[32], uint8_t pk[32]);
bool airplay2_x25519_shared(const uint8_t sk[32], const uint8_t peer_pk[32], uint8_t shared[32]);
bool airplay2_ed25519_keygen(uint8_t sk[32], uint8_t pk[32]);
bool airplay2_ed25519_pubkey(const uint8_t sk[32], uint8_t pk[32]);
bool airplay2_ed25519_sign(const uint8_t sk[32], const uint8_t *msg, size_t msg_len, uint8_t sig[64]);
bool airplay2_ed25519_verify(const uint8_t pk[32], const uint8_t *msg, size_t msg_len,
                             const uint8_t sig[64]);
bool airplay2_hkdf_sha512(const uint8_t *ikm, size_t ikm_len,
                          const uint8_t *salt, size_t salt_len,
                          const uint8_t *info, size_t info_len,
                          uint8_t *okm, size_t okm_len);
bool airplay2_chacha20_seal(const uint8_t key[32], const uint8_t nonce12[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *pt, size_t pt_len,
                            uint8_t *ct, uint8_t tag[16]);
bool airplay2_chacha20_open(const uint8_t key[32], const uint8_t nonce12[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *ct, size_t ct_len,
                            const uint8_t tag[16], uint8_t *pt);
void airplay2_hap_nonce_tag(uint8_t nonce12[12], const char tag8[8]);
void airplay2_hap_nonce_u64(uint8_t nonce12[12], uint64_t counter);

// HAP encrypted RTSP control channel state.
struct ap2_hap_channel {
    uint8_t write_key[32];
    uint8_t read_key[32];
    uint64_t write_nonce;
    uint64_t read_nonce;
    bool active;
};
bool airplay2_channel_init(struct ap2_hap_channel *ch, const uint8_t shared_secret[32]);
size_t airplay2_channel_encrypt(struct ap2_hap_channel *ch, const uint8_t *pt, size_t pt_len,
                                uint8_t *out, size_t out_cap);
bool airplay2_channel_decrypt(struct ap2_hap_channel *ch, const uint8_t *frame, size_t frame_len,
                              uint8_t *pt, size_t pt_cap, size_t *pt_len);

// --- HAP Pair-Verify (M1-M4) & Pair-Setup (SRP-6a M1-M6) ---
struct ap2_pair_verify {
    uint8_t eph_sk[32];
    uint8_t eph_pk[32];
    uint8_t peer_eph_pk[32];
    uint8_t shared[32];
    uint8_t session_key[32];
    struct ap2_credential cred;
    bool verified;
};
size_t airplay2_pv_m1(struct ap2_pair_verify *pv, const struct ap2_credential *cred,
                      uint8_t *out, size_t cap);
size_t airplay2_pv_m2_to_m3(struct ap2_pair_verify *pv, const uint8_t *m2, size_t m2_len,
                            uint8_t *m3_out, size_t m3_cap, uint8_t *hap_err);
bool airplay2_pv_m4_finish(struct ap2_pair_verify *pv, const uint8_t *m4, size_t m4_len,
                           struct ap2_hap_channel *channel_out, uint8_t *hap_err);

struct ap2_pair_setup {
    char controller_id[64];
    uint8_t controller_sk[32];
    uint8_t controller_pk[32];
    uint8_t salt[16];
    uint8_t server_pub[384];
    size_t server_pub_len;
    uint8_t srp_key[64];       // SHA-512(S)
    uint8_t encrypt_key[32];   // HKDF(srp_key, "Pair-Setup-Encrypt-Salt", "Pair-Setup-Encrypt-Info")
    uint8_t client_pub[384];
    size_t client_pub_len;
    uint8_t client_proof[64];
    bool transient;
    bool m2_received;
    bool m4_verified;
};
size_t airplay2_ps_m1(struct ap2_pair_setup *ps, const char *controller_id,
                      const uint8_t seed_opt[32], bool transient, uint8_t *out, size_t cap);
size_t airplay2_ps_m2_to_m3(struct ap2_pair_setup *ps, const uint8_t *m2, size_t m2_len,
                            const char *pin, uint8_t *m3_out, size_t m3_cap, uint8_t *hap_err);
size_t airplay2_ps_m4_to_m5(struct ap2_pair_setup *ps, const uint8_t *m4, size_t m4_len,
                            uint8_t *m5_out, size_t m5_cap, uint8_t *hap_err);
bool airplay2_ps_m6_finish(struct ap2_pair_setup *ps, const uint8_t *m6, size_t m6_len,
                           struct ap2_credential *cred_out, uint8_t *hap_err);

// --- Encrypted credential store (0600 AES-256-GCM) ---
bool airplay2_cred_save(const char *path, const uint8_t master_key[32],
                        const struct ap2_credential *creds, size_t count);
bool airplay2_cred_load(const char *path, const uint8_t master_key[32],
                        struct ap2_credential *creds, size_t max_creds, size_t *out_count);
bool airplay2_cred_load_or_init_key(const char *key_path, uint8_t master_key[32]);

// --- IEEE 1588 PTPv2 & NTP clock offset estimator ---
enum ap2_ptp_msg_type {
    AP2_PTP_SYNC = 0x0,
    AP2_PTP_DELAY_REQ = 0x1,
    AP2_PTP_FOLLOW_UP = 0x8,
    AP2_PTP_DELAY_RESP = 0x9
};
struct ap2_ptp_packet {
    uint8_t msg_type;
    uint8_t version;
    uint16_t msg_length;
    uint8_t domain;
    uint16_t flags;
    int64_t correction_ns;
    uint8_t source_port_id[10];
    uint16_t sequence_id;
    uint8_t control_field;
    int8_t log_msg_interval;
    uint64_t ts_sec;
    uint32_t ts_nsec;
    uint8_t req_port_id[10]; // Delay_Resp only
};
size_t airplay2_ptp_encode(const struct ap2_ptp_packet *pkt, uint8_t *out, size_t cap);
bool airplay2_ptp_decode(const uint8_t *buf, size_t len, struct ap2_ptp_packet *out);

struct ap2_clock_sync {
    enum ap2_timing_mode requested;
    enum ap2_timing_mode active;
    bool allow_no_ptp;
    bool locked;
    uint64_t samples;
    int64_t offset_ns;
    int64_t mean_delay_ns;
    int64_t jitter_ns;
    int64_t prev_offset_ns;
    int64_t prev_sample_mono_ns;
    double drift_ppm;
    uint32_t ptp_misses;
};
void airplay2_clock_init(struct ap2_clock_sync *cs, enum ap2_timing_mode mode, bool allow_no_ptp);
bool airplay2_clock_ptp_sample(struct ap2_clock_sync *cs,
                               int64_t t1_master_tx_ns, int64_t t2_slave_rx_ns,
                               int64_t t3_slave_tx_ns, int64_t t4_master_rx_ns,
                               int64_t now_mono_ns);
bool airplay2_clock_ntp_sample(struct ap2_clock_sync *cs,
                               uint64_t t1_ntp, uint64_t t2_ntp,
                               uint64_t t3_ntp, uint64_t t4_ntp,
                               int64_t now_mono_ns);
void airplay2_clock_ptp_timeout(struct ap2_clock_sync *cs);
void airplay2_clock_info(const struct ap2_clock_sync *cs, struct ap2_timing_info *out);
uint64_t airplay2_ns_to_ntp(int64_t unix_ns);
int64_t airplay2_ntp_to_ns(uint64_t ntp);

// --- RTSP / DMAP / bplist00 AirPlay 2 control framing ---
struct ap2_rtsp_response {
    int status;
    int cseq;
    char content_type[96];
    size_t header_len;
    size_t content_len;
};
size_t airplay2_rtsp_format(char *out, size_t cap, const char *method, const char *uri,
                            int cseq, const char *dacp_id, const char *active_remote,
                            const char *content_type, const uint8_t *body, size_t body_len,
                            const char *extra_headers);
bool airplay2_rtsp_parse_response(const uint8_t *buf, size_t len, struct ap2_rtsp_response *out);
float airplay2_volume_linear_to_db(double linear_0_to_1);
size_t airplay2_format_volume_request(char *out, size_t cap, const char *uri, int cseq,
                                      float volume_db);
size_t airplay2_dmap_now_playing(const struct ap2_now_playing *np, uint8_t *out, size_t cap);
size_t airplay2_bplist_now_playing(const struct ap2_now_playing *np, uint8_t *out, size_t cap);
size_t airplay2_bplist_setup(enum ap2_timing_mode timing, enum ap2_codec codec,
                             const uint8_t shk[32], uint64_t stream_conn_id,
                             uint8_t *out, size_t cap);
size_t airplay2_format_dmap_request(char *out, size_t cap, const char *uri, int cseq,
                                    uint32_t rtp_time, const struct ap2_now_playing *np);
size_t airplay2_format_artwork_request(char *out, size_t cap, const char *uri, int cseq,
                                       uint32_t rtp_time, const uint8_t *jpeg, size_t jpeg_len);

// --- PCM / ALAC-uncompressed RTP packetizer & buffer telemetry ---
enum { AP2_SAMPLES_PER_PACKET = 352, AP2_SAMPLE_RATE = 44100, AP2_CHANNELS = 2 };
struct ap2_packetizer {
    enum ap2_codec codec;
    uint16_t seq;
    uint32_t rtp_timestamp;
    uint32_t ssrc;
    uint8_t audio_key[32];
    bool encrypted;
    bool first_packet;
    int16_t *ring;
    uint32_t ring_cap_frames;
    uint32_t ring_read;
    uint32_t ring_write;
    uint32_t ring_count;
    struct ap2_stats stats;
};
bool airplay2_packetizer_init(struct ap2_packetizer *pk, enum ap2_codec codec,
                              uint32_t ring_ms, uint32_t lead_ms, uint32_t headroom_ms,
                              uint32_t ssrc, const uint8_t audio_key_opt[32]);
void airplay2_packetizer_free(struct ap2_packetizer *pk);
uint32_t airplay2_packetizer_write_pcm(struct ap2_packetizer *pk, const int16_t *interleaved_stereo,
                                       uint32_t frames);
void airplay2_packetizer_flush(struct ap2_packetizer *pk);
size_t airplay2_packetizer_next_rtp(struct ap2_packetizer *pk, uint8_t *out, size_t out_cap);

// --- Pear app lifecycle & UI integration ---
bool airplay2_scan(struct app *a);
int airplay2_count(const struct app *a);
const struct ap2_device *airplay2_device(const struct app *a, int index);
bool airplay2_pair_begin(struct app *a, int device_index);
bool airplay2_pair_finish(struct app *a, const char *pin);
void airplay2_pair_abort(struct app *a);
bool airplay2_pairing(const struct app *a);
bool airplay2_connect(struct app *a, int device_index, enum ap2_timing_mode timing);
bool airplay2_connect_address(struct app *a, const char *address, enum ap2_timing_mode timing);
void airplay2_disconnect(struct app *a);
bool airplay2_busy(const struct app *a);
bool airplay2_live(const struct app *a);
const char *airplay2_status(const struct app *a);
enum ap2_timing_mode airplay2_timing_pref(const struct app *a);
void airplay2_set_timing_pref(struct app *a, enum ap2_timing_mode mode);
void airplay2_update_playback(struct app *a);
bool airplay2_set_volume_db(struct app *a, float volume_db);
bool airplay2_flush_pcm(struct app *a);
bool airplay2_get_stats(const struct app *a, struct ap2_stats *out);
bool airplay2_get_timing(const struct app *a, struct ap2_timing_info *out);
void airplay2_status_summary(const struct app *a, char *buf, size_t cap);
bool airplay2_event(struct app *a, uint64_t tag, int result, bool more);
void airplay2_close(struct app *a);

#endif
