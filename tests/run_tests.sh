#!/usr/bin/env bash
# Runs each case through cshell and checks stdout + exit status.
# Usage: tests/run_tests.sh ./cshell
set -u
SH="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
cd "$TMP"

pass=0
fail=0

# check NAME EXPECTED_STDOUT EXPECTED_STATUS COMMAND_LINE
check() {
    local name="$1" want="$2" want_rc="$3" line="$4"
    local got rc
    got="$("$SH" -c "$line" 2>/dev/null)"
    rc=$?
    if [[ "$got" == "$want" && "$rc" == "$want_rc" ]]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf 'FAIL: %s\n  line:   %s\n  want:   %q (rc=%s)\n  got:    %q (rc=%s)\n' \
            "$name" "$line" "$want" "$want_rc" "$got" "$rc"
    fi
}

# --- simple commands ---
check "echo"              "hello world"   0  "echo hello world"
check "exit status"       ""              1  "false"
check "not found"         ""              127 "no_such_cmd_xyz"
check "not executable"    ""              126 "/etc/passwd"

# --- quoting and expansion ---
check "single quotes"     'a $HOME b'     0  "echo 'a \$HOME b'"
check "double quotes"     "x  y"          0  'echo "x  y"'
check "env var"           "v=42"          0  'export V=42; echo v=$V'
check "braces var"        "42x"           0  'export V=42; echo ${V}x'
check "status var"        "1"             0  'false; echo $?'
check "backslash"         'a b'           0  'echo a\ b'
check "tilde"             "$HOME"         0  'echo ~'
check "comment"           "x"             0  'echo x # ignored'
check "lone dollar"       "a\$ \$"        0  'echo a\$ $'
check "escaped dollar"    '$HOME'         0  'echo \$HOME'
check "dq escaped dollar" '$HOME'         0  'echo "\$HOME"'
check "empty var"         "[]"            0  'echo "[$NOPE_UNSET]"'

# --- field splitting ---
check "split var"         "3"             0  "export V='a b  c'; printf '%s\\n' \$V | wc -l"
check "quoted no split"   "a b  c"        0  "export V='a b  c'; echo \"\$V\""
check "split joins"       $'xa\nby'       0  "export V='a b'; printf '%s\\n' x\${V}y"
check "empty var no arg"  "0"             0  "sh -c 'echo \$#' sh \$NOPE_UNSET"
check "empty quoted arg"  "2"             0  "sh -c 'echo \$#' sh \"\$NOPE_UNSET\" ''"
check "export no split"   "a b"           0  "export V='a b'; export W=\$V; echo \"\$W\""
check "empty command"     "0"             0  "false; \$NOPE_UNSET; echo \$?"

# --- globbing ---
mkdir -p g/sub1 g/sub2 g/.hid
touch g/a.txt g/b.txt g/c.log g/.hidden 'g/with space.txt' 'g/st*r' g/sub1/x.c g/sub2/y.c g/-dash
check "star"              "g/a.txt g/b.txt g/with space.txt" 0 "echo g/*.txt"
check "star one arg each" "3"             0  "sh -c 'echo \$#' sh g/*.txt"
check "star skips hidden" "8"             0  "sh -c 'echo \$#' sh g/*"
check "dot star"          "g/.hid g/.hidden" 0 "echo g/.h*"
check "question mark"     "g/a.txt g/b.txt"  0 "echo g/?.txt"
check "set"               "g/a.txt g/c.log"  0 "echo g/[ac].*"
check "range"             "g/a.txt g/b.txt"  0 "echo g/[a-b].*"
check "negated set"       "g/c.log"       0  "echo g/[!ab].*"
check "caret set"         "g/c.log"       0  "echo g/[^ab].*"
check "glob in dir part"  "g/sub1/x.c g/sub2/y.c" 0 "echo g/*/*.c"
check "trailing slash"    "g/sub1/ g/sub2/"  0 "echo g/*/"
check "relative"          "a.txt b.txt"   0  "cd g; echo ?.txt"
check "absolute"          "$TMP/g/c.log"  0  "echo $TMP/g/*.log"
check "no match"          "g/*.zip"       0  "echo g/*.zip"
check "quoted star"       "g/*.txt"       0  "echo 'g/*.txt'"
check "dq star"           "g/*.txt"       0  'echo "g/*.txt"'
check "escaped star"      "g/*.txt"       0  'echo g/\*.txt'
check "part quoted"       'g/st*r'        0  "echo g/st'*'*"
check "glob from var"     "g/a.txt g/b.txt"  0 "export P='g/?.txt'; echo \$P"
check "var quoted glob"   "g/?.txt"       0  "export P='g/?.txt'; echo \"\$P\""
check "unclosed bracket"  "g/[ab"         0  "echo g/[ab"
check "backtracking"      "g/a.txt g/with space.txt"       0  "echo g/*a*.*t*t"
check "glob in pipe"      "3"             0  "ls g/*.txt | wc -l"
check "redirect no glob"  "hi"            0  "echo hi > 'q*'; cat 'q*'; rm 'q*'"

# --- command substitution ---
check "subst"             "a b"           0  "echo \$(echo a b)"
check "subst in word"     "x5y"           0  "echo x\$(echo 5)y"
check "subst splits"      "3"             0  "sh -c 'echo \$#' sh \$(printf 'a b\nc\n')"
check "subst dq keeps nl" $'a\n  b'       0  "echo \"\$(printf 'a\n  b\n\n')\""
check "subst nested"      "deep"          0  'echo $(echo $(echo $(echo deep)))'
check "subst nested dq"   "a  b c"        0  'echo "$(echo "a  b" "$(echo c)")"'
check "subst quoted )"    ")"             0  'echo $(echo ")")'
check "subst sq literal"  '$(echo a)'     0  "echo '\$(echo a)'"
check "subst esc literal" '$(echo a)'     0  'echo "\$(echo a)"'
check "subst pipeline"    "2"             0  "echo \$(printf 'a\nb\n' | wc -l)"
check "subst list"        "a b"           0  'echo $(echo a; true && echo b)'
check "subst empty"       "0"             0  "sh -c 'echo \$#' sh \$(true)"
check "subst empty dq"    "1"             0  "sh -c 'echo \$#' sh \"\$(true)\""
check "subst as command"  "hi"            0  '$(echo echo) hi'
check "subst status"      ""              3  '$(exit 3)'
check "subst sees status" "1"             0  'false; echo $(echo $?)'
check "subst no leak"     "$TMP"          0  'echo $(cd /) $(pwd)'
check "subst exit local"  "a b"           0  'echo $(echo a; exit 5) b'
check "subst export"      "1 2  3"        0  'export V=$(echo "1 2  3"); echo "$V"'
check "subst glob result" "g/a.txt g/b.txt" 0 "echo \$(echo 'g/?.txt')"
check "subst in redirect" "hi"            0  'echo hi > $(echo out1); cat out1'
check "subst in pipe"     "X"             0  'echo $(echo x) | tr a-z A-Z'
check "subst big output"  "108893"        0  'printf %s "$(seq 1 20000)" | wc -c'
check "subst unclosed"    ""              2  'echo $(echo a'
check "subst dq unclosed" ""              2  'echo "$(echo a"'

# --- pipes ---
check "pipe"              "3"             0  "printf 'a\nb\nc\n' | wc -l"
check "long pipe"         "C"             0  "printf 'a\nb\nc\n' | tail -n 1 | tr a-z A-Z"
check "pipe status=last"  ""              1  "true | false"
check "pipe status ok"    ""              0  "false | true"
check "pipe closes fds"   "5"             0  "seq 1 100000 | head -n 5 | tail -n 1"

# --- redirections ---
check "out redirect"      "hi"            0  "echo hi > f; cat f"
check "append"            $'1\n2'         0  "echo 1 > f; echo 2 >> f; cat f"
check "truncate"          "2"             0  "echo 1 > f; echo 2 > f; cat f"
check "in redirect"       "2"             0  "printf 'x\ny\n' > f; wc -l < f"
check "in+out"            "X"             0  "echo x > a; tr a-z A-Z < a > b; cat b"
check "stderr redirect"   "boom"          0  "ls /nope_dir 2> err; grep -c . err >/dev/null && echo boom"
check "redirect in pipe"  "2"             0  "printf 'a\nb\n' > f; cat < f | wc -l"
check "missing input"     ""              1  "cat < /no/such/file"
check "builtin redirect"  "$TMP"          0  "pwd > p; cat p"

# --- sequencing and logic ---
check "semicolon"         $'a\nb'         0  "echo a; echo b"
check "and ok"            "yes"           0  "true && echo yes"
check "and skip"          ""              1  "false && echo yes"
check "or"                "no"            0  "false || echo no"
check "or skip"           ""              0  "true || echo no"
check "and-or chain"      "c"             0  "false && echo b || echo c"
check "trailing ;"        "a"             0  "echo a;"

# --- subshells ---
check "subshell"          $'a\nb'         0  "(echo a; echo b)"
check "subshell cd"       "/ $TMP"        0  'echo $( (cd /; pwd); pwd )'
check "subshell export"   "[1]"           0  "export S=1; (export S=2); echo [\$S]"
check "subshell exit"     "3"             0  "(exit 3); echo \$?"
check "subshell status"   ""              1  "(true; false)"
check "subshell and-or"   "ok"            0  "(false) || (true && echo ok)"
check "subshell pipe in"  "A"             0  "echo a | (tr a-z A-Z)"
check "subshell pipe out" "2"             0  "(echo a; echo b) | wc -l"
check "subshell redirect" $'a\nb'         0  "(echo a; echo b) > sub; cat sub"
check "subshell in"       "x"             0  "echo x > sub; (cat) < sub"
check "subshell nested"   "deep"          0  "((echo deep))"
check "subshell bg"       $'fg\nbg'       0  "(sleep 0.2; echo bg) & echo fg; sleep 0.5"
check "subshell in subst" "a b"           0  'echo $( (echo a; echo b) )'
check "quoted parens"     "(a)"           0  "echo '(a)'"
check "empty subshell"    ""              2  "()"
check "unclosed subshell" ""              2  "(echo a"
check "extra )"           ""              2  "echo a)"
check "word after )"      ""              2  "(echo a) b"
check "( after word"      ""              2  "echo (a)"

# --- background ---
check "background order"  $'fg\nbg'       0  "sh -c 'sleep 0.3; echo bg' & echo fg; sleep 0.6"
check "background status" "0"             0  "false & echo \$?"

# --- builtins ---
check "cd"                "/"             0  "cd /; pwd"
check "cd home"           "$HOME"         0  "cd; pwd"
check "cd -"              "/"             0  "cd /; cd /tmp; cd -"
check "cd error"          ""              1  "cd /no/such/dir"
check "exit code"         ""              7  "exit 7"
check "exit stops line"   ""              3  "exit 3; echo after"
check "unset"             "[]"            0  "export Z=1; unset Z; echo [\$Z]"
check "builtin in pipe"   "1"             0  "pwd | wc -l"
check "cd in pipe no-op"  "$TMP"          0  "cd / | true; pwd"

# --- syntax errors ---
check "lead pipe"         ""              2  "| ls"
check "double pipe sym"   ""              2  "ls | | wc"
check "dangling &&"       ""              2  "echo a &&"
check "missing target"    ""              2  "echo a >"
check "unterminated"      ""              2  "echo 'abc"

# --- script mode ---
printf 'echo one\ncd /\npwd\nexit 4\necho never\n' > script.sh
got="$("$SH" script.sh)"; rc=$?
if [[ "$got" == $'one\n/' && $rc == 4 ]]; then pass=$((pass + 1)); else
    fail=$((fail + 1)); printf 'FAIL: script mode: %q rc=%s\n' "$got" "$rc"; fi

# --- stdin mode ---
got="$(printf 'echo a | tr a b\nfalse\necho $?\n' | "$SH")"; rc=$?
if [[ "$got" == $'b\n1' && $rc == 0 ]]; then pass=$((pass + 1)); else
    fail=$((fail + 1)); printf 'FAIL: stdin mode: %q rc=%s\n' "$got" "$rc"; fi

echo "passed: $pass, failed: $fail"
[[ $fail == 0 ]]
