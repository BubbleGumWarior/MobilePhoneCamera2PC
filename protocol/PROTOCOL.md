# BubbleLink wire protocol — v2

The PC listens on **TCP 47800**; the phone connects. One connection carries both control
messages and video, inside **TLS 1.2/1.3 with mutual certificate pinning**.

Both sides set `TCP_NODELAY`.

## Identity, pairing and trust

* Each side has a long-lived self-signed certificate (ECDSA P-256):
  * PC: generated on first run, stored DPAPI-protected in `%LOCALAPPDATA%\BubbleLink\identity.pfx`.
  * Phone: key pair generated inside the Android Keystore (never leaves the device).
* A side's **fingerprint** is the SHA-256 of its certificate (DER), as lowercase hex.
  The PC's **server id** is the first 16 hex characters of its fingerprint.
* **Pairing** (once per phone): the PC shows a QR code

  ```
  bubblelink://pair?v=2&n=<pc name>&id=<server id>&fp=<pc fingerprint>&h=<ip>[,<ip>…]&p=<port>&t=<pairing code>
  ```

  (query values URL-encoded). The pairing code is random, single use and expires after 10 minutes.
  The phone connects, **pins `fp`** for the TLS handshake, then sends `PAIR` with the code. On
  success the PC stores the phone's certificate fingerprint as a paired device.
* **Later connections:** the phone pins the stored PC fingerprint; the PC only accepts phones whose
  client-certificate fingerprint is in its paired list. TLS validation ignores CAs and names —
  only the pinned fingerprints matter.

## Same-network rules

* PC drops a connection unless the peer is loopback, or a private address (RFC 1918 / link-local)
  inside the subnet of one of the PC's own interfaces.
* Phone only connects over Wi-Fi/Ethernet, binds the socket to that network (never mobile data),
  and only to a private address inside its own subnet.
* Windows Firewall rule: Private profile only (later: remote address `LocalSubnet`).

## Discovery

The PC registers an mDNS / DNS-SD service:

| Field    | Value |
|----------|-------|
| type     | `_bubblelink._tcp.local` |
| instance | PC name |
| port     | 47800 |
| TXT      | `id=<server id>`, `v=2` |

The phone browses for `_bubblelink._tcp`, resolves instances, and connects to the one whose `id`
matches its paired PC. If nothing is found within a few seconds it falls back to the last address
that worked (or the ones from the QR code).

## Framing

Every message:

| Field   | Type      | Notes                                  |
|---------|-----------|----------------------------------------|
| type    | `u8`      | see table below                        |
| length  | `u32` LE  | payload length in bytes, max 8 MiB     |
| payload | bytes     |                                        |

All integers are little-endian. A receiver that sees an unknown `type` skips the payload.
A length above 8 MiB is a protocol error: close the connection.

## Messages

| Type | Name           | Direction  | Payload |
|------|----------------|------------|---------|
| 0x01 | `HELLO`        | both       | `u16 version` (=2), then UTF-8 device name |
| 0x02 | `PAIR`         | phone → PC | UTF-8 pairing code (from the QR) |
| 0x03 | `AUTH_RESULT`  | PC → phone | `u8 code`, then UTF-8 PC name. Codes: 0 accepted, 1 not paired, 2 bad or expired pairing code, 3 unsupported version, 4 PC full (4 phones already streaming) |
| 0x04 | `CAPABILITIES` | PC → phone | right after acceptance: `u8 codecs` (bit 0 H.264, bit 1 HEVC), `u16 maxWidth`, `u16 maxHeight`, `u16 maxFps` |
| 0x10 | `CODEC_CONFIG` | phone → PC | `u8 codec` (1 = H.264, 2 = HEVC), `u16 width`, `u16 height`, `u16 fps`, then Annex-B parameter sets (SPS+PPS, or VPS+SPS+PPS) |
| 0x11 | `VIDEO`        | phone → PC | `i64 captureTimeUs` (phone clock), `u8 flags` (bit 0 = keyframe), then one Annex-B access unit |
| 0x12 | `ORIENTATION`  | phone → PC | `u16 rotation` (degrees clockwise the PC must rotate frames: 0/90/180/270), `u8 flags` (bit 0 = mirror horizontally after rotating). Sent after `CODEC_CONFIG` and whenever it changes; default 0/0 |
| 0x40 | `STATS`        | phone → PC | once a second: `u16 encoderLatencyMs` (camera timestamp → encoded, average), `i16 batteryTempDeciC`, `u8 batteryPercent`, `u8 thermalStatus` (Android `PowerManager.THERMAL_STATUS_*`), `u32 bitrate` (current target, bit/s), `u16 droppedFrames` (last second) |
| 0x13 | `MODES`        | phone → PC | modes the phone can stream: `u8 count`, then per mode `u16 width`, `u16 height`, `u8 fps`, `u8 flags` (bit 0 HEVC, bit 1 high-speed session); then `u8 current` index (255 = none). Sent after each camera (re)start |
| 0x20 | `KEYFRAME_REQ` | PC → phone | empty |
| 0x21 | `SET_MODE`     | PC → phone | `u16 height`, `u8 fps`: the user picked a mode in the PC app; the phone switches to the nearest it supports and re-sends `MODES` |
| 0x30 | `PING`         | both       | `i64 senderTimeUs` |
| 0x31 | `PONG`         | both       | `i64 echoedTimeUs` (from the PING), `i64 responderTimeUs` |

## Multiple phones

Up to **4 phones** may stream at once. A phone that connects again (e.g. after a Wi-Fi hiccup)
replaces its own older connection; a fifth phone gets `AUTH_RESULT` 4. The PC shows one phone
full screen and 2–4 phones as a split screen (side by side / two-over-one / 2x2) in connection
order. Nothing changes on the wire for this.

## Session flow

1. Phone connects; TLS handshake with both certificates.
2. Phone sends `HELLO`, followed by `PAIR` if it is pairing. PC answers `HELLO`.
3. PC sends `AUTH_RESULT`, then `CAPABILITIES`. Anything but 0 is followed by the PC closing
   the connection. The phone picks its codec from `CAPABILITIES` (H.264 up to 1080p60, HEVC
   above that when both sides support it).
   An unpaired phone that doesn't send a valid `PAIR` within 15 s is dropped.
4. After acceptance only: phone sends `CODEC_CONFIG` (again whenever the encoder restarts) and
   streams `VIDEO`; the first frame after `CODEC_CONFIG` is a keyframe. Video before acceptance
   is a protocol error.
5. PC sends `KEYFRAME_REQ` when it cannot decode. The phone also forces a keyframe itself after
   it had to drop frames.
6. PC sends `PING` about once a second; the phone answers `PONG` once it knows which clock its
   frame timestamps use (until then pings go unanswered).

## Clock sync and latency

The phone stamps each frame with the camera timestamp, on the same clock it uses for
`PONG.responderTimeUs`. From a ping sent at PC time `t1`, answered at phone time `t2` and
received at PC time `t3`:

```
rtt    = t3 - t1
offset = t2 - (t1 + t3) / 2        // phone clock minus PC clock
```

The PC keeps the offset from the lowest-RTT ping of the last ~10. A frame's latency at any point
on the PC is `pcNow - (captureTimeUs - offset)`.

Android gotcha: camera/encoder timestamps are on CLOCK_BOOTTIME or CLOCK_MONOTONIC (they differ by
the time the phone has slept) and devices misreport which, so the phone decides from the first frame.

## Backpressure

The phone never queues more than a few frames. When its send queue is full it drops frames until
the next keyframe and asks the encoder for one immediately, so the stream recovers instead of
building delay.
