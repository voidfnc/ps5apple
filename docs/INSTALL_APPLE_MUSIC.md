# Installing Apple Music on the PS5 (do this first)

ps5apple patches an Apple Music app that is **already on your console**. It does not install the
app and it ships no copy of it, so before anything else in the [README](../README.md) you need
Apple Music **`01.000.035`** installed and opening on your jailbroken, PSN-signed-out PS5.

**Already have `01.000.035` installed and launching?** Skip this whole guide and go to the
[README](../README.md#install-and-use).

> **What this guide does and doesn't do.** ps5apple ships no Apple code and mirrors no files. This
> is the same method the authors used for their own test console: find the package through a public
> archive that **redirects to Sony's own servers**, download it to a PC, and join the pieces with
> the verifier in this repo. We do not host the package and we publish no direct download link. You
> download your own copy, for the console you own.

---

## The short version

1. **Get the package** — download Apple Music `01.000.035` from prosperopatches (it redirects to
   Sony's CDN) and merge the pieces into one `.pkg`. Easiest with `fetchpkg-gui`.
2. **Install it** — from a USB stick via Debug Settings, or over the network with the PS5Upload
   engine.
3. **Open it once, online** — let it reach the sign-in screen so it downloads its web frontend.
   Don't sign in yet.
4. **Make sure the tile says "Play"** — if it says "View product", activate an offline account first.
5. **Turn off auto-updates** so the app can't be replaced with a version the patch won't recognise.

Then continue in the [README](../README.md#install-and-use) to load the payload and sign in.

Steps 1–5 are spelled out below.

---

## Before you start

You need:

- A **jailbroken PS5** with an ELF loader and Debug Settings enabled — Payload Manager, etaHEN, or
  elfldr all qualify. Relapse covers fw 7.00–13.60; ElNino covers fw 14.00–14.42.
- A **PC**. The download/merge tools are Windows-friendly; the merger is plain Python and runs
  anywhere.
- **Either** a USB stick formatted **exFAT** (for the console-side install) **or** the PS5Upload
  engine (to install over the network).
- **Internet on the console, without PSN sign-in.** On first launch the app fetches its web frontend,
  so Apple's hosts must resolve. If you run a DNS blocker, make sure it leaves `*.apple.com` alone —
  a blocker that over-reaches leaves the app stuck with `WV-109144-9` / `NW-102261-2`. If you use
  **nanoDNS**, confirm it only sinkholes PlayStation hosts.

---

## Step 1 — Get the package (version `01.000.035`)

**Install `01.000.035` and nothing newer.** ps5apple supports only that build; the payload
hash-checks the app and refuses any other version rather than mis-patch it.

Why this exact build: `01.000.035` (≈130 MB, required firmware `12.00.00.43`) is the **highest
Apple Music build that runs on firmware 12.00**. PlayStation's "required firmware" is a *minimum*, so
`01.000.035` is also expected to install on firmware newer than 12.00 — that's why one app version is
meant to cover the whole jailbreak range (12.00–14.42). **Install `01.000.035` even if your firmware
would allow a newer build**; newer builds raise the firmware floor (`.036`→12.40, `.037`→12.70,
`.038`→13.00, `.039`→14.00) and are **not** supported by the patch. On fw 14.00–14.42 the newest
installable build is `.039`; install `.035` anyway — the patch only accepts that frontend. The full
version→firmware table and the firmware caveats are in [COMPATIBILITY.md](COMPATIBILITY.md).

### Where it comes from

PS5 app packages live on Sony's own CDN (`*.playstation.net`), reachable without a PSN sign-in but
addressed by a per-title UUID you can't guess from the title ID. **prosperopatches.com** is the
discovery layer: it catalogues every version of every title and **redirects to Sony's servers** — it
hosts nothing itself. Apple Music is listed there under title ID **`PPSA03622`**.

A retail package arrives in pieces, which you download into one folder and then join:

| Piece | Magic | What it is |
|---|---|---|
| main `.pkg` | `\x7fFIH` | the package container |
| `_sc.pkg` | `\x7fCNT` | the system-container piece (holds `param.json`) |
| `.crc` | — | one CRC32C per 64 KiB block, used to verify the download |

(`-DP.pkg`, if present, is ignored.)

The archive's links sit behind Cloudflare Turnstile, so **a human has to click through them in a real
browser** — automated fetchers get "Verification failed." Pick one of the two routes below.

### Route A — `fetchpkg-gui` (recommended, easiest on Windows)

[`drakmor/fetchpkg-gui`](https://github.com/drakmor/fetchpkg-gui) does the whole download-and-merge
for you; the only thing you do by hand is clear one "I'm human" check. **Most people should use this.**

1. **Download and run fetchpkg-gui** on your PC (grab the latest build from its
   [GitHub page](https://github.com/drakmor/fetchpkg-gui)).
2. **Find Apple Music** — search for title ID **`PPSA03622`** and select version **`01.000.035`**
   (required firmware `12.00.00.43`). **Do not pick a newer build** — the patch only accepts
   `01.000.035`.
3. **Clear the one human check.** A prosperopatches page opens in a real browser window; complete the
   **"I'm human" / Verify** box. That's the only manual step.
4. **Let it finish.** It downloads the pieces straight from Sony's CDN and merges them. When it's
   done you have **one merged `.pkg`** — that's the file you install in Step 2.

That's the whole download. Skip Route B unless you'd rather do it by hand.

### Route B — download the pieces, merge with this repo's tool

1. In your own browser, open `prosperopatches.com`, find Apple Music (`PPSA03622`), and expand the
   **`01.000.035`** entry (required firmware `12.00.00.43`).
2. Clear the Turnstile check and download the three pieces (main `.pkg`, `_sc.pkg`, `.crc`) into one
   **empty** folder. Keep their original filenames, and keep only this one version in the folder.
   - CLI alternative: [`ps5-payload-dev/fetchpkg`](https://github.com/ps5-payload-dev/fetchpkg) takes
     the manifest URL you copy from the page.
3. Merge and verify with the tool in this repo:

   ```
   python tools/merge_pkg.py <folder-with-the-pieces> \
       --output AppleMusic-PPSA03622-01.000.035.pkg \
       --expect-version 01.000.035
   ```

   `merge_pkg.py` joins the pieces **byte-for-byte** — no patching, signing, or decrypting. It checks
   the `FIH`/`CNT` magics, that the main piece is 64 KiB-aligned, that the embedded `param.json`
   carries the expected title/content ID and version, and **every** CRC32C block, then writes a
   `<output>.json` report with sizes and SHA-256s. It won't overwrite an existing output and rejects
   symlinks or a stray extra `.pkg` in the folder.

   > The CRC pass is pure Python and runs at a few MB/s, so a ~130 MB package takes a little while —
   > that's normal. A CRC match proves the pieces are internally consistent, not that they're
   > authentic; authenticity is Sony's signature, which the console checks at install time.

### Check you got the right file (optional)

A byte-for-byte merge of `01.000.035` made with this repo's `merge_pkg.py` has this SHA-256:

```
f3fa04682b5c98f90ba3f295d218a0353955a4f6278caade98ee598104891613
```

Compare yours:

```
Get-FileHash AppleMusic-PPSA03622-01.000.035.pkg -Algorithm SHA256   # Windows PowerShell
sha256sum AppleMusic-PPSA03622-01.000.035.pkg                        # Linux / macOS
```

If it matches, you have the exact package ps5apple was tested against. If you used **Route A**
(fetchpkg-gui) the value can differ by harmless container padding — that's fine. However you got it,
the real authenticity check is **Sony's own signature, which the console verifies at install**, so a
file that reads `01.000.035` and installs cleanly is good to go.

✅ **Done with Step 1 when** you have one merged `.pkg` (plus, from Route B, its `.json` report).

---

## Step 2 — Install it on the console

Retail Sony-signed packages install on an exploited console as-is — no fake-package conversion needed.

- **USB:** copy the merged `.pkg` to the root of an exFAT USB stick, plug it into the PS5, then go to
  Settings → **Debug Settings → Game → Package Installer** and pick the file.
- **Network:** install it with the PS5Upload engine or a package-installer payload.

✅ **Done with Step 2 when** the Apple Music tile is on the home screen. Confirm the version:
Options button on the tile → **Information** → it should read `01.000.035`.

---

## Step 3 — First launch (fetch the frontend)

Open Apple Music **once, with the console online**, and let it reach its sign-in screen. That is what
makes it download its web frontend into the on-disk cache that ps5apple later reads and patches.

- **Don't sign in yet**, and you **don't** need ps5apple loaded for this step — you just need the app
  to pull its frontend down.
- If you get a connection error instead of the sign-in screen, your DNS is blocking Apple's hosts —
  see the nanoDNS note under [Before you start](#before-you-start).

✅ **Done with Step 3 when** the app reaches Apple's "sign in / start free trial" screen.

---

## Step 4 — Make sure it will open ("Play" vs "View product")

Installing a title isn't the same as being licensed to launch it:

- If the tile shows **Play**, you're set — skip to Step 5.
- If it shows **View product** (or the app installs but won't open), the console has no entitlement
  for it yet. Two ways to fix it:
  - **Activated local account** — if your account is activated (e.g. a real PSN link done earlier),
    installed free apps show Play with nothing extra to do.
  - **Offline account activation** (the community method) — create a fresh offline user and run a
    standalone activator ELF (for example `ps5-account-activator` / `offact`) from your payload
    loader, then reboot. Still "View product" afterwards? Redo the activation and reboot.

> This is a Sony entitlement step, independent of ps5apple. ps5apple does not provide, bundle, or
> script account activation; it's described here only because a PSN-offline console needs the app to
> be launchable before there's anything to patch. Keep a jailbroken console signed out of PSN.

✅ **Done with Step 4 when** the Apple Music tile shows **Play**.

---

## Step 5 — Keep it from breaking (turn off updates)

So the app isn't silently replaced with a build the patch doesn't recognise:

- Settings → **Saved Data and Game/App Settings → Automatic Updates** → turn off **Auto-Download**.
- Settings → **System → Power Saving → Features Available in Rest Mode** → turn off **Stay Connected
  to the Internet**.
- **Do not update the console firmware past the line your jailbreak supports.** There are reports of
  an online media-app licence check on newer firmware (`CE-100096-6`).

---

## You're done — now set up ps5apple

Once Apple Music `01.000.035` is installed and launches to its sign-in screen, this guide is finished.
Continue in the [README](../README.md#install-and-use): load `ps5apple.elf`, then sign in **on the
TV in the PS5's own browser** (the recommended, no-phone path) — or capture your token from a phone —
and the patch is applied on the next launch.

---

*Independent community project, not affiliated with or endorsed by Apple Inc. or Sony Interactive
Entertainment. Obtain software only for hardware you own, and use your own paid Apple Music
subscription. See the project [README — Legal](../README.md#legal).*
