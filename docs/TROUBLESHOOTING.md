# Troubleshooting

Short problem/solution pairs for the setup described in the
[README](../README.md#install-and-use). Work through the section that
matches where you got stuck.

Two things worth knowing before you start:

- The console tells you what it is doing with top-right toasts. Most answers below start with
  "which toast did you see?".
- The setup code changes every time the payload is loaded. A lot of problems come down to an old
  code or an old bookmark.

> The recommended setup is **on the TV**: open Apple Music, choose *Sign in on this TV instead*, and
> sign in with your controller — no phone. The phone/desktop **bookmarklet** flow is also confirmed
> end to end on a desktop/laptop browser (sign in at music.apple.com → bookmarklet → token imported →
> Apple Music stages, restarts itself and signs in). **iOS Safari currently blocks the bookmarklet** — see
> [the bookmarklet did nothing](#the-bookmarklet-did-nothing-or-an-insecure-form-warning-appeared)
> below. If something else here does not match what you see, please open an issue and include the
> log files described under [Logs](#logs) (plus the diagnostics report, for a patch failure).

## Contents

- [The setup toast never appeared](#the-setup-toast-never-appeared)
- [I can't reach the setup page on my phone](#i-cant-reach-the-setup-page-on-my-phone)
- [The bookmarklet says there is no Apple Music session](#the-bookmarklet-says-there-is-no-apple-music-session)
- [The bookmarklet did nothing, or an insecure-form warning appeared](#the-bookmarklet-did-nothing-or-an-insecure-form-warning-appeared)
- [The setup code is rejected](#the-setup-code-is-rejected)
- [Apple Music still shows sign-in / free trial after import](#apple-music-still-shows-sign-in--free-trial-after-import)
- [Playback fails right after a cold boot](#playback-fails-right-after-a-cold-boot)
- ["Apple Music version not recognized"](#apple-music-version-not-recognized)
- [My token expired](#my-token-expired)
- [Starting over](#starting-over)
- [Logs](#logs)
- [Reporting a problem](#reporting-a-problem)

## The setup toast never appeared

After loading `ps5apple.elf` you should see:

```
ps5apple setup: open http://<your-ps5-ip>:19210/#code=XXXXXX on your phone.
```

**No ps5apple toast at all.** The payload probably did not start.

- Check that your ELF loader (Payload Manager, etaHEN, elfldr) reports the payload as sent and
  running, then send it again. Reloading is safe: a new copy replaces the old one, and no reboot is
  needed.
- Make sure you sent `ps5apple.elf`, not `amunmount.elf`. The second one is only the emergency
  unmount helper.
- Toasts disappear after a few seconds. If you may have just missed it, reload the payload and
  watch the top-right corner.

**The toast says `setup port 19210 busy. Phone capture disabled.`** Something else on the console
is already listening on port 19210. Reboot the console (or stop the other payload), then load
`ps5apple.elf` again.

**The toast shows `http://<ps5-ip>:19210/` and a separate `Code:` instead of a real address.** The
payload could not work out the console's LAN address. Look it up under
*Settings > Network > Connection Status > View Connection Status*, open
`http://<that address>:19210/` on your phone, and type the code into the "Setup code" box.

**A different toast appeared** (`ps5apple ready…`). A token is already saved from an earlier
setup. The setup toast is posted as well; reload the payload if you need to see it again.

## I can't reach the setup page on my phone

The page is served by the console itself, over plain HTTP, on your home network only.

- **Same network.** The phone must be on the same network as the PS5. Turn off mobile data and any
  VPN on the phone, and check that it is not on a guest Wi-Fi network.
- **Client / AP isolation.** Guest networks and some routers block devices from talking to each
  other ("AP isolation", "client isolation", separate IoT VLANs). Move the phone to the main
  network or turn the isolation off.
- **Right address.** Type the address exactly as shown, including `http://` and `:19210`. Many
  browsers switch to `https://` on their own, which will not work. Compare the address with the one
  under *Settings > Network > Connection Status*; it can change after a router or console restart.
- **Firewall.** If your router filters traffic between LAN devices, allow TCP port 19210 to the
  console.
- **Is the payload still running?** If the console was rebooted or went into rest mode, load
  `ps5apple.elf` again. That also gives you a new code.

A quick test from any computer on the same network: `http://<ps5-ip>:19210/status` should return a
short line of JSON. If it does, the console side is fine and the problem is on the phone's side.

## The bookmarklet says there is no Apple Music session

The message is:

```
ps5apple: no Apple Music session found on this page. Sign in at music.apple.com first, then open this bookmark there.
```

The bookmarklet reads your sign-in from the page it is run on, so:

- Run it **while you are on `music.apple.com`**, not on the setup page and not on another Apple
  site.
- Sign in first, with your own Apple ID, and wait until your library loads.
- Use the **same browser** you signed in with. Signing in inside the Apple Music app, or in a
  different browser, does not count.
- Do not use a private / incognito tab. Private tabs keep their own sign-in and usually cannot see
  your bookmarks' normal session.
- If you are signed in and it still fails, reload `music.apple.com` once and try again.

## The bookmarklet did nothing, or an insecure-form warning appeared

`music.apple.com` is an HTTPS page and the console speaks plain HTTP, so the bookmarklet sends the
token with an ordinary form submit. Browsers treat that differently.

**A warning such as "The information you're about to submit is not secure" appears.** This is
expected. Choose **Send anyway** (the wording varies). The token only travels across your own
network to your own PS5.

**iOS Safari says "Cannot Run Script - Safari cannot run the script because JavaScript is not
allowed to be used this way."** This is an Apple restriction on `javascript:` bookmarklets in
iOS Safari, not a ps5apple bug, and there is no setting that turns it off. iOS Chrome, Edge, Brave
and Firefox use the same WebKit engine underneath and hit the same wall. On iOS, use one of these
instead:

- **Best on iPhone/iPad: the ps5apple iOS Shortcut.** Apple's own Shortcuts app can read the token
  from an open `music.apple.com` tab and send it to the console — no bookmarklet. See
  [IOS_SHORTCUT.md](IOS_SHORTCUT.md) for the build-it-yourself steps (or import the shared link if
  the release provides one).
- **Or run the bookmarklet on a desktop or laptop browser** (Chrome, Edge, Brave, Firefox, or
  desktop Safari). This is the verified path. The token travels to the PS5 over your own network;
  it does not matter that it was captured on a computer rather than the phone.
- **Or paste the token by hand.** Use "Can't bookmark the link? Copy the code instead" /
  **Option 2 - paste the token** on the setup page. Getting the `media-user-token` value out of
  iOS Safari without developer tools is awkward, so the Shortcut or the desktop path is usually
  quicker.

**Nothing happens at all when you tap the bookmark (non-iOS).**

- On a phone, tapping a bookmark from the bookmarks list often opens it as a new page instead of
  running it. Stay on `music.apple.com`, type `ps5apple` in the address bar, and tap the bookmark
  in the suggestions.
- Check that the bookmark's address starts with `javascript:`. Some browsers strip that prefix when
  you paste. If it is missing, edit the bookmark and type `javascript:` back in at the front.
- If you could not save the link as a bookmark, use "Can't bookmark the link? Copy the code
  instead" on the setup page.

**The browser blocks the submit outright, with no way to continue.**

> **If this happens, please report it.** This is the one path that has not been verified live on
> every browser. Open an issue with your browser name and version, your phone's OS version, and
> the exact message shown.

In the meantime, use **Option 2 - paste the token** on the setup page: copy the value of the
`media-user-token` cookie for `music.apple.com` from your browser's developer tools (easiest on a
computer), paste it into the box, enter the setup code, and press **Save token**. The result is the
same.

## The setup code is rejected

The code is six characters, shown in the setup toast, and it is **new every time the payload is
loaded** (including after a console reboot).

- Read the code from the most recent toast. Reload the payload if you need to see it again.
- The saved bookmarklet has the code and the console's address baked in. After a payload reload or
  an IP address change the old bookmark is stale: open the setup URL from the new toast and save
  the bookmarklet again, replacing the old one.
- The code has no `0`, `1`, `O`, `I` or `L`, so there is nothing ambiguous to mistype. Upper or
  lower case does not matter.
- "Save token" and "Delete token" on the setup page both need the code in the "Setup code" box.
  Opening the full URL from the toast (the part after `#code=`) fills it in for you.

## Apple Music still shows sign-in / free trial after import

First check that the import worked: the console should have shown
`ps5apple: token imported. Launch Apple Music to sign in.`, and the pill at the top of the setup
page should read "token saved".

**On the first launch after an import, this is normal.** The first run is unpatched on purpose
while the patch is prepared. Leave the app alone and watch the toasts:

1. `setting up patch (first run, ~15s). Please wait...`
2. `patch ready - restarting Apple Music...` (the app closes and reopens by itself)
3. `patch active - sign in with your Apple ID.`

Do not close the app yourself during this.

**A toast asks you to close and reopen (or open) Apple Music.** The automatic restart could not
run. Do what the toast says; the patch is already prepared and the next launch uses it.

**The app is patched but still asks you to sign in.** The token may be expired, cut off when
copied, or from an Apple ID without an active subscription. [Start over](#starting-over) and
import again. ps5apple does not provide a subscription; Apple's servers check yours on every
request.

**`patch setup failed. Report: …/diagnostics`** (or, if the console's LAN address is unknown,
**`patch setup failed - see log. Reload the payload to retry.`**) Reload `ps5apple.elf` and open
Apple Music again. If it repeats, see [The diagnostics report](#the-diagnostics-report) and
[Logs](#logs).

**`token file unreadable - re-run phone setup.`** Delete the token and repeat the phone setup.

## Playback fails right after a cold boot

Fixed in **v0.1.2**. Earlier builds could fail the first two or three plays after a cold boot with
"the content can't be played... you don't have access or it's no longer available", then work — a
warm-up race in the app's native playback authorisation, not a problem with your subscription. The
v0.1.2 patch re-sends the auth hand-off a few times at startup and always attaches the
music-user-token header, so the first play works (validated on-console, fw 12.00). If you are on an
older build and see this, update to v0.1.2 — or try the track again a couple of times, or close and
reopen Apple Music.

## "Apple Music version not recognized"

The toast is:

```
ps5apple: patch not applied (version not recognized). Report: http://<ps5-ip>:19210/diagnostics
```

Only Apple Music **01.000.035** is supported. The payload hashes the installed app before touching
it and refuses any other build, so a different version is left alone rather than mis-patched —
**nothing on the console is changed**.

- Check the installed version on the console (Options button on the app tile > *Information*). It
  must read `01.000.035`.
- Install `01.000.035`; see [INSTALL_APPLE_MUSIC.md](INSTALL_APPLE_MUSIC.md) for the install path,
  and [README — Supported setup](../README.md#supported-setup) for the exact file hashes.
- Keep automatic updates off so the app is not replaced with a newer build.

### The diagnostics report

On this failure (and on a staging failure — `patch setup failed. Report: …`), **when the console's
LAN address is known**, the payload opens a **diagnostics page on the TV** in the PS5 browser and
writes the same report to `/data/ps5apple/diag-latest.txt`. You can also open it from your phone at
`http://<ps5-ip>:19210/diagnostics` — it has **Copy** and **Download** buttons.

The report is **token-free by construction**. It lists the payload version, the console firmware
(`fw=14.42` and so on, reported since v0.1.4 — older builds show `unknown`; the app-version field
is still `unknown`), file **sizes**, **SHA-256** fingerprints, patch-anchor
positions, and seed/mount **status flags** — and **never** your `media-user-token`, Apple ID,
account, console serial, or IP address. It is never uploaded anywhere; you share it only if you
choose to. A "version not recognized" report shows `reason=hash_gate`, your installed `launcher.js`
hash next to the `expected_launcher_sha256`, and typically `flip_state=other` — which together tell
a maintainer that you have a different app build. Attach it when
[reporting a problem](#reporting-a-problem).

## My token expired

Tokens last roughly 180 days. The pill at the top of the setup page shows the days remaining when
the expiry is known. When it runs out, Apple Music drops back to the sign-in screen.

Sign in again by either path in the [README](../README.md#install-and-use): on the TV (open Apple
Music, pick **Sign in on this TV instead**, sign in with your controller) or from a phone (open the
setup URL from the toast, save the bookmarklet again — it carries the new code — sign in at
`music.apple.com`, tap the bookmark). The patch is prepared again on the next launch, with one
automatic restart.

## Starting over

To remove the saved token, for example before switching to a different Apple ID:

- **From the phone:** open the setup page, enter the current setup code, and press
  **Delete token**.
- **By hand:** delete `/data/ps5apple/seed.json` on the console with FTP or a file manager.

Then sign in again (on the TV or from a phone). Close Apple Music before you delete or replace a
token, so the change is picked up cleanly on the next launch.

Related files, all under `/data/ps5apple/`:

| File | Purpose |
|---|---|
| `seed.json` | Your saved token. Private; never share it. |
| `no_autorestart` | Create this empty file to turn off the automatic first-run restart. |
| `watcher.log`, `capture.log` | Logs, see below. |
| `diag-latest.txt` | Token-free diagnostics report from the last patch failure. Safe to share. |

`amunmount.elf` is an emergency tool that clears a leftover overlay mount if the main payload ever
dies while Apple Music is running. You should not need it in normal use.

## Logs

| File | Contents |
|---|---|
| `/data/ps5apple/watcher.log` | Launch detection, patch preparation, mount and unmount, automatic restart. |
| `/data/ps5apple/capture.log` | One line per request to the setup page: method, path, result, and whether the code matched. |
| `/data/ps5apple/diag-latest.txt` | The token-free diagnostics report from the last patch failure (also served at `/diagnostics`). Safe to share. |

Fetch them with FTP or any file manager payload. **None of these files ever contains your token**;
they record sizes, hashes and outcomes only. `watcher.log` and `capture.log` do contain local
network addresses, which you may remove before sharing; `diag-latest.txt` carries none.

Never share `seed.json`.

## Reporting a problem

Open an issue on the project's GitHub page and include:

- Firmware version and Apple Music app version.
- Which of the eight README steps you reached, and the exact text of the last toast.
- Phone model, OS version, browser name and version (for setup-page and bookmarklet problems).
- `watcher.log` and `capture.log`.
- For a "version not recognized" or "patch setup failed" toast, the token-free diagnostics report
  (`/data/ps5apple/diag-latest.txt`, or **Copy**/**Download** from the `/diagnostics` page).

Do not post your token, `seed.json`, or your Apple ID.
