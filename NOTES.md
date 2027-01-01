# Notes

## Bash completion for cmpaf's arguments

Bash completes a command's arguments with a function registered by
`complete`.  Two ways to get completion for cmpaf:

### Quick: let bash-completion read `--help`

With the bash-completion package (Linux distributions; on Cygwin, the
`bash-completion` package in setup), one line, e.g. in `~/.bashrc`:

    complete -F _comp_complete_longopt cmpaf     # bash-completion 2.12 and newer
    complete -F _longopt cmpaf                   # older versions

It runs `cmpaf --help`, picks the `--long-options` out of it and
completes those; otherwise file names.  It doesn't know the short
options, which options take an argument, or that options must come
before the files.

### Better: a function for cmpaf

Knows the short options, completes program names after `-x`/`--exec`,
nothing (no file names) after options that take a number or a regular
expression, and after the first file only `--partitioned-cmp` (cmpaf
refuses other options there).  Needs no extra package.

```bash
# bash completion for cmpaf
_cmpaf()
{
    local cur=${COMP_WORDS[COMP_CWORD]}
    local prev=${COMP_WORDS[COMP_CWORD-1]}
    local opts='-h --help -V --version -s --settings -m --max-depth -x --exec
        --max-exec-params --min-file-size --max-file-size --file-match
        -p --print-entries --print-progress -v --invert-match
        --dont-print-open-error --print-comments --print-summary --span-fs
        --allow-unreliable-fs --partitioned-cmp -0 --null --'
    local i files=

    # The argument of an option
    case $prev in
        -x|--exec)
            COMPREPLY=($(compgen -c -- "$cur" | sort -u)) ; return ;;
        -m|--max-depth|--max-exec-params|--min-file-size|--max-file-size|--file-match)
            compopt +o default 2>/dev/null ; COMPREPLY=() ; return ;;
    esac
    # Options must come before the files (only --partitioned-cmp may
    # come between them); '--' ends the options
    for ((i = 1; i < COMP_CWORD; i++)); do
        case ${COMP_WORDS[i]} in
            -m|--max-depth|-x|--exec|--max-exec-params|--min-file-size|--max-file-size|--file-match)
                ((i++)) ;;
            --) files=yes ; break ;;
            -*) ;;
            *) files=yes ; break ;;
        esac
    done
    if [[ $cur == -* ]]; then
        if [[ -z $files ]]; then
            COMPREPLY=($(compgen -W "$opts" -- "$cur"))
        else
            COMPREPLY=($(compgen -W '--partitioned-cmp' -- "$cur"))
        fi
        return
    fi
    # Files and directories: bash's own completion (-o default)
    COMPREPLY=()
}
complete -o bashdefault -o default -F _cmpaf cmpaf
```

Install it in one of two ways:

- Save it as `~/.local/share/bash-completion/completions/cmpaf`.
  bash-completion loads it the first time `cmpaf <Tab>` is pressed.
- Without bash-completion: save it anywhere and add
  `source <that file>` to `~/.bashrc`.

Then open a new shell, or `source` the file in the current one.

To keep in sync: the option list in `opts`, and the two lists of options
that take an argument, must follow the options in `main()` in `cmpaf.c`
(and `--help`).  A new option that isn't added still works; it just
isn't completed.

Tested (2026-12-10, bash 5.3) by calling `_cmpaf` with `COMP_WORDS`
set by hand: `cmpaf --ma` → `--max-depth --max-exec-params
--max-file-size`; `cmpaf -v d --p` → `--partitioned-cmp`; `cmpaf -x rm
--nu` → `--null`; after `--` and for file arguments, file names.  Not
tried interactively, or on Cygwin.
