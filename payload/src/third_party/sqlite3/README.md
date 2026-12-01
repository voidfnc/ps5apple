# SQLite amalgamation (vendored)

Source: https://www.sqlite.org/2024/sqlite-amalgamation-3450100.zip (3.45.1, 2024-01-30).
Public domain ("The author disclaims copyright to this source code.").

Only `sqlite3.c` and `sqlite3.h` are vendored here. The ps5apple payload compiles
the amalgamation into the watcher ELF to read the PS5 WebKit cookie jar
(`/user/home/<uid>/webkit/shell/NKCookie.jar.db`) in WAL mode, read-only, after an
on-TV Apple sign-in.

Build flags used in the payload Makefile to keep the binary small and avoid pulling
in features we don't need:

```
-DSQLITE_OMIT_LOAD_EXTENSION
-DSQLITE_OMIT_AUTHORIZATION
-DSQLITE_OMIT_PROGRESS_CALLBACK
-DSQLITE_OMIT_SHARED_CACHE
-DSQLITE_OMIT_DEPRECATED
-DSQLITE_OMIT_TRACE
-DSQLITE_DEFAULT_MEMSTATUS=0
-DSQLITE_THREADSAFE=1
-DSQLITE_TEMP_STORE=2
-DSQLITE_USE_URI=1
```

Do not edit these files; re-vendor a newer amalgamation if upgrading.
