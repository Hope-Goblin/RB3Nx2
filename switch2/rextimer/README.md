# Switch 2 timer queue

The worker implements the ReXGlue 0.10.1 timer interface. The first valid timer
starts one worker. On Switch 2 it uses a libounce thread with a 256 KiB stack,
a mutex and a timed condition variable. The host tests use a C++ thread and
condition variable for the same queue logic.

Use the steady clock for deadlines. A zero interval fires once. Negative
intervals and empty callbacks are rejected. A callback that throws is retired.
Recurring callbacks stay aligned to their original schedule and skip missed
periods. Work runs serially, so callbacks should be short.

Keep the returned weak handle to cancel a callback. Release any mutex the
callback may need before calling `Disarm()`. External cancellation waits for
an active callback to finish. A callback may also disarm itself.

Call `rex::thread::ShutdownTimerQueue()` on the application thread before
destroying callback resources. Shutdown is terminal and safe to repeat.
A callback can request shutdown, but the application must still join the
worker by calling shutdown externally.

## Test

From the repository root, run the following command with your SDK directory.

```sh
python switch2/rextimer/tests/run.py --cxx clang++ --devkitpro DEVKITPRO_DIR --repeat 6
```

The script runs the host tests and links an ARM64 smoke executable in
temporary storage. It does not measure actual device scheduling or audio
latency. Omit the SDK argument and unset `DEVKITPRO` to run only host tests.
