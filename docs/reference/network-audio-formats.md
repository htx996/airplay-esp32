# Network audio format development profile

The ESP32-S3 three-protocol profile uses 32-bit I2S slots and stereo Q31 PCM
for DLNA and MiPlay. WAV accepts integer 16/24/32-bit mono/stereo; compressed
streams use the codec-reported sample format. Automatic mode follows the
decoded rate and precision. Fixed rate uses the existing bandlimited sinc
resampler in the network producer, not the AirPlay PTP scheduler. Output
precision is rounded after software EQ and volume. A 32-bit slot or upsample
does not restore missing source information. AirPlay keeps its original
decoder and native rate; manual settings apply only to DLNA/MiPlay and take
effect on the next session. Actual I2S rate and network input/target format
are exposed in /api/status. Settings persist via /api/network-inputs.
176.4/192 kHz and high-complexity EQ are experimental; physical timing,
clock-lock, memory headroom, playback and six-way handover require bench
validation. No claim of bit-perfect playback with DSP, gain or resampling.
