# Apple Music token capture on iPhone / iPad (iOS Shortcut)

On a computer you capture your Apple Music session token with a Safari
bookmarklet. **iOS Safari refuses `javascript:` bookmarklets** ("JavaScript is
not allowed to be used this way"), so on iPhone and iPad you use a **Shortcut**
instead. It reads the token from an open `music.apple.com` tab and sends it to
your console over your local network.

Your token never leaves your devices: the Shortcut reads it in Safari and posts
it straight to your PS5 on the LAN. It is never shown on screen or saved to a
file.

## Why a Shortcut (and not a bookmarklet or a web page)

`music.apple.com` is HTTPS; the PS5 setup server is plain `http://` on a LAN IP.
A `fetch()` from the page's own scripts to that server is blocked as
mixed/insecure content. The Shortcut splits the job across two actions that are
*not* bound by the page's security rules:

1. **Run JavaScript on Webpage** runs inside the Safari tab and reads the
   `media-user-token` cookie (it is not `HttpOnly`, so the page's own scripts
   can read it). It makes no network call — it only returns the token.
2. **Get Contents of URL** is iOS's native HTTP client. Because it is not the
   web page, it is not blocked by the page's HTTPS rule, so it can POST the
   token to your console's plain-HTTP server on the LAN.

## Requirements

- iPhone or iPad on **iOS / iPadOS 15 or later**.
- The phone and the PS5 on the **same local network**.
- Signed in at **music.apple.com** in **Safari**.
- **Settings > Shortcuts > Allow Running Scripts** turned **on**.

## Option A — build it yourself (recommended)

This keeps every step visible and needs no "Allow Untrusted Shortcuts" toggle.

1. **Settings > Shortcuts > Allow Running Scripts: ON.**
2. Open the **Shortcuts** app, tap **+**, rename the new shortcut to
   `Send Apple Music Token to PS5`.
3. **Add Action > Run JavaScript on Webpage.** Paste this into the code field:

   ```js
   var m = document.cookie.match(/(?:^|; )media-user-token=([^;]+)/);
   if (!m) { completion(""); }
   else { var t = m[1]; try { t = decodeURIComponent(t); } catch (e) {} completion(t); }
   ```

4. **Add a Text action.** Type only your console's LAN IP, e.g. `<PS5-IP>`
   (no `http://`, no `:19210`). You only change this if your PS5's IP changes.
5. **Add a Count action**, set it to **Characters**, input = the
   **JavaScript Result** variable.
6. **Add an If action:** `Count` **is less than** `32`. Inside it put
   **Show Alert** ("Open music.apple.com in Safari, sign in, then run this
   again.") then **Stop Shortcut**. Make sure **End If** follows.
7. **Add Ask for Input** (Text), prompt:
   `Enter the 6-character code shown on your PS5`.
8. **Add a Text action:** `http://` + your IP variable + `:19210/seed`
   (so it reads `http://<your-ip>:19210/seed`).
9. **Add Get Contents of URL**, URL = that last Text. Open **Show More**:
   - **Method: POST**
   - **Headers:** add `Accept` = `application/json`
   - **Request Body: Form**
   - Field `nonce` = the **Provided Input** (the entered code)
   - Field `mut` = the **JavaScript Result** (the token)
10. **Add Get Dictionary Value**, key `ok`, from the **Contents of URL**.
11. **Add an If:** `Dictionary Value` **is** `1`. Inside put **Show
    Notification** ("Token sent. Go back to your PS5."). Add **Otherwise >
    Show Alert** ("Re-check the 6-character code and that you're still signed in
    at music.apple.com."). Then **End If**.
12. Open the shortcut's **details (i)**, turn on **Show in Share Sheet**, and
    under accepted types keep only **Safari web pages**. Tap **Done**.

> If success is misreported on your iOS version, the JSON value `true` may read
> as the text `true` instead of `1` — change the If in step 11 to compare
> against `true`.

## Option B — import the shared link

If the release provides an iCloud link, tap it, review the actions, and tap
**Add Shortcut**. Importing a shared shortcut needs
**Settings > Shortcuts > Allow Untrusted Shortcuts** turned on; that switch only
appears after you have run at least one shortcut on the device.

## How to run it (every time)

1. On the PS5, load the payload. It shows a toast like
   `http://<PS5-IP>:19210/#code=XXXXXX`. Note the 6-character code (letters
   A-H J-N P-Z and digits 2-9; no I, L, O, 0 or 1; not case-sensitive).
2. In **Safari**, open **music.apple.com** and make sure you are **signed in**
   (tap your avatar; sign in if needed).
3. Tap the **Share** button, then in the actions row tap
   **Send Apple Music Token to PS5** (swipe left / Edit Actions to find or pin
   it).
4. The first time: tap **Allow** when Safari asks to let the shortcut read the
   page, and tap **Allow** on the **Local Network** prompt.
5. Type the **6-character code** and confirm.
6. On success you see **"Token sent."** Go back to the PS5 — launch Apple Music
   and it signs in (first launch stages the patch and restarts once).

## Troubleshooting

- **"Not signed in" / the token looks empty.** You are not signed in on that
  exact tab. Open `music.apple.com`, tap your avatar, sign in, then run the
  shortcut again from the Share sheet.
- **"Didn't work" alert.** The console rejected the request. The code changes
  every time the payload loads — re-read the current code off the PS5 and make
  sure you are still signed in at music.apple.com, then retry.
- **"Could not connect" / network error.** The phone could not reach the PS5.
  Confirm the console is awake with the payload running, that both devices are
  on the same Wi-Fi, and that the IP in the shortcut matches the PS5 toast.
- **No Local Network prompt, or it was denied.** Go to **Settings > Shortcuts**
  (or **Settings > Privacy & Security > Local Network**) and make sure
  **Local Network** is allowed for Shortcuts. Without it the console cannot be
  reached.
- **Nothing happens / a JavaScript error.** Make sure
  **Settings > Shortcuts > Allow Running Scripts** is on, and run the shortcut
  from the **Safari Share sheet** on an active `music.apple.com` page.

## Note on the http:// address

The console server is plain HTTP on your LAN. iOS Shortcuts' Get Contents of URL
is allowed to make cleartext requests to local addresses once you grant the
Local Network permission above. The token stays on your own network.
