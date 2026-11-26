# BubbleLink

Use your Android phone as a wireless webcam for your Windows 11 PC — on your own Wi-Fi only.
The phone's camera shows up in Discord, Zoom, Teams, OBS, browsers and the Camera app as
**"BubbleLink (Windows Virtual Camera)"**.

* **Local network only.** No accounts, cloud or relay. The PC accepts connections only from its own
  subnet, the phone only connects over Wi-Fi (never mobile data), and the firewall rule is limited to
  your local subnet on Private networks.
* **Private.** Phone and PC pair once with a QR code, then talk over TLS 1.3 with both sides' certificates
  pinned. Another device on the same Wi-Fi can't connect or watch.
* **Low latency.** Hardware H.264/HEVC on the phone; the PC decodes on the CPU or, for heavy streams like
  4K60, pipelined on the GPU — whichever keeps up. ~100 ms from capture to decoded frame on 5 GHz Wi-Fi.
* **Up to 4K, up to 120 fps** where the phone can do it (720p/1080p/1440p/4K × 30/60/90/120). The phone only
  offers combinations its camera and encoder support.
* **Up to 4 phones at once.** Two are shown side by side (e.g. both players' hands in a card game), three as
  two-over-one, four as a 2x2 grid. The BubbleLink camera offers 360p–4K at 30/60 fps, and 720p/1080p at
  120 fps, to apps. Each phone's resolution and frame rate can also be chosen from the PC.

Release and store preparation: [docs/DEPLOYMENT.md](docs/DEPLOYMENT.md) · listing drafts:
[docs/store-listing.md](docs/store-listing.md) · [privacy policy](docs/privacy-policy.md) ·
image prompts: [docs/image-prompts.md](docs/image-prompts.md).

## Install

1. **PC (Windows 11):** run `BubbleLink-Setup-<version>.exe`. It installs the app and the virtual camera,
   adds the firewall rule, and can start BubbleLink when you sign in. BubbleLink lives in the system tray;
   the camera is available while it runs.
2. **Phone (Android 8+):** install `BubbleLink-<version>.apk` (allow installs from your file manager/browser).
3. Put the phone on the same Wi-Fi as the PC. In the phone app tap **Pair** and scan the QR code in the
   BubbleLink window. From then on, just tap **Start**.

On the phone: pinch to zoom, tap to focus, double-tap for auto-focus; **Back/Front**, **Light** and
**Settings** (resolution, frame rate, focus — auto/tap or manual distance — exposure — auto with
brightness or manual ISO/shutter — and white balance presets/lock). Streaming continues with the screen off; stop it from the notification.
More phones: in the BubbleLink window click **Pair another phone**.

## Repository

| Path | What |
|---|---|
| `android/` | Phone app (Kotlin): Camera2 → MediaCodec H.264 → TLS, foreground service, pairing, mDNS discovery |
| `desktop/BubbleLink.Desktop/` | Tray app (C#/WPF): pairing QR, preview, stats |
| `desktop/BubbleLink.Core/` | Protocol, TLS server, pairing store, LAN policy, native wrappers |
| `desktop/native/vcam/` | Virtual camera media source DLL (C++, loaded by the Windows Frame Server) |
| `desktop/native/media/` | `BubbleLinkNative.dll`: H.264 decode, NV12 transforms, camera feed, mDNS |
| `desktop/native/host/` | `vcamhost` developer tool (test the camera without the app) |
| `desktop/BubbleLink.FakePhone/` | Streams an `.h264` file over the real protocol, for PC-side tests |
| `protocol/PROTOCOL.md` | Wire protocol, pairing, discovery and same-network rules |
| `installer/BubbleLink.iss` | Inno Setup installer script |
| `docs/PLAN.md` | Plan, milestones and measurements |

## Building

Requirements: Visual Studio 2022 Build Tools (C++ workload, Windows 11 SDK), .NET 8 SDK, Inno Setup 6,
Android SDK (platform 35, build-tools 35) and JDK 17+.

```powershell
.\release.ps1          # everything -> .\dist
```

The version for all parts comes from `VERSION`.

Android release signing reads `android\keystore.properties` (not in git):

```properties
storeFile=C:/Users/<you>/.phonecam/phonecam-release.jks
storePassword=...
keyAlias=phonecam
keyPassword=...
```

**Back up that keystore.** Android only installs updates signed with the same key; losing it means
uninstalling the app (and pairing again) to update.

### Development loop

```powershell
desktop\native\build.ps1                 # C++ (camera DLL, media DLL, vcamhost)
desktop\native\install.ps1               # register the camera DLL from the build (admin, once)
dotnet build desktop\BubbleLink.sln -c Release
android\gradlew.bat -p android assembleDebug
```

Test the PC side without a phone: set `BUBBLELINK_DEV_PAIRING_FILE=<path>` before starting the desktop app,
then `BubbleLink.FakePhone <clip.h264> --pair-file <path>`. Logs: `%LOCALAPPDATA%\BubbleLink\bubblelink.log`.
