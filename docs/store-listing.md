# Store listing drafts

Drafts to paste into Google Play Console and Microsoft Partner Center. Replace the [BRACKETS].
Claims are worded so they stay true on every phone: "up to", and capabilities depend on the device.

---

## Google Play — BubbleLink (paid)

**App name** (max 30): `BubbleLink – Phone Webcam`

**Short description** (max 80):
`Use your Android phone as a wireless webcam for Windows. QR pairing. Up to 4K.`

**Full description** (max 4000):

> Turn your Android phone into a high-quality wireless webcam for your Windows PC.
>
> Pair once by scanning a QR code — no IP addresses, no cables, no accounts. Your phone's camera then
> appears in Windows as a normal webcam you can pick in Discord, Microsoft Teams, Zoom, OBS Studio and
> browser video calls such as Google Meet.
>
> **Video quality**
> • Up to 4K resolution and up to 120 fps, depending on your phone
> • 720p, 1080p, 1440p and 4K at 30, 60, 90 or 120 fps — BubbleLink only offers what your phone's camera
>   and video encoder can actually do
> • Hardware H.264 and HEVC encoding, low latency
> • Front and rear cameras; change resolution and frame rate from the phone or the PC
>
> **Camera controls**
> • Pinch to zoom, tap to focus, manual focus distance
> • Exposure: automatic with brightness control, or manual ISO and shutter speed
> • White balance presets and lock
> • Torch
>
> **Private and local**
> • Works only on your own Wi-Fi network — never over mobile data or the internet
> • Encrypted (TLS 1.3) between your paired phone and PC; no accounts, no cloud, no tracking
>
> **Made for real use**
> • Keeps streaming with the screen off — stop it from the notification
> • Adapts quality automatically when Wi-Fi gets busy or the phone gets warm
> • Up to 4 phones on one PC, shown side by side or in a grid (great for showing several angles,
>   or both players' hands in a card game)
>
> **What you need**
> • The free BubbleLink app for Windows 11: [MICROSOFT STORE / DOWNLOAD LINK]
> • Phone and PC on the same Wi-Fi network (guest networks and routers with "client isolation"
>   block devices from seeing each other)
>
> One-time purchase. No subscription. No ads.
>
> Notes: 4K and 120 fps are not available on every phone, and not usually at the same time; the app
> shows the combinations your phone supports. Video apps receive up to 60 fps (120 fps at 720p/1080p
> in apps that support it, such as OBS).

**Category:** Tools (alternative: Video Players & Editors) · **Tags:** webcam, video calls

**Graphics**
- App icon 512x512 PNG: `assets/bubblelink-512.png`
- Feature graphic 1024x500 PNG: [TO MAKE — icon + "Your phone. Your webcam."]
- Phone screenshots (2–8, 16:9 landscape): streaming screen, settings panel, pairing scan, PC window
  showing the QR code, Discord/Teams with BubbleLink selected, split screen with two phones

### App content forms

**Privacy policy URL:** host `docs/privacy-policy.md` (e.g. GitHub Pages) and paste its URL.

**Data safety**
- Does your app collect or share any of the required user data types? **No**
  (video is sent only to the user's own PC on their local network and is not collected by the
  developer; Google's definitions treat on-device / user-directed transfers this way — re-check the
  current wording when filling it in)
- Is all user data encrypted in transit? **Yes** (TLS 1.3)
- Can users request deletion? Not applicable (nothing is collected)

**Foreground service declaration** (App content → Foreground service permissions)
- Type: `camera` → use case **Background camera streaming**
- Description: "BubbleLink streams the phone's camera to the user's own PC as a webcam. Streaming must
  continue while the user locks the screen or switches apps during a video call. The user starts it
  explicitly with Start; a notification is shown the whole time with a Stop button."
- Impact if deferred/interrupted: "The user's webcam feed in their video call or stream freezes."
- Have a short screen recording ready showing: Start → lock screen → PC still receives video → Stop
  from the notification.

**App access** (reviewers): "Full functionality needs the free BubbleLink app on a Windows 11 PC on the
same Wi-Fi: [LINK]. Steps: install and open it on the PC, tap Pair in the phone app and scan the QR code,
then Start. Demo video: [UNLISTED VIDEO LINK]."

**Content rating questionnaire:** utility app; no user-generated content shared with others, no
violence, no gambling → expect "Everyone / PEGI 3".

**Target audience:** 18+ (or 13+); not designed for children.

**Ads:** No.

---

## Microsoft Store — BubbleLink for Windows (free)

**Name:** `BubbleLink for Windows` · **Category:** Utilities & tools (or Photo & video)

**Short description:**
`Free companion for the BubbleLink Android app: use your phone as a wireless webcam.`

**Description:**

> Use your Android phone as a wireless webcam on Windows 11.
>
> Open the app, scan the QR code with the BubbleLink Android app, and your phone shows up as the
> "BubbleLink" camera in Discord, Teams, Zoom, OBS Studio and your browser.
>
> • Up to 4K and up to 120 fps (depending on the phone); apps can pick 360p to 4K at 30/60 fps, and
>   720p/1080p at 120 fps
> • Up to 4 phones at once, automatically arranged side by side or in a grid
> • Choose each phone's resolution and frame rate from the PC
> • Local network only, encrypted, no accounts
> • Lives in the system tray; can start with Windows
>
> Requires the BubbleLink Android app (Google Play) and Windows 11. Phone and PC must be on the same
> network.

**Installer:** `BubbleLink-Setup-<version>.exe`, silent switch `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART`
(Inno Setup), signed (see DEPLOYMENT.md §3).
