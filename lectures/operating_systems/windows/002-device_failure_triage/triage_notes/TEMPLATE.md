# <ID> — <one line: symptom, component, build>

<!-- Copy this file to <ID>-<short-name>.md (for example F04-bad-pointer.md, B2-blind.md).
     Write it from the evidence. Open the driver code only AFTER the note is written, to grade it.
     Someone who wasn't there should be able to act on it without asking you anything. -->

**Shape:** crash | watchdog | hang | not working | corruption
**Repro:** <steps, or the harness command>; happened <k> of <n> runs
**Expected / actual:** <one line each>

**Evidence:**
- Dump: <file, kind (kernel / mini / live), time>
- Stop code: <code> = <the rule that broke, in plain words>
- Parameters: <what each one means in THIS crash>
- Context: IRQL <n>, thread/process <...>, CPU <n>
- Top of stack: <module!function+offset> — culprit or just where it was noticed?
- Framework log / trace / event log: <the last relevant lines>
- PnP state (not-working only): problem code <n>, ProblemStatus <0x...>

**Layer and owner (guess):** <app | test | driver | framework | bus driver | firmware | lab> → <owner>, because <evidence>
**Ruled out:** <what, and how>
**Next capture if this were still open:** <what you'd collect next, and why>

---
<!-- After writing the note: -->
**Ground truth:** <the fault that was armed>. **Graded:** <right / partly / wrong>, and what I missed.
**Time to triage:** <minutes>
