# AirPlay 2 + MiPlay + DLNA development

Status: initial infrastructure only. Neither new protocol is advertised or
started yet. Existing AirPlay, HomeKit, Sendspin, Bluetooth, USB, OTA, EQ,
Wi-Fi configuration and board definitions are retained.

## Architecture

- Preserve the existing output engine and DAC initialization. Reuse
  audio_output_set_source and audio_output_set_source_rate for a network
  renderer; do not create another I2S channel.
- Separate discovery/listening from playback ownership. A successful stream
  start, not discovery, may acquire the output. Serialize transitions in a
  control task. Stop the previous producer, flush its PCM and stale metadata,
  configure the sample rate and resume playback. Keep USB/Bluetooth and
  AirPlay/Sendspin handover behavior intact. Initial policy: refuse a new
  network stream until the active owner has stopped; add preemption only
  after the callbacks have been integrated and tested.
- network_pcm is a bounded, caller-serialized, stereo int16 FIFO with session
  tokens for the two new inputs. It is not a global DAC arbiter. Tokens
  prevent a late disconnect or data callback from an old session touching a
  subsequent session. Allocate buffers in PSRAM when supported. Never block
  the playback task on network reads.
- Emit playback_events for the owning source and route transport commands
  only to that source. Existing enum values are preserved.

## Candidate sources and license gates

- MYHealer/miplay-mini-amp: AGPL-3.0 plus README non-commercial/research
  statements. The current GPL-3.0-or-later firmware includes an Espressif
  binary-component exception. Review permission, provenance and combined
  distribution obligations before incorporating any MiPlay implementation.
  Its callback API includes PCM, lifecycle, metadata and volume.
- MYHealer/dlna-esp32: no repository-level license was identified; do not
  copy its code without permission.
- imalexgao/esp32-s3-airplay-dlna-receiver: repository LICENSE restricts
  commercial use. Do not copy it into the GPL branch. Implement DLNA using
  public UPnP specifications and licensed existing decoder APIs.
- No external protocol source code is incorporated in this initial commit.

## Acceptance gates

1. DLNA: SSDP discovery, device/service descriptions, AVTransport,
   RenderingControl, ConnectionManager; bounded HTTP media reader,
   format detection, decoding, pause/stop/seek as supported, DIDL metadata.
2. MiPlay: discovery, control, session and media decoding, transport and
   metadata; test device compatibility on real Xiaomi phones.
3. Lifecycle: repeat start/stop, network loss/reconnect, stale callbacks,
   source switch, sample-rate switch; no second DAC or I2S instance.
4. UI: actual active protocol, enable settings and playback metadata. Never
   display either protocol as available before its service starts.
5. ESP32-S3 test build, OTA partition fit and internal/PSRAM low-water marks.
   Test Apple Home pairing, AirPlay realtime/buffered sync, EQ, OTA,
   existing inputs and at least one hour of playback per new protocol.
   Build success is not equivalent to hardware verification.

Host FIFO test: python3 tests/network_pcm/run.py

## Development build

The branch adds bounded RIFF/WAVE PCM parsing and SSDP M-SEARCH/response primitives. Neither runs a network listener yet; no DLNA device is advertised until the transport and playback ownership are connected. Host tests: `python3 tests/network_protocol/run.py`. The branch-only workflow compiles the generic ESP32-S3 image independently of the existing repository-wide format gate. It does not publish a release; the ordinary PR checks still apply.

## Experimental WAV service

The opt-in `config/sdkconfig.defaults.dlna-dev` overlay enables a Wi-Fi-only prototype on port 8080 with SSDP search replies, limited SOAP transport/volume actions, HTTP WAV playback from private IPv4 hosts, and non-preemptive RTSP output ownership. It disables Sendspin and USB input for this test profile only; normal configurations stay unchanged. This is not a complete UPnP DMR: SCPD argument/state declarations, subscriptions, notifications, seek, metadata, other codecs, automatic takeover, and hardware testing remain outstanding. MiPlay is not yet integrated. Do not distribute this build as a complete three-protocol receiver.

## Compressed media

The experimental DLNA service now detects WAV, MP3, native FLAC and ADTS AAC from media bytes. Compressed streams use Espressif's existing Audio Codec simple decoder with bounded PSRAM buffers and the same PCM queue. Output accepts 44.1/48 kHz mono/stereo, converts PCM to 16-bit, and rejects unsupported formats/rates. Actual decoder playback and interoperability still require device tests. CastFabric (https://github.com/DjangoAILab/CastFabric, MIT) is a candidate reference for MiPlay; its legacy and Safety paths need a native port rather than its Python/FFmpeg runtime. No MiPlay code copied in this commit.

## Shared experimental output

DLNA now claims the common network_output sink. The sink accepts only one DLNA or MiPlay source and retains the existing I2S/EQ path. An incoming AirPlay audio claim requests network cancellation and waits up to three seconds before refusing the claim; the network task releases ownership only after detaching its renderer. This is AirPlay-priority arbitration, not arbitrary all-source preemption. The experiment still excludes Sendspin and USB input; those remain unchanged in normal profiles.

## MiPlay protocol implementation

The bounded control header, RTP/TS packet validation, CRC, legacy hash/HMAC utilities and SafetyData AES-CBC envelope implementation follow the MIT-licensed CastFabric wire reference. License text: `licenses/CastFabric-MIT.txt`. The protocol engine is experimental: this commit does not start or advertise a MiPlay receiver. SafetyData is protocol interoperability, not a replacement for trusted-LAN isolation.

## Native MiPlay runtime prototype

The experimental overlay starts an additional TCP 8899 control listener and `_mi-connect._udp` announcement on the Wi-Fi interface. It implements the legacy challenge, SafetyInfo/SafetyAuth exchanges, bounded SafetyData controls, reverse three-connection WFD handshake, RTP MPEG-TS validation, AAC decoding via Espressif, metadata/volume/pause/resume, and shared PCM output. Reverse connections are restricted to the actual private IPv4 control peer. It has not been tested with a real MiPlay sender. Legacy UDP 5355 and Lyra discovery, vendor-specific encrypted media modes, multiroom timing, and compatibility across HyperOS versions are not established. MiPlay and DLNA refuse concurrent network claims; AirPlay may request takeover. Never expose these experimental services to the public Internet.

## Protocol selection and takeover

The experimental WebUI exposes separate NVS-backed DLNA and MiPlay settings, applied on restart. The shared status shell labels both inputs. A new network playback claim requests the previous network source to cancel, or uses the existing AirPlay RTSP client teardown path before claiming output. AirPlay likewise cancels a network source before taking the audio path. All waits are bounded; a timeout refuses the new source instead of mixing two writers. Buttons provide local pause/volume control; protocol-specific remote skip and remote pause synchronization are not established. Normal board profiles are unchanged.

## ESP-IDF v6.1 crypto compatibility

MiPlay uses PSA hash, HMAC and multipart AES-CBC instead of removed Mbed TLS legacy headers. CBC carries the last ciphertext block between records and retains zero padding and CRC behavior. The Base64 announcement uses the existing firmware encoder. No crypto or compiler warning checks are disabled. Hardware interoperability must still be verified.

## Coexistence audit: lifecycle and control

Reference designs: Squeezelite-ESP32 (single renderer ownership), gmrender-resurrect (UPnP transport and eventing), CastFabric (MiPlay legacy/Safety/WFD), and Espressif esp_audio_codec. Changes: DLNA replacement URI now cancels the previous track without holding the worker's cleanup mutex; Play is idempotent and transport queries use the shared pause state. Live MiPlay continues consuming and discarding PCM while paused, clears queued stale audio on pause/resume, and accepts source-version negotiation after legacy authentication. RTSP header reads have one message deadline instead of one deadline per byte. Network PCM re-buffers after underflow. These changes require target testing. No claim of DLNA certification or vendor compatibility is made.

SSDP now includes the UUID search target, `ssdp:alive` on startup/refresh and best-effort `ssdp:byebye` on interface departure. Announcements are multicast on the Wi-Fi interface; M-SEARCH responses are restricted to private IPv4 peers. UUID matching and notification formatting are covered by host tests.

GENA: AVTransport/RenderingControl/ConnectionManager have separate subscription endpoints. Four bounded subscriptions support renewal, unsubscribe, expiry, sequence numbers and state-change delivery. Callbacks are restricted to the subscribing private IPv4 peer and redirects are disabled. A low-priority task polls state and sends initial/changed notifications without blocking the audio or SOAP handlers. AVTransport and RenderingControl use LastChange; ConnectionManager publishes protocol/connection state. Callback and timeout parsers have host tests. This is a constrained LAN implementation (single callback URL and no IPv6), not UPnP certification.

MiPlay compatibility: CastFabric's modern Safety test opens `mirrorMode=1`, while legacy audio uses `mirrorMode=2`; both are now accepted after the appropriate authentication. Up to three control connections can authenticate concurrently, but a media-slot mutex limits actual MiPlay playback to one session through teardown. Idle connection probes no longer monopolize the listener. This is a bounded compatibility improvement, not real-device certification. DLNA SOAP is restricted to private IPv4 peers and initial GENA NOTIFY is armed only after sending the subscription response.

## Diagnostics and acceptance

MiPlay performs a target-side PSA known-answer self-test before advertisement. The values were independently generated using Python hashlib/HMAC and OpenSSL AES-CBC. The Web status endpoint exposes bounded network PCM diagnostics and heap readings; see [Three-protocol acceptance checklist](multi-protocol-validation.md) for the opt-in real-board DLNA/GENA smoke script and the six-direction takeover matrix. The smoke script is syntax-checked in CI, not executed against hardware in CI.
