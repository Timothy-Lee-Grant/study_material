# Understanding Threads, Tasks, `async`/`await`, and Hosted Services in .NET

*A conceptual guide to what executes, what waits, and what makes work concurrent or parallel.*

## 0. The central correction

Your mental model of an OS thread is largely correct. The crucial misconception is:

> **`async` does not create a thread, and `await` does not mean “switch to another thread.”**

A thread is an execution lane. A `Task` is primarily a representation of an operation's eventual completion. It is **not a thread** and does not inherently own one.

| Thread | Task / operation |
|---|---|
| Executes instructions; consumes CPU while running | Represents completion/progress |
| OS schedules it | May be running, waiting, or complete |
| Can be blocked | Can remain incomplete without holding a thread |

Four ideas are distinct:

- **Synchronous:** caller waits until method returns.
- **Asynchronous waiting:** operation can complete later; caller's thread needn't remain blocked.
- **Concurrency:** operations are in progress during overlapping periods.
- **Parallelism:** computations execute simultaneously on different CPU cores.

Concurrency does not require parallelism. Async I/O commonly creates concurrency without continuously consuming CPU.

## 1. Your OS thread model still applies

```text
Thread A ── instructions ── instructions ──
Thread B ── instructions ── instructions ──
Thread C ── instructions ── instructions ──
                    │
                    ▼
             OS scheduler / cores
```

A thread has execution state (instruction pointer, registers, stack pointer, stack, scheduling state). The OS can preempt it, save context, run another thread, then resume the first.

Threads can be running, ready, blocked/waiting, or terminated. A blocked thread isn't using CPU for useful application work, but still exists and consumes resources.

.NET uses OS threads. The ThreadPool is a runtime-managed collection of reusable worker threads; it is not a tiny fixed number and does not promise one thread per task or request.

## 2. The .NET execution picture

```text
C# code
 ├─ ordinary method call
 ├─ async method → Task
 ├─ Task.Run(delegate) → queued work
 └─ await operation
           │
           ▼
      .NET runtime / ThreadPool / async I/O
           │
           ▼
      OS threads execute instructions
           │
           ▼
      Windows scheduler → CPU cores
```

The ThreadPool reuses worker threads rather than creating a dedicated thread for every small work item.

## 3. What `async` actually does

```csharp
static async Task<int> ReadAndComputeAsync()
{
    Console.WriteLine("A");
    string text = await ReadAsync();
    Console.WriteLine("B");
    return text.Length;
}
```

The compiler transforms this into a state machine. Its exact generated code is an implementation detail, but conceptually it resembles:

```csharp
// PSEUDOCODE, not exact compiler output.
struct StateMachine
{
    int state;                     // Which step comes next?
    TaskAwaiter<string> awaiter;
    // Fields for locals/parameters needed after suspension.

    void MoveNext()
    {
        if (state == 0)
        {
            Console.WriteLine("A");
            Task<string> task = ReadAsync();

            if (!task.IsCompleted)
            {
                state = 1;
                awaiter = task.GetAwaiter();
                RegisterContinuation(ref this);
                return;               // Stop this invocation.
            }
        }

        if (state == 1)
        {
            string text = awaiter.GetResult();
            Console.WriteLine("B");
            CompleteTask(text.Length);
        }
    }
}
```

The state machine preserves the logical control flow: current state, locals needed later, parameters/`this` as needed, awaiter, and task-completion machinery.

### Is it always a heap object?

Not in the simple “every async call allocates a heap object immediately” sense. The compiler commonly generates a state-machine struct. It can begin as a local value and be stored/boxed as needed when it must survive the call. The returned `Task` may allocate, but optimizations and completed-task caching can avoid some allocations.

The important concept is **preserving continuation state**, not one guaranteed heap object per `async` call.

An async method can also complete synchronously:

```csharp
static async Task<int> FastAsync() => 42;
```

`async` alone does not force a thread switch or delay.

## 4. What `await` does

```text
Evaluate awaited operation
        │
        ▼
Is it already complete?
   ┌────┴────┐
  YES        NO
   │          │
Get result    Save continuation state
immediately   Register continuation
   │          │
Continue      Return control to caller
              │
              ▼
       Operation completes later
              │
              ▼
       Continuation is invoked/scheduled
              │
              ▼
       State machine resumes
```

If the operation is already complete, execution may continue immediately. If it is incomplete, the method suspends **without blocking the current thread**.

The awaited operation determines how completion is detected. It isn't always a simple OS event callback:

- Socket operation: OS networking/completion mechanisms.
- Timer: timer expiration.
- Task: another operation completes.
- Semaphore: another operation releases it.
- Custom awaitable: its own completion mechanism.

The state machine is the remembered recipe for continuing. The awaitable is the thing whose completion allows that continuation.

## 5. The key case: I/O-bound requests

```csharp
app.MapGet("/customer/{id}", async (int id, CustomerDb db) =>
{
    Customer customer = await db.GetCustomerAsync(id);
    return customer;
});
```

Simplified timeline:

```text
Request 1: worker → start DB query → await → worker released
Request 2: worker → start DB query → await → worker released
Request 3: worker → start DB query → await → worker released

Database operations proceed...

Completion 1 → continuation runs on an available thread
Completion 2 → continuation runs on an available thread
Completion 3 → continuation runs on an available thread
```

Thread IDs are illustrative. A continuation is not guaranteed to use the same thread.

Each request has logical state and a task representing progress. It doesn't need a dedicated worker while the database waits. A worker can handle other requests.

This is why a server can have thousands of outstanding I/O requests without thousands of blocked threads. It does **not** mean thousands of requests execute CPU instructions simultaneously.

## 6. What `Task.Run` means

```csharp
Task<int> task = Task.Run(() => ExpensiveCalculation(input));
```

Approximately:

```text
Calling thread:
  queue delegate ── continue with other work

ThreadPool worker:
  execute ExpensiveCalculation
  complete Task<int>
```

`Task.Run` queues a delegate to the ThreadPool. It does not create a dedicated thread for each call.

Use it mainly for **CPU-bound work** when you want to move computation off the current thread or run it concurrently.

For naturally asynchronous I/O, usually do not wrap it:

```csharp
// Appropriate:
string data = await httpClient.GetStringAsync(url);

// Usually needless:
string data = await Task.Run(() => httpClient.GetStringAsync(url));
```

The latter queues a worker just to start I/O that already supports asynchronous waiting.

A CPU-heavy delegate occupies its worker until it finishes. `Task.Run` does not make that delegate magically cooperative.

## 7. CPU-heavy work: .NET absolutely can parallelize

```csharp
Task<int> a = Task.Run(ComputeA);
Task<int> b = Task.Run(ComputeB);
Task<int> c = Task.Run(ComputeC);
Task<int> d = Task.Run(ComputeD);

int[] results = await Task.WhenAll(a, b, c, d);
```

```text
Main/request thread:
  queue A, B, C, D → await all → suspend

ThreadPool workers:
  worker 1: ComputeA ───────────────┐
  worker 2: ComputeB ────────────┐  │
  worker 3: ComputeC ─────────┐  │  │
  worker 4: ComputeD ──────┐  │  │  │
                            └──┴──┴──┴─ all complete
                                      │
                                      ▼
                              continuation resumes
```

If cores and scheduling permit, computations can execute in parallel. With fewer cores, the OS schedules them in turns. Your original model of the OS switching between runnable threads remains valid.

Usually you don't need a dedicated `Thread` per computation. Dedicated threads are appropriate for special requirements (thread affinity, apartment state, particular lifecycle/priority, or isolating a long-running blocking loop). For ordinary work, use tasks and bounded concurrency.

## 8. `Task.WhenAll` doesn't start tasks

```csharp
Task<A> taskA = DoAAsync(); // starts A
Task<B> taskB = DoBAsync(); // starts B

await Task.WhenAll(taskA, taskB); // represents both completing
```

`WhenAll` composes completion. The calls to the methods initiate the operations.

Sequential I/O:

```csharp
var a = await DoAAsync();
var b = await DoBAsync(); // begins after A completes
```

Concurrent I/O:

```csharp
Task<A> taskA = DoAAsync();
Task<B> taskB = DoBAsync();

await Task.WhenAll(taskA, taskB);
var a = await taskA;
var b = await taskB;
```

For CPU-bound methods that are synchronous, use `Task.Run` if you want off-thread execution.

## 9. Hosted services: what the host is doing

```csharp
public sealed class TelemetryWorker : BackgroundService
{
    protected override async Task ExecuteAsync(
        CancellationToken stoppingToken)
    {
        while (!stoppingToken.IsCancellationRequested)
        {
            Telemetry reading = await ReadTelemetryAsync(stoppingToken);
            await SaveReadingAsync(reading, stoppingToken);
            await Task.Delay(TimeSpan.FromSeconds(1), stoppingToken);
        }
    }
}
```

```text
Host starts
  ├─ constructs service
  ├─ invokes startup
  └─ starts ExecuteAsync
          │
          ▼
      long-lived logical operation
          ├─ await telemetry I/O → thread released
          ├─ await storage I/O → thread released
          ├─ await timer → thread released
          └─ loop repeats

Host shutdown → cancellation token → loop exits / cleanup
```

The host tracks the task representing the service's lifetime. It doesn't need to reserve one worker for the service forever.

By default, hosted services start in registration order, and the host waits for each `StartAsync` to complete. Keep startup short. Put long-running behavior in `ExecuteAsync`.

**.NET version note:** In .NET 10, the whole `BackgroundService.ExecuteAsync` runs on a background thread, so its synchronous portion no longer delays other hosted services from starting. Earlier versions could run the synchronous portion during startup until the method first became asynchronous. The broader advice remains: keep startup quick.

## 10. A hosted service with both I/O and CPU work

```csharp
public sealed class ReportWorker : BackgroundService
{
    protected override async Task ExecuteAsync(
        CancellationToken stoppingToken)
    {
        while (!stoppingToken.IsCancellationRequested)
        {
            ReportInput input = await GetNextInputAsync(stoppingToken);

            Report report = await Task.Run(
                () => BuildReport(input, stoppingToken),
                stoppingToken);

            await StoreReportAsync(report, stoppingToken);
        }
    }
}
```

| Phase | Kind | Thread behavior |
|---|---|---|
| `GetNextInputAsync` | I/O | Starts I/O; asynchronously waits |
| `BuildReport` | CPU | Occupies a worker while computing |
| `StoreReportAsync` | I/O | Starts I/O; asynchronously waits |

The loop is logically sequential because it needs each input and result. If you want multiple jobs in flight, explicitly design bounded concurrency, ordering, cancellation, and memory use.

## 11. Async code can still be single-threaded

```csharp
static async Task ExampleAsync()
{
    await Task.Delay(100);
    Console.WriteLine("Done");
}
```

This is asynchronous, but it may use only one thread at a time. The timer completes, and the continuation runs later.

This code runs CPU work synchronously before suspending:

```csharp
static async Task ExampleAsync()
{
    DoCpuWork();          // occupies caller's thread
    await Task.Delay(100);
}
```

This also occupies the continuation thread during the computation:

```csharp
static async Task ExampleAsync()
{
    await Task.Delay(100);
    DoCpuWork();          // CPU work, not magically asynchronous
}
```

To move CPU work off the caller:

```csharp
await Task.Run(DoCpuWork);
```

**Async is not a CPU-parallelism switch.**

## 12. What is a continuation?

A continuation is simply the code that should run after an operation completes.

For:

```csharp
string data = await ReadAsync();
Process(data);
```

the continuation is the logical remainder: retrieve the result, call `Process`, and continue.

It is not necessarily a new dedicated thread or a separate heap object for every `await`. Think in terms of logical control flow and the runtime/compiler's optimized machinery.

## 13. ThreadPool starvation

Bad server pattern:

```csharp
// Blocks a worker while I/O waits.
string result = httpClient.GetStringAsync(url)
                          .GetAwaiter()
                          .GetResult();
```

If many requests block workers waiting for I/O, the pool may struggle to schedule continuations and other work. This is **ThreadPool starvation**.

Prefer:

```csharp
string result = await httpClient.GetStringAsync(url);
```

Async I/O improves scalability because waiting requests do not need to hold worker threads.

## 14. Request = logical journey, not a thread

```text
Request state
  │
  ├─ handler executes on a thread
  ├─ start database operation
  ├─ await:
  │    save state
  │    arrange continuation
  │    release thread
  ├─ database completes
  ├─ continuation becomes runnable
  ├─ some thread runs remaining handler
  ├─ await response write (thread may again be released)
  └─ request completes
```

A request's logical state can remain alive in memory while waiting. The thread that was executing it can do other work.

For tens of thousands of requests, don't imagine a guaranteed stack of nested heap state-machine objects for each await. There is per-operation state and buffer cost, but compiler/runtime/networking machinery optimizes representation. The scalability benefit is not requiring a dedicated blocked thread per I/O operation.

## 15. Rules of thumb

| Situation | Usually use |
|---|---|
| Network/database/file I/O | `async` / `await` directly |
| CPU work off current thread | `Task.Run` |
| Independent async operations | Start them, then `Task.WhenAll` |
| Parallel CPU computations | Tasks + bounded parallelism / parallel APIs |
| Long-lived service | `BackgroundService` / `IHostedService` |
| Special dedicated-thread requirement | `Thread` only when justified |
| Wait without blocking a thread | `await` |
| Synchronous wait | Blocking; use carefully in servers |

## 16. One diagram to retain

```text
                    .NET APPLICATION
┌────────────────────────────────────────────────────────────┐
│ Host                                                     │
│  ├─ calls hosted-service startup                         │
│  ├─ tracks service lifetime Task                         │
│  └─ requests cancellation at shutdown                     │
│                                                          │
│ Handlers / BackgroundService / async methods             │
│  ├─ C# instructions                                      │
│  ├─ state machines                                       │
│  ├─ Tasks representing completion                        │
│  └─ continuations                                         │
│                                                          │
│ ThreadPool: worker A, worker B, worker C, ...            │
└────────────────────────────────────────────────────────────┘
             │ CPU work                 │ async I/O
             ▼                          ▼
      OS thread executes         OS/device/runtime handles
      instructions               operation / waiting
             │                          │
             ▼                          ▼
      OS scheduler               completion notification
             │                          │
             └──────────────┬───────────┘
                            ▼
                continuation becomes runnable
                            │
                            ▼
                 a thread executes the rest
```

**Takeaway:** Threads execute instructions. Tasks represent completion. Async state machines preserve control flow. `await` suspends without holding a thread. The ThreadPool supplies reusable execution threads. The OS scheduler provides preemption and CPU sharing. They cooperate, but they are not the same mechanism.

## 17. Experiments

### A — `async` doesn't promise a thread switch

```csharp
static async Task PrintAsync()
{
    Console.WriteLine($"Before: {Environment.CurrentManagedThreadId}");
    await Task.Delay(500);
    Console.WriteLine($"After:  {Environment.CurrentManagedThreadId}");
}

await PrintAsync();
```

Thread IDs may differ or may be the same. Neither is guaranteed by `async`.

### B — CPU work occupies a worker

```csharp
static long Compute()
{
    Console.WriteLine($"Thread: {Environment.CurrentManagedThreadId}");
    long sum = 0;
    for (int i = 0; i < 500_000_000; i++)
        sum += i;
    return sum;
}

long result = await Task.Run(Compute);
```

The loop is real CPU work; the executing worker is occupied until it finishes.

### C — Overlapping I/O

```csharp
static async Task<string> SimulatedIoAsync(string name)
{
    Console.WriteLine($"{name} started on {Environment.CurrentManagedThreadId}");
    await Task.Delay(1000);
    Console.WriteLine($"{name} finished on {Environment.CurrentManagedThreadId}");
    return name;
}

Task<string> a = SimulatedIoAsync("A");
Task<string> b = SimulatedIoAsync("B");
Task<string> c = SimulatedIoAsync("C");

await Task.WhenAll(a, b, c);
```

The three delays overlap. There need not be three dedicated threads sleeping.

## 18. Official references

- [C# asynchronous programming overview](https://learn.microsoft.com/en-us/dotnet/csharp/asynchronous-programming/)
- [The `await` operator](https://learn.microsoft.com/en-us/dotnet/csharp/language-reference/operators/await)
- [Async scenarios: I/O-bound vs CPU-bound](https://learn.microsoft.com/en-us/dotnet/standard/async-in-depth)
- [Background tasks and hosted services](https://learn.microsoft.com/en-us/aspnet/core/fundamentals/host/hosted-services?view=aspnetcore-10.0)
- [BackgroundService behavior change in .NET 10](https://learn.microsoft.com/en-us/dotnet/core/compatibility/extensions/10.0/backgroundservice-executeasync-task)

## 19. Final mental checkpoint

Whenever you see:

```csharp
await SomeOperationAsync();
```

Ask:

1. What operation is being awaited—network, disk, timer, another task, or CPU work?
2. Which thread is executing this code right now?
3. If the operation is incomplete, what happens to that thread?

Usually the current thread is released; the async method's state is preserved and its continuation is arranged for later.
