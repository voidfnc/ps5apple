#!/usr/bin/env python3
# ps5apple - build the patched Apple Music (PS5) web frontend.
#
# Copyright (C) 2026 voidfnc
#
# This program is free software: you can redistribute it and/or modify it under
# the terms of the GNU General Public License as published by the Free Software
# Foundation, either version 3 of the License, or (at your option) any later
# version. See <https://www.gnu.org/licenses/>.
#
# Approach modeled on spotless (https://github.com/abhi245y/spotless, GPL-3.0).
#
# ---------------------------------------------------------------------------
# WHAT THIS DOES
#   Takes YOUR OWN dumped, unmodified Apple Music (PS5) frontend files and emits
#   patched copies that let the app sign in and recognise an active subscription
#   while the console is signed out of PlayStation Network, using YOUR OWN Apple
#   ID and YOUR OWN paid Apple Music subscription.
#
#   It makes five edits to app/launcher.js and one to app/Metrics.js:
#     1. first-party-auth : flip Config.supportsFirstPartyAuth() false -> true,
#        so the app uses Apple's own in-app sign-in instead of the Sony
#        PSN-link dialog (which fails offline).
#     2. account-seed     : write a signed-in account record + a cookie jar that
#        carries YOUR media-user-token into the app's own local storage at
#        startup, so account.isSignedIn becomes true with no PSN broker. The app
#        then mints its own developer token and authorises /me calls on your
#        token (Bearer + the media-user-token cookie), exactly as the stock
#        third-party path does.
#     3. subscription-gate: report the subscription as active. You must already
#        hold an active paid subscription; Apple's servers still enforce it on
#        your real token. This only works around the app's offline capability
#        probe, which is unreliable on a non-Apple device.
#     4. auth-warmup-retry: re-send the first-party Authenticate hand-off at
#        1.5/4/9s after music-service init, so the first playback attempt does
#        not race the one-shot native hand-off (the "content can't be played"
#        that used to clear on a second press).
#     5. mut-header       : attach the music-user-token request header on the
#        first-party path too, not only the legacy branch (a safe backstop).
#     6. Metrics.js guard : a one-token null-guard that fixes a boot-time
#        TypeError the app hits in this configuration.
#
# NO APPLE CODE SHIPS IN THIS REPOSITORY. The "anchor" strings below are short
# minified signatures used only to locate each edit in YOUR dump; the injected
# code is original. You supply the dump (from your own device) and your own
# media-user-token.
#
# SECURITY: your media-user-token is secret. It is read from --mut (or the file
# named by --mut-file) and written ONLY into the output launcher.js, which lands
# in out/ (git-ignored). NEVER commit the output, your token, or your dump.
#
# USAGE
#   python -I tools/build_patch.py \
#       --launcher dumps/applemusic-frontend-01.000.035/app/launcher.js \
#       --metrics  dumps/applemusic-frontend-01.000.035/app/Metrics.js \
#       --mut-file /path/to/your.media-user-token \
#       --outdir out
#
#   Then set PATCHED_SHA256 / LAUNCHER_SIZE in payload/src/ps5apple.c to the
#   values this prints, build the payload, and stage out/ as the overlay.
# ---------------------------------------------------------------------------
import sys, os, argparse, hashlib, uuid, json

# --- the supported build (Apple Music PS5 01.000.035) --------------------------
LAUNCHER_ORIG_SHA = "bcc6c3efe9ac5e983a2f6b93774860243064ad8939fc5fac99c484ed4911cf60"
LAUNCHER_ORIG_SIZE = 1268865
FLIP_OFFSET = 17530            # 0-based; 0x31 '1' -> 0x30 '0'
METRICS_ORIG_SIZE = 13380

# minified signatures used only to locate edits (no Apple code is redistributed)
FLIP_FIND   = b"supportsFirstPartyAuth(){return!1}"
FLIP_REPL   = b"supportsFirstPartyAuth(){return!0}"
SEED_ANCHOR = b"const t=e.get(We.d.AMSKIT_LOCAL_STORAGE_VERSION_KEY,null,null);"
ISSUB_FIND  = b"isSubscribed(){return this.subscriptionStatus===He.Enabled}"
ISSUB_REPL  = b"isSubscribed(){return!0}"
METRICS_FIND = b"if(e&&e.disabled)return"
METRICS_REPL = b"if(!e||e.disabled)return"
# auth-warmup-retry: re-send the hand-off at 1.5/4/9s (additive, offset > flip)
AUTHRETRY_FIND = b'ne.C.onTokenUpdated((()=>(0,re.h)(e.cookies,e.iTunes.getBagValue("countryCode"),e.musicSubscription)))}async setupAccountLinking'
AUTHRETRY_REPL = b'ne.C.onTokenUpdated((()=>(0,re.h)(e.cookies,e.iTunes.getBagValue("countryCode"),e.musicSubscription)));for(const _t of[1500,4000,9000])setTimeout((()=>{try{(0,re.h)(e.cookies,e.iTunes.getBagValue("countryCode"),e.musicSubscription)}catch(_){}}),_t)}async setupAccountLinking'
# unconditional music-user-token header (length-neutral: 28 -> 28 bytes)
MUTHDR_FIND = b'else c["music-user-token"]=a'
MUTHDR_REPL = b'a&&(c["music-user-token"]=a)'


def die(msg):
    sys.stderr.write("error: " + msg + "\n")
    sys.exit(1)


def build_launcher(data: bytes, mut: str, storefront: str) -> bytes:
    if len(data) != LAUNCHER_ORIG_SIZE:
        die("launcher.js is %d bytes, expected %d (unsupported build)" % (len(data), LAUNCHER_ORIG_SIZE))
    if hashlib.sha256(data).hexdigest() != LAUNCHER_ORIG_SHA:
        die("launcher.js sha256 does not match the supported 01.000.035 build")
    if data[FLIP_OFFSET:FLIP_OFFSET + 1] != b"\x31":
        die("flip byte is not 0x31; wrong build or already patched")
    if b"ps5diag" in data:
        die("launcher.js already contains injected markers; use a clean dump")
    if '"' in mut or '\\' in mut:
        die("media-user-token contains a character that cannot be embedded safely")

    acct_id = str(uuid.uuid4())
    # 1. first-party flip
    assert data.count(FLIP_FIND) >= 1
    out = data.replace(FLIP_FIND, FLIP_REPL, 1)
    if out[FLIP_OFFSET:FLIP_OFFSET + 1] != b"\x30":
        die("flip did not land at the expected offset")

    # 2. account seed (written via the app's own storage API at AMSKit bootstrap)
    if out.count(SEED_ANCHOR) != 1:
        die("seed anchor not found exactly once")
    seed = (
        'try{'
        'var __id="' + acct_id + '",__mut="' + mut + '",__sf="' + storefront + '";'
        'var __n=new Date().toISOString(),__f=new Date(Date.now()+315360000000).toISOString();'
        'var __acct=[{identifier:__id,identity:{accountId:"UserId_1",username:"UserId_1"},'
        'storefront:{storefront:__sf},properties:{firstName:"",lastName:"",username:"",signedIn:true,activationOrder:0}}];'
        'var __jar={version:"tough-cookie@2.5.0",storeType:"MemoryCookieStore",rejectPublicSuffixes:true,cookies:['
        '{key:"media-user-token",value:__mut,expires:__f,domain:"apple.com",path:"/",secure:true,httpOnly:false,hostOnly:false,creation:__n,lastAccessed:__n}]};'
        'e.set("account.previousAccounts.5",__acct,null);'
        'e.set("ActiveAccount",__id,null);'
        'e.set("cookies."+__id,__jar,null);'
        'e.set("music.gdpr.deviceObject",{consentDate:Date.now(),version:7,dsPersonId:""},null);'
        'e.set(We.d.AMSKIT_LOCAL_STORAGE_VERSION_KEY,2,null);'
        '}catch(_){}'
    ).encode()
    out = out.replace(SEED_ANCHOR, seed + SEED_ANCHOR, 1)

    # 3. subscription gate (your subscription is real; Apple still enforces it on the token)
    if out.count(ISSUB_FIND) != 1:
        die("subscription-gate anchor not found exactly once")
    out = out.replace(ISSUB_FIND, ISSUB_REPL, 1)

    # 4. auth warm-up retry: re-send the first-party Authenticate hand-off at
    #    1.5/4/9s after music-service init, reusing the app's own re.h call, so
    #    the first playback attempt does not race the one-shot native hand-off.
    if out.count(AUTHRETRY_FIND) != 1:
        die("auth-warmup-retry anchor not found exactly once")
    out = out.replace(AUTHRETRY_FIND, AUTHRETRY_REPL, 1)

    # 5. unconditional music-user-token header (first-party path, not only legacy)
    if out.count(MUTHDR_FIND) != 1:
        die("mut-header anchor not found exactly once")
    out = out.replace(MUTHDR_FIND, MUTHDR_REPL, 1)
    return out


def build_metrics(data: bytes) -> bytes:
    if len(data) != METRICS_ORIG_SIZE:
        die("Metrics.js is %d bytes, expected %d (unsupported build)" % (len(data), METRICS_ORIG_SIZE))
    if data.count(METRICS_FIND) != 1:
        die("Metrics.js guard anchor not found exactly once")
    return data.replace(METRICS_FIND, METRICS_REPL, 1)


def main():
    ap = argparse.ArgumentParser(description="Build the patched Apple Music (PS5) frontend.")
    ap.add_argument("--launcher", required=True, help="path to YOUR dumped app/launcher.js")
    ap.add_argument("--metrics", required=True, help="path to YOUR dumped app/Metrics.js")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--mut", help="your media-user-token (secret)")
    g.add_argument("--mut-file", help="file containing your media-user-token")
    ap.add_argument("--storefront", default="143441-1,29", help="X-Apple-Store-Front value (default US)")
    ap.add_argument("--outdir", default="out", help="output directory (git-ignored)")
    a = ap.parse_args()

    mut = a.mut if a.mut is not None else open(a.mut_file, "r", encoding="utf-8").read().strip()
    if not mut:
        die("empty media-user-token")

    with open(a.launcher, "rb") as f:
        launcher = build_launcher(f.read(), mut, a.storefront)
    with open(a.metrics, "rb") as f:
        metrics = build_metrics(f.read())

    os.makedirs(a.outdir, exist_ok=True)
    lpath = os.path.join(a.outdir, "launcher.js")
    mpath = os.path.join(a.outdir, "Metrics.js")
    with open(lpath, "wb") as f:
        f.write(launcher)
    with open(mpath, "wb") as f:
        f.write(metrics)

    lsha = hashlib.sha256(launcher).hexdigest()
    msha = hashlib.sha256(metrics).hexdigest()
    print("wrote %s" % lpath)
    print("  launcher.js  size=%d  sha256=%s" % (len(launcher), lsha))
    print("wrote %s" % mpath)
    print("  Metrics.js   size=%d  sha256=%s" % (len(metrics), msha))
    print("")
    print("Set these in payload/src/ps5apple.c, then rebuild the payload:")
    print('  #define PATCHED_SHA256 "%s"' % lsha)
    print("  #define LAUNCHER_SIZE  %dLL" % len(launcher))
    print("")
    print("The launcher.js above contains your media-user-token. Do NOT commit out/.")
    # machine-readable summary for scripting (also git-ignored under out/)
    with open(os.path.join(a.outdir, "build-info.json"), "w", encoding="utf-8") as f:
        json.dump({
            "launcher": {"size": len(launcher), "sha256": lsha},
            "metrics": {"size": len(metrics), "sha256": msha},
            "storefront": a.storefront,
        }, f, indent=2)


if __name__ == "__main__":
    main()
