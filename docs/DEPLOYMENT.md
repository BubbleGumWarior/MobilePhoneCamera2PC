# BubbleLink — deployment guide

_Written 26 November 2026 against the product plan ("Android Phone-to-PC Webcam App"). Store rules
change; each rule below was checked on this date — re-check the linked pages when you get there._

---

## 0. Where the product stands against the plan

| Plan item | Status | Evidence |
|---|---|---|
| QR-code pairing, no IPs to type | Done | Paired your Samsung; fake-phone tests: reused/wrong codes rejected |
| Wi-Fi only, same network | Done | PC drops non-local peers; phone binds to Wi-Fi, refuses mobile data |
| Windows virtual webcam | Done | Seen by Media Foundation, DirectShow, Edge/Chromium (`getUserMedia` 1080p 30 fps live) |
| Up to 4K | Done | 4K60 HEVC decoded at 60 fps (GPU, ~27 ms), camera delivered 4K60 |
| Up to 120 fps | Done | 1080p120 end to end: phone → PC → camera format 1080p120 at **120.2 fps** |
| Resolution / fps selection | Done | Phone settings (only supported combos) **and** PC window per phone (verified) |
| Front / rear, zoom, focus (tap + manual), exposure (auto/EV, manual ISO/shutter), white balance | Done | Built; your phone verified zoom/focus/torch; **manual focus, ISO, WB not yet tried on a real phone** |
| Detect device capabilities, only show what works | Done | Mode detection per camera + encoder; manual controls hidden when unsupported |
| Clear connection error messages | Done | Phone: checklist after repeated failures; PC: guest-Wi-Fi help + "Public network" warning |
| Diagnostics | Done | Live fps / bitrate / latency / temperature on phone and PC |
| Free Windows app, installer | Done | `BubbleLink-Setup-1.2.0.exe`: install / upgrade / uninstall tested on this PC |
| Google Play-ready Android build | Done | `BubbleLink-1.2.0.aab`, targets Android 16 (API 36) as Play now requires |
| Several apps using the camera at once | Windows setting | Windows 11 gives any camera to one app at a time unless *Settings → Bluetooth & devices → Cameras → BubbleLink → "Allow multiple apps to use camera at the same time"* is on |
| Discord, Teams, Zoom, OBS, Meet; Windows restart; several phones; several Wi-Fi networks | **You** | Checklist in §3 — needs hands-on testing |
| Microsoft Store packaging | Decision | §5: needs a code-signing certificate |

Extras beyond the plan: up to 4 phones on one PC (auto split screen), background streaming, adaptive
bitrate, thermal protection, TLS 1.3 encryption.

---

## 1. Decisions to make before anything is published

These are hard or impossible to change later.

1. **App name: BubbleLink** (chosen 26 Nov 2026). No app with this name was found on Google Play or the
   App Store, but "Bubble" alone is a known software brand (bubble.io): still do a trademark search
   (WIPO Global Brand Database, CIPC in South Africa) before launch, and consider registering the name.
2. **Package name: `com.bubbleapps.bubblelink`.** It can never change once the app is on Google Play.
3. **Google Play account type.**
   - *Personal* (quickest): must run a **closed test with at least 12 testers for 14 days** before
     production access.
   - *Organisation*: needs a registered business and a D-U-N-S number; exempt from that test.
4. **Windows code signing** (needed for the Microsoft Store EXE route and to avoid SmartScreen
   warnings): an **OV code-signing certificate**, roughly $150–300/year. Microsoft's cheaper Artifact
   Signing (~$10/month) is only open to *individuals* in the USA and Canada, so from South Africa it's
   OV (or Artifact Signing later through a company in an eligible country).
5. **Where to host** the privacy policy and the Windows installer. Simple and free: a GitHub repository
   with GitHub Releases (stable, versioned HTTPS links — the Store requires that) and GitHub Pages for the
   privacy policy.
6. **Support email address** (shown on both stores).

---

## 2. Today: safety nets

1. **Put the code in git and push it to a private remote** (GitHub/GitLab). Nothing has been committed
   yet; the whole project exists only in `D:\Coding\MobilePhoneCamera2PC`.
2. **Back up the Android signing key**: `%USERPROFILE%\.phonecam\phonecam-release.jks` and its password
   (in `android\keystore.properties`). Put both in a password manager and on an offline drive. With Play
   App Signing this key becomes your *upload key* — losing it means a support ticket to reset it.
3. Keep `dist\` builds you hand to testers; `release.ps1` rebuilds everything from `VERSION`.

---

## 3. Finish testing (plan Phase 3)

Install `dist\BubbleLink-Setup-1.2.0.exe` on the PC (the 1.2.0 install was not approved earlier today) and
`dist\BubbleLink-1.2.0.apk` on your phone.

**On your Samsung**
- [ ] Settings shows the modes your phone really supports; try the highest (4K? 120 fps?)
- [ ] 120 fps, and 4K HEVC: smooth in the PC window; check the PC's latency figure
- [ ] Manual focus, manual ISO/shutter, white-balance presets and lock
- [ ] Change the phone's mode from the PC window's Phones list
- [ ] Turn Wi-Fi off mid-stream → phone shows the "can't reach" checklist → turn it on → it reconnects

**Windows apps** (pick "BubbleLink (Windows Virtual Camera)")
- [ ] Discord · [ ] Microsoft Teams (new) · [ ] Zoom · [ ] OBS Studio (try 1080p 120 fps)
- [ ] Google Meet in Chrome and in Edge
- [ ] Two apps at once with Windows' multi-app camera setting on
- [ ] Restart Windows → BubbleLink starts in the tray → camera is listed
- [ ] Phone disconnects during a call → "Waiting for phone" → reconnects without the app losing the camera

**More hardware** (the closed test in §4 is a good way to get this)
- [ ] 3–5 other Android phones: Pixel, a cheaper Samsung A-series, Xiaomi/Oppo, an Android 10–12 phone
- [ ] A Windows 11 PC without the HEVC extension (phone should fall back to H.264)
- [ ] A PC without a dedicated GPU (CPU decoding at 1080p60)

**Networks**
- [ ] 5 GHz and 2.4 GHz · [ ] PC on Wi-Fi instead of Ethernet · [ ] mesh Wi-Fi
- [ ] Guest network (should fail with the troubleshooting message) · [ ] phone hotspot with the PC on it

**Endurance**
- [ ] A one-hour 1080p30 call: phone temperature, battery drain, no drift in latency

---

## 4. Google Play (Android, paid)

| # | Step | Notes |
|---|---|---|
| 1 | Create a developer account | US$25 once. Identity verification is part of sign-up; this also covers Android developer verification, which Google is rolling out worldwide from January 2027. |
| 2 | Set up a **payments profile** (merchant account) | Required to sell paid apps: bank account and tax details. |
| 3 | Create the app and choose **Paid** | An app published as free can't be made paid later. |
| 4 | Upload `dist\BubbleLink-<v>.aab` | Opt in to Play App Signing; your keystore is the upload key. |
| 5 | App content forms | Privacy policy URL, Data safety, **foreground service (camera) declaration**, app access for reviewers, content rating, target audience, ads = no. Wording is in `docs/store-listing.md`. |
| 6 | Store listing | Text, the 512 px icon (`assets/bubblelink-512.png`), feature graphic, landscape screenshots. |
| 7 | Price | Your plan's R49.99 / US$3.99. Prices include VAT; Google's service fee is 15% on the first US$1M a year. So R49.99 nets roughly **R37** per sale (R49.99 ÷ 1.15 VAT × 0.85). Update the plan's revenue table. |
| 8 | **Closed test, 12+ testers for 14 days** (personal accounts) | Testers join with their Google account through an opt-in link and must stay opted in for all 14 days. Testers of a paid app buy it unless you give them promo codes. |
| 9 | Apply for production access | Google's review usually takes up to about a week. |
| 10 | Production release | Start with a staged rollout (for example 20%) and watch Android vitals for crashes and ANRs. |

**Updates:** bump `VERSION`, run `.\release.ps1`, upload the new `.aab`. The version code is derived
automatically (1.2.0 → 10200).

---

## 5. Microsoft Store / Windows distribution (free)

**Recommended: Microsoft Store listing of the existing installer ("MSI or EXE app")**

1. Create a Partner Center developer account (free for individuals).
2. Buy an **OV code-signing certificate** (Sectigo, DigiCert, SSL.com, …). Since 2023 the private key
   must live on a hardware token or a cloud signing service; the CA validates your identity, which can
   take a few days, so order early.
3. Sign everything: `BubbleLink.exe`, `BubbleLinkNative.dll`, `BubbleLinkVCam.dll` and the installer, with a
   timestamp. Send me the certificate's details (token or cloud signing tool) and I'll add signing to
   `release.ps1` and the Inno Setup script.
4. Publish the installer at a **versioned HTTPS URL** that never changes content, e.g. a GitHub Release
   asset `…/v1.2.0/BubbleLink-Setup-1.2.0.exe`.
5. In Partner Center submit it as an EXE app: the URL, x64, silent install switches
   `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART`, minimum Windows 11, listing text from
   `docs/store-listing.md`.
6. Certification takes a few days. For updates you submit a new URL.

**Also possible**
- *Direct download* (GitHub Releases or your own site) with the same signed installer. Works alongside the
  Store. Unsigned, it still works, but Windows SmartScreen warns users — fine for testers, not for launch.
- *MSIX* (Microsoft signs it for free): this would mean repackaging the virtual camera and the firewall
  rule as package extensions. It hasn't been tried with this camera DLL, so treat it as a later project,
  not the launch path.

---

## 6. Suggested timeline

| When | What |
|---|---|
| Week 0 | §1 decisions, §2 safety nets, Play account + payments profile, order the OV certificate |
| Week 0–1 | §3 testing on your own devices; fix anything found |
| Week 1 | Closed test live with 12+ testers (needs a privacy policy URL and the Windows installer link) |
| Week 1–3 | 14-day closed test running; testers cover the device/network list; MS Store submission once signed |
| Week 3 | Apply for production access |
| Week 4 | Launch (staged rollout) |

---

## 7. After launch

- **Support FAQ** (most likely questions):
  - Windows network set to Public → phones blocked.
  - Guest Wi-Fi or routers with client isolation.
  - Windows' multi-app camera setting.
  - Windows 10 isn't supported (the virtual camera API needs Windows 11).
  - PCs without the HEVC extension fall back to H.264.
- **Crash data:** Play Console's Android vitals reports crashes and ANRs without any extra SDK. BubbleLink
  deliberately has no analytics.
- **Pricing changes:** only after reviews are in, as your plan says; Play lets you change the price any time.

---

## 8. Notes on the plan itself

- **Revenue table:** after 15% VAT and Google's 15% fee, R49.99 is about R37 net, so 1,000 sales ≈
  R37,000 rather than R49,990.
- **"Up to 120 FPS":** the phone captures at up to 120 fps where supported, and Windows apps can take
  120 fps at 720p/1080p (e.g. OBS). Most video-call apps use 30 fps anyway. Keep the "depends on your
  phone" wording.
- **Requirements to state:** Windows 11, Android 8.0+, same Wi-Fi network.
- **Competitor comparisons:** verify each "only we have X" claim before advertising it, as the plan
  already says.
