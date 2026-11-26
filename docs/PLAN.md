# BubbleLink — Android phone as a wireless Windows webcam (LAN only)

## Decisions (v1)

| Topic | Choice |
|---|---|
| Phone | Android only — Kotlin, CameraX, MediaCodec |
| PC | Windows 11 only (needs the `MFCreateVirtualCamera` API, build 22000+) |
| How Windows sees it | A real webcam ("BubbleLink") usable in Zoom, Teams, Discord, OBS, browsers, Camera app |
| Audio | Out of scope for v1 (video only) |
| Desktop language | C# / .NET 8 (WPF) + a small C++ DLL for the virtual camera source |
| Network | Same LAN only. No cloud, relay, STUN/TURN or internet dependency |

## Architecture

```
 ANDROID PHONE                                  WINDOWS 11 PC
┌───────────────────────────┐                 ┌──────────────────────────────────────────┐
│ CameraX (front/back)      │                 │ BubbleLink.Desktop (C#, tray app)           │
│   │ Surface               │                 │   Discovery (mDNS advertise)              │
│   ▼                       │   TLS 1.3/TCP   │   Connection server (TLS, pinned certs)   │
│ MediaCodec H.264 encoder ─┼────────────────►│   H.264 decode (Media Foundation, HW)     │
│   (HW, low-latency, CBR)  │  same subnet    │   Scale/convert → NV12 1080p30            │
│ Control channel ◄─────────┼─────────────────┤   Preview window + settings               │
│ Foreground service        │                 │        │ shared memory + event            │
│ Wi-Fi lock, wake lock     │                 │        ▼                                  │
└───────────────────────────┘                 │ vcam.dll (C++ IMFMediaSource)             │
                                              │   runs inside Windows Frame Server svc    │
                                              │        ▼                                  │
                                              │ Zoom / Teams / OBS / Browser / Camera app │
                                              └──────────────────────────────────────────┘
```

**Roles:** the PC is the server, the phone is the client. The PC advertises itself on the LAN; the phone
finds it and connects. This lets Windows Firewall enforce "local subnet only" on the inbound port.

## Components

### 1. Android app (`android/`)
- **Camera:** CameraX `Preview` use case rendering into the MediaCodec encoder's input `Surface`
  (zero-copy). Front/back switch, tap-to-focus, zoom, torch, exposure lock.
- **Encoder:** H.264 via `MediaCodec`, hardware only. Baseline/constrained-baseline profile (no B-frames),
  `KEY_LATENCY=0`, `KEY_PRIORITY=0` (realtime), CBR ~8 Mbps @ 1080p30, I-frame interval 2 s, on-demand
  keyframes when the PC asks.
- **Streaming:** `ForegroundService` of type `camera` (required on Android 14+; must be started while the
  app is visible). `WifiLock` (`WIFI_MODE_FULL_LOW_LATENCY`) + partial wake lock while streaming.
  Option to dim/black out the screen to save battery and heat.
- **Network safety:** only start if the active network is Wi-Fi/Ethernet; bind the socket to that network
  (`Network.bindSocket`) so traffic never goes over mobile data; refuse targets that are not private
  addresses in the phone's own subnet.
- **Backpressure:** if the send queue holds more than ~2 frames, drop non-key frames instead of building
  latency.
- **UI:** paired PCs list, Start/Stop, camera/resolution/fps/bitrate, live stats (fps, bitrate, battery
  temperature).

### 2. Desktop app (`desktop/BubbleLink.Desktop`, `desktop/BubbleLink.Core`)
- **Tray app** that starts with Windows; window shows preview, connection status, settings, paired phones.
- **Discovery:** advertise `_bubblelink._tcp.local` via mDNS (fallback: show IP:port in the QR / for manual
  entry, since some routers block mDNS).
- **Server:** TCP listener → `SslStream` (TLS 1.3) with a self-signed certificate generated on first run.
- **Decode:** Media Foundation H.264 decoder MFT (hardware DXVA, `CODECAPI_AVLowLatencyMode` on), via
  Vortice.MediaFoundation bindings. Fallback if interop gets painful: FFmpeg.AutoGen.
- **Frame output:** convert/scale to NV12 at the format the virtual camera advertises, write to a shared
  memory ring buffer, signal an event.
- **Placeholder:** when no phone is connected, push a "Waiting for phone…" frame so apps that already
  opened the camera don't error out.

### 3. Virtual camera source (`desktop/vcam`, C++)
- COM DLL implementing `IMFMediaSource` / `IMFMediaStream` (+ `IKsControl` stub), registered in HKLM.
- Desktop app calls `MFCreateVirtualCamera` (lifetime `System`, so the device persists across app restarts)
  pointing at the DLL's CLSID → "BubbleLink" appears as a camera.
- The DLL runs **inside the Frame Server service (Local Service account), not in our app**, so frames
  must cross a process/session boundary. Plan: the DLL (which has `SeCreateGlobalPrivilege`) creates a
  `Global\` shared-memory section + event with a DACL that lets the interactive user write; the desktop
  app opens it when it appears.
- Advertise NV12 1920×1080 @ 30 fps (v1). Later: also 1280×720 and tell the phone to match the format the
  consuming app picked.
- Reference: the open-source "VCamSample" (smourier) project shows the full Windows 11 virtual camera pattern.

### 4. Installer (`installer/`)
- Inno Setup (or WiX): installs app + vcam.dll, registers the COM server (admin once), adds firewall rule,
  adds startup entry.
- Firewall rule: inbound TCP on our port, **Profile = Private, RemoteAddress = LocalSubnet**.

## Same-network-only enforcement (defense in depth)
1. **Windows Firewall** rule scoped to `LocalSubnet` on the Private profile only (blocked on Public Wi-Fi).
2. **Desktop app** checks every incoming connection: the remote IP must be private (RFC 1918, link-local,
   IPv6 ULA/link-local) and inside the subnet of the interface it arrived on; otherwise drop.
3. **Phone** only connects over Wi-Fi/Ethernet, socket bound to that network, target in its own subnet.
4. **Discovery** uses mDNS, which is link-local by design and never leaves the LAN.
5. **No internet components** at all: no accounts, cloud, STUN/TURN, telemetry.
6. **Pairing + TLS** so another device on the same Wi-Fi can't connect or sniff the video.

## Pairing and security
- First run, the PC shows a **QR code**: `bubblelink://pair?host=<ip>&port=<port>&fp=<cert-sha256>&code=<one-time-token>`.
- Phone scans it, connects with TLS, pins the PC's certificate fingerprint, presents the one-time token, and
  the PC stores the phone's own certificate fingerprint. After that both sides pin each other (mutual TLS).
- Later sessions: phone finds the PC by mDNS (matching pinned fingerprint), connects — no QR needed.
- PC can revoke paired phones. One phone streaming at a time in v1.

## Wire protocol (inside TLS, one TCP connection)
Frame: `[type: u8][length: u32 LE][payload]`

| Type | Direction | Payload |
|---|---|---|
| `HELLO` | both | protocol version, device name, capabilities |
| `PAIR` / `PAIR_OK` | phone → PC / PC → phone | one-time token, phone cert fingerprint |
| `CONFIG` | PC → phone | requested resolution, fps, bitrate, camera, mirror |
| `CODEC_CONFIG` | phone → PC | SPS/PPS |
| `VIDEO` | phone → PC | pts (µs), keyframe flag, Annex-B NAL units |
| `KEYFRAME_REQ` | PC → phone | — (decoder error, new consumer, etc.) |
| `CONTROL` | PC → phone | torch, zoom, focus point, switch camera |
| `STATS` | both | fps, bitrate, queue depth, battery temp |
| `PING` / `PONG` | both | timestamp, for RTT and keep-alive |

Full spec goes in `protocol/PROTOCOL.md` and is the contract both sides test against. TCP is fine for v1
on a LAN; if Wi-Fi latency spikes are a problem, move video to UDP/RTP with keyframe-on-loss later.

**Latency target:** < 150 ms glass-to-glass at 1080p30 on 5 GHz Wi-Fi.

## Repository layout
```
android/                 Kotlin app (Gradle)
desktop/
  BubbleLink.sln
  BubbleLink.Desktop/      WPF tray app (UI, pairing, settings)
  BubbleLink.Core/         protocol, discovery, TLS server, decoder, shared-memory writer
  BubbleLink.Core.Tests/
  native/                C++: vcam/ (camera DLL), media/ (decoder + camera feed), host/ (vcamhost tool)
protocol/PROTOCOL.md     wire format spec
installer/               Inno Setup script
docs/PLAN.md             this file
```

## Milestones (riskiest first)
1. **Virtual camera spike** — vcam.dll generating a test pattern; "BubbleLink" shows in the Windows Camera
   app, a browser, Zoom/Teams/Discord and OBS. Settles the shared-memory/permissions question.
   *Done (2026-11-26):* frames from a normal user process reach apps through Frame Server at 30 fps via the
   `Global\` section the DLL creates. Windows lists the device as "BubbleLink (Windows Virtual Camera)".
   Tools: `desktop/native/build.ps1`, `install.ps1`, `vcamhost start|capture|selftest`.
2. **Raw pipeline** — Android: CameraX → H.264 → TCP to a hard-coded IP. PC: console/WPF app receives,
   decodes, shows in a window. Measure latency.
   *Done (2026-11-26):* Camera2 (not CameraX: it needs two outputs, preview + encoder) → MediaCodec
   H.264 → TCP 47800. PC decodes with the MS H.264 MFT in `BubbleLinkNative.dll` and previews in WPF.
   Samsung SM-S731B on Wi-Fi: 1080p, ~30 fps, ~8 Mbit/s, RTT 5–25 ms. Gotcha: encoder timestamps may be
   on CLOCK_MONOTONIC even when the camera reports REALTIME, so the phone picks the clock from the first frame.
   `BubbleLink.FakePhone` streams an .h264 file over the same protocol for PC-only testing.
3. **Bridge** — decoded frames → shared memory → vcam.dll. Phone video now appears as a webcam. Placeholder
   frame when disconnected.
   *Done (2026-11-26), built with milestone 2:* `pcn_camfeed_publish` letterbox-scales to 1080p and publishes.
   The desktop app now creates the camera itself (`pcn_vcam_create`, session lifetime), so it's listed in
   Discord/Zoom while the app runs. Verified visible and capturable via DirectShow as well as Media Foundation.
4. **Pairing, TLS and LAN enforcement** — QR pairing, mutual cert pinning, mDNS discovery, subnet checks,
   Wi-Fi-only binding on the phone.
   *Built (2026-11-26), PC side verified with FakePhone:* protocol v2 (see `protocol/PROTOCOL.md`), TLS 1.3,
   single-use 10-minute pairing codes, reused/wrong codes and wrong PC fingerprints rejected, mDNS via
   Windows `DnsServiceRegister` answering PTR/SRV/TXT/A. Phone: Keystore identity, Google code scanner,
   NsdManager discovery, socket bound to the Wi-Fi network.
   *Verified on the Samsung SM-S731B:* paired via QR, TLS 1.3, 1080p ~30 fps, 7.6 Mbit/s, RTT ~7 ms,
   capture→decoded latency median 113 ms (p90 120 ms) — first trustworthy latency figure.
5. **Controls and robustness** — camera switch, resolution/fps/bitrate, torch/zoom/focus, auto-reconnect,
   keyframe requests, foreground service, Wi-Fi/wake locks, stats overlay, thermal throttling.
   *Built (2026-11-26), PC side verified with FakePhone:* foreground service (type camera) with Wi-Fi
   low-latency + wake locks and a Stop notification; preview detaches/reattaches without stopping the
   encoder; TEMPLATE_PREVIEW with stabilization off and fast NR/edge; pinch zoom, tap focus, double-tap AF,
   torch, 720p/1080p, camera/quality switch without reconnecting; adaptive bitrate (−30% on drops, +15% after
   5 clean s, ceiling 75%/50% at moderate/severe thermal, stop at critical); `ORIENTATION` (PC rotates/mirrors,
   verified 180° and 90°+mirror) and `STATS` (encode latency, battery, thermal, bitrate) messages.
   Not yet: remote controls from the PC (zoom/torch/switch via a `CONTROL` message).
   *Verified on the Samsung SM-S731B (0.5.0):* background streaming, controls, 720p/1080p switching without
   reconnect. Capture→decoded median 96 ms (was 113 ms); of that ~81 ms is on the phone (camera timestamp →
   encoder output), network + PC decode ~15 ms. Further gains would have to come from the phone side
   (60 fps, vendor low-latency encoder keys).
6. **Packaging** — installer, COM registration, firewall rule, autostart, signed APK.
   *Done (2026-11-26), v1.0.0:* `release.ps1` builds `dist\BubbleLink-Setup-<v>.exe` (Inno Setup; self-contained
   .NET app, camera DLL registered, firewall rule "BubbleLink (local network only)" TCP 47800 LocalSubnet/Private,
   optional sign-in autostart with `--minimized`) and `dist\BubbleLink-<v>.apk` (release key in
   `%USERPROFILE%\.bubblelink`, referenced by gitignored `android\keystore.properties`). Desktop app is a
   single-instance tray app (closing hides; Quit removes the camera) with "Forget paired phones".
   Install → uninstall → reinstall verified on this PC. Gotcha: Frame Server keeps the camera DLL loaded, so
   setup stops the `FrameServer` service first and clears any delete-at-reboot an older uninstall queued
   (otherwise Inno demands a restart, or the reboot deletes the new DLL). Uninstall may leave the unregistered
   DLL file behind if a camera app still holds it; harmless, overwritten on reinstall.
   Not done: code signing of the installer/exe (SmartScreen will warn), remote controls from the PC, 60 fps.

### v1.1 (2026-11-26)
* **Modes up to 4K / 120 fps.** Phone detects resolution x fps combinations its camera (normal or
  constrained high-speed session) and hardware encoders support; H.264 up to 1080p60, HEVC above when the
  PC reports it (`CAPABILITIES`). Settings panel: resolution, fps, exposure (auto+EV or manual ISO/shutter),
  white balance (presets + lock); high-speed mode limits controls to EV and locks (Android restriction).
* **PC decoding.** Starts on the CPU (fastest at <=1080p, no added delay); switches to the GPU when the CPU
  needs >75% of the frame interval, and back if that's slower. GPU readback is pipelined (+1 frame):
  measured on Ryzen 7 7700 + RX 6900 XT, 4K60 HEVC went from 32 fps (blocking readback, 23 ms wait/frame) to
  a steady 60 fps at 9 ms/frame, ~27 ms latency; 1080p120 H.264 on the CPU: 120 fps, ~4 ms.
* **Virtual camera** offers 1080p/720p/1440p/4K/360p at 30/60; frames cross in two shared-memory slots
  (fixes placeholder flashes seen at 4K60 with one slot) and the camera repeats the last good frame on a
  missed read.
* **Multiple phones:** up to 4 (each tile still >= 960x540 at 1080p; ~30–60 Mbit/s total Wi-Fi; four decodes
  are cheap). Auto layout side by side / two-over-one / 2x2 at 60 fps, 4K canvas once any phone sends
  >=1440p. Verified with four fake phones at once (1080p30, 1080p120, 1080p30, 4K60 HEVC) and a fifth refused.

### v1.2 (2026-11-26) — plan audit and store readiness
* Gaps against the product plan closed: manual focus distance; choosing each phone's mode from the PC
  (`MODES`/`SET_MODE`); virtual camera formats 1080p120/720p120 (Frame Server pacing needed a
  high-resolution waitable timer: 70 → 120.2 fps); troubleshooting messages (phone checklist, PC guest-Wi-Fi
  help and Windows "Public network" warning).
* Verified on this PC: Edge `getUserMedia` 1080p 30.3 fps live; PC mode picker → phone request; phone
  drop/reconnect while an app is reading. A second app on the camera is refused by Windows unless its
  multi-app camera setting is on (same for every camera).
* Play: targets API 36 (required since 31 Aug 2026), AGP 8.13.2 / Gradle 8.14.3, edge-to-edge insets, `.aab`
  output. See `docs/DEPLOYMENT.md`.

## Later / out of scope for v1
- Phone microphone as a Windows microphone (needs a virtual audio driver)
- iPhone app
- USB connection via ADB as a fallback when Wi-Fi is poor
- Multiple phones / multiple virtual cameras
- Windows 10 support (would need a legacy DirectShow filter)
- UDP/RTP transport, HEVC

## Known risks
- **Virtual camera lives in a service process** — IPC and permissions are the trickiest part (milestone 1).
- **Router quirks** — guest networks / AP isolation block device-to-device traffic; some routers drop mDNS
  (manual IP fallback).
- **Phone thermals and battery** at 1080p30 for long calls — default to 720p option, screen-off streaming.
- **Android background limits** — camera only stays available via a foreground service started from the UI.
- **App compatibility** — some apps only enumerate cameras at startup; verify the main ones in milestone 1.
