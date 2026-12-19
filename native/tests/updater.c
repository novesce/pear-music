// SPDX-License-Identifier: GPL-3.0-only
#include "updater.h"
#include "app.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void) {
    // 1. Version comparison (semver, prerelease, git-rev, nightly dates).
    assert(updater_compare_versions("1.2.3", "1.2.3") == 0);
    assert(updater_compare_versions("v1.2.3", "1.2.3") == 0);
    assert(updater_compare_versions("1.2.4", "1.2.3") > 0);
    assert(updater_compare_versions("1.2.3", "1.2.4") < 0);
    assert(updater_compare_versions("2.0.0", "1.9.99") > 0);
    assert(updater_compare_versions("1.2.3", "1.2.3-rc1") > 0);
    assert(updater_compare_versions("1.2.3-rc1", "1.2.3") < 0);
    assert(updater_compare_versions("0.1.0-r45.g1234abc", "0.1.0-r44.g9999fff") > 0);
    assert(updater_compare_versions("nightly-20261219", "nightly-20261218") > 0);
    assert(updater_compare_versions("nightly-20261218", "nightly-20261219") < 0);

    // 2. URL allowlist checks (HTTPS + GitHub only).
    assert(updater_url_allowed("https://github.com/novesce/pear-music/releases/download/v1.0.0/pear.tar.gz"));
    assert(updater_url_allowed("https://objects.githubusercontent.com/github-production-release-asset/foo"));
    assert(updater_url_allowed("https://api.github.com/repos/novesce/pear-music/releases"));
    assert(!updater_url_allowed("http://github.com/novesce/pear-music/releases/download/v1.0.0/pear.tar.gz"));
    assert(!updater_url_allowed("https://evil.example.com/pear.tar.gz"));
    assert(!updater_url_allowed("file:///etc/passwd"));

    // 3. GitHub Releases JSON parsing & channel selection.
    const char *releases_json =
        "["
        "  {\"tag_name\":\"v9.9.9\",\"draft\":true,\"prerelease\":false,\"published_at\":\"2026-12-20T00:00:00Z\","
        "   \"assets\":["
        "     {\"name\":\"pear-music-9.9.9-x86_64.tar.gz\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v9.9.9/pear-music-9.9.9-x86_64.tar.gz\"},"
        "     {\"name\":\"SHA256SUMS\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v9.9.9/SHA256SUMS\"}"
        "   ]},"
        "  {\"tag_name\":\"v1.3.0-nightly.20261219\",\"draft\":false,\"prerelease\":true,\"published_at\":\"2026-12-19T12:00:00Z\","
        "   \"assets\":["
        "     {\"name\":\"pear-music-1.3.0-nightly-x86_64.tar.gz\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v1.3.0-nightly/pear-music-1.3.0-nightly-x86_64.tar.gz\"},"
        "     {\"name\":\"pear-music-1.3.0-nightly-aarch64.tar.gz\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v1.3.0-nightly/pear-music-1.3.0-nightly-aarch64.tar.gz\"},"
        "     {\"name\":\"SHA256SUMS\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v1.3.0-nightly/SHA256SUMS\"}"
        "   ]},"
        "  {\"tag_name\":\"v1.2.0\",\"draft\":false,\"prerelease\":false,\"published_at\":\"2026-12-10T10:00:00Z\","
        "   \"assets\":["
        "     {\"name\":\"pear-music-1.2.0-x86_64.tar.gz\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v1.2.0/pear-music-1.2.0-x86_64.tar.gz\"},"
        "     {\"name\":\"SHA256SUMS\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v1.2.0/SHA256SUMS\"}"
        "   ]},"
        "  {\"tag_name\":\"v1.1.0\",\"draft\":false,\"prerelease\":false,\"published_at\":\"2026-11-01T10:00:00Z\","
        "   \"assets\":["
        "     {\"name\":\"pear-music-1.1.0-x86_64.tar.gz\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v1.1.0/pear-music-1.1.0-x86_64.tar.gz\"},"
        "     {\"name\":\"SHA256SUMS\",\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v1.1.0/SHA256SUMS\"}"
        "   ]}"
        "]";

    struct updater_release rel;
    // Stable channel ignores drafts & prereleases and picks v1.2.0.
    assert(updater_parse_releases_json(releases_json, strlen(releases_json), UPDATER_STABLE, "x86_64", &rel));
    assert(rel.valid && !rel.prerelease);
    assert(!strcmp(rel.tag, "v1.2.0") && !strcmp(rel.version, "1.2.0"));
    assert(!strcmp(rel.asset_name, "pear-music-1.2.0-x86_64.tar.gz"));
    assert(strstr(rel.sums_url, "SHA256SUMS"));

    // Nightly channel picks v1.3.0-nightly.20261219 and matches aarch64 asset.
    assert(updater_parse_releases_json(releases_json, strlen(releases_json), UPDATER_NIGHTLY, "aarch64", &rel));
    assert(rel.valid && rel.prerelease);
    assert(!strcmp(rel.version, "1.3.0-nightly.20261219"));
    assert(!strcmp(rel.asset_name, "pear-music-1.3.0-nightly-aarch64.tar.gz"));

    // Release without SHA256SUMS is rejected.
    const char *no_sums =
        "[{\"tag_name\":\"v2.0.0\",\"draft\":false,\"prerelease\":false,"
        "\"assets\":[{\"name\":\"pear-2.0.0-x86_64.tar.gz\","
        "\"browser_download_url\":\"https://github.com/novesce/pear-music/releases/download/v2.0.0/pear-2.0.0-x86_64.tar.gz\"}]}]";
    assert(!updater_parse_releases_json(no_sums, strlen(no_sums), UPDATER_STABLE, "x86_64", &rel));

    // 4. SHA256SUMS parsing & conflict detection.
    const unsigned char payload[] = "pear-music-release-binary-payload-v1.2.0\n";
    char expected_hex[65];
    assert(updater_sha256_bytes(payload, sizeof payload - 1, expected_hex));
    assert(strlen(expected_hex) == 64);

    char sums_text[512];
    snprintf(sums_text, sizeof sums_text,
             "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  other.tar.gz\n"
             "%s *./pear-music-1.2.0-x86_64.tar.gz\n",
             expected_hex);
    char parsed_hex[65];
    assert(updater_parse_sha256sums(sums_text, "pear-music-1.2.0-x86_64.tar.gz", parsed_hex));
    assert(!strcmp(parsed_hex, expected_hex));
    assert(!updater_parse_sha256sums(sums_text, "missing.tar.gz", parsed_hex));

    // Conflicting duplicate entry in SHA256SUMS must fail closed.
    char conflict_sums[512];
    snprintf(conflict_sums, sizeof conflict_sums,
             "%s  pear-music-1.2.0-x86_64.tar.gz\n"
             "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb  pear-music-1.2.0-x86_64.tar.gz\n",
             expected_hex);
    assert(!updater_parse_sha256sums(conflict_sums, "pear-music-1.2.0-x86_64.tar.gz", parsed_hex));

    // 5. Atomic staging, SHA-256 verification, downgrade & tamper rejection.
    char tmpdir[] = "/tmp/pear-updater-XXXXXX";
    assert(mkdtemp(tmpdir));
    char staged[PATH_MAX];

    // Valid upgrade + matching SHA-256 succeeds and creates 0600 file.
    assert(updater_stage_atomic(tmpdir, "pear-music-1.2.0-x86_64.tar.gz",
                                payload, sizeof payload - 1, expected_hex,
                                "0.1.0", "1.2.0", staged, sizeof staged));
    struct stat st;
    assert(lstat(staged, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
    assert(updater_verify_staged(staged, expected_hex, "0.1.0", "1.2.0"));

    // Downgrade or equal version rejected.
    assert(!updater_verify_staged(staged, expected_hex, "1.2.0", "1.2.0"));
    assert(!updater_verify_staged(staged, expected_hex, "1.5.0", "1.2.0"));
    assert(!updater_stage_atomic(tmpdir, "pear-music-1.0.0-x86_64.tar.gz",
                                 payload, sizeof payload - 1, expected_hex,
                                 "1.2.0", "1.0.0", staged, sizeof staged));

    // Tampered payload rejected before rename.
    unsigned char tampered[sizeof payload];
    memcpy(tampered, payload, sizeof payload);
    tampered[0] ^= 0xff;
    assert(!updater_stage_atomic(tmpdir, "pear-music-1.3.0-x86_64.tar.gz",
                                 tampered, sizeof payload - 1, expected_hex,
                                 "0.1.0", "1.3.0", staged, sizeof staged));

    // Path traversal asset name rejected.
    assert(!updater_stage_atomic(tmpdir, "../escape.tar.gz",
                                 payload, sizeof payload - 1, expected_hex,
                                 "0.1.0", "1.3.0", staged, sizeof staged));

    // Cleanup.
    char rmpath[PATH_MAX];
    snprintf(rmpath, sizeof rmpath, "%s/pear-music-1.2.0-x86_64.tar.gz", tmpdir);
    assert(unlink(rmpath) == 0 && rmdir(tmpdir) == 0);

    puts("updater: ok");
    return 0;
}
