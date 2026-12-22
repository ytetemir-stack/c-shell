#!/usr/bin/env python3
"""Drives cshell through a real pseudo-terminal to test job control and signals.

Usage: python3 tests/interactive_test.py ./cshell   (needs: pip install pexpect)
"""
import os
import sys
import pexpect

SH = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./cshell")
PROMPT = r"\$ "
failures = 0


def step(name, fn):
    global failures
    try:
        fn()
        print(f"ok   {name}")
    except (pexpect.TIMEOUT, pexpect.EOF, AssertionError) as e:
        failures += 1
        print(f"FAIL {name}: {type(e).__name__}")
        print("     buffer:", repr(sh.before)[-300:])


sh = pexpect.spawn(SH, env={**os.environ, "USER": "t", "TERM": "dumb"},
                   encoding="utf-8", timeout=5)
sh.expect(PROMPT)


def ctrl_c_kills_foreground_job():
    sh.sendline("sleep 30")
    sh.expect(r"sleep 30")
    import time; time.sleep(0.3)
    sh.sendintr()                        # Ctrl+C goes to sleep's process group
    sh.expect(r"\^C\r\n")                # newline after ^C, like bash
    sh.expect(r"\[130\]")                # prompt shows status 128+SIGINT
    sh.expect(PROMPT)
    sh.sendline("echo alive")
    sh.expect("alive")
    sh.expect(PROMPT)


def ctrl_c_at_prompt_redraws():
    sh.send("half typed line")
    sh.sendintr()
    sh.expect(PROMPT)
    sh.sendline("echo still here")
    sh.expect("still here")
    sh.expect(PROMPT)


def ctrl_z_then_fg():
    sh.sendline("sleep 1")
    import time; time.sleep(0.3)
    sh.sendcontrol("z")
    sh.expect(r"\[1\]  Stopped\s+sleep 1")
    sh.expect(PROMPT)
    sh.sendline("jobs")
    sh.expect(r"\[1\]  Stopped\s+sleep 1")
    sh.expect(PROMPT)
    sh.sendline("fg")
    sh.expect(r"sleep 1\r\n")
    sh.expect(PROMPT, timeout=5)        # job finished normally after resume
    sh.sendline("echo $?")
    sh.expect(r"\r\n0\r\n")
    sh.expect(PROMPT)


def ctrl_z_then_bg():
    sh.sendline("sleep 0.8")
    import time; time.sleep(0.3)
    sh.sendcontrol("z")
    sh.expect(r"Stopped")
    sh.expect(PROMPT)
    sh.sendline("bg")
    sh.expect(r"\[1\]  sleep 0\.8 &")
    sh.expect(PROMPT)
    time.sleep(1.0)
    sh.sendline("")
    sh.expect(r"\[1\]  Done\s+sleep 0\.8")
    sh.expect(PROMPT)


def background_job_reported_done():
    sh.sendline("sleep 0.3 &")
    sh.expect(r"\[1\] \d+")
    sh.expect(PROMPT)
    import time; time.sleep(0.6)
    sh.sendline("")
    sh.expect(r"\[1\]  Done\s+sleep 0\.3")
    sh.expect(PROMPT)


def ctrl_c_kills_whole_pipeline():
    sh.sendline("sleep 30 | sleep 30 | cat")
    import time; time.sleep(0.3)
    sh.sendintr()
    sh.expect(PROMPT)
    sh.sendline("jobs")
    sh.expect(PROMPT)
    assert "sleep" not in sh.before, sh.before


def interactive_program_gets_terminal():
    # cat reads from the terminal: works only if its process group owns the tty
    sh.sendline("cat")
    sh.sendline("ping-pong")
    sh.expect("ping-pong\r\nping-pong")
    sh.sendeof()
    sh.expect(PROMPT)


def ctrl_c_stops_the_whole_line():
    import time
    sh.sendline("sleep 30; echo NOT''REACHED")
    time.sleep(0.3)
    sh.sendintr()
    sh.expect(r"\[130\]")
    assert "NOTREACHED" not in sh.before, sh.before
    sh.expect(PROMPT)


def ctrl_c_in_substitution():
    import time
    sh.sendline("echo NOT''REACHED $(sleep 30)")
    time.sleep(0.3)
    sh.sendcontrol("z")                  # ignored: only the shell could resume it
    time.sleep(0.2)
    sh.sendintr()
    sh.expect(r"\[130\]")
    assert "NOTREACHED" not in sh.before, sh.before
    sh.expect(PROMPT)
    sh.sendline("echo $(echo al)ive")
    sh.expect(r"\r\nalive\r\n")
    sh.expect(PROMPT)


def subshell_is_one_job():
    import time
    sh.sendline("(sleep 0.6; echo sub''shell done)")
    time.sleep(0.2)
    sh.sendcontrol("z")                  # stops the subshell and its sleep
    sh.expect(r"\[1\]  Stopped\s+\(sleep 0\.6; echo")
    sh.expect(PROMPT)
    sh.sendline("fg")
    sh.expect("subshell done")
    sh.expect(PROMPT)
    sh.sendline("(sleep 30; echo NOT''REACHED)")
    time.sleep(0.3)
    sh.sendintr()
    sh.expect(r"\[130\]")
    assert "NOTREACHED" not in sh.before, sh.before
    sh.expect(PROMPT)


def continuation_prompt():
    sh.sendline("if true")
    sh.expect("\r\n> ")
    sh.sendline("then echo multi''line")
    sh.expect("\r\n> ")
    sh.sendline("fi")
    sh.expect("multiline")
    sh.expect(PROMPT)
    sh.sendline("echo 'open")
    sh.expect("\r\n> ")
    sh.sendintr()                        # drops the unfinished command
    sh.expect(PROMPT)
    sh.sendline("")
    sh.expect(PROMPT)
    sh.sendline("echo fre''sh")
    sh.expect("\r\nfresh")
    sh.expect(PROMPT)


def ctrl_c_ends_loops():
    import time
    for body in ("sleep 0.05", "pwd > /dev/null", "echo $(sleep 0.05) > /dev/null"):
        sh.sendline(f"while true; do {body}; done; echo NOT''REACHED")
        time.sleep(0.4)
        sh.sendintr()
        sh.expect(r"\[130\]")
        assert "NOTREACHED" not in sh.before, sh.before
        sh.expect(PROMPT)


def ctrl_c_is_never_lost():
    # hits all moments of a job's life, also when it has just exited
    import time
    for i in range(40):
        sh.sendline("while true; do true; done")
        time.sleep(0.03 + i * 0.0007)
        sh.sendintr()
        sh.expect(r"\[130\]", timeout=2)
        sh.expect(PROMPT)


def job_can_handle_ctrl_c_in_loop():
    import time
    sh.sendline("while true; do sh -c 'trap \"echo cau\"ght INT; sleep 0.5; sleep 0.6; echo j\"\"ob end'; "
                "echo next; break; done")
    time.sleep(0.2)
    sh.sendintr()
    sh.expect("caught")
    sh.expect("job end")
    sh.expect("next")
    sh.expect(PROMPT)


def ctrl_z_leaves_loop():
    import time
    sh.sendline("while true; do sleep 0.7; done")
    time.sleep(0.3)
    sh.sendcontrol("z")
    sh.expect(r"\[1\]  Stopped\s+sleep 0\.7")
    sh.expect(PROMPT)
    sh.sendline("fg")
    sh.expect(r"sleep 0\.7\r\n")
    sh.expect(PROMPT)


def loop_with_redirected_stdin():
    # fd 0 is a file here, but job control still needs the terminal
    import time
    sh.sendline("while true; do sleep 30; done < /dev/null")
    time.sleep(0.3)
    sh.sendintr()
    sh.expect(r"\[130\]")
    sh.expect(PROMPT)


def bad_arithmetic_drops_the_line():
    sh.sendline("X=$((1 / 0)); echo NOT''REACHED")
    sh.expect("division by zero")
    sh.expect(r"\[1\]")
    assert "NOTREACHED" not in sh.before, sh.before
    sh.expect(PROMPT)
    sh.sendline("for I in 1 2; do echo i$((I * 10)); done")
    sh.expect("i10\r\ni20")
    sh.expect(PROMPT)


def ctrl_d_exits():
    sh.sendeof()
    sh.expect("exit")
    sh.expect(pexpect.EOF)


step("Ctrl+C kills foreground job, not the shell", ctrl_c_kills_foreground_job)
step("Ctrl+C at prompt gives a fresh prompt", ctrl_c_at_prompt_redraws)
step("Ctrl+Z stops a job, fg resumes it", ctrl_z_then_fg)
step("Ctrl+Z then bg resumes in background", ctrl_z_then_bg)
step("background job reported as Done", background_job_reported_done)
step("Ctrl+C kills every stage of a pipeline", ctrl_c_kills_whole_pipeline)
step("foreground job owns the terminal", interactive_program_gets_terminal)
step("Ctrl+C drops the rest of the line", ctrl_c_stops_the_whole_line)
step("Ctrl+C aborts a command substitution", ctrl_c_in_substitution)
step("Ctrl+Z, fg and Ctrl+C work on a whole subshell", subshell_is_one_job)
step("unfinished commands continue on the next line", continuation_prompt)
step("Ctrl+C ends a loop", ctrl_c_ends_loops)
step("Ctrl+C is never lost between short jobs", ctrl_c_is_never_lost)
step("a job in a loop can handle Ctrl+C itself", job_can_handle_ctrl_c_in_loop)
step("Ctrl+Z in a loop stops the job and leaves the loop", ctrl_z_leaves_loop)
step("job control works in a loop with redirected stdin", loop_with_redirected_stdin)
step("an arithmetic error drops the line, not the shell", bad_arithmetic_drops_the_line)
step("Ctrl+D exits", ctrl_d_exits)

print("failed:", failures)
sys.exit(1 if failures else 0)
