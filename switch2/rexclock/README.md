# Switch 2 clock backend

`clock_switch2.cpp` implements ReXGlue's platform counter and system time functions.
The counter frequency comes from libounce at runtime. Use the counter for intervals
and the separate wall clock for UTC timestamps. An unavailable wall clock returns zero.

The launcher compiles this file and `switch2/vendor/rexglue/src/core/clock.cpp` with
`BAND3_NX2_SDK`, `BAND3_NX2_REX_CLOCK_CORE` and the vendored include directory.
The first flag removes the desktop configuration dependency. The second lets the
SDK core provide the public host tick selectors. A standalone host-only build
can omit the second flag and the SDK core.

The scaled clock starts on its first use, with the hardware tick frequency and
unit speed. Set its frequency before sampling when a different time unit is needed.
Changing frequency keeps accumulated ticks, so start a new measurement interval
after a change. Elapsed wall time remains continuous. Positive speed factors are
rounded to the nearest millionth. Zero or unrepresentable rates are ignored.
The counter advances across any pause during which the hardware counter advances.
Reset frame timing baselines after a pause.

## Validation

From the project root, with a C++23 GCC or Clang host compiler on PATH, run

```sh
python switch2/rexclock/tests/run.py --cxx clang++ --devkitpro DEVKITPRO_DIR
```

Replace `DEVKITPRO_DIR` with the SDK directory. Omit the argument and unset
`DEVKITPRO` to run only host tests. The native tests substitute deterministic
counter and UTC readings. They exercise conversion boundaries, scaled time,
duration conversions, sample-by-sample rounding and concurrent reads. The ARM64
checks inspect compiled symbols and partially link the clock objects. They do
not measure hardware timing, audio output latency or frame delivery.
