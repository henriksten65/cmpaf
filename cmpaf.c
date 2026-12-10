/*
 * This program compares the contents of files and reports which ones
 * have the same content.
 *
 * It is meant to (also) run on machines with very little memory.  And
 * to be somewhat efficient.
 *
 */

/*
 * TODO (not sorted):
 *  - Make number of parameters to execv() flexible but limit at ARG_MAX (through sysconf()?).
 *    N.B.: ARG_MAX is the (character) length of the arguments, not the number of arguments.
 *  - Tests with large files (> 2^32 bytes); see cmpaf_test.sh and cmpaf_fuzz.py
 *    for the existing tests.
 *  - Also output how much space will be deleted if all extraneous copies are removed.
 *  - Add functionality for option '--print-summary'
 */

#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <signal.h>
#include <setjmp.h>
#include <regex.h>
#include <limits.h>
#include <mntent.h>
#ifndef MOUNTED
# define MOUNTED "/etc/mtab"
#endif

#include "cmpaf.h"

/* The release; git tags are named v<version> */
#define CMPAF_VERSION "1.0"

#ifndef PRINT_DBG_MSGS
# define PRINT_DBG_MSGS 0
#endif

#if PRINT_DBG_MSGS
# define DBGMSG(...) printf(__VA_ARGS__)
#else
# define DBGMSG(...) /* debug message not inserted */
#endif

#define ERR_USAGE            0
#define ERR_SETTINGS         0
#define ERR_MAX_DEPTH        1
#define ERR_MAX_EXEC_PARAMS  2
#define ERR_EXEC_PROG        3
#define ERR_TOO_MANY_ENTRIES 4
#define ERR_MIN_FILE_SIZE    5
#define ERR_MAX_FILE_SIZE    6
#define ERR_FILE_MATCH       7
#define ERR_ORIGINAL_DIR     8
#define ERR_OUT_OF_MEMORY_1  9
#define ERR_OUT_OF_MEMORY_2 10
#define ERR_OUT_OF_MEMORY_3 11
#define ERR_OUT_OF_MEMORY_4 12
#define ERR_OUT_OF_MEMORY_5 13
#define ERR_OUT_OF_MEMORY_6 14
#define ERR_READ_FILE       15 /* Exit status: some files couldn't be read */
#define ERR_PARTITIONED_CMP 16
#define ERR_OUT_OF_MEMORY_7 17
#define ERR_CHDIR           18
#define ERR_UNKNOWN_OPTION  19
#define ERR_WRITE           20 /* Exit status: output couldn't be written */
#define ERR_EXEC_FAILED     21 /* Exit status: an --exec program failed */
#define ERR_TOO_MANY_EQUAL  22 /* More equal files than --max-exec-params */
#define ERR_UNRELIABLE_FS   23 /* A file system without reliable inode numbers */
/* #define ERR_FILE_MATCH_CNT   9 */

/* Cygwin: built with -DCYGWIN=1, or detected */
#if defined(__CYGWIN__) && !defined(CYGWIN)
# define CYGWIN 1
#endif

#if CYGWIN == 1
typedef struct stat hs_stat_s;
#define hs_stat_fnc lstat
#define hs_fstat_fnc fstat
#else
typedef struct stat64 hs_stat_s;
#define hs_stat_fnc lstat64
#define hs_fstat_fnc fstat64
#endif

/*
 * File system types (as in the mount table) whose inode numbers can't be
 * trusted to tell files apart: the same file reached by two paths could
 * then be reported as its own duplicate.  cmpaf refuses to work on them.
 * On Cygwin, FAT and exFAT have no file IDs, so Cygwin makes inode numbers
 * up from the path name.  Space-separated; may be set when compiling.
 */
#ifndef UNRELIABLE_INODE_FS
# if CYGWIN == 1
#  define UNRELIABLE_INODE_FS "vfat exfat"
# else
#  define UNRELIABLE_INODE_FS ""
# endif
#endif

/* Maximum number of filename arguments to send to the command-line
 * supplied program to call for each set of equal files */
static uint32_t g_max_execv_parameters = 200;

/* Default number of entries when allocating a new hash table for each
 * new device found */
#define HASH_DEFAULT_SIZE 100000

/* Upper limit for '--max-exec-params' (keeps the argument array size sane) */
#define MAX_EXEC_PARAMS_LIMIT 1000000

/* Largest value of an off_t (signed, any width) */
#define OFF_T_MAX_ULL ((unsigned long long)((((off_t)1 << (sizeof(off_t) * 8 - 2)) - 1) * 2 + 1))

/* Default size when allocating a new memory block for fast-allocating
 * space for our own data */
#define MEM_BLOCK_SIZE 1000000

/* Size of memory buffer to use when comparing files */
#define CMP_BUF_SIZE 1048576

static char *membuf_i = 0;
static char *membuf_j = 0;

/* Maximum number of regular expressions to allow for matching filenames */
/* #define MAX_REGEX_CNT 10 */

typedef enum { FALSE = 0, TRUE = 1 } TBool;

typedef struct EntryInfo_s
{
    char *path;                  /* Directory part; 0 for command-line arguments */
    char *name;                  /* Name in 'path'; the full path once name_is_full is set */
    ino_t ino;                   /* Identity when collected: checked again when the */
    dev_t dev;                   /* file is opened for comparison (open_unchanged()) */
    union
    {
        off_t size;              /* Files */
        uint32_t depth;          /* Directories: the depth it was traversed at */
    };
    struct EntryInfo_s *next;
    uint32_t crc32;
    uint32_t partition : 1;
    uint32_t name_is_full : 1;   /* 'name' includes the path (see compare_group()) */
    uint32_t compared_equal : 1; /* Equal to an earlier entry; skip it as 'i' */
    uint32_t has_match : 1;      /* Equal to at least one other entry */
    uint32_t unreadable : 1;     /* Couldn't be opened/read */
    char type;                   /* 'f' or 'd' */
} EntryInfo;

static char      *original_dir = 0;     /* Only used if original_dir_fd can't be opened */
static int        original_dir_fd = -1;

static char      *g_exec_prog = 0;
static char     **g_argv = 0;
static uint32_t   g_argv_cap = 0;

static TBool      g_check_max_depth = FALSE;
static uint32_t   g_max_depth = 0;

/* Deepest directory nesting that is traversed: the traversal is
 * recursive and keeps a descriptor open per level, so this keeps it within
 * the stack size and the number of open files (see main()) */
static uint32_t   g_max_nesting = 0;

/* A directory was skipped for g_max_nesting: directories reached again
 * at a smaller depth are then traversed again (see add_to_collection()) */
static TBool      g_nesting_limit_hit = FALSE;

/* Stack bytes allowed per nesting level: several times what
 * collect_dir_info() uses (about 450 bytes, gcc -fstack-usage) */
#define STACK_BYTES_PER_LEVEL 2048

/* Descriptors kept free of the traversal (standard streams, the starting
 * directory, the mount table, ...) */
#define NOFILE_RESERVE 16

static TBool      g_print_entries_while_collecting = FALSE;

static TBool      g_print_progress = FALSE;

static TBool      g_print_open_error = TRUE;

static TBool      g_print_comments = FALSE;

static TBool      g_print_summary = FALSE;

/* Some file or directory couldn't be read (or changed while running);
 * makes the exit status ERR_READ_FILE */
static TBool      g_read_error = FALSE;

/* An --exec program failed (couldn't be started or exited with non-zero
 * status); makes the exit status ERR_EXEC_FAILED.  (One killed by a
 * signal stops cmpaf at once, with that status.) */
static TBool      g_exec_error = FALSE;

static uint32_t   g_total_files = 0;
static uint32_t   g_total_dirs = 0;

static TBool      g_check_min_file_size = TRUE;
static off_t      g_min_file_size = 1;

static TBool      g_check_max_file_size = FALSE;
static off_t      g_max_file_size = 0;

static TBool      g_span_filesystems = FALSE;

/* --allow-unreliable-fs: warn about, instead of refusing, file systems
 * listed in UNRELIABLE_INODE_FS */
static TBool      g_allow_unreliable_fs = FALSE;

static TBool      g_partitioned_compare = FALSE;
static TBool      g_current_partition = 0;

static TBool      g_trailing_null = FALSE;

static TBool      g_invert = FALSE;

/*static uint32_t   g_regex_cnt = 0; */
/*static regex_t    g_file_match_regex[MAX_REGEX_CNT]; */
static TBool      g_check_file_match = FALSE;
static regex_t    g_file_match_regex;
static const char *g_file_match_pattern = 0;

static FILE      *g_print_info_fd;

static uint8_t  *g_fd_buf = 0;
static uint32_t  g_fd_buf_len = 0;


static void release_memory_and_exit(int rv);
static void release_memory(void);
static void print_usage_and_exit(const char *progname, int rv);
static TBool parse_unsigned(const char *s, unsigned long long max, unsigned long long *value);
static rlim_t count_open_fds(rlim_t limit);
static void print_settings_and_exit(void);
/* static char *hs_get_current_dir_name(void); */
static void mem_init(void);
static void hash_init(void);
static void hash_deinit(void);
static void mem_deinit(void);
static void collect_entry_info_pathless(char *entry_name);
static void compare_entries(void);
static TBool compare_file_contents(int fd_i, int fd_j,
                                   EntryInfo *entry_i, EntryInfo *entry_j);
static void file_size_readable_init(void);
static int  hs_lstat(const char *path, hs_stat_s *buf);
static void return_to_original_dir(void);
static void ensure_argv_capacity(uint32_t cap);
static void print_unique_entry(const EntryInfo *ei);
static void install_sigbus_handler(void);
static TBool mapped_crc32(const void *buf, size_t n, uint32_t *crc);
static int open_path(const char *path, int flags);

int
main(int argc, char *argv[])
{
    int rv = 0;
    const char *progname = argv[0];
    TBool end_of_args = FALSE;
    TBool print_settings = FALSE;

    g_print_info_fd = stdout;
    install_sigbus_handler();
    /* waitpid() for --exec programs fails if SIGCHLD is ignored, which a
     * parent can leave so across exec() */
    signal(SIGCHLD, SIG_DFL);
    {
        struct rlimit rl;

        if ((getrlimit(RLIMIT_STACK, &rl) == 0) && (rl.rlim_cur != RLIM_INFINITY))
        {
            g_max_nesting = (rl.rlim_cur / STACK_BYTES_PER_LEVEL > UINT32_MAX)
                            ? UINT32_MAX : (uint32_t)(rl.rlim_cur / STACK_BYTES_PER_LEVEL);
        }
        else
        {
            /* Unlimited (or unknown): as with a 128 MiB stack */
            g_max_nesting = (128u << 20) / STACK_BYTES_PER_LEVEL;
        }
        if ((getrlimit(RLIMIT_NOFILE, &rl) == 0) && (rl.rlim_cur != RLIM_INFINITY))
        {
            /* Descriptors still free: some may be inherited from the parent */
            rlim_t free_fds = rl.rlim_cur - count_open_fds(rl.rlim_cur);
            rlim_t levels = (free_fds > 2 * NOFILE_RESERVE) ? (free_fds - NOFILE_RESERVE) : (free_fds / 2);

            if (levels < g_max_nesting)
            {
                g_max_nesting = (uint32_t)levels;
            }
        }
    }
    mem_init();
    hash_init();
    file_size_readable_init();
    /* Return to the starting directory by descriptor: its path may not
     * work any more (renamed while running) or at all (getcwd() fails
     * for deleted or very deep directories) */
#ifdef O_PATH
    original_dir_fd = open(".", O_PATH | O_DIRECTORY | O_CLOEXEC);
#else
    original_dir_fd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#endif
    if (original_dir_fd == -1)
    {
        original_dir = getcwd(NULL, 0);
        if (original_dir == 0)
        {
            fprintf(stderr, "%s:%d: Couldn't open or get the current directory -- getcwd: %s\n", __FILE__, __LINE__, strerror(errno));
            release_memory_and_exit(ERR_ORIGINAL_DIR);
        }
    }

    while ((argc > 1) && (argv[1][0] == '-') && (end_of_args == FALSE))
    {
        if ((strcmp(argv[1], "-h") == 0) ||
            (strcmp(argv[1], "-?") == 0) ||
            (strcmp(argv[1], "--help") == 0))
        {
            print_usage_and_exit(progname, ERR_USAGE);
        }
        else if ((strcmp(argv[1], "-V") == 0) ||
                 (strcmp(argv[1], "--version") == 0))
        {
            printf("cmpaf %s\n", CMPAF_VERSION);
            release_memory_and_exit(fflush(stdout) == 0 ? 0 : ERR_WRITE);
        }
        else if ((strcmp(argv[1], "-s") == 0) ||
                 (strcmp(argv[1], "--settings") == 0) ||
                 (strcmp(argv[1], "--print-settings-and-exit") == 0))
        {
            /* After all options, so they are all shown */
            print_settings = TRUE;
        }
        else if ((strcmp(argv[1], "-m") == 0) ||
                 (strcmp(argv[1], "--max-depth") == 0))
        {
            if (argc > 2)
            {
                unsigned long long value;

                if (parse_unsigned(argv[2], UINT32_MAX, &value) == FALSE)
                {
                    fprintf(stderr, "Expected an unsigned integer to '--max-depth', got: %s\n", argv[2]);
                    release_memory_and_exit(ERR_MAX_DEPTH);
                }
                g_max_depth = value;
                g_check_max_depth = TRUE;
                --argc;
                ++argv;
            }
            else
            {
                fprintf(stderr, "Expected an argument to '--max-depth'\n");
                release_memory_and_exit(ERR_MAX_DEPTH);
            }
        }
        else if ((strcmp(argv[1], "-x") == 0) ||
                 (strcmp(argv[1], "--exec") == 0))
        {
            if (argc > 2)
            {
                g_exec_prog = argv[2];
                --argc;
                ++argv;
            }
            else
            {
                fprintf(stderr, "Expected an argument to '--exec'\n");
                release_memory_and_exit(ERR_EXEC_PROG);
            }
        }
        else if (strcmp(argv[1], "--file-match") == 0)
        {
            if (argc > 2)
            {
                int regcomp_rv;

                if (g_check_file_match == TRUE)
                {
                    /* Only the last '--file-match' is used */
                    regfree(&g_file_match_regex);
                    g_check_file_match = FALSE;
                }
                regcomp_rv = regcomp(&g_file_match_regex, argv[2], REG_EXTENDED | REG_NOSUB);

                if (regcomp_rv != 0)
                {
                    size_t bufsize = regerror(regcomp_rv, &g_file_match_regex, 0, 0);

                    if (bufsize != 0)
                    {
                        char errbuf[bufsize];

                        regerror(regcomp_rv, &g_file_match_regex, errbuf, sizeof errbuf);
                        fprintf(stderr, "Regular expression error: %s\n", errbuf);
                    }
                    else
                    {
                        fprintf(stderr, "Not a proper (extended) regular expression: %s\n", argv[2]);
                    }
                    release_memory_and_exit(ERR_FILE_MATCH);
                }
                g_check_file_match = TRUE;
                g_file_match_pattern = argv[2];
                --argc;
                ++argv;
            }
            else
            {
                fprintf(stderr, "Expected an argument to '--file-match'\n");
                release_memory_and_exit(ERR_FILE_MATCH);
            }
        }
        else if (strcmp(argv[1], "--max-exec-params") == 0)
        {
            if (argc > 2)
            {
                unsigned long long value;

                if (parse_unsigned(argv[2], MAX_EXEC_PARAMS_LIMIT, &value) == FALSE)
                {
                    fprintf(stderr, "Expected an unsigned integer to '--max-exec-params', got: %s\n", argv[2]);
                    release_memory_and_exit(ERR_MAX_EXEC_PARAMS);
                }
                g_max_execv_parameters = value;
                if (g_max_execv_parameters < 3)
                {
                    /* Program name plus at least two equal files */
                    fprintf(stderr, "'--max-exec-params' must be at least 3, got: %s\n", argv[2]);
                    release_memory_and_exit(ERR_MAX_EXEC_PARAMS);
                }
                --argc;
                ++argv;
            }
            else
            {
                fprintf(stderr, "Expected an argument to '--max-exec-params'\n");
                release_memory_and_exit(ERR_MAX_EXEC_PARAMS);
            }
        }
        else if (strcmp(argv[1], "--min-file-size") == 0)
        {
            if (argc > 2)
            {
                unsigned long long value;

                if (parse_unsigned(argv[2], OFF_T_MAX_ULL, &value) == FALSE)
                {
                    fprintf(stderr, "Expected an unsigned integer to '--min-file-size', got: %s\n", argv[2]);
                    release_memory_and_exit(ERR_MIN_FILE_SIZE);
                }
                g_min_file_size = value;
                g_check_min_file_size = TRUE;
                --argc;
                ++argv;
            }
            else
            {
                fprintf(stderr, "Expected an argument to '--min-file-size'\n");
                release_memory_and_exit(ERR_MIN_FILE_SIZE);
            }
        }
        else if (strcmp(argv[1], "--max-file-size") == 0)
        {
            if (argc > 2)
            {
                unsigned long long value;

                if (parse_unsigned(argv[2], OFF_T_MAX_ULL, &value) == FALSE)
                {
                    fprintf(stderr, "Expected an unsigned integer to '--max-file-size', got: %s\n", argv[2]);
                    release_memory_and_exit(ERR_MAX_FILE_SIZE);
                }
                g_max_file_size = value;
                g_check_max_file_size = TRUE;
                --argc;
                ++argv;
            }
            else
            {
                fprintf(stderr, "Expected an argument to '--max-file-size'\n");
                release_memory_and_exit(ERR_MAX_FILE_SIZE);
            }
        }
        else if ((strcmp(argv[1], "-p") == 0) ||
                 (strcmp(argv[1], "--print-entries") == 0))
        {
            g_print_entries_while_collecting = TRUE;
            g_print_progress = FALSE;
            g_invert = FALSE;
        }
        else if (strcmp(argv[1], "--print-progress") == 0)
        {
            g_print_progress = TRUE;
            g_print_entries_while_collecting = FALSE;
            g_invert = FALSE;
        }
        else if ((strcmp(argv[1], "-v") == 0) ||
                 (strcmp(argv[1], "--invert-match") == 0))
        {
            /* Will print *files* (not links, directories or other types of entries) */
            g_print_progress = FALSE;
            g_print_entries_while_collecting = FALSE;
            g_invert = TRUE;
        }
        else if (strcmp(argv[1], "--dont-print-open-error") == 0)
        {
            g_print_open_error = FALSE;
        }
        else if (strcmp(argv[1], "--print-comments") == 0)
        {
            g_print_comments = TRUE;
        }
        else if (strcmp(argv[1], "--print-summary") == 0)
        {
            g_print_summary = TRUE;
            fprintf(stderr, "Warning: '--print-summary' is not implemented yet; ignored.\n");
        }
        else if (strcmp(argv[1], "--span-fs") == 0)
        {
            g_span_filesystems = TRUE;
        }
        else if (strcmp(argv[1], "--allow-unreliable-fs") == 0)
        {
            g_allow_unreliable_fs = TRUE;
        }
        else if (strcmp(argv[1], "--partitioned-cmp") == 0)
        {
            fprintf(stderr, "Found '--partitioned-cmp' without any previous entries; error.\n");
            release_memory_and_exit(ERR_PARTITIONED_CMP);
        }
        else if ((strcmp(argv[1], "-0") == 0) ||
                 (strcmp(argv[1], "--null") == 0))
        {
            g_trailing_null = TRUE;
        }
        else if (strcmp(argv[1], "--") == 0)
        {
            end_of_args = TRUE;
        }
        else
        {
            fprintf(stderr, "Unknown option: %s\n", argv[1]);
            print_usage_and_exit(progname, ERR_UNKNOWN_OPTION);
        }
        --argc;
        ++argv;
    }
    if (print_settings == TRUE)
    {
        print_settings_and_exit();
    }
    if (g_trailing_null)
    {
        g_print_info_fd = stderr;
    }
    if ((g_invert == TRUE) && (g_exec_prog != 0))
    {
        fprintf(stderr, "'--invert-match' can't be combined with '--exec'\n");
        release_memory_and_exit(ERR_EXEC_PROG);
    }
    if (end_of_args == FALSE)
    {
        /* Options must come before the files: an option after them would
         * otherwise be taken for a (missing) file and silently ignored */
        int i;

        for (i = 1; i < argc; ++i)
        {
            if ((argv[i][0] == '-') && (strcmp(argv[i], "--partitioned-cmp") != 0))
            {
                fprintf(stderr, "cmpaf: '%s' after the files: options must come first.  For file names\n"
                        "starting with '-', put '--' before the file names.\n", argv[i]);
                release_memory_and_exit(ERR_UNKNOWN_OPTION);
            }
        }
    }
    argc -= (optind - 1);
    argv += (optind - 1);
    {
        /* --partitioned-cmp: once, with files on both sides.  Otherwise
         * the result would be empty, or files meant for partition 0 (to
         * be kept) would end up in partition 1 (whose copies are listed) */
        int i;
        int marker = 0;

        for (i = 1; i < argc; ++i)
        {
            if (strcmp(argv[i], "--partitioned-cmp") == 0)
            {
                if (marker != 0)
                {
                    fprintf(stderr, "cmpaf: '--partitioned-cmp' given more than once\n");
                    release_memory_and_exit(ERR_PARTITIONED_CMP);
                }
                marker = i;
            }
        }
        if ((marker != 0) && ((marker == 1) || (marker == argc - 1)))
        {
            fprintf(stderr, "cmpaf: '--partitioned-cmp' needs files or directories both before and after it\n");
            release_memory_and_exit(ERR_PARTITIONED_CMP);
        }
    }
    if (argc == 1)
    {
        if (g_print_comments == TRUE)
        {
            fprintf(g_print_info_fd, "# Collecting files in current directory.\n");
        }
        collect_entry_info_pathless(".");
    }
    else
    {
        int i;

        for (i = 1; i < argc; ++i)
        {
            if (strcmp(argv[i], "--partitioned-cmp") == 0)
            {
                /* Only once (checked above) */
                g_partitioned_compare = TRUE;
                g_current_partition = 1;
                if (g_print_comments == TRUE)
                {
                    fprintf(g_print_info_fd, "# Switched to partition %d\n", g_current_partition);
                }
            }
            else
            {
                if (g_print_comments == TRUE)
                {
                    fprintf(g_print_info_fd, "# Collecting files in '%s'\n", argv[i]);
                }
                collect_entry_info_pathless(argv[i]);
                return_to_original_dir();
            }
        }
    }
    /* Now all files have been collected into one or more hash tables, (sort and) compare all like-sized files */
    if (g_print_comments == TRUE)
    {
        fprintf(g_print_info_fd, "# All file entries collected, starting to compare.\n");
    }
    return_to_original_dir();
    if (g_print_progress == TRUE)
    {
        fprintf(g_print_info_fd, "# f %u / d %u\n", g_total_files, g_total_dirs);
    }
    compare_entries();
    release_memory();
    if (g_read_error == TRUE)
    {
        rv = ERR_READ_FILE;
    }
    if (g_exec_error == TRUE)
    {
        rv = ERR_EXEC_FAILED;
    }
    if ((fflush(stdout) != 0) || ferror(stdout))
    {
        /* E.g. a full disk: the list of files is incomplete */
        perror("cmpaf: Error writing output");
        rv = ERR_WRITE;
    }

    return rv;
}

static void
release_memory_and_exit(int rv)
{
    release_memory();
    exit(rv);
}

static void
release_memory(void)
{
    free(g_argv);
    g_argv = 0;
    hash_deinit();
    mem_deinit();
    if (g_check_file_match == TRUE)
    {
        regfree(&g_file_match_regex);
        g_check_file_match = FALSE;
    }
    if (original_dir_fd != -1)
    {
        close(original_dir_fd);
        original_dir_fd = -1;
    }
    if (original_dir != 0)
    {
        free(original_dir);
        original_dir = 0;
    }
    if (membuf_i != 0)
    {
        free(membuf_i);
        membuf_i = 0;
    }
    if (membuf_j != 0)
    {
        free(membuf_j);
        membuf_j = 0;
    }
    if (g_fd_buf != 0)
    {
        free(g_fd_buf);
        g_fd_buf = 0;
    }
}

static void
print_usage_and_exit(const char *progname, int rv)
{
    printf("Usage: %s [ options ] [ files ... | dirs ... ]\n", progname);
    printf("\n");
    printf("Options:\n\n");
    printf("  -? | -h | --help\n");
    printf("        Print this help\n");
    printf("\n");
    printf("  -V | --version\n");
    printf("        Print the version of cmpaf and exit\n");
    printf("\n");
    printf("  -s | --settings | --print-settings-and-exit\n");
    printf("        Print program settings and exit\n");
    printf("\n");
    printf("  -m | --max-depth n\n");
    printf("        Collect entries at most n levels below each directory argument\n");
    printf("        (1: only the entries of the directory itself; 0: none).  Default is\n");
    printf("        unlimited\n");
    printf("\n");
    printf("  -x | --exec progname\n");
    printf("        For each group of files with equal contents, call progname with the\n");
    printf("        filenames as arguments. The order of the filenames is undefined\n");
    printf("        The option --exec can't (yet) handle cmpaf command-line arguments\n");
    printf("        to 'progname' (as in \"cmpaf -x rm -i\").\n");
    printf("\n");
    printf("  --max-exec-params n\n");
    printf("        The maximum number of arguments to 'progname' for -x, counting\n");
    printf("        'progname' itself.  At least 3.  Default %u\n", g_max_execv_parameters);
    printf("\n");
    printf("  -p | --print-entries\n");
    printf("        Print the filesystem entries as they are collected.  Only files,\n");
    printf("        directories, and hard links are printed.\n");
    printf("\n");
    printf("  -v | --invert-match\n");
    printf("        Instead of the groups of equal files, print the files that have no\n");
    printf("        equal file.  With --partitioned-cmp, print the files in partition 1\n");
    printf("        that have no equal file in partition 0.  Can't be combined with -x.\n");
    printf("\n");
    printf("  --print-progress\n");
    printf("        Print meta-info about what the program does.\n");
    printf("\n");
    printf("  --min-file-size n\n");
    printf("        File size has to be at least n (inclusive) for the file to be\n");
    printf("        taken into account\n");
    printf("\n");
    printf("  --max-file-size n\n");
    printf("        File size has to be at most n (inclusive) for the file to be\n");
    printf("        taken into account\n");
    printf("\n");
    printf("  --file-match regex\n");
    printf("        Only file names (no path involved) matching 'regex' are taken\n");
    printf("        into account.\n");
    printf("\n");
    printf("  --span-fs\n");
    printf("        When encountering another filesystem, recurse into it.  Default is\n");
    printf("        to not span filesystems.\n");
    printf("\n");
    printf("  --allow-unreliable-fs\n");
    printf("        Run also on file systems whose inode numbers can't tell files apart\n");
    printf("        (%s), with a warning, instead of refusing.\n",
           (UNRELIABLE_INODE_FS[0] != '\0') ? UNRELIABLE_INODE_FS : "none in this build");
    printf("        On them, a file reached by two paths (e.g. 'cmpaf dir dir/sub', or\n");
    printf("        through a symbolic link given as 'link/') may be reported as its own\n");
    printf("        duplicate: removing \"copies\" could then remove the only copy.\n");
    printf("\n");
    printf("  --dont-print-open-error\n");
    printf("        When an error occurs regarding opening of a file or directory,\n");
    printf("        don't print out information about it on stderr.\n");
    printf("\n");
    printf("  --print-comments\n");
    printf("        Print some information about what the program does\n");
    printf("\n");
    printf("  --partitioned-cmp\n");
    printf("        Split the command-line file/directory arguments at this point;\n");
    printf("        those to the left are in partition 0, those to the right are in\n");
    printf("        partition 1 - compare only when files are in different partitions.\n");
    printf("        Will only print (or execute 'progname' (for -x)) filenames from\n");
    printf("        partition 1 that has a match in partition 0.  May be given once,\n");
    printf("        with files or directories both before and after it.\n");
    printf("\n");
    printf("  -0 | --null\n");
    printf("        End each output record with a NUL character instead of a newline,\n");
    printf("        for file names that contain newlines.  With --partitioned-cmp or -v\n");
    printf("        the records are plain file names, usable with 'xargs -0 ...'.  Otherwise\n");
    printf("        they keep the group index (\"0 dir/a\"), as each group includes the\n");
    printf("        file to keep.  See the comments below.\n");
    printf("\n");
    printf("  --\n");
    printf("        Marks the end of arguments.  Useful if first file or directory\n");
    printf("        starts with a '-'\n");
    printf("\n");
    printf("Comments:\n\n");
    printf("  When recursing into a directory supplied on the command line, doesn't recurse\n");
    printf("  into other mounted filesystems \"below\" unless --span-fs has been entered.\n\n");
    printf("  --print-entries, --print-progress and --invert-match are mutually exclusive,\n");
    printf("  setting one will unset the others.\n\n");
    printf("  Setting -0 (--null) will make --print-comments, --print-progress and\n");
    printf("  --print-entries go through stderr instead of stdout.\n\n");
    printf("  In each group, files are ordered by the directory they were found in (as\n");
    printf("  a string), then by name; files given directly as arguments come after\n");
    printf("  those found in directories.  The file with index 0 is the first.\n\n");
    printf("  To remove all but the first file of each group, also for names with\n");
    printf("  newlines (GNU grep and sed):\n");
    printf("    cmpaf -0 dir | grep -zv '^0 ' | sed -z 's/^[0-9]* //' | xargs -0 -o rm -i\n");
    printf("  (xargs -o lets 'rm -i' ask on the terminal; without it, 'rm -i' reads\n");
    printf("  its answers from /dev/null and removes nothing.)\n\n");
    printf("  Multiple hard links will only use the first one encountered for comparisons;\n");
    printf("  all other will be ignored.  With --print-entries, they will be printed,\n");
    printf("  prefixed with a 'h'.\n\n");
    printf("  By default, the flag '--min-file-size 1' will be set.\n\n");
    printf("  Exit status is 0 on success, %d if some file or directory couldn't be\n", ERR_READ_FILE);
    printf("  read (also with --dont-print-open-error), %d if an --exec program failed\n", ERR_EXEC_FAILED);
    printf("  (couldn't be started, exited with non-zero status or was killed; if it\n");
    printf("  was killed by a signal, e.g. SIGPIPE, cmpaf stops at once), %d if\n", ERR_WRITE);
    printf("  the output couldn't be written (with several of these, the last one\n");
    printf("  listed), %d (see below), or another non-zero value for errors that stop\n", ERR_TOO_MANY_EQUAL);
    printf("  cmpaf, such as bad options.\n\n");
    printf("  When using -x (--exec), if there are more equal files than '--max-exec-params'\n");
    printf("  allows, cmpaf stops with exit status %d, without calling 'progname' for that\n", ERR_TOO_MANY_EQUAL);
    printf("  group.  Groups handled before it have already been passed to 'progname'.\n\n");
    printf("  Without '--exec progname', cmpaf will list each equal-contents filegroup with\n");
    printf("  an index starting at 0.  Intended for manual removal of superfluous files.\n\n");
    printf("  Intended --partitioned-cmp usage:\n");
    printf("    cmpaf [ flags ] entry_1 [ a b c ... ] --partitioned-cmp entry_2 [ u v w ... ]\n");
    printf("  will compare entries only if they are in different partitions, i.e. entries within\n");
    printf("  entry_1 (and a b c ...) will not be compared between, neither will entries\n");
    printf("  within entry_2 u v w ....  This flag partitions into two \"comparison spaces\",\n");
    printf("  so to speak.  A usage could be:\n");
    printf("    cmpaf --null master_a master_b --partitioned-cmp working_folder \\\n");
    printf("    | xargs -0 -o rm -i\n");
    printf("  which will remove all files from 'working_folder' that have been copied into one\n");
    printf("  of the master folders.  Beware; comparison is based on contents, not name.\n");
    if (UNRELIABLE_INODE_FS[0] != '\0')
    {
        printf("\n  Files on these file system types are refused (exit status %d), as their\n", ERR_UNRELIABLE_FS);
        printf("  inode numbers can't tell files apart: %s\n", UNRELIABLE_INODE_FS);
        printf("  See --allow-unreliable-fs.\n");
    }

#define xstr(s) str(s)
#define str(s) #s

    printf("\n  cmpaf %s, compiled at %s\n", CMPAF_VERSION, xstr(NOW));
    if ((fflush(stdout) != 0) && (rv == 0))
    {
        rv = ERR_WRITE;
    }
    release_memory_and_exit(rv);
}

static void
print_settings_and_exit(void)
{
    printf("Version: %s\n", CMPAF_VERSION);
    printf("Program to call for each group (--exec): %s\n", (g_exec_prog != 0) ? g_exec_prog : "none");
    printf("Max parameters for call of external program: %u\n", g_max_execv_parameters);
    printf("Output records end with: %s\n", (g_trailing_null == TRUE) ? "NUL (-0)" : "newline");
    /* printf("Maximal number of vector entries in per-device hash tables: %u\n", 3 << 30); */
    if (g_check_max_depth == FALSE)
    {
        printf("Recurse unlimited\n");
    }
    else
    {
        printf("Recursion limited to depth %u\n", g_max_depth);
    }
    printf("Print entries while collecting: %s\n", (g_print_entries_while_collecting == TRUE) ? "yes" : "no");
    printf("Checking minimum file size: %s\n", (g_check_min_file_size == TRUE) ? "yes" : "no");
    if (g_check_min_file_size == TRUE)
    {
        printf("  Minimum file size accepted for inclusion: %llu\n", (unsigned long long)g_min_file_size);
    }
    if (g_check_max_file_size == TRUE)
    {
        printf("Maximum file size accepted for inclusion: %llu\n", (unsigned long long)g_max_file_size);
    }
    if (g_check_file_match == TRUE)
    {
        printf("Only file names matching: %s\n", g_file_match_pattern);
    }
    printf("Print files without an equal file instead (--invert-match): %s\n", (g_invert == TRUE) ? "yes" : "no");
    if (g_span_filesystems)
    {
        printf("Recurse into encountered (mounted) filesystems\n");
    }
    else
    {
        printf("Don't recurse into encountered (mounted) filesystems\n");
    }
    printf("File systems refused for unreliable inode numbers: %s%s\n",
           (UNRELIABLE_INODE_FS[0] != '\0') ? UNRELIABLE_INODE_FS : "none",
           ((UNRELIABLE_INODE_FS[0] != '\0') && (g_allow_unreliable_fs == TRUE)) ? " (allowed: --allow-unreliable-fs)" : "");
    printf("Size of off_t: %d bytes\n", (int)sizeof(off_t));
    DBGMSG("Default number of entries when allocating a hash table for entries on a new device: %u\n", HASH_DEFAULT_SIZE);
    DBGMSG("Default size when allocating a new memory block for fast-allocating space for our own data: %u\n", MEM_BLOCK_SIZE);
    /* printf("Maximum number of regular expressions matching filenames: %u\n", MAX_REGEX_CNT); */
    release_memory_and_exit((fflush(stdout) == 0) ? ERR_SETTINGS : ERR_WRITE);
}

#if 0
static char *
hs_get_current_dir_name(void)
{
    char *current_dir_name = getcwd(NULL, 0);

    return current_dir_name;
}
#endif

static EntryInfo *add_to_collection(char *path, const char *entry_name, hs_stat_s *buf, uint32_t depth);
static TBool depth_allows_entries(uint32_t depth);
static void collect_dir_info(const char *path, const char *entry_name, uint32_t depth,
                             const hs_stat_s *expected, int parent_fd);

static dev_t g_current_dev = 0;

static char *mem_alloc_string(uint32_t len);

static void
collect_entry_info_pathless(char *entry_name)
{
    hs_stat_s buf;

    if (g_print_progress == TRUE)
    {
        fprintf(g_print_info_fd, "# Collecting entries in '%s'\n", entry_name);
    }
    if (hs_lstat(entry_name, &buf) != 0)
    {
        g_read_error = TRUE;
        if (g_print_open_error == TRUE)
        {
            fprintf(stderr, "%s:%d: Error: Couldn't get information about '%s' -- lstat: %s\n", __FILE__, __LINE__, entry_name, strerror(errno));
        }
    }
    else
    {
        EntryInfo *entryInfo;

        if (entry_name[0] == '-')
        {
            /* Make all names built from this argument start with "./",
             * so --exec programs (and xargs) don't take them for options */
            char *name = mem_alloc_string(strlen(entry_name) + 3);

            name[0] = '.';
            name[1] = '/';
            strcpy(name + 2, entry_name);
            entry_name = name;
        }
        if (!S_ISREG(buf.st_mode) && !S_ISDIR(buf.st_mode))
        {
            fprintf(stderr, "Skipping '%s': not a regular file or directory%s\n", entry_name,
                    S_ISLNK(buf.st_mode) ? " (symbolic links are not followed)" : "");
        }
        entryInfo = add_to_collection(NULL, entry_name, &buf, 0);

        g_current_dev = buf.st_dev;
        if (entryInfo != 0)
        {
            /* A directory returned is to be traversed */
            if (entryInfo->type == 'd')
            {
                collect_dir_info(NULL, entry_name, 0, &buf, -1);
            }
        }
    }
}

/*
 * Are the entries of a directory collected by collect_dir_info() with
 * this 'depth' within --max-depth?
 */
static TBool
depth_allows_entries(uint32_t depth)
{
    return ((g_check_max_depth == FALSE) || (depth < g_max_depth)) ? TRUE : FALSE;
}

/*
 * The separator to print between 'path' (may be 0 or "") and a name in
 * it, for messages: "%s%s%s", dir_path(path), dir_sep(path), name
 */
static const char *
dir_path(const char *path)
{
    return (path == 0) ? "" : path;
}

static const char *
dir_sep(const char *path)
{
    return ((path == 0) || (path[0] == '\0') || (path[strlen(path) - 1] == '/')) ? "" : "/";
}

/*
 * "<path>/<name>" in memory from mem_alloc_string(), with the separator
 * of dir_sep(): none if 'path' is 0, empty or ends with '/'
 */
static char *
join_path(const char *path, const char *name)
{
    const char *sep = dir_sep(path);
    uint32_t path_len = strlen(dir_path(path));
    uint32_t sep_len = strlen(sep);
    uint32_t name_len = strlen(name);
    char *joined = mem_alloc_string(path_len + sep_len + name_len + 1);

    memcpy(joined, dir_path(path), path_len);
    memcpy(joined + path_len, sep, sep_len);
    memcpy(joined + path_len + sep_len, name, name_len + 1);
    return joined;
}

/*
 * Is the directory we opened the one lstat() saw?  If not, it was
 * replaced (e.g. by a symbolic link) in between.
 */
static TBool
same_directory(const hs_stat_s *opened, const hs_stat_s *expected)
{
    return (S_ISDIR(opened->st_mode) &&
            (opened->st_dev == expected->st_dev) &&
            (opened->st_ino == expected->st_ino)) ? TRUE : FALSE;
}

/*
 * Collect the entries of directory 'entry_name' (in the current
 * directory), which lstat() described as 'expected'.  'parent_fd' is an
 * open descriptor for the current directory, to return to afterwards;
 * -1 for a command-line argument (main() returns to the original
 * directory itself).
 */
static void
collect_dir_info(const char *path, const char *entry_name, uint32_t depth,
                 const hs_stat_s *expected, int parent_fd)
{
    int dir_fd;
    hs_stat_s opened;

    /* (add_to_collection() checked --max-depth and g_max_nesting) */
    /* Don't follow a symbolic link that replaced the directory after lstat() */
    dir_fd = open(entry_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd == -1)
    {
        g_read_error = TRUE;
        if (g_print_open_error == TRUE)
        {
            fprintf(stderr, "%s:%d: Error: Couldn't open directory '%s%s%s' -- %s\n", __FILE__, __LINE__,
                    dir_path(path), dir_sep(path), entry_name, strerror(errno));
        }
    }
    else if ((hs_fstat_fnc(dir_fd, &opened) != 0) || (same_directory(&opened, expected) == FALSE))
    {
        g_read_error = TRUE;
        fprintf(stderr, "%s:%d: Skipping directory '%s%s%s': it changed while cmpaf was running\n", __FILE__, __LINE__,
                dir_path(path), dir_sep(path), entry_name);
        close(dir_fd);
    }
    else if (fchdir(dir_fd) != 0)
    {
        g_read_error = TRUE;
        if (g_print_open_error == TRUE)
        {
            fprintf(stderr, "%s:%d: Error: Couldn't chdir to '%s%s%s' -- %s\n", __FILE__, __LINE__,
                    dir_path(path), dir_sep(path), entry_name, strerror(errno));
        }
        close(dir_fd);
    }
    else
    {
        DIR *dirp = fdopendir(dir_fd);

        if (dirp == 0)
        {
            g_read_error = TRUE;
            if (g_print_open_error == TRUE)
            {
                fprintf(stderr, "%s:%d: Error: Couldn't open directory '%s%s%s' -- %s\n", __FILE__, __LINE__,
                        dir_path(path), dir_sep(path), entry_name, strerror(errno));
            }
            close(dir_fd);
        }
        else
        {
            struct dirent *direntp;
            char *new_path;

            new_path = join_path(path, entry_name);
            /* errno tells a readdir() error from the end of the directory */
            while ((errno = 0, direntp = readdir(dirp)) != NULL)
            {
                if ((direntp->d_name[0] == '.') &&
                    ((direntp->d_name[1] == '\0') ||
                     ((direntp->d_name[1] == '.') && (direntp->d_name[2] == '\0'))))
                {
                    /* Skip . and .. */
                }
                else
                {
                    hs_stat_s buf;

                    if (hs_lstat(direntp->d_name, &buf) != 0)
                    {
                        g_read_error = TRUE;
                        if (g_print_open_error == TRUE)
                        {
                            fprintf(stderr, "%s:%d: Error: Couldn't get information about '%s%s%s' -- lstat: %s\n", __FILE__, __LINE__,
                                    new_path, dir_sep(new_path), direntp->d_name, strerror(errno));
                        }
                    }
                    else
                    {
                        if ((g_span_filesystems == FALSE) && (buf.st_dev != g_current_dev))
                        {
                            /* Don't recurse into other file systems */
                        }
                        else
                        {
                            EntryInfo *entryInfo = add_to_collection(new_path, direntp->d_name, &buf, depth + 1);

                            /* A directory returned is to be traversed */
                            if ((entryInfo != 0) && (entryInfo->type == 'd'))
                            {
                                collect_dir_info(new_path, direntp->d_name, depth + 1, &buf, dirfd(dirp));
                            }
                        }
                    }
                }
            }
            if (errno != 0)
            {
                g_read_error = TRUE;
                if (g_print_open_error == TRUE)
                {
                    fprintf(stderr, "%s:%d: Error: Couldn't read all of directory '%s' -- readdir: %s\n", __FILE__, __LINE__, new_path, strerror(errno));
                }
            }
            closedir(dirp);
        }
        if (parent_fd != -1)
        {
            /* Back to the parent: by descriptor, as ".." need not be
             * the directory we came from (the directory may have been
             * moved meanwhile) */
            if (fchdir(parent_fd) != 0)
            {
                fprintf(stderr, "%s:%d: Error: Couldn't return to the parent of '%s%s%s' -- fchdir: %s\n", __FILE__, __LINE__,
                        dir_path(path), dir_sep(path), entry_name, strerror(errno));
                release_memory_and_exit(ERR_CHDIR);
            }
        }
    }
}

typedef struct HashTableRoot_s
{
    uint32_t size;
    uint32_t used;
    uint32_t max_fill;
    uint32_t file_cnt;
    dev_t dev;
    struct HashTableRoot_s *next;
    EntryInfo **entries;
} HashTableRoot;

static HashTableRoot *get_hash_table(dev_t dev, const char *entry_name);
static void check_inode_reliability(const char *entry_name);

/*
 * The file name without directories: command-line arguments ('path' ==
 * 0) may contain a path, as in "dir/file".
 */
static const char *
file_name_part(const char *path, const char *entry_name)
{
    const char *slash = (path == 0) ? strrchr(entry_name, '/') : 0;

    return (slash != 0) ? slash + 1 : entry_name;
}
static void increase_hash_table_size(HashTableRoot *h);
static EntryInfo *mem_alloc_EntryInfo(void);

/* One line of --print-entries output: "<tag><type> <path>/<name>" */
static void
print_collected(const char *tag, char type, const char *path, const char *name)
{
    fprintf(g_print_info_fd, "%s%c %s%s%s\n", tag, type, dir_path(path), dir_sep(path), name);
}

/*
 * May a directory be traversed at 'depth' (that of collect_dir_info())?
 * Within --max-depth, and within the nesting the stack size allows
 * (reported, as the directory is then left out).
 */
static TBool
may_traverse(const char *path, const char *entry_name, uint32_t depth)
{
    if (depth_allows_entries(depth) == FALSE)
    {
        return FALSE;
    }
    if (depth >= g_max_nesting)
    {
        /* Each level uses stack (and a descriptor) */
        g_read_error = TRUE;
        g_nesting_limit_hit = TRUE;
        fprintf(stderr, "%s:%d: Skipping directory '%s%s%s': nested more than %u levels deep (the limit\n"
                "comes from the stack size and the number of open files, 'ulimit -s' and 'ulimit -n')\n", __FILE__, __LINE__,
                dir_path(path), dir_sep(path), entry_name, g_max_nesting);
        return FALSE;
    }
    return TRUE;
}

/*
 * Collect an entry (if it passes the filters).  Returns a file just
 * collected, or a directory to traverse at 'depth'; otherwise 0: not a
 * file or directory, filtered out, already collected (a hard link, or
 * reached twice), or a directory that may not be traversed at 'depth'
 * (see may_traverse()).  Such a directory isn't remembered, so it is
 * still collected if it is reached again (e.g. as a later argument)
 * where it may be traversed.  A directory already traversed is traversed
 * again if it is now reached at a smaller depth and --max-depth or the
 * nesting limit may have kept part of it from being collected (files
 * already collected are skipped then).
 */
EntryInfo *
add_to_collection(char *path, const char *entry_name, hs_stat_s *buf, uint32_t depth)
{
    char type;
    EntryInfo *ei = 0;

    if (S_ISREG(buf->st_mode))
    {
        type = 'f';
    }
    else if (S_ISDIR(buf->st_mode))
    {
        type = 'd';
    }
    else
    {
        type = '?';
        ei = 0;
    }
    if (type != '?')
    {
        HashTableRoot *h = get_hash_table(buf->st_dev, entry_name);
        uint32_t idx = buf->st_ino % h->size;
#if 0
        TBool include_entry;
#endif

        ei = h->entries[idx];

        while ((ei != 0) && (ei->ino != buf->st_ino))
        {
            ei = ei->next;
        }
        if (ei != 0)
        {
            /* Found a hard link to something already in the table, i.e. already seen! */
            if (g_print_entries_while_collecting == TRUE)
            {
                print_collected("H", ei->type, ei->path, ei->name);
                print_collected("h", type, path, entry_name);
            }
            if (((g_check_max_depth == TRUE) || (g_nesting_limit_hit == TRUE)) &&
                (ei->type == 'd') && (depth < ei->depth) && (depth_allows_entries(depth) == TRUE))
            {
                /* Traversed before, but with fewer levels left (--max-depth or
                 * the nesting limit; otherwise a directory is traversed
                 * completely at once) */
                ei->depth = depth;
            }
            else
            {
                /* Already collected: don't collect (or recurse into) it again */
                ei = 0;
            }
        }
        else
        {
            uint32_t entry_name_len = strlen(entry_name);

            if (g_print_entries_while_collecting == TRUE)
            {
                print_collected("", type, path, entry_name);
            }
#if 0
            DBGMSG("type = %c, g_check_min_file_size = %d, buf->st_size = %u, g_check_max_file_size = %d, buf->st_size = %u\n", type, g_check_min_file_size, (uint32_t)buf->st_size, g_check_max_file_size, (uint32_t)buf->st_size);
            if (g_check_file_match == TRUE)
            {
                DBGMSG("  g_check_file_match = %d, regexec(%s, ...) = %d\n", g_check_file_match, entry_name, regexec(&g_file_match_regex, entry_name, 0, 0, 0));
            }
#endif
#if 0
            include_entry = TRUE;
            if (type == 'f')
            {
                if (g_check_min_file_size && (buf->st_size < g_min_file_size))
                {
                    include_entry = FALSE;
                }
                if (g_check_max_file_size && (buf->st_size > g_max_file_size))
                {
                    include_entry = FALSE;
                }
                if ((g_check_file_match == TRUE) && (regexec(&g_file_match_regex, entry_name, 0, 0, 0) != 0))
                {
                    include_entry = FALSE;
                }
            }
#endif
            /* Include current entry if it is a directory to descend into or if
             * it is a file that fulfills the requirements we have for it */
            if (((type == 'd') && (may_traverse(path, entry_name, depth) == TRUE))
                || ((type == 'f') && (((g_check_min_file_size == FALSE) || (buf->st_size >= g_min_file_size)) &&
                    ((g_check_max_file_size == FALSE) || (buf->st_size <= g_max_file_size)) &&
                    ((g_check_file_match == FALSE) || (regexec(&g_file_match_regex, file_name_part(path, entry_name), 0, 0, 0) == 0)))))
            {
                DBGMSG("including entry %s\n", entry_name);
                ei = mem_alloc_EntryInfo();
                ei->path = path;
                ei->name = mem_alloc_string(entry_name_len + 1);
                memcpy(ei->name, entry_name, entry_name_len + 1);
                ei->ino = buf->st_ino;
                ei->dev = buf->st_dev;
                ei->type = type;
                if (type == 'd')
                {
                    ei->depth = depth;
                }
                else
                {
                    ei->size = buf->st_size;
                }
                ei->crc32 = 0;
                ei->partition = g_current_partition;
                ei->name_is_full = FALSE;
                ei->compared_equal = FALSE;
                ei->has_match = FALSE;
                ei->unreadable = FALSE;
                ei->next = h->entries[idx];
                h->entries[idx] = ei;
                ++(h->used);
                if (ei->type == 'f')
                {
                    ++(h->file_cnt);
                }
                if (g_print_progress == TRUE)
                {
                    if (ei->type == 'f')
                    {
                        ++g_total_files;
                    }
                    else if (ei->type == 'd')
                    {
                        ++g_total_dirs;
                    }
                    if (((g_total_files + g_total_dirs) & 0xFF) == 0)
                    {
                        fprintf(g_print_info_fd, "# f %u / d %u\n", g_total_files, g_total_dirs);
                    }
                }
                if ((h->used > h->max_fill) && (h->size < INT32_MAX))
                {
                    /* Increase hash table size when the number of elements gets too large */
                    increase_hash_table_size(h);
                    idx = buf->st_ino % h->size; /* Must recompute the hash index too */
                }
            }
        }
    }

    return ei;
}

static HashTableRoot *hashTableListRoot = 0;
static HashTableRoot *lastHashTableRoot = 0;

static void
hash_init(void)
{
}

static void
hash_deinit(void)
{
    HashTableRoot *hashInfo = hashTableListRoot;

    while (hashInfo != 0)
    {
        hashTableListRoot = hashTableListRoot->next;
        free(hashInfo->entries);
        free(hashInfo);
        hashInfo = hashTableListRoot;
    }
}

/*
 * The hash table for device 'dev'; created (after checking that the file
 * system's inode numbers can be trusted) when 'entry_name', in the
 * current directory, is the first entry seen on it.
 */
static HashTableRoot *
get_hash_table(dev_t dev, const char *entry_name)
{
    if ((lastHashTableRoot == 0) || (lastHashTableRoot->dev != dev))
    {
        HashTableRoot *hashInfo = hashTableListRoot;

        while ((hashInfo != 0) && (hashInfo->dev != dev))
        {
            hashInfo = hashInfo->next;
        }
        if (hashInfo == 0)
        {
            uint32_t i;

            check_inode_reliability(entry_name);

            hashInfo = (HashTableRoot *)malloc(sizeof(HashTableRoot));
            if (hashInfo == 0)
            {
                fprintf(stderr, "%s:%d: Couldn't allocate a hash table\n", __FILE__, __LINE__);
                release_memory_and_exit(ERR_OUT_OF_MEMORY_4);
            }
            hashInfo->size = HASH_DEFAULT_SIZE;
            hashInfo->entries = (EntryInfo **)malloc(hashInfo->size * sizeof (EntryInfo *));
            if (hashInfo->entries == 0)
            {
                free(hashInfo);
                fprintf(stderr, "%s:%d: Couldn't allocate room for %u hash entries\n", __FILE__, __LINE__, (uint32_t)HASH_DEFAULT_SIZE);
                release_memory_and_exit(ERR_OUT_OF_MEMORY_4);
            }
            for (i = 0; i < hashInfo->size; ++i)
            {
                hashInfo->entries[i] = 0;
            }
            hashInfo->used = 0;
            hashInfo->max_fill = (hashInfo->size * 3) / 4;
            hashInfo->file_cnt = 0;
            hashInfo->dev = dev;
            hashInfo->next = hashTableListRoot; /* Push this new hashtable onto first position */
            hashTableListRoot = hashInfo;
        }
        lastHashTableRoot = hashInfo;
    }
    return lastHashTableRoot;
}

static void
increase_hash_table_size(HashTableRoot *h)
{
    uint32_t old_size = h->size;
    EntryInfo **old_entries = h->entries;
    uint32_t new_size = 2 * old_size;
    EntryInfo **new_entries = (EntryInfo **)malloc(new_size * sizeof (EntryInfo *));
    EntryInfo *ei1;
    EntryInfo *ei2;
    uint32_t old_idx;
    uint32_t new_idx;

    if (new_entries == 0)
    {
        fprintf(stderr, "Couldn't allocate room for %u hash entries\n", new_size);
        release_memory_and_exit(ERR_OUT_OF_MEMORY_4);
    }
    for (new_idx = 0; new_idx < new_size; ++new_idx)
    {
        new_entries[new_idx] = 0;
    }
    for (old_idx = 0; old_idx < old_size; ++old_idx)
    {
        ei1 = old_entries[old_idx];
        while (ei1 != 0)
        {
            new_idx = ei1->ino % new_size;
            ei2 = ei1->next;
            ei1->next = new_entries[new_idx];
            new_entries[new_idx] = ei1;
            ei1 = ei2;
        }
    }
    free(h->entries);
    h->size = new_size;
    h->max_fill = (h->size * 3) / 4;
    h->entries = new_entries;
}

static int compare_entries_aux(const void *a, const void *b);
static int compare_entries_path_name(const EntryInfo *ei1, const EntryInfo *ei2);
static void compare_group(EntryInfo **first, uint32_t cnt);

static void
compare_entries(void)
{
    uint32_t old_total_size = 0;
    uint32_t total_size = 0;
    HashTableRoot *h = hashTableListRoot;
    EntryInfo **entries;
    uint32_t dst_idx = 0;
    uint32_t src_idx;
    EntryInfo *ei;
    uint32_t src_cnt = 0;
    uint32_t idx_start = 0;
    uint32_t idx_end = 0;
    uint32_t fs_count = 0;

    while (h != 0)
    {
        ++fs_count;
        old_total_size = total_size;
        total_size += h->file_cnt;
        if (total_size < old_total_size)
        {
            /* Number of elements didn't fit in data type for 'total_size' */
            fprintf(stderr, "%s:%d: Too many entries!\n", __FILE__, __LINE__);
            release_memory_and_exit(ERR_TOO_MANY_ENTRIES);
        }
        h = h->next;
    }
    if (g_print_comments == TRUE)
    {
        fprintf(g_print_info_fd, "# %u filesystem%s, %u file entries\n", fs_count, (fs_count == 1) ? "" : "s", total_size);
    }
    if (total_size > 0)
    {
        entries = (EntryInfo **)malloc(total_size * sizeof(EntryInfo *));
        if (entries == 0)
        {
            fprintf(stderr, "%s:%d: Couldn't allocate room for %u entries\n", __FILE__, __LINE__, total_size);
            release_memory_and_exit(ERR_OUT_OF_MEMORY_7);
        }
        h = hashTableListRoot;
        while (h != 0)
        {
            for (src_idx = 0; src_idx < h->size; ++src_idx)
            {
                ei = h->entries[src_idx];
                while (ei != 0)
                {
                    if (ei->type == 'f')
                    {
                        entries[dst_idx] = ei;
                        ++src_cnt;
                        ++dst_idx;
                    }
                    ei = ei->next;
                }
            }
            h = h->next;
        }
        qsort(entries, total_size, sizeof entries[0], compare_entries_aux);
        idx_start = 0;
        while (idx_start < total_size)
        {
            idx_end = idx_start + 1;
            while ((idx_end < total_size)
                   && (entries[idx_end]->size == entries[idx_start]->size))
            {
                ++idx_end;
            }
            /* With --partitioned-cmp, only groups with files in both
             * partitions (sorted by partition) can have a match */
            if ((idx_end - idx_start > 1) &&
                ((g_partitioned_compare == FALSE) ||
                 ((entries[idx_start]->partition == 0) && (entries[idx_end - 1]->partition == 1))))
            {
                compare_group(entries + idx_start, idx_end - idx_start);
            }
            else if (g_invert == TRUE)
            {
                /* No other file with this size (in the other partition) */
                uint32_t k;

                for (k = idx_start; k < idx_end; ++k)
                {
                    print_unique_entry(entries[k]);
                }
            }
            idx_start = idx_end;
        }
        free(entries);
    }
}

static int
compare_entries_aux(const void *a, const void *b)
{
    EntryInfo *ei1 = *((EntryInfo **)a);
    EntryInfo *ei2 = *((EntryInfo **)b);

    DBGMSG("cmp %s/%s (%d)\n    %s/%s (%d)\n",
           ei1->path, ei1->name, ei1->partition,
           ei2->path, ei2->name, ei2->partition);
    if (ei1->size < ei2->size)
    {
        return -1;
    }
    else if (ei1->size > ei2->size)
    {
        return 1;
    }
    else
    {
        if (g_partitioned_compare == TRUE)
        {
            if (ei1->partition < ei2->partition)
            {
                return -1;
            }
            else if (ei1->partition > ei2->partition)
            {
                return 1;
            }
        }
        /* Same size (and partition): order by name, so the output does
         * not depend on directory or hash table order */
        return compare_entries_path_name(ei1, ei2);
    }
}

static int compare_entries_path_name(const EntryInfo *ei1, const EntryInfo *ei2);

static int
compare_entries_crc32_aux(const void *a, const void *b)
{
    EntryInfo *ei1 = *((EntryInfo **)a);
    EntryInfo *ei2 = *((EntryInfo **)b);

    if (ei1->crc32 < ei2->crc32)
    {
        return -1;
    }
    else if (ei1->crc32 > ei2->crc32)
    {
        return 1;
    }
    else
    {
        return compare_entries_path_name(ei1, ei2);
    }
}

static int
compare_entries_path_name(const EntryInfo *ei1, const EntryInfo *ei2)
{
    const char *path1 = ei1->path;
    const char *path2 = ei2->path;
    const char *name1 = ei1->name;
    const char *name2 = ei2->name;

    if (g_partitioned_compare == TRUE)
    {
        if (ei1->partition < ei2->partition)
        {
            return -1;
        }
        else if (ei1->partition > ei2->partition)
        {
            return 1;
        }
    }
    /* Continue here if we're not doing partitioned compare or if we're
     * in the same partition */
    if (path1 == 0)
    {
        if (path2 == 0)
        {
            return strcmp(name1, name2);
        }
        else
        {
            return 1;
        }
    }
    else
    {
        if (path2 == 0)
        {
            return -1;
        }
        else
        {
            int cmp = strcmp(path1, path2);
    
            if (cmp == 0)
            {
                return strcmp(name1, name2);
            }
            else
            {
                return cmp;
            }
        }
    }
}

static char *file_size_readable(off_t size);
static void compute_crc32(EntryInfo *ei);
static void compare_actual_files(EntryInfo **entries, uint32_t cnt);
static int open_unchanged(EntryInfo *ei);
static void *map_whole_file(int fd, off_t size);

/*
 * Requires cnt to be > 0.
 */
static void
compare_group(EntryInfo **entries, uint32_t cnt)
{
    uint32_t i;
    char *fn;

    if (g_print_comments == TRUE)
    {
        fprintf(g_print_info_fd, "# Size %s, filecount %lu\n", file_size_readable(entries[0]->size), (unsigned long)cnt);
    }
    for (i = 0; i < cnt; ++i)
    {
        EntryInfo *ei = entries[i];

        if ((ei->path == 0) || (ei->path[0] == '\0'))
        {
            fn = ei->name;
        }
        else
        {
            fn = join_path(ei->path, ei->name);
        }
        DBGMSG("%d: fn = %s\n", __LINE__, fn);
        /* Replace old (short) filename with complete path so we don't have
         * to do it again, later */
        ei->name = fn;
        ei->name_is_full = TRUE;
        ei->crc32 = 0;
        ei->compared_equal = FALSE;
        ei->has_match = FALSE;
        ei->unreadable = FALSE;
        if (g_print_comments == TRUE)
        {
            fprintf(g_print_info_fd, "#   %s\n", ei->name);
        }
    }
    if (cnt == 2)
    {
        /* Compare the two files immediately */
        compare_actual_files(entries, 2);
    }
    else
    {
        /* Start by computing the CRC32 for the first n kB of each of the files and compare only the files with the same CRC32! */
        uint32_t idx_start;
        uint32_t idx_end;

        for (i = 0; i < cnt; ++i)
        {
            compute_crc32(entries[i]);
        }
        qsort(entries, cnt, sizeof entries[0], compare_entries_crc32_aux);
#if PRINT_DBG_MSGS
        for (i = 0; i < cnt; ++i)
        {
            printf("%s\n", entries[i]->name);
        }
        printf("\n");
#endif
        idx_start = 0;
        while (idx_start < cnt)
        {
            DBGMSG("%u %s\n", entries[idx_start]->crc32, entries[idx_start]->name);
            idx_end = idx_start + 1;
#if PRINT_DBG_MSGS
            printf("cnt = %u, idx_start = %u, idx_end = %u\n", cnt, idx_start, idx_end);
            printf("entries[%u]->crc32 = %u\n", idx_start, entries[idx_start]->crc32);
            if (idx_end < cnt)
            {
                if (entries[idx_end]->crc32 != entries[idx_start]->crc32)
                {
                    printf("!=");
                }
                printf("entries[%u]->crc32 = %u\n", idx_end, entries[idx_end]->crc32);
            }
#endif
            while ((idx_end < cnt) && (entries[idx_end]->crc32 == entries[idx_start]->crc32))
            {
                DBGMSG("%u %s/%s\n", (uint32_t)entries[idx_end]->crc32, entries[idx_end]->path, entries[idx_end]->name);
                ++idx_end;
            }
            if (idx_end == idx_start + 1)
            {
                /* Only one entry with this crc32 value */
                if ((g_invert == TRUE) && (entries[idx_start]->unreadable == FALSE))
                {
                    print_unique_entry(entries[idx_start]);
                }
            }
            else
            {
                compare_actual_files(entries + idx_start, idx_end - idx_start);
            }
            idx_start = idx_end;
        }
    }
}

/* Not inlined into mapped_crc32(): its variables would then live in a
 * function that calls sigsetjmp() (gcc -Wclobbered) */
#ifdef __GNUC__
static uint32_t crc32(uint32_t crc, const void *buf, size_t size) __attribute__((noinline));
#else
static uint32_t crc32(uint32_t crc, const void *buf, size_t size);
#endif
static uint32_t crc32_fd(uint32_t crc, int fd, size_t size, EntryInfo *ei);
static TBool read_fully(int fd, void *buf, size_t len, EntryInfo *ei, off_t pos);

static void
compute_crc32(EntryInfo *ei)
{
    int fd;
    void *file_mem;
    uint32_t map_length = (ei->size > 8192) ? 8192 : ei->size;

    ei->crc32 = 0;
    if (map_length == 0)
    {
        /* Empty file (only with '--min-file-size 0'); mmap() can't map 0 bytes */
        return;
    }
    fd = open_unchanged(ei);
    if (fd == -1)
    {
        /* Error already reported */
    }
    else
    {
        file_mem = mmap(NULL, map_length, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
        if (file_mem == MAP_FAILED)
        {
            DBGMSG("%s:%d: Couldn't map '%s'; reading it instead\n", __FILE__, __LINE__, ei->name);
            ei->crc32 = crc32_fd(0, fd, map_length, ei);
        }
        else
        {
            TBool mapped_ok = mapped_crc32(file_mem, map_length, &ei->crc32);

            munmap(file_mem, map_length);
            if (mapped_ok == FALSE)
            {
                /* SIGBUS: read it instead (reports what's wrong) */
                ei->crc32 = crc32_fd(0, fd, map_length, ei);
            }
        }
        close(fd);
    }
}

/*
 * open() for a path that may be longer than PATH_MAX (the traversal
 * itself works with relative names, so it collects such files): the
 * directories in it are opened in pieces shorter than PATH_MAX.
 */
static int
open_path(const char *path, int flags)
{
    const char *p = path;
    int dir_fd = AT_FDCWD;
    int fd = -1;
    int saved_errno;
    char *piece;

    if (strlen(path) < PATH_MAX)
    {
        return open(path, flags);
    }
    piece = (char *)malloc(PATH_MAX);
    if (piece == 0)
    {
        errno = ENOMEM;
        return -1;
    }
    while (strlen(p) >= PATH_MAX)
    {
        /* The longest leading piece shorter than PATH_MAX ending before a '/' */
        size_t n = PATH_MAX - 1;
        int new_dir_fd;

        while ((n > 0) && (p[n] != '/'))
        {
            --n;
        }
        if (n == 0)
        {
            errno = ENAMETOOLONG;
            break;
        }
        memcpy(piece, p, n);
        piece[n] = '\0';
#ifdef O_PATH
        new_dir_fd = openat(dir_fd, piece, O_PATH | O_DIRECTORY | O_CLOEXEC);
#else
        new_dir_fd = openat(dir_fd, piece, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#endif
        if (dir_fd != AT_FDCWD)
        {
            saved_errno = errno;
            close(dir_fd);
            errno = saved_errno;
        }
        dir_fd = new_dir_fd;
        if (dir_fd == -1)
        {
            break;
        }
        p += n;
        while (*p == '/')
        {
            ++p;
        }
    }
    if ((dir_fd != -1) && (strlen(p) < PATH_MAX))
    {
        fd = openat(dir_fd, p, flags);
    }
    saved_errno = errno;
    if ((dir_fd != -1) && (dir_fd != AT_FDCWD))
    {
        close(dir_fd);
    }
    free(piece);
    errno = saved_errno;
    return fd;
}

/*
 * Reading a mapping of a file that shrank (or whose disk gives a read
 * error) raises SIGBUS.  While 'g_sigbus_armed' is set, the handler
 * returns to the sigsetjmp() in mapped_memcmp() or mapped_crc32(), which
 * then fail; the caller reads the files with read() instead, which tells
 * which file is to blame (and marks it unreadable).
 */
static sigjmp_buf g_sigbus_env;
static volatile sig_atomic_t g_sigbus_armed = 0;

static void
sigbus_handler(int sig)
{
    if (g_sigbus_armed)
    {
        g_sigbus_armed = 0;
        siglongjmp(g_sigbus_env, 1);
    }
    /* Not ours: die as without the handler */
    signal(sig, SIG_DFL);
    raise(sig);
}

static void
install_sigbus_handler(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = sigbus_handler;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGBUS, &sa, 0);
}

/* memcmp() of two mappings: FALSE on SIGBUS, else TRUE with '*equal' set */
static TBool
mapped_memcmp(const void *a, const void *b, size_t n, TBool *equal)
{
    if (sigsetjmp(g_sigbus_env, 1) != 0)
    {
        return FALSE;
    }
    g_sigbus_armed = 1;
    *equal = (memcmp(a, b, n) == 0) ? TRUE : FALSE;
    g_sigbus_armed = 0;
    return TRUE;
}

/* crc32() of a mapping: FALSE on SIGBUS, else TRUE with '*crc' set */
static TBool
mapped_crc32(const void *buf, size_t n, uint32_t *crc)
{
    if (sigsetjmp(g_sigbus_env, 1) != 0)
    {
        return FALSE;
    }
    g_sigbus_armed = 1;
    *crc = crc32(0, buf, n);
    g_sigbus_armed = 0;
    return TRUE;
}

/*
 * Open a file for comparison.  Fails (returns -1, marks the entry
 * unreadable and reports why) if it can't be opened, if it isn't the
 * file that was collected (device and inode number) or if its size
 * changed since it was collected: comparing a file that changes under
 * us gives wrong results.  (A file that shrinks while it is mapped is
 * caught by the SIGBUS handler, see mapped_memcmp().)
 */
static int
open_unchanged(EntryInfo *ei)
{
    /* O_NOFOLLOW: a symbolic link that replaced the file isn't followed
     * (symbolic links are never compared).  O_NONBLOCK: opening a FIFO
     * that replaced the file must not block (it is rejected below) */
    int fd = open_path(ei->name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
    hs_stat_s buf;

    if (fd == -1)
    {
        ei->unreadable = TRUE;
        g_read_error = TRUE;
        if (g_print_open_error == TRUE)
        {
            fprintf(stderr, "%s:%d: Error: Couldn't open %s -- %s\n", __FILE__, __LINE__, ei->name, strerror(errno));
        }
    }
    else if ((hs_fstat_fnc(fd, &buf) != 0) || !S_ISREG(buf.st_mode) || (buf.st_size != ei->size) ||
             (buf.st_dev != ei->dev) || (buf.st_ino != ei->ino))
    {
        /* Also another file than the one collected: a directory in its
         * path was replaced (e.g. by a symbolic link to another one), and
         * the file could otherwise be compared with itself */
        ei->unreadable = TRUE;
        g_read_error = TRUE;
        fprintf(stderr, "%s:%d: Skipping %s: it changed while cmpaf was running\n", __FILE__, __LINE__, ei->name);
        close(fd);
        fd = -1;
    }
    else
    {
        /* A regular file: back to normal (blocking) reads */
        int flags = fcntl(fd, F_GETFL);

        if ((flags != -1) && (flags & O_NONBLOCK))
        {
            (void)fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
        }
    }
    return fd;
}

/*
 * Map a whole file, or return MAP_FAILED (so the caller reads it
 * instead) when that isn't possible: empty files, and files larger than
 * the address space (mmap()'s length is a size_t; on 32-bit systems a
 * larger off_t would be silently truncated, comparing only part of the
 * files).
 */
static void *
map_whole_file(int fd, off_t size)
{
    if ((size <= 0) || ((unsigned long long)size > (unsigned long long)SIZE_MAX))
    {
        return MAP_FAILED;
    }
    return mmap(NULL, (size_t)size, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
}

static void
compare_actual_files(EntryInfo **entries, uint32_t cnt)
{
    uint32_t i;
    int fd_i;
    void *map_i;
    uint32_t j;
    int fd_j;
    void *map_j;
    uint32_t exec_argc;
    /* With --exec, the number of arguments is limited by
     * '--max-exec-params'; otherwise all equal files are printed.  With
     * --partitioned-cmp, the first file (in partition 0) is dropped from
     * the arguments, so one more fits. */
    uint32_t max_args = (g_exec_prog != 0)
                        ? g_max_execv_parameters + ((g_partitioned_compare == TRUE) ? 1 : 0)
                        : cnt + 1;

    ensure_argv_capacity(max_args + 1);
    for (i = 0; i < cnt - 1; ++i)
    {
        if ((entries[i]->compared_equal == TRUE) ||
            (entries[i]->unreadable == TRUE))
        {
            /* Skip this - it has already been compared equal to some
             * earlier entry, or it couldn't be opened */
        }
        else
        {
            fd_i = -1;
            map_i = MAP_FAILED;
            g_argv[1] = entries[i]->name;
            exec_argc = 2;

            fd_i = open_unchanged(entries[i]);
            if (fd_i == -1)
            {
                /* Error already reported */
            }
            else
            {
                map_i = map_whole_file(fd_i, entries[i]->size);
                /* Stop if entries[i] can't be read after all (read error) */
                for (j = i + 1; (j < cnt) && (entries[i]->unreadable == FALSE); ++j)
                {
                    DBGMSG("E %d %s\n  %d %s>\n", (int)entries[i]->partition, entries[i]->name, (int)entries[j]->partition, entries[j]->name);
                    if ((entries[j]->compared_equal == TRUE) ||
                        (entries[j]->unreadable == TRUE) ||
                        (g_partitioned_compare && (entries[i]->partition == entries[j]->partition)))
                    {
                        /* Skip this - it has already been compared equal to some earlier entry, */
                        /* or it couldn't be opened, */
                        /* *or* we are doing a partitioned comparison and these are both in the same partition */
                        DBGMSG("F skipped\n");
                    }
                    else
                    {
                        DBGMSG("G comparing\n");
                        /* Now we have a entries[j] to compare with; make sure entries[i] is open for comparison */
                        DBGMSG("entries[%d]->name = \"%s\"\n", j, entries[j]->name);
                        fd_j = open_unchanged(entries[j]);
                        if (fd_j == -1)
                        {
                            /* Error already reported */
                        }
                        else
                        {
                            TBool compared_equal = FALSE;

                            /* Now (fd_i != -1) && (fd_j != -1) */
                            map_j = MAP_FAILED;
                            if (map_i != MAP_FAILED)
                            {
                                map_j = map_whole_file(fd_j, entries[j]->size);
                            }

                            if ((map_i != MAP_FAILED) && (map_j != MAP_FAILED))
                            {
                                DBGMSG("Comparing with memcmp\n");
                                if (mapped_memcmp(map_i, map_j, (size_t)entries[j]->size, &compared_equal) == FALSE)
                                {
                                    /* SIGBUS: a file shrank or can't be read.
                                     * Compare with read() instead, which marks
                                     * the file to blame unreadable; no more
                                     * mappings for entries[i] */
                                    munmap(map_i, entries[i]->size);
                                    map_i = MAP_FAILED;
                                    munmap(map_j, entries[j]->size);
                                    map_j = MAP_FAILED;
                                    compared_equal = compare_file_contents(fd_i, fd_j, entries[i], entries[j]);
                                }
                            }
                            else
                            {
                                /* At least one of the files couldn't be mmap'ed - do a standard file compare instead. */
                                DBGMSG("Couldn't map at least one file: Using a standard file compare.\n");
                                compared_equal = compare_file_contents(fd_i, fd_j, entries[i], entries[j]);
                            }

                            if (compared_equal == TRUE)
                            {
                                DBGMSG("H - compared equal\n");
                                /* Same code as the other 'file contents' compare */
                                entries[j]->compared_equal = TRUE;
                                entries[j]->has_match = TRUE;
                                entries[i]->has_match = TRUE;
                                if (!g_partitioned_compare || (entries[j]->partition == 1))
                                {
                                    if (exec_argc < max_args)
                                    {
                                        g_argv[exec_argc] = entries[j]->name;
                                        ++exec_argc;
                                    }
                                    else
                                    {
                                        /* Only with --exec (otherwise there is room
                                         * for all files): don't run the program on
                                         * part of a group */
                                        fprintf(stderr, "cmpaf: More files equal to %s than '--max-exec-params' (%u) allows; "
                                                "'%s' not run for them.  Stopping.\n",
                                                entries[i]->name, g_max_execv_parameters, g_exec_prog);
                                        if (map_j != MAP_FAILED)
                                        {
                                            munmap(map_j, entries[j]->size);
                                        }
                                        close(fd_j);
                                        if (map_i != MAP_FAILED)
                                        {
                                            munmap(map_i, entries[i]->size);
                                        }
                                        close(fd_i);
                                        fflush(stdout);
                                        release_memory_and_exit(ERR_TOO_MANY_EQUAL);
                                    }
                                }
                            }

                            if (map_j != MAP_FAILED)
                            {
                                munmap(map_j, entries[j]->size);
                            }
                            close(fd_j);
                        }
                    }
                }

                if (map_i != MAP_FAILED)
                {
                    munmap(map_i, entries[i]->size);
                }
                close(fd_i);

                if ((entries[i]->unreadable == TRUE) && (exec_argc > 2))
                {
                    /* entries[i] couldn't be read to the end: no group with
                     * it (it would be the file to keep).  The files found
                     * equal to it (g_argv[2...], in the order of 'entries')
                     * are compared again among themselves */
                    uint32_t k = 2;

                    for (j = i + 1; (j < cnt) && (k < exec_argc); ++j)
                    {
                        if (entries[j]->name == g_argv[k])
                        {
                            entries[j]->compared_equal = FALSE;
                            entries[j]->has_match = FALSE;
                            ++k;
                        }
                    }
                    exec_argc = 2;
                }
                if ((exec_argc > 2) && (g_invert == FALSE))
                {
                    if (g_exec_prog == 0)
                    {
                        uint32_t i0;
                        uint32_t start_idx = g_partitioned_compare ? 2 : 1;

                        /* With -0, records end with NUL instead of newline */
                        char term = g_trailing_null ? '\0' : '\n';

                        for (i0 = start_idx; i0 < exec_argc; ++i0)
                        {
                            if (g_partitioned_compare)
                            {
                                /* Only partition 1 files: all of them can go */
                                printf("%s%c", g_argv[i0], term);
                            }
                            else
                            {
                                /* Keep the group indexes, also with -0: the
                                 * output must not be usable as a plain list
                                 * of files to remove (it includes the first
                                 * file of each group) */
                                printf("%u %s%c", i0 - 1, g_argv[i0], term);
                            }
                        }
                    }
                    else
                    {
                        pid_t child_pid;
                        int child_status;
                        char **argv = g_argv;

                        if (g_partitioned_compare)
                        {
                            /* If we did a partitioned compare, then we will
                             * have to remove the first argument as it is
                             * located in partition 0!  All the others are
                             * in partition 1.
                             */
                            ++argv; /* This will make the assignment below
                                     * overwrite the first argument... */
                            --exec_argc;
                        }
                        argv[0] = g_exec_prog;
                        argv[exec_argc] = 0;
                        /* Don't let the child inherit (and later repeat) buffered output */
                        fflush(NULL);
                        child_pid = fork();
                        if (child_pid == -1)
                        {
                            g_exec_error = TRUE;
                            fprintf(stderr, "%s:%d: fork failed -- fork: %s\n", __FILE__, __LINE__, strerror(errno));
                        }
                        else if (child_pid == 0)
                        {
                            execvp(argv[0], argv);
                            fprintf(stderr, "%s:%d: execvp of '%s' failed -- execvp: %s\n", __FILE__, __LINE__, argv[0], strerror(errno));
                            /* Must not return into the parent's code */
                            _exit(127);
                        }
                        else
                        {
                            pid_t wait_rv;

                            while (((wait_rv = waitpid(child_pid, &child_status, 0)) == -1) && (errno == EINTR))
                            {
                                /* Interrupted; wait again */
                            }
                            if (wait_rv == -1)
                            {
                                g_exec_error = TRUE;
                                fprintf(stderr, "%s:%d: waitpid failed -- waitpid: %s\n", __FILE__, __LINE__, strerror(errno));
                            }
                            else if (WIFEXITED(child_status) && (WEXITSTATUS(child_status) != 0))
                            {
                                /* Also when it couldn't be started (127,
                                 * reported by the child above) */
                                g_exec_error = TRUE;
                                fprintf(stderr, "cmpaf: '%s' exited with status %d\n", g_exec_prog, WEXITSTATUS(child_status));
                            }
                            else if (WIFSIGNALED(child_status))
                            {
                                /* E.g. SIGPIPE: its output is gone.  Stop, as
                                 * xargs does */
                                fprintf(stderr, "cmpaf: '%s' was killed by signal %d; stopping.\n", g_exec_prog, WTERMSIG(child_status));
                                release_memory_and_exit((fflush(stdout) == 0) ? ERR_EXEC_FAILED : ERR_WRITE);
                            }
                        }
                    }
                }
            }
        }
    }
    if (g_invert == TRUE)
    {
        /* Print the files that didn't compare equal to any other file */
        for (i = 0; i < cnt; ++i)
        {
            if ((entries[i]->has_match == FALSE) &&
                (entries[i]->unreadable == FALSE))
            {
                print_unique_entry(entries[i]);
            }
        }
    }
}

/*
 * Read exactly 'len' bytes (at file position 'pos', for messages).  On a
 * read error or unexpected end of file: report it, mark 'ei' unreadable
 * (so it is neither reported as equal nor as unique) and return FALSE.
 */
static TBool
read_fully(int fd, void *buf, size_t len, EntryInfo *ei, off_t pos)
{
    size_t total = 0;

    while (total < len)
    {
        ssize_t n = read(fd, (char *)buf + total, len - total);

        if ((n == -1) && (errno == EINTR))
        {
            continue;
        }
        if (n <= 0)
        {
            g_read_error = TRUE;
            ei->unreadable = TRUE;
            if (g_print_open_error == TRUE)
            {
                fprintf(stderr, "%s:%d: Error reading %s at position %llu: %s\n", __FILE__, __LINE__, ei->name,
                        (unsigned long long)(pos + (off_t)total),
                        (n == 0) ? "unexpected end of file" : strerror(errno));
            }
            return FALSE;
        }
        total += (size_t)n;
    }
    return TRUE;
}

static TBool
compare_file_contents(int fd_i, int fd_j, EntryInfo *entry_i, EntryInfo *entry_j)
{
    off_t size = entry_i->size;
    off_t bytes_read_total = 0;
    off_t bytes_to_read;

    if (membuf_i == 0)
    {
        membuf_i = (char *)malloc(CMP_BUF_SIZE);
        membuf_j = (char *)malloc(CMP_BUF_SIZE);
        if ((membuf_i == 0) || (membuf_j == 0))
        {
            fprintf(stderr, "%s:%d: Couldn't allocate %lu bytes for comparing file contents.  Exiting.\n",
                    __FILE__, __LINE__, (unsigned long)(2 * CMP_BUF_SIZE));
            release_memory_and_exit(ERR_OUT_OF_MEMORY_5);
        }
    }
    /* fd_i is reused for several comparisons, and an earlier one may
     * have stopped anywhere in the file */
    if (lseek(fd_i, 0, SEEK_SET) == (off_t)-1)
    {
        g_read_error = TRUE;
        entry_i->unreadable = TRUE;
        fprintf(stderr, "%s:%d: Couldn't seek in %s -- %s\n", __FILE__, __LINE__, entry_i->name, strerror(errno));
        return FALSE;
    }
    if (lseek(fd_j, 0, SEEK_SET) == (off_t)-1)
    {
        g_read_error = TRUE;
        entry_j->unreadable = TRUE;
        fprintf(stderr, "%s:%d: Couldn't seek in %s -- %s\n", __FILE__, __LINE__, entry_j->name, strerror(errno));
        return FALSE;
    }
    while (bytes_read_total < size)
    {
        bytes_to_read = (bytes_read_total + CMP_BUF_SIZE > size) ? (size - bytes_read_total) : CMP_BUF_SIZE;

        if ((read_fully(fd_i, membuf_i, (size_t)bytes_to_read, entry_i, bytes_read_total) == FALSE) ||
            (read_fully(fd_j, membuf_j, (size_t)bytes_to_read, entry_j, bytes_read_total) == FALSE))
        {
            return FALSE;
        }

        if (memcmp(membuf_i, membuf_j, (size_t)bytes_to_read) != 0)
        {
            return FALSE;
        }
        bytes_read_total += bytes_to_read;
        /* printf("%lf\n", (double)bytes_read_total / (double)size); */
    }
    return TRUE;
}

typedef struct MemBlock_s
{
    void *mem_block;
    uint32_t size;
    uint32_t used;
    struct MemBlock_s *next;
} MemBlock;

static MemBlock *memBlockRoot = 0;

static void
mem_init(void)
{
    /* No code needed here; auto-initialization is done in 'mem_alloc()' */
}

static void
mem_deinit(void)
{
    MemBlock *p0 = memBlockRoot;

    while (p0 != 0)
    {
        MemBlock *p1 = p0->next;

        free(p0->mem_block);
        free(p0);
        p0 = p1;
    }
    memBlockRoot = 0;
}

static void *mem_alloc(uint32_t len, uint32_t align);

static EntryInfo *
mem_alloc_EntryInfo(void)
{
    return (EntryInfo *)mem_alloc(sizeof(EntryInfo), _Alignof(EntryInfo));
}

#if 0
static EntryInfo *
mem_alloc_EntryInfo_n(uint32_t cnt)
{
    return (EntryInfo *)mem_alloc(cnt * sizeof(EntryInfo), _Alignof(EntryInfo));
}
#endif

static char *
mem_alloc_string(uint32_t len)
{
    return (char *)mem_alloc(len, 1);
}

/*
 * 'align' must be a power of two.  New blocks come from malloc() and are
 * suitably aligned for any type.
 */
static void *
mem_alloc(uint32_t len, uint32_t align)
{
    void *rv = 0;

    if (memBlockRoot != 0)
    {
        /* Pad so the returned memory is aligned (a struct may follow a string) */
        uint32_t aligned_used = (memBlockRoot->used + align - 1) & ~(align - 1);

        memBlockRoot->used = (aligned_used > memBlockRoot->size) ? memBlockRoot->size : aligned_used;
    }
    if ((memBlockRoot == 0) || (memBlockRoot->used + len > memBlockRoot->size))
    {
        MemBlock *newMemBlock = (MemBlock *)malloc(sizeof(MemBlock));

        if (newMemBlock == 0)
        {
            fprintf(stderr, "%s:%d: Couldn't allocate a new memory block!\n", __FILE__, __LINE__);
            release_memory_and_exit(ERR_OUT_OF_MEMORY_1);
        }
        if (len > MEM_BLOCK_SIZE)
        {
            newMemBlock->mem_block = malloc(len);
            newMemBlock->size = len;
        }
        else
        {
            newMemBlock->mem_block = malloc(MEM_BLOCK_SIZE);
            newMemBlock->size = MEM_BLOCK_SIZE;
        }
        if (newMemBlock->mem_block == 0)
        {
            fprintf(stderr, "%s:%d: Couldn't allocate a new memory block of size %u.\n", __FILE__, __LINE__, newMemBlock->size);
            release_memory_and_exit(ERR_OUT_OF_MEMORY_2);
        }
        newMemBlock->used = 0;
        newMemBlock->next = memBlockRoot;
        memBlockRoot = newMemBlock;
    }
    if (memBlockRoot->used + len > memBlockRoot->size)
    {
        fprintf(stderr, "%s:%d: Failed to allocate %u bytes of memory from memory block!\n", __FILE__, __LINE__, len);
        release_memory_and_exit(ERR_OUT_OF_MEMORY_3);
    }
    rv = (char *)memBlockRoot->mem_block + memBlockRoot->used;
    memBlockRoot->used += len;

    return rv;
}


/*
 *
 * Bit index (last digit) 3210 9876 5432 1098 7654 3210 9876 5432 1098 7654 3210 9876 5432 1098 7654 3210
 * Every tenth bit set    0001 0000 0000 0100 0000 0001 0000 0000 0100 0000 0001 0000 0000 0100 0000 0000
 * In hex                    1    0    0    4    0    1    0    0    4    0    1    0    0    4    0    0
 *
 * kB: 0x400
 * MB: 0x100000
 * GB: 0x40000000
 * TB: 0x10000000000
 * PB: 0x4000000000000
 * EB: 0x1000000000000000
 *
 */

typedef struct
{
    off_t exp;
    char *txt;
} exp_info;

exp_info exp_tbl[] =
{
    { 1,  "B" },
    { 0, "kB" },
    { 0, "MB" },
    { 0, "GB" },
    { 0, "TB" },
    { 0, "PB" },
    { 0, "EB" }
};

static void
file_size_readable_init(void)
{
    exp_tbl[0].exp = 1;
    exp_tbl[1].exp = 0x400 * exp_tbl[0].exp;
    exp_tbl[2].exp = 0x400 * exp_tbl[1].exp;
    exp_tbl[3].exp = 0x400 * exp_tbl[2].exp;
    exp_tbl[4].exp = 0x400 * exp_tbl[3].exp;
    exp_tbl[5].exp = 0x400 * exp_tbl[4].exp;
    exp_tbl[6].exp = 0x400 * exp_tbl[5].exp;
}

static char *
file_size_readable(off_t size)
{
    int i;
    static char buf[100];
    int start_idx;

    if (sizeof(off_t) > 4)
    {
        start_idx = 6;
    }
    else
    {
        start_idx = 3;
    }
    for (i = start_idx; i > 0; --i)
    {
        if (size >= exp_tbl[i].exp)
        {
            snprintf(buf, sizeof buf, "%.2f %s (%llu B)", (double)size / (double)exp_tbl[i].exp, exp_tbl[i].txt, (unsigned long long)size);

            return buf;
        }
    }
    snprintf(buf, sizeof buf, "%llu B", (unsigned long long)size);

    return buf;
}

/*
 * Parse a decimal unsigned number: no sign, no empty string, nothing
 * after the digits, and at most 'max'.
 */
static TBool
parse_unsigned(const char *s, unsigned long long max, unsigned long long *value)
{
    char *end;

    if ((s[0] < '0') || (s[0] > '9'))
    {
        return FALSE;
    }
    errno = 0;
    *value = strtoull(s, &end, 10);

    return ((*end == '\0') && (errno == 0) && (*value <= max)) ? TRUE : FALSE;
}

/*
 * The number of open descriptors below 'limit' (e.g. inherited ones)
 */
static rlim_t
count_open_fds(rlim_t limit)
{
    rlim_t n = 0;
    DIR *d = opendir("/proc/self/fd");

    if (d != 0)
    {
        int own_fd = dirfd(d);
        struct dirent *e;

        while ((e = readdir(d)) != 0)
        {
            char *end;
            unsigned long fd;

            if ((e->d_name[0] < '0') || (e->d_name[0] > '9'))
            {
                continue;
            }
            fd = strtoul(e->d_name, &end, 10);
            if ((*end == '\0') && ((long)fd != (long)own_fd) && (fd < limit))
            {
                ++n;
            }
        }
        closedir(d);
    }
    else
    {
        /* No /proc: try each descriptor (up to a sane number) */
        rlim_t fd;
        rlim_t bound = (limit < 65536) ? limit : 65536;

        for (fd = 0; fd < bound; ++fd)
        {
            if (fcntl((int)fd, F_GETFD) != -1)
            {
                ++n;
            }
        }
    }
    return (n < limit) ? n : limit;
}

static void
return_to_original_dir(void)
{
    if ((original_dir_fd != -1) ? (fchdir(original_dir_fd) != 0) : (chdir(original_dir) != 0))
    {
        fprintf(stderr, "%s:%d: Error: Couldn't return to the starting directory -- chdir: %s\n", __FILE__, __LINE__, strerror(errno));
        release_memory_and_exit(ERR_CHDIR);
    }
}

static void
ensure_argv_capacity(uint32_t cap)
{
    if (cap > g_argv_cap)
    {
        char **p = realloc(g_argv, cap * sizeof(char *));

        if (p == 0)
        {
            fprintf(stderr, "%s:%d: Couldn't allocate room for %u arguments\n", __FILE__, __LINE__, cap);
            release_memory_and_exit(ERR_OUT_OF_MEMORY_7);
        }
        g_argv = p;
        g_argv_cap = cap;
    }
}

/*
 * Print a file that has no equal file (for --invert-match)
 */
static void
print_unique_entry(const EntryInfo *ei)
{
    char term = g_trailing_null ? '\0' : '\n';

    if (g_partitioned_compare && (ei->partition != 1))
    {
        /* Only files in partition 1 are of interest */
        return;
    }
    if (ei->name_is_full == TRUE)
    {
        printf("%s%c", ei->name, term);
    }
    else
    {
        printf("%s%s%s%c", dir_path(ei->path), dir_sep(ei->path), ei->name, term);
    }
}

static int
hs_lstat(const char *path, hs_stat_s *buf)
{
    return hs_stat_fnc(path, buf);
}

/*
 * Exit with an error if 'entry_name' (relative to the current directory)
 * is on a file system listed in UNRELIABLE_INODE_FS.  Called once for
 * each device.
 */
static void
check_inode_reliability(const char *entry_name)
{
    const char *unreliable = UNRELIABLE_INODE_FS;
    char *real_path;
    FILE *mounts;
    struct mntent *m;
    size_t best_len = 0;
    char *best_type = 0;

    if (unreliable[0] == '\0')
    {
        return;
    }
    real_path = realpath(entry_name, NULL);
    mounts = setmntent(MOUNTED, "r");
    if ((real_path == 0) || (mounts == 0))
    {
        /* Can't tell: say so, but go on */
        fprintf(stderr, "cmpaf: Warning: couldn't check the file system type of '%s'\n", entry_name);
        free(real_path);
        if (mounts != 0)
        {
            endmntent(mounts);
        }
        return;
    }
    /* The mount point that is the longest prefix of the path */
    while ((m = getmntent(mounts)) != 0)
    {
        size_t len = strlen(m->mnt_dir);

        while ((len > 1) && (m->mnt_dir[len - 1] == '/'))
        {
            --len;
        }
        if ((strncmp(real_path, m->mnt_dir, len) == 0) &&
            ((len == 1) || (real_path[len] == '/') || (real_path[len] == '\0')) &&
            ((best_type == 0) || (len >= best_len)))
        {
            free(best_type);
            best_type = strdup(m->mnt_type);
            best_len = len;
        }
    }
    endmntent(mounts);
    if (best_type != 0)
    {
        /* Is it in the space-separated list? */
        size_t type_len = strlen(best_type);
        const char *p = unreliable;

        while (*p != '\0')
        {
            size_t word_len = strcspn(p, " ");

            if ((word_len == type_len) && (strncmp(p, best_type, word_len) == 0) && (g_allow_unreliable_fs == TRUE))
            {
                fprintf(stderr, "cmpaf: Warning: '%s' is on a %s file system, whose inode numbers can't tell\n"
                        "files apart: a file reached by two paths may be reported as its own duplicate.\n",
                        real_path, best_type);
                break;
            }
            if ((word_len == type_len) && (strncmp(p, best_type, word_len) == 0))
            {
                fprintf(stderr, "cmpaf: '%s' is on a %s file system, whose inode numbers can't tell files\n"
                        "apart (the same file could be reported as its own duplicate).  Not supported;\n"
                        "see --allow-unreliable-fs.\n",
                        real_path, best_type);
                free(best_type);
                free(real_path);
                release_memory_and_exit(ERR_UNRELIABLE_FS);
            }
            p += word_len;
            p += strspn(p, " ");
        }
    }
    free(best_type);
    free(real_path);
}

/* ------------------------------------------------------------------------ */

/*-
 *  COPYRIGHT (C) 1986 Gary S. Brown.  You may use this program, or
 *  code or tables extracted from it, as desired without restriction.
 *
 *  First, the polynomial itself and its table of feedback terms.  The
 *  polynomial is
 *  X^32+X^26+X^23+X^22+X^16+X^12+X^11+X^10+X^8+X^7+X^5+X^4+X^2+X^1+X^0
 *
 *  Note that we take it "backwards" and put the highest-order term in
 *  the lowest-order bit.  The X^32 term is "implied"; the LSB is the
 *  X^31 term, etc.  The X^0 term (usually shown as "+1") results in
 *  the MSB being 1
 *
 *  Note that the usual hardware shift register implementation, which
 *  is what we're using (we're merely optimizing it by doing eight-bit
 *  chunks at a time) shifts bits into the lowest-order term.  In our
 *  implementation, that means shifting towards the right.  Why do we
 *  do it this way?  Because the calculated CRC must be transmitted in
 *  order from highest-order term to lowest-order term.  UARTs transmit
 *  characters in order from LSB to MSB.  By storing the CRC this way
 *  we hand it to the UART in the order low-byte to high-byte; the UART
 *  sends each low-bit to hight-bit; and the result is transmission bit
 *  by bit from highest- to lowest-order term without requiring any bit
 *  shuffling on our part.  Reception works similarly
 *
 *  The feedback terms table consists of 256, 32-bit entries.  Notes
 *
 *      The table can be generated at runtime if desired; code to do so
 *      is shown later.  It might not be obvious, but the feedback
 *      terms simply represent the results of eight shift/xor opera
 *      tions for all combinations of data and CRC register values
 *
 *      The values must be right-shifted by eight bits by the "updcrc
 *      logic; the shift must be unsigned (bring in zeroes).  On some
 *      hardware you could probably optimize the shift in assembler by
 *      using byte-swap instructions
 *      polynomial $edb88320
 *
 *
 * CRC32 code derived from work by Gary S. Brown.
 */

static uint32_t crc32_tab[] = {
	0x00000000, 0x77073096, 0xee0e612c, 0x990951ba, 0x076dc419, 0x706af48f,
	0xe963a535, 0x9e6495a3,	0x0edb8832, 0x79dcb8a4, 0xe0d5e91e, 0x97d2d988,
	0x09b64c2b, 0x7eb17cbd, 0xe7b82d07, 0x90bf1d91, 0x1db71064, 0x6ab020f2,
	0xf3b97148, 0x84be41de,	0x1adad47d, 0x6ddde4eb, 0xf4d4b551, 0x83d385c7,
	0x136c9856, 0x646ba8c0, 0xfd62f97a, 0x8a65c9ec,	0x14015c4f, 0x63066cd9,
	0xfa0f3d63, 0x8d080df5,	0x3b6e20c8, 0x4c69105e, 0xd56041e4, 0xa2677172,
	0x3c03e4d1, 0x4b04d447, 0xd20d85fd, 0xa50ab56b,	0x35b5a8fa, 0x42b2986c,
	0xdbbbc9d6, 0xacbcf940,	0x32d86ce3, 0x45df5c75, 0xdcd60dcf, 0xabd13d59,
	0x26d930ac, 0x51de003a, 0xc8d75180, 0xbfd06116, 0x21b4f4b5, 0x56b3c423,
	0xcfba9599, 0xb8bda50f, 0x2802b89e, 0x5f058808, 0xc60cd9b2, 0xb10be924,
	0x2f6f7c87, 0x58684c11, 0xc1611dab, 0xb6662d3d,	0x76dc4190, 0x01db7106,
	0x98d220bc, 0xefd5102a, 0x71b18589, 0x06b6b51f, 0x9fbfe4a5, 0xe8b8d433,
	0x7807c9a2, 0x0f00f934, 0x9609a88e, 0xe10e9818, 0x7f6a0dbb, 0x086d3d2d,
	0x91646c97, 0xe6635c01, 0x6b6b51f4, 0x1c6c6162, 0x856530d8, 0xf262004e,
	0x6c0695ed, 0x1b01a57b, 0x8208f4c1, 0xf50fc457, 0x65b0d9c6, 0x12b7e950,
	0x8bbeb8ea, 0xfcb9887c, 0x62dd1ddf, 0x15da2d49, 0x8cd37cf3, 0xfbd44c65,
	0x4db26158, 0x3ab551ce, 0xa3bc0074, 0xd4bb30e2, 0x4adfa541, 0x3dd895d7,
	0xa4d1c46d, 0xd3d6f4fb, 0x4369e96a, 0x346ed9fc, 0xad678846, 0xda60b8d0,
	0x44042d73, 0x33031de5, 0xaa0a4c5f, 0xdd0d7cc9, 0x5005713c, 0x270241aa,
	0xbe0b1010, 0xc90c2086, 0x5768b525, 0x206f85b3, 0xb966d409, 0xce61e49f,
	0x5edef90e, 0x29d9c998, 0xb0d09822, 0xc7d7a8b4, 0x59b33d17, 0x2eb40d81,
	0xb7bd5c3b, 0xc0ba6cad, 0xedb88320, 0x9abfb3b6, 0x03b6e20c, 0x74b1d29a,
	0xead54739, 0x9dd277af, 0x04db2615, 0x73dc1683, 0xe3630b12, 0x94643b84,
	0x0d6d6a3e, 0x7a6a5aa8, 0xe40ecf0b, 0x9309ff9d, 0x0a00ae27, 0x7d079eb1,
	0xf00f9344, 0x8708a3d2, 0x1e01f268, 0x6906c2fe, 0xf762575d, 0x806567cb,
	0x196c3671, 0x6e6b06e7, 0xfed41b76, 0x89d32be0, 0x10da7a5a, 0x67dd4acc,
	0xf9b9df6f, 0x8ebeeff9, 0x17b7be43, 0x60b08ed5, 0xd6d6a3e8, 0xa1d1937e,
	0x38d8c2c4, 0x4fdff252, 0xd1bb67f1, 0xa6bc5767, 0x3fb506dd, 0x48b2364b,
	0xd80d2bda, 0xaf0a1b4c, 0x36034af6, 0x41047a60, 0xdf60efc3, 0xa867df55,
	0x316e8eef, 0x4669be79, 0xcb61b38c, 0xbc66831a, 0x256fd2a0, 0x5268e236,
	0xcc0c7795, 0xbb0b4703, 0x220216b9, 0x5505262f, 0xc5ba3bbe, 0xb2bd0b28,
	0x2bb45a92, 0x5cb36a04, 0xc2d7ffa7, 0xb5d0cf31, 0x2cd99e8b, 0x5bdeae1d,
	0x9b64c2b0, 0xec63f226, 0x756aa39c, 0x026d930a, 0x9c0906a9, 0xeb0e363f,
	0x72076785, 0x05005713, 0x95bf4a82, 0xe2b87a14, 0x7bb12bae, 0x0cb61b38,
	0x92d28e9b, 0xe5d5be0d, 0x7cdcefb7, 0x0bdbdf21, 0x86d3d2d4, 0xf1d4e242,
	0x68ddb3f8, 0x1fda836e, 0x81be16cd, 0xf6b9265b, 0x6fb077e1, 0x18b74777,
	0x88085ae6, 0xff0f6a70, 0x66063bca, 0x11010b5c, 0x8f659eff, 0xf862ae69,
	0x616bffd3, 0x166ccf45, 0xa00ae278, 0xd70dd2ee, 0x4e048354, 0x3903b3c2,
	0xa7672661, 0xd06016f7, 0x4969474d, 0x3e6e77db, 0xaed16a4a, 0xd9d65adc,
	0x40df0b66, 0x37d83bf0, 0xa9bcae53, 0xdebb9ec5, 0x47b2cf7f, 0x30b5ffe9,
	0xbdbdf21c, 0xcabac28a, 0x53b39330, 0x24b4a3a6, 0xbad03605, 0xcdd70693,
	0x54de5729, 0x23d967bf, 0xb3667a2e, 0xc4614ab8, 0x5d681b02, 0x2a6f2b94,
	0xb40bbe37, 0xc30c8ea1, 0x5a05df1b, 0x2d02ef8d
};

uint32_t
crc32(uint32_t crc, const void *buf, size_t size)
{
	const uint8_t *p;

	p = buf;
	crc = crc ^ ~0U;

	while (size--)
		crc = crc32_tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);

	return crc ^ ~0U;
}

uint32_t
crc32_fd(uint32_t crc, int fd, size_t size, EntryInfo *ei)
{
    if (size == 0)
    {
        return crc32(crc, "", 0);
    }
    if (g_fd_buf_len < size)
    {
        free(g_fd_buf);
        g_fd_buf_len = 0;
        g_fd_buf = (uint8_t *)malloc(size);
        if (g_fd_buf == 0)
        {
            fprintf(stderr, "%s:%d: Failed to allocate %u bytes of memory for file crc32 computation!\n", __FILE__, __LINE__, (uint32_t)size);
            release_memory_and_exit(ERR_OUT_OF_MEMORY_6);
        }
        g_fd_buf_len = size;
    }
    if (read_fully(fd, g_fd_buf, size, ei, 0) == FALSE)
    {
        /* 'ei' is now marked unreadable; the CRC doesn't matter */
        return 0;
    }

    return crc32(crc, g_fd_buf, size);
}

/* Local Variables: */
/* eval: (font-lock-mode -1) */
/* End: */

