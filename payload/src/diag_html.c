/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - embedded diagnostics page, served at GET /diagnostics.
 *
 * Shown when patching fails (e.g. an unrecognized Apple Music build). It lets
 * the owner read the privacy-scrubbed diagnostic report and send it to us in a
 * GitHub issue so we can add support for their firmware / app version.
 *
 * The page is a TEMPLATE: http_server.c substitutes {{PS5_HOST}} (the validated
 * request Host: value). It does NOT embed the report or the nonce; its JS
 * fetches the report from GET /diagnostics.txt, so this file never contains any
 * runtime data. Authoring rules match wizard_html.c: single quotes in HTML/JS,
 * no backslashes (except JS \\u / \\n escapes).
 *
 * Nothing is uploaded by the page or the console: the owner reads the report,
 * copies or downloads it, and chooses whether to attach it to an issue.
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

const char g_diag_html[] =
"<!doctype html>\n"
"<html lang='en'>\n"
"<head>\n"
"<meta charset='utf-8'>\n"
"<meta name='viewport' content='width=device-width, initial-scale=1'>\n"
"<title>ps5apple diagnostics</title>\n"
"<style>\n"
":root{color-scheme:dark}\n"
"*{box-sizing:border-box}\n"
"body{margin:0;font:16px/1.55 system-ui,-apple-system,'Segoe UI',sans-serif;\n"
"  background:radial-gradient(circle at 50% 0,#1a1f2b,#0c0e13);color:#eef1f6;\n"
"  padding:4vmin 3vmin}\n"
".card{max-width:46rem;margin:0 auto}\n"
"h1{margin:0 0 .15em;font-size:clamp(1.4rem,4vmin,2rem);color:#fff}\n"
".sub{color:#aeb6c6;margin:0 0 1.6em}\n"
".row{display:flex;gap:1rem;flex-wrap:wrap;align-items:flex-start}\n"
"#qr{background:#fff;padding:12px;border-radius:12px;display:none}\n"
"#qr svg{width:150px;height:150px;display:block}\n"
".steps{margin:0 0 1.4em;padding-left:1.3em;color:#cfd7e6}\n"
".steps li{margin:.35em 0}\n"
".btns{display:flex;gap:.7rem;flex-wrap:wrap;margin:.4em 0 1.2em}\n"
"button,a.btn{font:inherit;font-weight:600;padding:.6em 1.1em;border-radius:10px;\n"
"  border:1px solid #3a4150;background:#23262e;color:#cfd7e6;cursor:pointer;\n"
"  text-decoration:none;display:inline-block}\n"
"button.primary{background:#1d4ed8;border-color:#2b5cf0;color:#fff}\n"
"button:focus,a.btn:focus{outline:2px solid #6aa9ff;outline-offset:2px}\n"
"#issue{display:none}\n"
"textarea{width:100%;height:16rem;background:#0f1218;color:#cbd3e1;\n"
"  border:1px solid #2a313d;border-radius:10px;padding:.8em;font:13px/1.5\n"
"  ui-monospace,Menlo,Consolas,monospace;resize:vertical}\n"
".note{color:#8a93a6;font-size:.92rem;margin:.6em 0}\n"
".note b{color:#cfd7e6}\n"
".ok{color:#9df0bd}\n"
".none{color:#ffd27d}\n"
"code{background:#20242e;padding:.08em .4em;border-radius:5px}\n"
"</style>\n"
"</head>\n"
"<body>\n"
"<div class='card'>\n"
"<h1>Apple Music couldn't be patched</h1>\n"
"<p class='sub'>Nothing on your console was changed. Send us this report and we\n"
"can add support for your firmware / app version.</p>\n"
"\n"
"<div class='row'>\n"
"<div id='qr' aria-label='Open on another device'></div>\n"
"<ol class='steps'>\n"
"<li><b>Copy</b> the report (or <b>Download</b> it).</li>\n"
"<li>Open a <b>GitHub issue</b> and paste it into the report box.</li>\n"
"<li>That's it &mdash; you choose what to share; nothing is sent automatically.</li>\n"
"</ol>\n"
"</div>\n"
"\n"
"<div class='btns'>\n"
"<button id='copy' class='primary' type='button'>Copy report</button>\n"
"<a class='btn' href='/diagnostics.txt' download='ps5apple-diagnostics.txt'>Download</a>\n"
"<button id='issue' type='button'>Open GitHub issue</button>\n"
"</div>\n"
"\n"
"<p class='note'><b>What's in it:</b> firmware and app version, file fingerprints\n"
"(SHA-256) and patch-anchor positions, and the payload version. <b>Never included:</b>\n"
"your Apple ID, sign-in token, account, console serial, or IP address. Read it below\n"
"before sharing.</p>\n"
"\n"
"<textarea id='report' readonly spellcheck='false' aria-label='Diagnostic report'>Loading&hellip;</textarea>\n"
"<p class='note' id='msg'></p>\n"
"<p class='note'>Served by your PS5 at <code>{{PS5_HOST}}</code>.</p>\n"
"</div>\n"
"\n"
"<script src='/qrcode.min.js'></script>\n"
"<script>\n"
"(function(){\n"
"'use strict';\n"
"function $(id){return document.getElementById(id);}\n"
/* Set ISSUE_URL to the repo's compat-report New Issue URL when the project is
 * public; while empty the button stays hidden. */
"var ISSUE_URL='';\n"
"var ta=$('report'),msg=$('msg');\n"
"fetch('/diagnostics.txt',{cache:'no-store'}).then(function(r){\n"
"  if(!r.ok){throw new Error('none');}return r.text();\n"
"}).then(function(t){\n"
"  ta.value=t;\n"
"}).catch(function(){\n"
"  ta.value='';\n"
"  ta.placeholder='No diagnostics recorded. If Apple Music failed to patch, open it once and come back here.';\n"
"  msg.className='note none';\n"
"  msg.textContent='No report yet.';\n"
"});\n"
"$('copy').addEventListener('click',function(){\n"
"  if(!ta.value){return;}\n"
"  try{\n"
"    ta.focus();ta.select();ta.setSelectionRange(0,ta.value.length);\n"
"    var done=false;\n"
"    try{done=document.execCommand('copy');}catch(e){done=false;}\n"
"    if(done){msg.className='note ok';msg.textContent='Copied. Now open an issue and paste it.';}\n"
"    else{msg.className='note none';msg.textContent='Press and hold the text above, choose Copy, then open an issue.';}\n"
"  }catch(e){msg.className='note none';msg.textContent='Select the text above and copy it.';}\n"
"});\n"
"if(ISSUE_URL){var b=$('issue');b.style.display='inline-block';\n"
"  b.addEventListener('click',function(){window.open(ISSUE_URL,'_blank','noopener');});}\n"
"try{\n"
"  if(typeof qrcode!=='undefined'){\n"
"    var url=location.protocol+'//'+location.host+'/diagnostics';\n"
"    var q=qrcode(0,'M');q.addData(url);q.make();\n"
"    var el=$('qr');el.innerHTML=q.createSvgTag({cellSize:4,margin:2,scalable:true});\n"
"    el.style.display='inline-block';\n"
"  }\n"
"}catch(e){}\n"
"})();\n"
"</script>\n"
"</body>\n"
"</html>\n";

const size_t g_diag_html_size = sizeof(g_diag_html) - 1;
