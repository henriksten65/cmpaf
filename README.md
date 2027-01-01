# cmpaf

Finds files with equal contents. Give it files and directories, and it lists
the groups of identical files, whatever their names.

- Compares the actual contents byte by byte; a checksum is only used to rule
  files out early.
- Only reads files that have the same size as another file.
- Written in C with no dependencies beyond the C library, and meant to also
  run on machines with very little memory.
- Never changes or removes any files itself. It prints lists, or runs a
  program you choose.

## Building

Needs gcc and GNU make. Developed on Linux; also meant to build on Cygwin.

```sh
git clone https://github.com/henriksten65/cmpaf.git
cd cmpaf
make
```

This builds `cmpaf`, and `cmpaf-dbg`, which prints debug messages. There is no
install target: copy `cmpaf` to a directory in your `PATH`.

[NOTES.md](NOTES.md) describes how to set up bash completion.

## Usage

    cmpaf [ options ] [ files ... | dirs ... ]

Without arguments, the current directory is searched. Directories are searched
recursively. Options must come before the files.

```console
$ cmpaf .
0 ./d.txt
1 ./sub/e.txt
0 ./a.txt
1 ./c.txt
2 ./sub/b.txt
```

Each group starts over at index 0. Here `d.txt` and `sub/e.txt` are equal, and
so are `a.txt`, `c.txt` and `sub/b.txt`.

### Common options

| Option | Meaning |
| --- | --- |
| `-v`, `--invert-match` | List the files that have *no* equal file |
| `-x`, `--exec prog` | Run `prog` once per group, with the file names as arguments |
| `-0`, `--null` | End records with NUL instead of newline |
| `-m`, `--max-depth n` | Search at most `n` levels below each directory |
| `--min-file-size n` | Skip files smaller than `n` bytes (default 1, so empty files are skipped) |
| `--max-file-size n` | Skip files larger than `n` bytes |
| `--file-match regex` | Only consider files whose name (without path) matches |
| `--span-fs` | Also search other file systems mounted below the directories |
| `--partitioned-cmp` | Compare two sets of files with each other (see below) |

`cmpaf --help` describes all options, the order within groups and the exit
status.

### Comparing two sets of files

`--partitioned-cmp` goes between the files. Files are then only compared
across the two sets, and only files from the *right* side that have an equal
file on the left are listed, without an index:

```sh
# Files in working_folder that are already in one of the masters
cmpaf master_a master_b --partitioned-cmp working_folder

# Files in working_folder that are in neither
cmpaf -v master_a master_b --partitioned-cmp working_folder
```

### Removing duplicates

Comparison is by contents, not name, so check the list before you remove
anything. These commands use `rm -i`, which asks about each file.

Remove what is already in a master folder:

```sh
cmpaf -0 master_a master_b --partitioned-cmp working_folder | xargs -0 -o rm -i
```

Remove all but the first file of each group (needs GNU grep and sed):

```sh
cmpaf -0 dir | grep -zv '^0 ' | sed -z 's/^[0-9]* //' | xargs -0 -o rm -i
```

Do not use `-x rm` for this: `--exec` passes *every* file in the group,
including the one you want to keep.

## Good to know

- Symbolic links are not followed.
- Of several hard links to the same file, only the first one found is used.
- On Cygwin, FAT and exFAT file systems are refused by default, because their
  inode numbers can't tell files apart. See `--allow-unreliable-fs` in
  `cmpaf --help`.
- The exit status is 0 on success, whether or not equal files were found, and
  15 if some file or directory couldn't be read.

## Tests

```sh
make run_tests            # test suite, and random trees if python3 is found
make run_valgrind_tests   # the same under valgrind, with fewer random trees
```

Test data is made in temporary directories, not in the source tree.
[REVIEW_NOTES.md](REVIEW_NOTES.md) records design decisions and known
limitations.

## License

[MIT](LICENSE): use it as you like, but keep the copyright notice in copies.
The CRC32 code is derived from work by Gary S. Brown; see the notice in
`cmpaf.c`.
