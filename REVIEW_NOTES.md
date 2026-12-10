# Review notes

Decisions from code reviews, so later reviews don't raise them again.

## Intentional

- `cmpaf_test.sh`, `run_err ()`: `2>&1 >/dev/null` (shellcheck SC2069) is
  deliberate: it captures stderr only and discards stdout.
- `cmpaf_test.sh`: `ulimit -s` and `ulimit -n` (shellcheck SC3045, not
  POSIX) are used only behind a check that they work; the tests skip
  otherwise.
- Test data, helper programs and the random trees are made in temporary
  directories (`mktemp -d`, under `$TMPDIR` or `/tmp`), never in the
  source tree, which is a Dropbox folder (owner's request, 2026-12-10).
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
- clang-tidy: `insecureAPI.DeprecatedOrUnsafeBufferHandling` (asks for
  C11 Annex K `fprintf_s` etc., not in glibc or Cygwin), the `strcpy` in
  `collect_entry_info_pathless()` (buffer sized `strlen + 3`),
  "not null-terminated" in `join_path()` (the name's `memcpy` brings the
  NUL), multilevel `void *` conversions (`malloc`/`free`/`qsort`), the
  narrowing `off_t` assignments of `parse_unsigned()` results (range
  checked against `OFF_T_MAX_ULL`) and dead stores: not bugs.
- `ruff` E501 (line length) in `cmpaf_fuzz.py`: style.
- With `--partitioned-cmp`, a size group with files in only one partition
  is not read at all: with `-v` its partition-1 files are listed (even
  unreadable ones, which are then not reported, exit status unaffected),
  like files that have no other file of their size.
- `--exec`: a program killed by a signal (e.g. SIGPIPE, as in
  `cmpaf -x echo dir | head -1`) stops cmpaf at once with status 21, as
  xargs does (owner's decision, 2026-12-10); other failures don't stop it.
- A directory reached again is traversed again only if it is now reached
  at a smaller depth and `--max-depth` or the nesting limit (stack size,
  open files) may have cut its first traversal short; otherwise it was
  traversed completely the first time.

## Won't fix (owner's decision, 2026-12-10)

- Order within a group (which file is index 0, the one kept): stays as
  documented in --help (by directory string, then name; files given as
  arguments come last).  Changing it would change which file the removal
  pipeline keeps.
- Comparison time is quadratic when many same-size files share their first
  8 KiB but differ later (e.g. 800 one-MiB files: ~41 s).  A fix would
  read the candidates block by block in step (one descriptor and buffer per
  file) or hash whole files first (reads real duplicates twice).  Left as
  is: the case is rare, and cmpaf is meant to need little memory.

## Open (needs a decision by the owner)

- Cygwin: `UNRELIABLE_INODE_FS` lists only `vfat exfat`.  Cygwin may also
  make up inode numbers on other file systems (possibly netapp, CD-ROM/UDF,
  some SMB shares).  Also, if Cygwin's mount table lists only drive
  letters (`/cygdrive/x`) and fstab entries, a FAT volume mounted on an
  NTFS folder or reached by a UNC path is matched to the NTFS entry and
  not refused.  Unverified.
