# Installing Apple Music on the PS5 (prerequisite)

ps5apple patches an Apple Music app that is **already installed** on your console. It does not
install the app, and it does not ship a copy of it. This guide explains how to get Apple Music onto
a jailbroken, PSN-signed-out PS5 yourself — the step you do **before** anything else in the
[README](../README.md).

If Apple Music `01.000.035` is already installed and launches on your console, you can skip this
guide and go straight to the [README](../README.md#install-and-use-eight-steps-phone-first).

> **Scope and honesty.** ps5apple ships no Apple code and mirrors nothing. This guide describes the
> same method the project's authors used to obtain their own copy for testing: discover the package
> through a public archive that **redirects to Sony's own servers**, download it to a PC, and join
> the pieces with the verifier in this repo. We do not host the package, and we do not publish a
> direct download link to it. You download your own copy, for the console you own.

---

## What you need

- A jailbroken PS5 with an ELF loader and the Debug Settings menu enabled (the kernel-exploit flag).
  Payload Manager / etaHEN / elfldr all qualify.
- A PC (the download-and-merge tools are Windows-friendly; the merger is plain Python and runs
  anywhere).
- A USB stick formatted **exFAT** (for the console-side install), or the PS5Upload engine.
- Internet on the console **without** PSN sign-in — the app fetches its web frontend on first
  launch, so Apple's hosts must resolve. A DNS payload that over-blocks will leave the app unable to
  load (you would see `WV-109144-9` / `NW-102261-2`). If you run **nanoDNS**, confirm it only
  sinkholes PlayStation hosts and leaves `*.apple.com` alone.

---

## Which version: `01.000.035`

**Install Apple Music `01.000.035` and nothing newer.** ps5apple only supports that build — the
payload hash-checks the app and refuses any other version rather than mis-patch it.

`01.000.035` (≈130 MB, required firmware `12.00.00.43`) is the **highest build that runs on firmware
12.00**. PlayStation's "required firmware" is a *minimum*, so `01.000.035` is also expected to
install and run on firmware newer than 12.00 — which is why one app version is meant to cover the
whole jailbreak range. Newer app builds raise that minimum (`.036`→12.40, `.037`→12.70, `.038`→13.00,
`.039`→14.00) and are **not** supported by ps5apple.

> Keep automatic updates **off** afterwards (Settings → Saved Data and Game/App Settings →
> Automatic Updates → turn off Auto-Download; and Rest Mode → turn off Stay Connected to the
> Internet) so the app is not silently replaced with a build the patch does not recognise.
> **Do not update the console firmware past the line your jailbreak supports**; there are reports of
> an online media-app licence check on newer firmware (`CE-100096-6`).

---

## Where the package comes from

PS5 app updates live on Sony's own content CDN (`*.playstation.net`), reachable without a PSN
sign-in but addressed by a per-title UUID that is not derivable from the title ID. A public archive,
**prosperopatches.com**, is the discovery layer: it catalogues every version of every title and
**redirects to Sony's servers** — it does not mirror the files. Apple Music is listed there under
title ID **`PPSA03622`**.

A retail PS5 package arrives in pieces:

| Piece | Magic | What it is |
|---|---|---|
| main `.pkg` | `\x7fFIH` | the package container |
| `_sc.pkg` | `\x7fCNT` | the system-container piece (holds `param.json`) |
| `.crc` | — | one CRC32C per 64 KiB block, used to verify the download |

(`-DP.pkg`, if present, is ignored.) You download all of these for one version into one folder, then
join them into a single installable `.pkg` with the verifier in this repo.

The archive's download links sit behind Cloudflare Turnstile, so **a human has to click through them
in a real browser** — automated fetchers get "Verification failed." There are two practical routes.

### Route A — `fetchpkg-gui` (easiest on Windows)

[`drakmor/fetchpkg-gui`](https://github.com/drakmor/fetchpkg-gui) embeds the prosperopatches page in
a real browser window, so you clear Turnstile once by hand, and it then downloads the pieces from
Sony's CDN and merges them for you. Point it at Apple Music `01.000.035`, let it finish, and you have
a single merged `.pkg`. This is the route most people should use.

### Route B — download the pieces, merge with this repo's tool

1. In your own browser, open `prosperopatches.com`, find Apple Music (`PPSA03622`), and expand the
   **`01.000.035`** entry (required firmware `12.00.00.43`).
2. Clear the Turnstile check and download the three pieces (main `.pkg`, `_sc.pkg`, `.crc`) into one
   empty folder — keep their original filenames, and keep only this one version in the folder.
   - CLI alternative: [`ps5-payload-dev/fetchpkg`](https://github.com/ps5-payload-dev/fetchpkg) takes
     the manifest URL you copy from the page.
3. Merge and verify with the tool in this repo:

   ```
   python tools/merge_pkg.py <folder-with-the-pieces> \
       --output AppleMusic-PPSA03622-01.000.035.pkg \
       --expect-version 01.000.035
   ```

   `merge_pkg.py` joins the pieces **byte-for-byte** — it does no patching, signing or decrypting. It
   checks the `FIH`/`CNT` magics, that the main piece is 64 KiB-aligned, that the embedded
   `param.json` carries the expected title/content ID and version, and **every** CRC32C block, then
   writes a `<output>.json` report with sizes and SHA-256s. It refuses to overwrite an existing
   output and rejects symlinks or a stray extra `.pkg` in the folder. (A CRC match proves the pieces
   are internally consistent, not that they are authentic — that is Sony's signature's job, checked
   by the console at install time.)

   > Note: the CRC32C pass is pure Python and runs at a few MB/s, so verifying a ~130 MB package
   > takes a little while. That is normal.

Either route gives you one merged, Sony-signed `.pkg` ready to install.

---

## Install it on the console

Retail Sony-signed packages install natively on an exploited console — no fake-package conversion.

- **USB:** copy the merged `.pkg` to the root of an exFAT USB stick, plug it into the PS5, then
  Settings → **Debug Settings → Game → Package Installer**, and pick the file.
- **Or** install over the network with the PS5Upload engine / a package-installer payload.

When it finishes, confirm the installed version: Options button on the Apple Music tile →
**Information** → it should read `01.000.035`.

---

## First launch (populate the frontend)

Open Apple Music **once, with the console online**, and let it reach its sign-in screen. This is what
makes it download its web frontend into the on-disk cache that ps5apple later reads and patches. You
do **not** sign in yet and you do **not** need ps5apple loaded for this step — you just need the app
to fetch its frontend.

If the app shows a connection error instead of the sign-in screen, your DNS is blocking Apple's
hosts — see the nanoDNS note under [What you need](#what-you-need).

---

## Licensing: "Play" vs "View product"

Installing a title is not the same as being licensed to launch it. If the app tile shows **Play**,
you are set. If it shows **View product** (or the app installs but will not open), the console has no
entitlement for it:

- The simplest fix is an **activated local account**. If your account is activated (for example via a
  real PSN link done earlier), installed free apps show Play with nothing extra to do.
- Otherwise, offline account activation is the community method: create a fresh offline user and run
  a standalone activator ELF (for example `ps5-account-activator` / `offact`) from your payload
  loader, then reboot. If it still shows "View product" afterwards, redo the activation and reboot.

> This is a Sony entitlement step, independent of ps5apple. ps5apple does not provide, bundle, or
> script account activation; it is described here only because a PSN-offline console needs the app to
> be launchable before there is anything to patch. Keep a jailbroken console signed out of PSN.

---

## Then: set up ps5apple

Once Apple Music `01.000.035` is installed and launches to its sign-in screen, you are done with this
guide. Continue with the
[README](../README.md#install-and-use-eight-steps-phone-first): load `ps5apple.elf`, capture your
own token from your phone (or on the TV), and the patch is applied on the next launch.

---

*Independent community project, not affiliated with or endorsed by Apple Inc. or Sony Interactive
Entertainment. Obtain software only for hardware you own, and use your own paid Apple Music
subscription. See the project [README — Legal](../README.md#legal).*
