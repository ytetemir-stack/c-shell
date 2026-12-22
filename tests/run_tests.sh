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

# --- variables ---
check "assign"            "1"             0  'X=1; echo $X'
check "assign not exported" "[]"          0  "X=1; sh -c 'echo [\$X]'"
check "assign exported"   "[2]"           0  "export X=1; X=2; sh -c 'echo [\$X]'"
check "export later"      "[1]"           0  "X=1; export X; sh -c 'echo [\$X]'"
check "prefix assign"     "[1]"           0  "X=1 sh -c 'echo [\$X]'"
check "prefix is local"   "[]"            0  "X=1 true; echo [\$X]"
check "prefix builtin"    "/ old"         0  "HOME=/ cd; HOME=old; echo \$(pwd) \$HOME"
check "prefix restores"   "a"             0  "X=a; X=b pwd > /dev/null; echo \$X"
check "prefix same twice" "[a]"           0  "X=a; X=b X=c pwd > /dev/null; echo [\$X]"
check "assign several"    "1 12"          0  'A=1 B=${A}2; echo $A $B'
check "assign no split"   "a  b"          0  'X="a  b"; Y=$X; echo "$Y"'
check "assign no glob"    "*"             0  'X=*; echo "$X"'
check "assign tilde"      "$HOME/x"       0  'X=~/x; echo $X'
check "assign subst"      "ab"            0  'X=$(echo a)b; echo $X'
check "assign status"     ""              3  'X=$(exit 3)'
check "assign self"       "aa"            0  'X=a; X=$X$X; echo $X'
check "assign quoted ="   ""              127 "X'='1"
check "assign as arg"     "X=1"           0  "echo X=1"
check "bad name"          ""              127 "1X=1"
check "unset local"       "[]"            0  'X=1; unset X; echo [$X]'
check "export bad name"   ""              1  "export 1x=2"
check "assign in pipe"    "[]"            0  'X=1 | true; echo [$X]'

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

# --- arithmetic ---
check "arith"             "7"             0  'echo $((1 + 2 * 3))'
check "arith parens"      "9"             0  'echo $(((1 + 2) * 3))'
check "arith left assoc"  "1 2"           0  'echo $((10 - 5 - 4)) $((100 / 10 / 5))'
check "arith signs"       "-3 -1 2"       0  'echo $((-7 / 2)) $((-7 % 2)) $((- -2))'
check "arith compare"     "1 0 1 1 0"     0  'echo $((1 < 2)) $((2 <= 1)) $((3 == 3)) $((3 != 4)) $((!5))'
check "arith bits"        "8 2 7 6 1 -1"  0  'echo $((1 << 3)) $((8 >> 2)) $((5 | 2)) $((5 ^ 3)) $((5 & 3)) $((~0))'
check "arith logic"       "1 0 1"         0  'echo $((1 && 2)) $((1 && 0)) $((0 || 3))'
check "arith ternary"     "a5 b6"         0  'echo a$((1 ? 5 : 6)) b$((0 ? 5 : 6))'
check "arith bases"       "31 15"         0  'echo $((0x1f)) $((017))'
check "arith vars"        "12 12"         0  'X=5; echo $((X + 7)) $(($X + 7))'
check "arith unset is 0"  "1"             0  'echo $((NOPE_UNSET + 1))'
check "arith assign"      "6 6"           0  'echo $((X = 2 * 3)) $X'
check "arith op assign"   "12"            0  'X=5; X=$((X += 7)); echo $X'
check "arith no eval"     "0 1"           0  'X=1; echo $((0 && (X = 9) / 0)) $X'
check "arith empty"       "0"             0  'echo $(( ))'
check "arith nested"      "10"            0  'echo $(( $(echo 4) + $((2 * 3)) ))'
check "arith dq"          "x 3 y"         0  'echo "x $((1+2)) y"'
check "arith no glob"     "6"             0  'echo $((2*3))'
check "arith wraps"       "-9223372036854775808" 0 'echo $((9223372036854775807 + 1))'
check "arith min / -1"    "-9223372036854775808" 0 'M=$((1 << 63)); echo $((M / -1))'
check "arith div zero"    ""              1  'echo no $((1 / 0)); echo no'
check "arith error"       ""              1  'X=$((1 +))'
check "arith bad text"    ""              1  'echo $((1 2))'
check "arith bad prefix"  ""              1  'X=$((1 +)) echo no'
check "arith bad prefix 2" ""             1  'X=$((1 +)) pwd'
check "arith bad in pipe" "0"             0  'echo $((1 +)) | wc -c'
check "subst of subshell" "a b"           0  'echo $((echo a); (echo b))'
check "arith in loop"     $'0\n1\n2'      0  'I=0; while [ $I -lt 3 ]; do echo $I; I=$((I + 1)); done'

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

# --- if ---
check "if true"           "y"             0  "if true; then echo y; fi"
check "if false"          ""              0  "if false; then echo y; fi"
check "if else"           "n"             0  "if false; then echo y; else echo n; fi"
check "if elif"           "2"             0  "if false; then echo 1; elif true; then echo 2; else echo 3; fi"
check "if elif else"      "3"             0  "if false; then echo 1; elif false; then echo 2; else echo 3; fi"
check "if status"         ""              4  "if true; then sh -c 'exit 4'; fi"
check "if none status"    "0"             0  "if false; then echo y; fi; echo \$?"
check "if cond list"      "y"             0  "if false; true; then echo y; fi"
check "if cond pipe"      "y"             0  "if echo abc | grep -q b; then echo y; fi"
check "if test cmd"       "y"             0  '[ 1 -lt 2 ] && if [ -d / ]; then echo y; fi'
check "if nested"         "in"            0  "if true; then if true; then echo in; fi; fi"
check "if in shell"       "/"             0  "if true; then cd /; fi; pwd"
check "if redirect"       $'a\nb'         0  "if true; then echo a; echo b; fi > ifout; cat ifout"
check "if in pipe"        "A"             0  "if true; then echo a; fi | tr a-z A-Z"
check "if and-or"         "z"             0  "if false; then true; else false; fi || echo z"
check "if exit"           ""              6  "if true; then exit 6; fi; echo no"
check "if as argument"    "if then fi"    0  "echo if then fi"
check "if quoted"         ""              127 "'if' true"

# --- while ---
cat > count.sh <<'SCRIPT'
export N=0
while [ $N -lt 5 ]; do
    export N=$(expr $N + 1)
    if [ $N -eq 2 ]; then
        continue
    fi
    if [ $N -eq 4 ]; then break; fi
    echo $N
done
echo end $N
SCRIPT
check "while count"       $'1\n3\nend 4'  0  "$SH count.sh"
check "while false"       "0"             0  "while false; do echo x; done; echo \$?"
check "while break"       "x"             0  "while true; do echo x; break; echo y; done"
check "break 2"           $'a\nz'         0  "while true; do while true; do echo a; break 2; done; echo b; done; echo z"
check "break too many"    "z"             0  "while true; do break 9; done; echo z"
check "continue 2"        $'a\nz'         0  "while mkdir c2; do while true; do echo a; continue 2; done; echo b; done; echo z"
check "break outside"     "z"             0  "break; echo z"
check "break bad number"  "1"             0  "while true; do break x; echo \$?; break; done"
check "break in subshell" "z"             0  "while true; do (break; true) && echo z; break; done"
check "while exit"        ""              5  "while true; do exit 5; done"
check "while redirect"    "x"             0  "while true; do echo x; break; done > w; cat w"
check "while stdin"       "2"             0  "printf 'a\nb\n' > w; while true; do wc -l; break; done < w"
check "fds restored"      "after"         0  "while true; do echo x; break; done > w; echo after"
check "while in pipe"     "1"             0  "while true; do echo x; break; done | wc -l"
check "while bg"          $'fg\nbg'       0  "while true; do sleep 0.2; echo bg; break; done & echo fg; sleep 0.5"
check "while in subst"    "[x]"           0  'echo [$(while true; do echo x; break; done)]'
check "re-expanded"       $'0\n1'         0  'export I=0; while [ $I -lt 2 ]; do echo $I; export I=$(expr $I + 1); done'
check "many bg jobs"      "ok"            0  'export I=0; while [ $I -lt 150 ]; do true & export I=$(expr $I + 1); done; sh -c "exit 0" && echo ok'

# --- for ---
check "for"               $'a\nb'         0  'for X in a b; do echo $X; done'
check "for empty"         "0"             0  'false; for X in; do echo no; done; echo $?'
check "for glob"          $'g/a.txt\ng/b.txt' 0 'for F in g/?.txt; do echo $F; done'
check "for subst"         "1-2-3-"        0  'for X in $(seq 1 3); do printf %s- $X; done'
check "for quoted"        "[a b]"         0  'for X in "a b"; do echo "[$X]"; done'
check "for keeps var"     "b"             0  'for X in a b; do true; done; echo $X'
check "for break"         "a"             0  'for X in a b c; do if [ $X = b ]; then break; fi; echo $X; done'
check "for continue"      $'a\nc'         0  'for X in a b c; do if [ $X = b ]; then continue; fi; echo $X; done'
check "for nested"        "1x 1y 2x 2y "  0  'for A in 1 2; do for B in x y; do printf "$A$B "; done; done'
check "for continue 2"    "1x 2x "        0  'for A in 1 2; do for B in x y; do printf "$A$B "; continue 2; done; done'
check "for status"        ""              1  'for X in a; do false; done'
check "for list is fixed" "a b "          0  'X=1; for X in a b; do printf "$X "; done'
check "for in pipe"       "2"             0  'for X in a b; do echo $X; done | wc -l'
check "for redirect"      $'a\nb'         0  'for X in a b; do echo $X; done > fo; cat fo'
check "for multiline"     $'a\nb'         0  $'for X in a b\ndo\n  echo $X\ndone'
check "for keyword args"  "do done"       0  'for X in do done; do printf "$X "; done | sed "s/ $//"'
check "for as argument"   "for in"        0  'echo for in'
check "for assign word"   "A=1"           0  'for X in A=1; do echo $X; done'
check "for bad arith"     ""              1  'for X in $((1 +)); do echo no; done; echo no'
check "error in subshell" "1"             0  '(X=$((1 / 0)); echo no); echo $?'

# --- commands over several lines ---
check "newline separates" $'a\nb'         0  $'echo a\necho b'
check "comment line"      $'a\nb'         0  $'echo a # it\'s fine\necho b'
check "newline in quotes" $'a\nb'         0  $'echo "a\nb"'
check "newline after &&"  "b"             0  $'true &&\n\necho b'
check "newline after |"   "A"             0  $'echo a |\ntr a-z A-Z'
check "joined lines"      "ab c"          0  $'echo a\\\nb \\\n c'
check "multiline if"      "y"             0  $'if true\nthen\n  # comment\n  echo y\nfi'
check "multiline subst"   "a b"           0  $'echo $(echo a\necho b)'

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

check "if without fi"     ""              2  "if true; then echo a"
check "if without then"   ""              2  "if true; echo a; fi"
check "empty then"        ""              2  "if true; then fi"
check "stray fi"          ""              2  "echo a; fi"
check "stray done"        ""              2  "done"
check "while no done"     ""              2  "while true; do echo a"
check "for bad name"      ""              2  "for 1x in a; do true; done"
check "for without in"    ""              2  "for X; do true; done"
check "for no do"         ""              2  "for X in a; echo b; done"
check "for no done"       ""              2  "for X in a; do echo b"
check "wrong closer"      ""              2  "while true; do echo a; fi"
check "word after fi"     ""              2  "if true; then echo a; fi b"
printf 'if true; do\necho dangerous\nfi\n' > broken.sh
check "error stops script" ""             2  "$SH broken.sh"
printf 'echo a\nif true; then\n' > unfinished.sh
check "unfinished script" "a"             2  "$SH unfinished.sh"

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
