# Dec 20, 2026

1. How can I get started playing with and investigating this lab?

2. What concepts does this lab teach, and what should I be focused on?

Answers:

# OS-Win 002: your questions, answered

> **Date:** 2026-12-20 · **Companion to:** `002-device_failure_triage.md` (the lecture) and `README.md` (the commands). Every command and snippet used here is shown here.

## Direct answers

1. **Start on the Mac, not the VM.** You can explore the lab's logic today with no Windows at all: run the harness's offline tests and do the prediction exercise in §1.2. Then the real start is two sessions on the VM: **S0**, which proves a crash will leave useful evidence (kernel symbols are the big one), and **S1**, the first compile. You can't play with any fault until both are done, so they come first. 
2. **The lab teaches one skill: given a failure, say which layer failed, whose code it is, and what evidence proves it.** Everything else serves that skill. Focus on four things: the five failure shapes, the execution-context rules, *who is waiting on whom* in a hang, and *victim vs culprit*. The PowerShell and driver code are tools to understand at the contract level, not to master line by line (§2.3).

## Contents

- [1. Getting started](#1-getting-started)
- [2. What the lab teaches, and what to focus on](#2-what-the-lab-teaches-and-what-to-focus-on)

---

## 1. Getting started

### 1.1 The order, and why

```
 Step 0 (Mac, 30 min)  ──►  S0 (VM, 1–2 h)  ──►  S1 (VM, 2–3 h)  ──►  S2: first crash  ──►  ...
 explore the logic          will a crash leave       first compile of        the fun part
 without Windows            evidence?                the drivers
```

Each step guards the next:

- **S0 before S1:** if kernel symbols don't resolve for your VM's exact build, every dump will show addresses instead of function names, and triage becomes guessing. This is the same problem that stalled the earlier driver lab (the Insider build was ahead of the public symbol server), so it's the most likely thing to go wrong.
- **S1 before any fault:** the drivers have never been compiled. Expect a handful of compile errors. Fix them before arming anything, so that when behavior changes, you know exactly why.

### 1.2 Step 0: on the Mac, today

**a) Run the harness's tests.** This needs PowerShell 7 on the Mac.

```bash
brew install --cask powershell           # skip if `pwsh --version` already works
cd ~/Desktop/projects/Studying_Lectures/lectures/operating_systems/windows/002-device_failure_triage/harness
pwsh ./tests/TgLab.Tests.ps1
```

You should see 33 lines starting with `ok`, then `all checks passed`. Then open `tests/TgLab.Tests.ps1` and read the `Get-TgOutcome` section. Each line is one situation the harness might observe, together with the verdict it must give:

```powershell
Check 'rebooted -> CRASH'               { (Get-TgOutcome (With @{ BootChanged = $true; ConnectionLost = $true; ExitCode = 255 })).Shape -eq 'CRASH' }
Check 'timed out, still up -> HANG'     { (Get-TgOutcome (With @{ TestTimedOut = $true; ExitCode = $null })).Shape -eq 'HANG' }
Check 'crash outranks the timeout'      { (Get-TgOutcome (With @{ BootChanged = $true; TestTimedOut = $true })).Shape -eq 'CRASH' }
```

**b) A prediction exercise (10 minutes).** The harness only sees a few facts from outside the VM. Here are the rules it applies, in order. The first rule that matches wins:

```
1. not reachable before the test     → INFRA
2. boot time changed                 → CRASH
3. stopped answering, never back     → INFRA
4. test didn't finish in time        → HANG
5. ssh dropped, same boot            → INFRA
6. device has a problem code         → NOT_WORKING
7. test exited non-zero              → FAIL
8. a reading out of range            → FAIL
   otherwise                         → PASS
```

Predict the verdict for each row before opening the answers:

| # | Reachable before? | Boot time changed? | Came back? | Timed out? | SSH dropped? | Problem code | Exit code |
|---|---|---|---|---|---|---|---|
| A | yes | no | yes | no | no | 0 | 0 |
| B | yes | yes | yes | yes | yes | 0 | (none) |
| C | yes | no | yes | yes | no | 0 | (none) |
| D | yes | no | yes | no | no | 43 | 1 |
| E | no | — | — | — | — | — | — |
| F | yes | no | yes | no | no | 0 | 1 |

<details><summary>Answers</summary>

A: PASS. B: CRASH (a reboot explains the timeout and the dropped connection too, which is why rule 2 comes before rules 4 and 5). C: HANG (the machine is still up and the test never finished). D: NOT_WORKING (rule 6 comes before rule 7: the test failed *because* the device has Code 43, and the problem code is the more specific fact). E: INFRA (the lab failed, not the product). F: FAIL, but on this evidence alone, product bug or test bug is still open. That's H2's lesson (lecture §13).
</details>

**c) Read three sections of the lecture:** §1 (the five shapes), §2 (the lab in one picture) and §3 (execution contexts). They're the map for everything else, and they take about 30 minutes.

### 1.3 S0 and S1 on the VM

Copy the folder to the VM (a shared folder or `scp`), then in an **elevated** PowerShell:

```powershell
pwsh C:\lab\002\env\Test-LabEnvironment.ps1
```

It prints a table of PASS / WARN / FAIL lines with the fix for each, and writes `env_check.md`. Its exit code is the number of FAIL lines. Work through the FAIL lines in this order:

| If this fails | Do this | Why it's first |
|---|---|---|
| `ntoskrnl.exe symbols` | Move to a build that has public symbols (an older snapshot or a released build), then pause Windows Update | Without it, no dump is readable |
| `Dump type` / `Automatic restart` | Startup and Recovery: Kernel memory dump, restart on | No dump means no evidence, and no restart means the harness can't see a crash |
| `Kernel debugging` | `bcdedit /debug off`, reboot | Otherwise F08's watchdog may never fire |
| `Test signing` | `bcdedit /set testsigning on`, reboot | The drivers won't load |
| `OpenSSH server`, `PowerShell 7` | The command in the Fix column | Needed only from S5 on |

Then **S1:** build the drivers and tools (README "Build"), install them (README "Install on the VM"), and run:

```bat
cd C:\lab\002\tools
tgfault list              &:: serial 1 should show as started
tgplug in 2
tgfault read 2 3          &:: three readings near 22.00 C
```

When those three readings appear, take the `lab002-baseline` snapshot. **That's the moment the lab becomes playable.**

### 1.4 Your first crash (S2), by hand

```bat
tgfault arm 2 F04
tgfault read 2 1          &:: the VM bug checks and restarts
```

After it restarts, open the dump with `kd` and follow the lecture's "first five minutes" (§7.2): `!analyze -v`, `k`, `lm m tg*`, `!irql`. Write `triage_notes/F04-bad-pointer.md` from `TEMPLATE.md` **before** looking at the code, then grade the note against the code. That loop is the whole lab in miniature: cause, observe, collect, triage, write it up, check.

### 1.5 If you only have a few hours this week

The lab's minimum path is S0 → S5. If even that won't fit before the move, the best few hours are **S0 + S1 + the F04 crash by hand**. One real dump read end to end is worth more than reading the rest of the lecture. Everything after that builds on a working environment, and right now the environment is the only blocker.

---

## 2. What the lab teaches, and what to focus on

### 2.1 The one skill

> Given a failure: **which layer failed, whose code is it, and what evidence proves it?**

That's a routing question. The answer is a layer (app, test, driver, framework, bus driver, lab) and an owner, backed by evidence someone else can check. Every concept in the lab exists to make that answer possible and correct.

### 2.2 The concepts, ranked

| Rank | Concept | What you should be able to do | Where |
|---|---|---|---|
| 1 | **The five failure shapes** (not working, crash, watchdog, hang, corruption) | Name the shape from the symptom alone, and the first tool for it | Lecture §1 |
| 2 | **Execution contexts (IRQL)** | Say why code at `DISPATCH_LEVEL` can't wait, can't touch pageable memory, and must finish fast, and which stop code each broken rule gives | §3, §8 |
| 3 | **Reading a dump** | The first-five-minutes routine, and telling "where it was noticed" from "where the bug is" | §7.2–7.3 |
| 4 | **Who waits on whom** | In a hang dump, walk thread → IRP → device stack → queue | §9 |
| 5 | **Victim vs culprit, and what Verifier changes** | Explain why F11 crashes in `nt` without Verifier and at your driver's free with it | §8.1, §12 |
| 6 | **Not working, by layer** | Code 28 = install, Code 10 = start, Code 43 = failed after start, each with its own log | §11 |
| 7 | **A controller that survives the device under test** | Explain why the test runner can't live on the machine being crashed, and why evidence is collected before the revert | §2, §10 |
| 8 | **Classifying a red result** | Product bug, test bug, infrastructure or flaky, from the evidence | §13 |

Ranks 1–5 are the core. Ranks 6–8 are quicker, partly because you already know a lot of rank 7 from CI pipelines.

### 2.3 How deep to go in each part of the code

| Part | Depth | Why |
|---|---|---|
| The fault paths in `tgsensor.c` (the `F0x` blocks) | 🟢 **Own it.** Read each one after triaging it | They're the answer key for your notes |
| The sampler, DPC and teardown order (lecture §4) | 🟢 **Own it** | This *is* the execution-context material, in real code |
| `Get-TgOutcome` and the order of its rules | 🟢 **Own it** | It's the classification logic in nine lines |
| The rest of `TgLab.psm1` (process timeouts, ssh, scp, XML) | 🔵 **Contract.** Know what each function promises, not how | Plumbing. It's tested, and you can treat it as a tool |
| `tgfault.c`, `tgplug.c`, `tgfind.c` | 🔵 **Contract** | User-mode helpers. 001 already covered how apps find devices |
| KMDF internals (how the framework implements queues and power) | ⚫ **Black box for now** | You need its *behavior* (§4.2), not its source |
| How `kd` and the symbol server work inside | ⚫ **Black box for now** | You need the commands and what their output means |

### 2.4 What NOT to focus on

- **Writing good drivers.** These drivers exist to fail on purpose. Their style isn't something to copy, and polishing them is time taken from triage.
- **Memorizing stop codes.** You'll look them up every time, and so does everyone. What matters is reading one: the rule it names, what its parameters mean in *this* crash, and whose code is on the stack.
- **Perfecting the harness.** It's good enough when it runs the Smoke set unattended. Adding features to it is a planning trap. The skill being built is reading evidence, not writing PowerShell.

### 2.5 How you'll know you have it

The finish line from the plan, unchanged: **three blind triage notes** (the harness picks the faults; you don't know which) that each name the shape, the stop code in words, the layer and the module, **in under 15 minutes each**, with the ground truth agreeing. One more test you can run at any time is to explain these out loud on a walk, about two minutes each:

1. The five failure shapes, and the first question for each.
2. Why code holding a spin lock can't wait.
3. Why the module on top of the stack isn't always the culprit.
4. Why the test controller can't be the device under test.
