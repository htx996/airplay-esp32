# Three-protocol acceptance checklist

This is an experimental firmware, not a DLNA or Xiaomi certified product.
Keep the stable main branch unchanged until the following target tests pass.

## Automated on each development push

- PCM FIFO ownership and stale-token rejection.
- WAV parser, codec sniffing, SSDP UUID/search/alive/byebye formatting.
- GENA callback and timeout validation.
- MiPlay control header, RTP/TS and CRC.
- ESP-IDF v6.1 ESP32-S3 firmware and merged binary build.
- At firmware startup: MiPlay PSA known-answer self-test (MD5, HMAC-SHA1,
  HMAC-SHA256, AES-CBC chain and damaged record rejection).

## On the physical board

1. Boot the development binary on the correct 16 MB ESP32-S3 with PSRAM.
   Preserve the existing GPIO configuration. Lower speaker volume before tests.
2. Confirm AirPlay 2 remains visible, pair in Apple Home, play ALAC/AAC,
   verify metadata/artwork, volume and multiroom synchronization against main.
3. Run `python3 tests/hardware/dlna_smoke.py DEVICE_IP --allow-playback` from a
   computer on the same trusted LAN. It tests XML descriptions, GENA initial
   notification, playback, pause/resume, replacement URI, rendered position,
   stop and subscription renewal. The quiet tone must also be audible.
4. Use CastFabric's MiPlaySourceSimulator against DEVICE_IP:8899 or actual
   Xiaomi system audio casting. Verify modern Safety and legacy controls,
   first-audio notification, reverse WFD, audible PCM, pause/reconnect.
5. Exercise every directed source switch: AirPlay→DLNA, DLNA→AirPlay,
   AirPlay→MiPlay, MiPlay→AirPlay, DLNA→MiPlay, MiPlay→DLNA. Repeat at least
   30 times. One writer only; no noise, old metadata, or stale playback.
6. Repeat with 2 mobile devices, idle TCP probes, Wi-Fi restart, DHCP change,
   low signal and long pauses. Test 8–24 hours continuous playback.
7. Inspect `/api/status` → `network_audio`: owner, buffered frames, sample rate,
   rendered frames, underruns, claims/rejections, free internal heap/PSRAM.
   Compare at baseline and after every stress loop. A build result alone
   does not establish protocol interoperability or memory stability.
8. Verify NVS input enable/disable, GPIO, EQ, existing WebUI, OTA, and Apple
   Home pairing survive upgrade/reboot. Test a normal nonexperimental build too.

## Known scope limitations

- Experimental profile targets Wi-Fi ESP32-S3 I2S; Sendspin and USB input
  remain disabled in this profile, with normal board profiles unchanged.
- DLNA accepts local literal IPv4 HTTP media URLs, 44.1/48 kHz stereo/mono,
  WAV, MP3, FLAC, ADTS AAC. HTTPS, DNS media hosts, full seek, high-resolution
  rate matrix, album-art and complete UPnP service coverage are not established.
- GENA has four subscriptions and single same-peer callback URLs. This is
  intentional to limit embedded socket use and cross-host callback abuse.
- MiPlay mDNS discovery and reverse WFD are implemented from the MIT reference,
  but legacy UDP discovery, vendor-specific encrypted media, exact multiroom
  synchronization, and HyperOS model compatibility require further evidence.
- No release without actual board/phone tests and clean CI gates.
