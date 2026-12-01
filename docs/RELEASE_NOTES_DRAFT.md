> DRAFT — the phone→token→patch flow is confirmed end-to-end on hardware from a **desktop/laptop
> browser**, and the on-TV sign-in flow is confirmed on hardware too. The iPhone path (iOS Shortcut)
> is host-validated against the console endpoint but still needs an on-device end-to-end run. Before
> publishing: fill the **release date** and the two **SHA-256** values from the release build of
> `ps5apple.elf` / `amunmount.elf` (they can only come from the built binaries).

# ps5apple v0.1.0 (first public release)

<!-- Set the date below and the two SHA-256 values in Downloads from the release build. -->
_Released: &lt;DATE&gt;_

## What it is

ps5apple is a small homebrew payload for a jailbroken PlayStation 5 that makes the Apple Music app
usable on a console that is signed out of PlayStation Network, with **your own** Apple ID and
**your own** paid Apple Music subscription. The stock app ties sign-in to a PSN account link; on a
PSN-signed-out console it stays on a "sign in / start free trial" screen. ps5apple patches the
app's locally cached web frontend, on the console, so Apple's own sign-in path is used and your
existing subscription is recognised. The recommended setup needs no phone: open Apple Music, pick
**Sign in on this TV instead**, and sign in to `music.apple.com` with your controller, in the PS5's
own browser. A phone path (QR code + bookmarklet) is there as an alternative. No PC build step, and
no Apple code is shipped.

## Requirements

- A jailbroken PS5 with an ELF loader (Payload Manager, etaHEN, elfldr). The payload targets the
  current jailbreak window (**fw 7.00–13.60**, the Relapse chain) and is meant to run across it from
  one build; it is **tested only on 12.00** so far (see Known limitations).
- Apple Music app version **01.000.035** installed. Other versions are refused by a hash check.
  (`01.000.035` should install on firmware newer than 12.00 — required firmware is a minimum — so
  one app version is expected to cover the whole range; unverified above 12.00.)
- An **active, paid Apple Music subscription** on your own Apple ID.
- A phone (or any device with a modern browser) on the **same local network** as the console.

## Quickstart

Full detail is in the
[README](../README.md#install-and-use).

1. Install Apple Music `01.000.035` on the console — see
   [INSTALL_APPLE_MUSIC.md](INSTALL_APPLE_MUSIC.md).
2. Download `ps5apple.elf` below and load it with your ELF loader.

**Recommended — on the TV, no phone:**

3. Open Apple Music. With no token saved yet, ps5apple opens a setup wizard on the TV.
4. Press **Sign in on this TV instead**, then sign in at `music.apple.com` with your controller.
5. Close the card — the console toasts `token imported`. Open Apple Music again; the first launch
   prepares the patch, closes, and reopens by itself, signed in.

**Alternative — from a phone:** the console also shows a setup address
(`http://<your-ps5-ip>:19210/#code=XXXXXX`) and the TV wizard a QR code. Open that page, save the
`ps5apple import` bookmarklet, sign in at `music.apple.com`, and tap the bookmark. On iPhone/iPad use
the [iOS Shortcut](IOS_SHORTCUT.md) (Safari blocks the bookmarklet).

Tokens last about 180 days. To renew, or to switch accounts, sign in again by either path.

Stuck? See [TROUBLESHOOTING.md](TROUBLESHOOTING.md).

## What this is NOT

- **Not free Apple Music.** It does not bypass a subscription or a trial. Apple's servers still
  authorise every library and playback request against your own account.
- **Not a jailbreak.** It does not provide an exploit, an ELF loader, or the Apple Music app.
- **Not affiliated with or endorsed by Apple Inc. or Sony Interactive Entertainment.** It is an
  independent community project. Patching the app runs against both companies' terms of service;
  use it at your own risk, on hardware you own.
- **Not a PSN workaround.** It does not sign you in to PSN or unlock any PSN feature.

## Downloads

| File | Purpose | SHA-256 |
|---|---|---|
| `ps5apple.elf` | The payload: resident watcher plus the phone setup server. This is the one you load. | `<SHA-256 TO BE FILLED AT RELEASE>` |
| `amunmount.elf` | Emergency unmount helper. Only needed if the main payload dies while Apple Music is running. | `<SHA-256 TO BE FILLED AT RELEASE>` |

Verify a download before loading it:

```
sha256sum ps5apple.elf amunmount.elf            # Linux / macOS
Get-FileHash ps5apple.elf -Algorithm SHA256     # Windows PowerShell
```

Both files can also be built from source with the
[ps5-payload-dev SDK](https://github.com/ps5-payload-dev/sdk); see
[payload/README.md](../payload/README.md).

## Validation status

- Patch, sign-in, subscription recognition and playback: working on firmware 12.00 with app
  01.000.035, console signed out of PSN.
- Overlay delivery, safe unmount on app exit, and the automatic first-run restart: validated
  on-console.
- Setup surfaces (the setup page, its QR code, `/qrcode.min.js`, the on-TV wizard, and the
  iOS-Shortcut JSON endpoint): validated on-console (fw 12.00). On first launch — before any token
  is captured — the watcher **opens the setup wizard on the TV by itself**, in the PS5's own system
  browser, so the QR and live status are on-screen without hunting for a URL. Confirmed on hardware:
  the browser-launch call returned success, fired once, applied no overlay mount, and left the
  kernel log free of any abort.
- Phone-first token capture (setup page, bookmarklet, on-console patch generation from the
  captured token): **validated end-to-end on fw 12.00 from a desktop/laptop browser** — bookmarklet
  imports the token, Apple Music stages, restarts itself, and signs in with the owner's Apple ID.
- **iPhone/iPad:** the Safari bookmarklet is blocked by Apple, so use the **iOS Shortcut**
  ([docs/IOS_SHORTCUT.md](IOS_SHORTCUT.md)), a desktop browser, or the paste-the-token fallback. The
  Shortcut is host-validated against the console's endpoint; an on-device end-to-end run is still to
  be confirmed.

## Known limitations

- **Tested on one firmware; one app version.** The payload is built to run across the Relapse
  jailbreak window (fw 7.00–13.60) from a single build, but only firmware **12.00** has actually been
  tested — other firmwares are expected to work but unverified, and the overlay mount and the
  app-relaunch call are the parts most likely to need a real test per firmware. Only Apple Music
  **01.000.035** is supported (other app versions are refused by hash and would each need their own
  dump + patch). `01.000.035` should install on newer firmware, but that path is unverified above
  12.00 and a reported online license check (`CE-100096-6`) could interfere. Reports from other
  firmwares are welcome.
- **The first launch restarts once.** The first run after a token import shows the stock sign-in
  screen for about 15 seconds while the patch is prepared, then the app closes and reopens patched.
- **Playback warm-up after a cold boot.** The first two or three plays can fail with a "content
  can't be played" message and then work. It clears by itself.
- **iOS Safari blocks the bookmarklet.** iPhone/iPad Safari refuses `javascript:` bookmarklets
  ("JavaScript is not allowed to be used this way"); this is an Apple restriction, and the other iOS
  browsers use the same engine, so they behave the same. The iPhone path is the **ps5apple iOS
  Shortcut** ([docs/IOS_SHORTCUT.md](IOS_SHORTCUT.md)); you can also run the bookmarklet from a
  desktop/laptop browser or use the paste-the-token fallback.
- **Insecure-form warning.** The bookmarklet submits from an HTTPS page to the console over HTTP,
  so some browsers show a warning that must be tapped through. The token travels only across your
  own network to your own console.
- **The setup code changes on every payload load.** The saved bookmarklet carries the code and the
  console's address, so it must be saved again after a reload or an IP change.
- **The payload is not persistent.** Load it again after each console reboot, or add it to your
  loader's autoload list.
- **Tokens expire** after roughly 180 days and must be re-imported from the phone.
- **Setup runs over plain HTTP on your LAN,** protected by the six-character code. Run it on a
  network you trust.

## Privacy

Your token is stored only on the console, in `/data/ps5apple/seed.json` (mode 0600). It is never
logged, never shown in a toast, and never sent anywhere except from your phone to your console.
Your Apple ID password never reaches the PS5.

## License and credits

GPL-3.0. The design is modeled on [spotless](https://github.com/abhi245y/spotless) (GPL-3.0), the
equivalent project for Spotify. Source for this release is in this repository at the release tag.
