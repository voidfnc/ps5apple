/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ps5apple - embedded "token imported" page, served at GET /success after a
 * successful POST /seed (303 redirect target). Static, no placeholders.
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

const char g_success_html[] =
"<!doctype html>\n"
"<html lang='en'>\n"
"<head>\n"
"<meta charset='utf-8'>\n"
"<meta name='viewport' content='width=device-width, initial-scale=1'>\n"
"<title>ps5apple &mdash; token imported</title>\n"
"<style>\n"
":root{color-scheme:dark}\n"
"body{font:17px/1.5 system-ui,-apple-system,'Segoe UI',sans-serif;\n"
"  background:#111;color:#e6e6e6;margin:0;min-height:100vh;\n"
"  display:flex;align-items:center;justify-content:center;text-align:center}\n"
"main{padding:2rem 1.25rem;max-width:28rem}\n"
".ok{width:6rem;height:6rem;line-height:6rem;margin:0 auto 1.25rem;\n"
"  border-radius:50%;background:#12381f;color:#5fdc8a;font-size:3.5rem;\n"
"  border:2px solid #2f8f55}\n"
"h1{margin:0 0 .5rem;font-size:1.6rem;color:#fff}\n"
"p{margin:.4rem 0;color:#cfcfcf}\n"
"a{color:#9cc8ff}\n"
"</style>\n"
"</head>\n"
"<body>\n"
"<main>\n"
"<div class='ok' role='img' aria-label='Success'>&#10003;</div>\n"
"<h1>Token imported</h1>\n"
"<p>Launch Apple Music on your PS5 to sign in.</p>\n"
"<p><a href='/'>Back to setup</a></p>\n"
"</main>\n"
"</body>\n"
"</html>\n";

const size_t g_success_html_size = sizeof(g_success_html) - 1;
