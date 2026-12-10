# Review notes

Decisions from code reviews, so later reviews don't raise them again.

## Intentional

- `cmpaf_test.sh`, `run_err ()`: `2>&1 >/dev/null` (shellcheck SC2069) is
  deliberate: it captures stderr only and discards stdout.
- `cmpaf_test.sh`: `ulimit -s` (shellcheck SC3045, not POSIX) is used only
  behind a check that it works; the tests skip otherwise.
- `gcc -fanalyzer` "use of uninitialized value '*p'" in `crc32()`: false
  positive.  `crc32()` only gets a successful mapping, or `g_fd_buf` after
  `read_fully()` filled all of it (`crc32_fd()` returns before otherwise).
- `-Wcast-qual` / `-Wwrite-strings` / `-Wdiscarded-qualifiers` warnings
  (qsort comparators, `exp_tbl`, `collect_entry_info_pathless(".")`): const
  nits, not bugs; nothing writes through those pointers.
- `crc32()` is `noinline` on purpose: inlined into `mapped_crc32()` it
  triggers gcc's `-Wclobbered` (its variables would live in a function
  that calls `sigsetjmp()`).
- Under ASan, the LD_PRELOAD tests need
  `ASAN_OPTIONS=verify_asan_link_order=0`; that is ASan's rule, not a bug.
- A directory reached again is traversed again only if it is now reached
  at a smaller depth and `--max-depth` or the nesting limit (stack size)
  may have cut its first traversal short; otherwise it was traversed
  completely the first time.

## Won't fix (owner's decision, 2026-12-10)

- Comparison time is quadratic when many same-size files share their first
  8 KiB but differ later (e.g. 800 one-MiB files: ~41 s).  A fix would
  read the candidates block by block in step (one descriptor and buffer per
  file) or hash whole files first (reads real duplicates twice).  Left as
  is: the case is rare, and cmpaf is meant to need little memory.

## Open (needs a decision by the owner)

- Cygwin: `UNRELIABLE_INODE_FS` lists only `vfat exfat`.  Cygwin may also
  make up inode numbers on other file systems (possibly netapp, CD-ROM/UDF,
  some SMB shares).  Unverified.
