# BubbleLink — prompts for AI image generation

Prompts for every image the stores and the apps need. They work with image generators such as
Midjourney, DALL·E / ChatGPT, Ideogram, Adobe Firefly, Leonardo or Google Imagen. Ideogram and
ChatGPT render text best, so use those for anything with words in it.

## Brand basics (keep every image consistent)

Paste this block at the start of any prompt, or keep it in mind when editing:

> Brand: "BubbleLink", an app that turns an Android phone into a wireless webcam for a Windows PC.
> Style: clean, modern, friendly tech; flat vector with soft depth (subtle gradients, gentle shadows).
> Colours: deep navy background #181E28, bubble/glass highlights in light cyan #7FD6F5, accent
> warm orange #FFAA28 (the camera lens), off-white #ECF0F5. Rounded shapes, no clutter.
> Motif: a glossy soap-bubble that doubles as a camera lens, connecting a phone and a monitor.

What the AI must **not** do (add to any prompt as a negative / "avoid"): real brand logos (Android,
Windows, Discord, Zoom, Teams, Google), real people's faces you don't have rights to, tiny unreadable
text, watermarks, photorealistic clutter.

---

## 1. App icon (Google Play 512×512, Android launcher, Windows)

The most important image. It must read clearly at 48 px, so: one central symbol, no words.

**Prompt A, bubble-lens:**
> App icon, 1024x1024, square with no rounded corners (the store rounds them). A single glossy
> soap bubble in the centre that is also a camera lens: cyan-tinted glass rim, warm orange #FFAA28 iris,
> a small white specular highlight top-left. Behind it, a minimal off-white outline of a smartphone held
> in landscape. Solid deep navy #181E28 background, subtle radial glow behind the bubble. Flat vector
> with soft depth, bold simple shapes, readable at very small sizes. No text, no letters.

**Prompt B, link:**
> App icon, 1024x1024, flat vector. Two overlapping translucent bubbles forming a chain link: the left
> bubble contains a tiny phone silhouette, the right bubble a tiny monitor silhouette; where they overlap,
> a glowing orange #FFAA28 camera lens. Deep navy #181E28 background, cyan #7FD6F5 bubble rims,
> off-white details. Minimal, geometric, readable at 48 px. No text.

**Prompt C, monogram:**
> App icon, 1024x1024. A rounded lowercase "b" whose bowl is a glossy camera lens (orange #FFAA28 iris,
> cyan glass rim) with a tiny bubble floating off the top of the stem. Deep navy #181E28 background,
> flat vector, bold and simple, centred with generous padding.

**After generating:**
- Keep the important part inside the central ~66% of the image. Android crops icons into circles and
  squircles.
- For the Android adaptive icon you need the symbol on a transparent background, separately:
  > Same design as before, only the foreground symbol on a fully transparent background, centred, with
  > the symbol filling about 60% of the canvas.
- Send me the final icon (PNG, at least 1024×1024) and I'll wire it into the Android launcher icon,
  the 512 px Play icon, the notification icon (white silhouette) and the Windows .ico.

## 2. Google Play feature graphic (1024×500)

Shown at the top of the store listing. Keep the main subject centred: Play overlays a video play button
in the middle if you add a promo video, and it crops the edges on some devices.

> Wide banner 1024x500 for a Google Play listing. Left half: a modern Android phone mounted in landscape
> on a small desk tripod, its camera highlighted by a glowing orange #FFAA28 lens ring. Right half: a
> slim desktop monitor showing a crisp video call tile. Between them, a soft trail of translucent cyan
> bubbles (#7FD6F5) flowing from phone to monitor, suggesting a wireless link. Deep navy #181E28
> background with subtle gradient and bokeh. Clean flat-vector illustration with soft depth. Space at
> the top-left for the title "BubbleLink" and the tagline "Your phone. Your webcam." in a rounded
> geometric sans-serif, white and orange. No other text, no real logos.

Text variant, if your generator struggles with words: generate the art without text, then add
"BubbleLink" and the tagline in Canva/Figma (font suggestions: Nunito, Poppins or Quicksand, bold).

## 3. Phone screenshot frames (Google Play: 2–8 images, 16:9 landscape recommended)

Use **real screenshots** of the app (Play requires screenshots to show the actual app). Use AI only for
the frame and background around them, then place your screenshot in a design tool.

> Marketing screenshot background, 1920x1080, deep navy #181E28 with a soft cyan bubble bokeh and a
> subtle light glow in the centre where a phone screenshot will be placed. Clean empty area in the middle
> 70% of the frame, a short headline space at the top. Flat, modern, no devices, no text.

Headline ideas, one per screenshot (add them as text yourself):
1. "Scan once. Stream forever." (pairing screen)
2. "Up to 4K and 120 fps*" (settings panel; footnote "*depends on your phone")
3. "Real camera controls" (focus / exposure / white balance)
4. "Works in your favourite apps" (PC with the BubbleLink camera selected in a call)
5. "Up to 4 phones, side by side" (split-screen PC window)
6. "Private by design: local Wi-Fi, encrypted" (streaming screen)

## 4. Microsoft Store images

The Microsoft Store needs at least one screenshot, 1366×768 or larger. Use real screenshots of the PC
window: QR pairing, live video with stats, and two phones in split screen. Optional promotional
artwork:

> Hero image 1920x1080 for the Microsoft Store listing of "BubbleLink for Windows": a clean desk with a
> monitor showing a sharp webcam video, an Android phone on a mini tripod beside it acting as the
> camera, translucent cyan bubbles linking phone and monitor. Deep navy and soft cyan lighting, orange
> accent on the phone's lens. Modern flat-vector illustration with soft depth. Leave the left third
> calm for the title. No real logos or text.

Store tile / logo (square, from the app icon): done — `assets/bubblelink-store-300.png`.

> **App icon status:** chosen and wired in (26 Nov 2026). Source: `assets/bubblelink-icon-source.webp`;
> `python assets/build-icons.py` regenerates every size (Play 512, Microsoft Store 300, Windows .ico,
> Android launcher art). To change the icon, replace the source (1024x1024) and run the script.

## 5. Promo video thumbnail (YouTube / Play promo video, 1280×720)

> YouTube thumbnail 1280x720: big bold text "PHONE → WEBCAM" in white with an orange arrow, a phone
> on a tripod on the left with a glowing orange lens, a monitor on the right showing a video call,
> cyan bubbles between them. High contrast, deep navy background, playful but clean. Text must be
> large and perfectly legible.

## 6. Social / landing page (optional, later)

> Square 1080x1080 social post: centred BubbleLink bubble-lens icon floating above a phone and a
> laptop, the tagline "A better webcam is already in your pocket." in a rounded sans-serif, deep navy
> background, cyan bubbles, orange accents, clean flat vector.

## 7. In-app images (optional)

- **Empty state / onboarding** (phone app, shown before pairing):
  > Simple friendly illustration, transparent background, 800x600: a phone scanning a QR code on a laptop
  > screen, with a small bubble trail between them. Navy, cyan and orange palette, flat vector,
  > minimal, no text.
- **Placeholder** shown in video calls while no phone is connected (1920×1080; currently drawn in code
  as "BUBBLELINK / WAITING FOR PHONE"):
  > 1920x1080 still: deep navy background, soft cyan bubbles, centred BubbleLink bubble-lens icon, empty
  > space below for status text. Calm, uncluttered, flat vector.

---

### Checklist of what the stores need

| Where | Image | Size | Required |
|---|---|---|---|
| Google Play | App icon | 512×512 PNG (32-bit) | Yes |
| Google Play | Feature graphic | 1024×500 PNG/JPG | Yes |
| Google Play | Phone screenshots | 2–8, 16:9 or 9:16, min 320 px side | Yes |
| Google Play | Promo video | YouTube link | Optional |
| Microsoft Store | Screenshots | 1366×768 or larger, 1–10 | Yes |
| Microsoft Store | Store logo | 1:1 (e.g. 300×300) | Yes (from the app icon) |
| Microsoft Store | Hero / promotional art | 1920×1080 etc. | Optional |

Check the current size limits in Play Console and Partner Center when you upload; they occasionally
change.
