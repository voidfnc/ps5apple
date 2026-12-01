/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - embedded on-TV setup wizard, served at GET /wizard.
 *
 * This page is meant to be opened in the PS5's own system browser (the watcher
 * can launch it with sceSystemServiceLaunchWebBrowser) so the owner sees setup
 * guidance and live status on the TV. It is a big, 10-foot layout that leads
 * with the on-TV sign-in button (the recommended, no-phone path) and offers a
 * QR of the setup URL plus the three steps as the phone/computer alternative.
 * A status line polls GET /status and flips to a success panel once a token has
 * been captured.
 *
 * Like setup_html.c this is a TEMPLATE: http_server.c substitutes
 *     {{PS5_HOST}}  -> the validated request Host: value (ip[:port])
 *     {{NONCE}}     -> the current 6-char setup code
 * so the QR encodes this console's address and the current code. Keep the page
 * free of any other "{{" sequence. Authoring rules match setup_html.c: single
 * quotes in HTML/JS, no backslashes.
 *
 * Copyright (C) 2026 voidfnc
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <stddef.h>

const char g_wizard_html[] =
"<!doctype html>\n"
"<html lang='en'>\n"
"<head>\n"
"<meta charset='utf-8'>\n"
"<meta name='viewport' content='width=device-width, initial-scale=1'>\n"
"<title>ps5apple setup</title>\n"
"<style>\n"
":root{color-scheme:dark}\n"
"*{box-sizing:border-box}\n"
"html,body{height:100%}\n"
"body{margin:0;font:20px/1.5 system-ui,-apple-system,'Segoe UI',sans-serif;\n"
"  background:radial-gradient(circle at 50% 0,#1a1f2b,#0c0e13);color:#eef1f6;\n"
"  display:flex;align-items:center;justify-content:center;padding:3vmin}\n"
".card{width:100%;max-width:60rem;text-align:center}\n"
"h1{margin:0 0 .2em;font-size:clamp(1.8rem,5vmin,3rem);color:#fff}\n"
".sub{color:#aeb6c6;font-size:clamp(1rem,2.4vmin,1.4rem);margin:0 0 4vmin}\n"
".big{font-size:clamp(1.3rem,3.4vmin,2rem);font-weight:600;margin:0 0 3vmin}\n"
"#qr{background:#fff;padding:18px;display:inline-block;border-radius:16px;\n"
"  box-shadow:0 10px 40px rgba(0,0,0,.5)}\n"
"#qr svg{width:clamp(200px,32vmin,320px);height:clamp(200px,32vmin,320px);\n"
"  display:block}\n"
"ol{display:inline-block;text-align:left;margin:4vmin 0 0;padding-left:1.4em;\n"
"  font-size:clamp(1rem,2.4vmin,1.35rem);line-height:1.8;max-width:34rem}\n"
"li{margin:.3em 0}\n"
".pill{display:inline-block;margin-top:3vmin;padding:.5em 1.3em;border-radius:99px;\n"
"  background:#23262e;color:#cfd7e6;font-size:clamp(1rem,2.4vmin,1.35rem);\n"
"  border:1px solid #3a4150}\n"
".pill.ok{background:#12381f;color:#9df0bd;border-color:#2f8f55}\n"
".pill.wait::before{content:'';display:inline-block;width:.8em;height:.8em;\n"
"  margin-right:.5em;border-radius:50%;border:2px solid #6aa9ff;\n"
"  border-top-color:transparent;vertical-align:-.1em;animation:spin 1s linear infinite}\n"
"@keyframes spin{to{transform:rotate(360deg)}}\n"
".check{font-size:clamp(3rem,9vmin,5rem);line-height:1;color:#5fe0a0;margin:0 0 2vmin}\n"
".host{color:#8a93a6;font-size:clamp(.85rem,1.8vmin,1.05rem);margin-top:4vmin}\n"
"code{background:#20242e;padding:.08em .4em;border-radius:5px}\n"
".or{color:#6c7488;font-size:clamp(.95rem,2vmin,1.15rem);margin:3vmin 0 2vmin}\n"
"#tvbtn{font:inherit;font-size:clamp(1.05rem,2.6vmin,1.4rem);font-weight:600;\n"
"  padding:.75em 1.6em;border-radius:12px;border:1px solid #3a4150;\n"
"  background:#23262e;color:#cfd7e6;cursor:pointer}\n"
"#tvbtn:focus{outline:2px solid #6aa9ff;outline-offset:3px}\n"
".tvhint{color:#8a93a6;font-size:clamp(.9rem,1.9vmin,1.1rem);margin:1.6vmin auto 0;max-width:40rem}\n"
"</style>\n"
"</head>\n"
"<body>\n"
"<div class='card'>\n"
"<h1>ps5apple &mdash; Apple Music setup</h1>\n"
"<p class='sub'>Sign in with your own Apple ID while signed out of PlayStation Network.</p>\n"
"\n"
"<div id='waiting'>\n"
"<p class='big'>Sign in right here on your TV</p>\n"
"<button id='tvbtn' type='button'>Sign in on this TV</button>\n"
"<p class='tvhint'>Opens Apple sign-in on your PS5. Sign in at\n"
"<code>music.apple.com</code> with your controller, then close the card with the\n"
"controller &mdash; the payload picks up your token on its own. No phone needed.</p>\n"
"<p id='status' class='pill wait' role='status' aria-live='polite'>Waiting for your token&hellip;</p>\n"
"<p class='or'>&mdash;&nbsp; or use a phone / computer &nbsp;&mdash;</p>\n"
"<div id='qr' aria-label='Setup QR code'></div>\n"
"<ol>\n"
"<li>Scan the code above with a phone's camera, or open the setup address on any\n"
"device on your network.</li>\n"
"<li>Sign in at <code>music.apple.com</code> with your Apple ID.</li>\n"
"<li>Send your token (bookmarklet on a computer, the iOS Shortcut on iPhone,\n"
"or paste). This screen updates on its own.</li>\n"
"</ol>\n"
"</div>\n"
"\n"
"<div id='done' style='display:none'>\n"
"<p class='check'>&#10003;</p>\n"
"<p class='big'>Token received</p>\n"
"<p class='sub' id='donesub'>Launch <b>Apple Music</b> on your PS5 to finish signing in.</p>\n"
"</div>\n"
"\n"
"<p class='host'>Served by your PS5 at <code>{{PS5_HOST}}</code>. Setup code <code>{{NONCE}}</code>.</p>\n"
"</div>\n"
"\n"
"<script src='/qrcode.min.js'></script>\n"
"<script>\n"
"(function(){\n"
"'use strict';\n"
"function $(id){return document.getElementById(id);}\n"
"var NONCE='{{NONCE}}';\n"
"try{\n"
"  var url=location.protocol+'//'+location.host+'/#code='+NONCE;\n"
"  if(typeof qrcode!=='undefined'){\n"
"    var q=qrcode(0,'M');q.addData(url);q.make();\n"
"    $('qr').innerHTML=q.createSvgTag({cellSize:6,margin:2,scalable:true});\n"
"  }\n"
"}catch(e){}\n"
"var seeded=false;\n"
"function toDone(j){\n"
"  if(seeded){return;}\n"
"  seeded=true;\n"
"  $('waiting').style.display='none';\n"
"  if(j&&j.expiresAt){\n"
"    var t=Date.parse(j.expiresAt);\n"
"    if(!isNaN(t)){\n"
"      $('donesub').innerHTML='Launch <b>Apple Music</b> on your PS5 to finish '+\n"
"        'signing in. Token valid ~'+Math.max(0,Math.round((t-Date.now())/86400000))+' days.';\n"
"    }\n"
"  }\n"
"  $('done').style.display='block';\n"
"}\n"
"function poll(){\n"
"  fetch('/status',{cache:'no-store'}).then(function(r){return r.json();})\n"
"  .then(function(j){\n"
"    if(j&&j.seeded){toDone(j);}\n"
"    else{var s=$('status');if(s){s.textContent='Waiting for your token\\u2026';s.className='pill wait';}}\n"
"  }).catch(function(){\n"
"    var s=$('status');if(s&&!seeded){s.textContent='Connecting to PS5\\u2026';s.className='pill';}\n"
"  });\n"
"}\n"
"poll();\n"
"setInterval(poll,3000);\n"
"var btn=$('tvbtn');\n"
"if(btn){btn.addEventListener('click',function(){\n"
"  try{btn.disabled=true;btn.textContent='Opening Apple sign-in\\u2026';}catch(e){}\n"
"  location.href='https://music.apple.com';\n"
"});}\n"
"})();\n"
"</script>\n"
"</body>\n"
"</html>\n";

const size_t g_wizard_html_size = sizeof(g_wizard_html) - 1;
