# Apple Home integration status

This worktree contains the AirPlay 2 Apple Home integration tested on an
ESP32-S3 N16R8 receiver. The user authorized an application-only OTA to
`192.168.2.129` on 2026-12-13. After the final OTA, the user confirmed that
AirPlay audio played and the Apple Home card showed track information and
controlled playback. This verifies that device and iPhone path; it is not a
claim of compatibility with every board or AirPlay controller.

## Implemented in the firmware source

- Stable accessory identity from the existing Ed25519 key, shared by Bonjour,
  `/info`, `/configure`, Pair Setup and Pair Verify.
- Home pairing records in NVS (`airplay/hk_pairs`) with a verified first admin,
  admin-only management, and removal/reset handling. Existing open AirPlay
  access (`acl=0`) is retained.
- AirPlaySpeaker model advertisement, Home pairing status flag, and group TXT
  updates. Relay status bit 11 is deliberately absent.
- Separate RTSP connections for the audio owner and Home control sessions.
  A control-only SETUP does not replace the audio owner or change its decoder
  key. Event-port tasks close before their connection storage is freed.
- `/configure` and `/info` binary plist responses, including UTF-8 device
  names and a bounded parser for nested Boolean fields.

The Web device settings now offer six AirPlay 2 model identifiers. The choice
is validated against a fixed allowlist, stored in NVS as `ap_model`, and takes
effect only after a reboot so Bonjour, RTSP and `/info` stay consistent. The
default remains `AirPlaySpeaker1,1`; AirPlay 1 mode keeps its separate classic
AirPort identity. The user reports that the generic speaker and AirPort
choices can be added to Apple Home, while the first and second-generation
HomePod choices cannot. HomePod mini and Apple TV 4K remain unverified. The
new selectable-model firmware and matching Web image have been built and
tested locally but have not been OTA-installed on the receiver.

## Remaining protocol scope

The event port currently accepts a peer and consumes its bytes but does not
decrypt, parse, or relay MediaRemote messages. The receiver does not implement
the MRP relay between a Home controller and the active AirPlay source. The
source [Shairport Sync discussion #2181](https://github.com/mikebrady/shairport-sync/discussions/2181)
reports an uppercase `psi` fix **on a build already configured with the MRP
relay**. It does not establish that `psi` alone provides Home artwork or
play/pause/volume control. The separate [remote-control discussion
#2262](https://github.com/mikebrady/shairport-sync/discussions/2262) describes
the audio event channel and a different remote-control-only protobuf channel.
Despite that missing relay, the user confirmed that the Apple Home card showed
track information and its play/pause control worked while an iPhone was
streaming. This verifies that specific path, not independent HomePod or Apple
TV playback and control.

On `192.168.2.129`, the OTA returned HTTP 200, the device rebooted into
`0.3.0-g6fb98f4-dirty`, kept its name and GPIO mapping, served the same Web
response bytes, published `_airplay._tcp` with uppercase `psi` and a stable
`pi`, and returned a valid Pair Setup M2 to a non-mutating M1 probe. It was
still online 85 seconds after boot. Apple Home enrollment was verified in the
later live attempt described below.
During a live Home add attempt on 2026-12-13, the iPhone completed transient
Pair Setup and opened a remote-only event port, then sent `GET /info` followed
by `RECORD`. The receiver incorrectly returned RTSP 455 for the remote-only
`RECORD`, and the client immediately disconnected. The receiver now returns
200 without claiming or starting audio. After the application-only OTA of
that fix, a controller completed `/pair-add` (stored as admin), `/pair-list`,
and `/configure`; Bonjour advertised `flags=0x404`. A later connection from
the same controller completed Pair Verify and enabled RTSP encryption. This
verifies that the pairing record was saved and usable during the live attempt.
The user confirmed that Apple Home added the speaker. The record was also
loaded again after a later application OTA reboot (`1 controller`).

The first post-enrollment audio attempt stalled because Pair Verify switched
the RTSP connection to encrypted mode *before* sending M4; M4 was therefore
encrypted although the client still expected plaintext. The 2026-12-13 fix
sends M4 in plaintext and enables encryption only after the response succeeds.
In a live iPhone test after OTA, Pair Verify proceeded to the audio session
SETUP, PTP locked, RTP decrypted with zero decrypt failures, the playout
buffer stayed near 248 blocks with no concealed holes, and the user confirmed
the speaker connected and produced sound. The user also confirmed track
information and effective play/pause control in Apple Home. A Home controller
connected while music played, but one event-port accept returned errno 23; the
audio session continued. ESP32-S3 builds now allow 24 rather than 16 sockets
to accommodate simultaneous audio and Home control connections; this was
built and sent by application-only OTA after the audio test. Longer playback
stability, removal and re-add, and HomePod-originated control remain unverified.
The user reconfirmed audio output and effective Apple Home controls after the
final 24-socket OTA.

## Build and revert

With ESP-IDF 6.1 selected, run `idf.py -B build-homekit-check build`. The
application image is `build-homekit-check/airplay2-receiver.bin`; the website
image is `build-homekit-check/storage.bin`. Use the board's actual partition
table and OTA mechanism before any installation. The application image was
sent to `192.168.2.129`; the website image was not.

The prior application firmware should remain in the other OTA slot, but this
has not been read back or rollback-tested. To revert source changes, use the
pre-work Git revision or a separate worktree; do not reset this worktree,
because it contains unrelated user changes. The previous application binary
was not captured before this OTA; do not assume the inactive slot's contents
until inspected. For subsequent tests, retain known-good application and
storage binaries before OTA. Pairings are stored in NVS and a firmware
rollback alone does not erase them.
