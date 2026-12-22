# cshell: a Unix shell written in C

A small POSIX-style shell built from scratch on top of raw system calls
(`fork`, `execvp`, `waitpid`, `pipe`, `dup2`, `setpgid`, `tcsetpgrp`, `sigaction`).
No readline, no external libraries: about 3,000 lines of C11.

```
t:~/c-shell$ ls src/*.c | wc -l
12
t:~/c-shell$ sleep 30
^C
t:~/c-shell [130]$ sleep 100 &
[1] 48211
t:~/c-shell$ vim notes.txt          # Ctrl+Z
[2]  Stopped                 vim notes.txt
t:~/c-shell$ jobs
[1]  Running                 sleep 100
[2]  Stopped                 vim notes.txt
t:~/c-shell$ fg %2
```

## Demo

[![cshell session: pipes, job control, scripts, test suite](docs/media/cshell-demo.gif)](docs/media/cshell-demo.mp4)

<sub>A real cshell session in a Linux pty, recorded on 23.12.2026 and rendered as a terminal animation. [MP4 version](docs/media/cshell-demo.mp4). Stills: [pipes](docs/media/screen-0.jpg), [jobs](docs/media/screen-1.jpg), [scripts](docs/media/screen-2.jpg), [tests](docs/media/screen-3.jpg).</sub>

## Features

| Area | What works |
|---|---|
| Commands | `PATH` lookup via `execvp`, exit codes `127` (not found) and `126` (not executable) |
| Pipes | any length: `cat log | grep ERR | sort | uniq -c` |
| Redirections | `<`, `>`, `>>`, `2>`, also on builtins (`pwd > file`) |
| Lists | `;`, `&&`, `\|\|` with bash-style short-circuiting |
| Subshells | `(cd /tmp; ls) \| wc -l`, with their own directory, variables and redirections |
| Conditions | `if` / `elif` / `else` / `fi` |
| Loops | `while` / `do` / `done`, `for X in words`, `break [n]`, `continue [n]` |
| Several lines | an open quote, `if`, `while`, `(` or a trailing `&&` continues on the next line (`> ` prompt) |
| Background | `cmd &`, `[n] Done` notifications before the next prompt |
| Job control | Ctrl+Z, `jobs`, `fg [%n]`, `bg [%n]` |
| Signals | Ctrl+C kills the foreground job (every stage of a pipeline), never the shell; Ctrl+C at the prompt clears the line |
| Quoting | `'single'`, `"double"`, `\` escapes |
| Variables | `X=1` for the shell, `X=1 cmd` for one command, `export X` for all commands |
| Expansion | `$VAR`, `${VAR}`, `$?`, `~`; unquoted values are split into words |
| Arithmetic | `$((N + 1))` on 64-bit integers: the C operators, `? :`, `=`, `+=`, hex and octal |
| Command substitution | `$(cmd)`, nested and inside double quotes: `echo "$(basename "$(pwd)")"` |
| Globbing | `*`, `?`, `[abc]`, `[a-z]`, `[!abc]`, in any part of a path: `src/*/*.c` |
| Builtins | `cd [dir\|-]`, `pwd`, `exit [n]`, `export`, `unset`, `jobs`, `fg`, `bg`, `break`, `continue`, `help` |
| Modes | interactive REPL, `cshell script.sh`, `cshell -c 'cmd'`, commands on stdin |

A script that uses most of this:

```sh
N=0
for F in src/*.c; do
    LINES=$(grep -c . "$F")
    if [ $LINES -lt 100 ]; then continue; fi
    N=$((N + 1))
    echo "$N. $(basename "$F" .c): $LINES"
done | sort -n | tail -n 3
(cd src; cat *.[ch]) | wc -l
```

Not supported (on purpose, to keep the core readable): here-docs, `case`,
functions, `++` in arithmetic, backquotes, `$IFS`.

## Build and run

```sh
make            # builds ./cshell
./cshell
make test       # 258 non-interactive tests
python3 tests/interactive_test.py ./cshell   # signals and job control through a real pty (pip install pexpect)
make asan       # rebuild with AddressSanitizer + UBSan and run the tests
```

Requires Linux or macOS and a C11 compiler. CI builds with gcc and clang with `-Werror`.

## Architecture

```
 input line
     │
     ▼
 lexer.c    "ls *.c | wc > out &"  →  WORD WORD PIPE WORD GT WORD AMP
     │      (words keep their quotes; or: "need more lines")
     ▼
 parser.c   recursive descent: tokens → tree
     │      list → pipeline[] → command[]; a subshell, `if`, `while` or
     │      `for` is a command that contains lists
     ▼
 exec.c     walks the tree; fork / pipe / dup2 / execvp for every stage
     │  ▲
     │  └── expand.c   just before a command runs: ~, $VAR, $(cmd), $((1+2)),
     │          │      splitting, quote removal
     │          └────  glob.c   * ? [a-z] matched against directory entries
     ▼
 jobs.c     process groups, waitpid, Stopped / Done bookkeeping
```

### How one pipeline runs: fork, exec, wait

For `grep foo < in.txt | sort > out.txt`:

```
 shell (pgid S, owns the terminal)
   │
   ├─ pipe(fds)                         fds[0] read end, fds[1] write end
   │
   ├─ fork() ─► child 1 ── setpgid(0, 0)          becomes group leader P
   │                       tcsetpgrp(tty, P)       job gets the terminal
   │                       signals → SIG_DFL
   │                       dup2(open("in.txt"), 0)
   │                       dup2(fds[1], 1)
   │                       execvp("grep", ...)
   │
   ├─ fork() ─► child 2 ── setpgid(0, P)           joins the same group
   │                       dup2(fds[0], 0)
   │                       dup2(open("out.txt"), 1)
   │                       execvp("sort", ...)
   │
   ├─ close(fds[0]), close(fds[1])      otherwise sort never sees EOF
   ├─ tcsetpgrp(tty, P)
   ├─ waitpid(-1, &st, WUNTRACED)  ×2   until every stage exits or stops
   └─ tcsetpgrp(tty, S), restore termios
```

Points worth noting:

- **`setpgid` is called in both the parent and the child.** Whichever runs
  first wins, so there is no window where a child is still in the shell's
  group and could get the shell's signals.
- **The parent closes every pipe end.** A forgotten write end keeps the
  reader blocked forever; `seq 1 100000 | head -n 5` is in the tests for this.
- **The exit status of a pipeline is the status of its last stage**, and a
  process killed by a signal reports `128 + signo` (so Ctrl+C gives `130`).
- **Builtins run inside the shell** when they are alone in the foreground,
  because `cd` and `exit` must change the shell itself. Their redirections are
  applied to the shell's own fds and restored with saved `dup` copies. Inside a
  pipeline a builtin runs in a forked child like any other command.
- **`$(...)` is a fork with stdout connected to a pipe.** The child stays in the
  shell's own process group: Ctrl+C kills it and also reaches the shell, which
  then drops the whole line. The words of a pipeline are expanded in the child
  that runs the stage, so `echo $(sleep 5) &` does not block the prompt.
- **Words are expanded each time a command runs**, never in the tree itself, so
  `$N` in a loop body gets its new value on every iteration.
- **`if`, `while` and `for` run inside the shell**, so `cd` and `export` in a body
  persist. `( )`, and any stage of a pipeline, runs in a forked copy of the shell
  with job control switched off: everything it starts stays in one process group
  and Ctrl+Z / `fg` act on all of it at once.
- **Ctrl+C has to end a loop, not only its current command.** When a foreground
  job dies of `SIGINT`, or the shell gets the signal itself between two
  commands, the rest of the line is dropped.
- **`fork` runs with `SIGINT` blocked.** A new child still has the shell's
  handler, and a Ctrl+C at that moment would vanish into the child's copy of a
  flag. The child resets its handlers, then unblocks the signal.
- **A sentinel process keeps the job's group alive in loops.** Between the exit
  of a short job and the shell's `tcsetpgrp`, the terminal's foreground group is
  empty and a Ctrl+C would go nowhere: about 1 in 8 was lost in
  `while true; do true; done`. One extra process moves from job to job with
  `setpgid` and passes the signal on to the shell (`sentinel.c`).

### Signals and the terminal

The shell is the leader of its own process group. Every job gets a new
process group, and a foreground job is made the terminal's foreground group
with `tcsetpgrp`. The kernel sends Ctrl+C (`SIGINT`) and Ctrl+Z (`SIGTSTP`)
to the terminal's foreground group, so they reach every process of the job
and never the shell.

| Signal | In the shell | In children |
|---|---|---|
| `SIGINT` | handler without `SA_RESTART`: interrupts `getline`, prompt is redrawn | default (terminate) |
| `SIGTSTP`, `SIGTTIN`, `SIGTTOU`, `SIGQUIT` | ignored | default |

When a job stops, `waitpid(..., WUNTRACED)` returns, the job is marked
`Stopped`, and the shell takes the terminal back. `fg` hands the terminal to the
job's group and sends `SIGCONT` to the whole group (`kill(-pgid, SIGCONT)`).
Background jobs are collected with `waitpid(-1, ..., WNOHANG)` before each
prompt, which also keeps zombies from piling up.

## Project layout

```
src/
  shell.h      shared types: tokens, commands, pipelines, jobs
  main.c       REPL, -c and script modes, signal setup, prompt
  lexer.c      tokenizer: operators, word boundaries, comments
  parser.c     tokens → command tree, syntax errors
  expand.c     ~, $VAR, $?, $(cmd), field splitting, quote removal
  arith.c      $(( )): precedence climbing parser and evaluator
  vars.c       shell variables and the environment
  glob.c       wildcard matching and directory walk
  exec.c       fork / pipe / dup2 / execvp, redirections, if / while / for, $(cmd)
  jobs.c       job table, waitpid, Stopped / Done reporting
  sentinel.c   keeps Ctrl+C from getting lost between jobs of a loop
  builtins.c   cd, pwd, exit, export, unset, jobs, fg, bg, break, ...
  util.c       checked malloc, growing strings and arrays
tests/
  run_tests.sh          258 cases: output and exit status for each feature
  interactive_test.py   pty-driven tests for Ctrl+C, Ctrl+Z, fg, bg, &, loops
```
