# btop-xe

A Linux fork of [btop](https://github.com/aristocratos/btop) for monitoring Intel Xe GPUs and Intel NPUs alongside the CPU. It adds utilization histories, independent GPU and NPU panels, and power readings where the hardware and kernel expose them.

The executable is still `btop`. It reads your existing btop configuration and discovers devices through Linux driver interfaces. No monitoring service is required.

## Try it

Run `btop`. The default layout stays `cpu mem net proc`. Look for GPU and NPU meters in the CPU box. On a machine with one GPU and one NPU, press **5** for the GPU history and **6** for the NPU history. Press either key again to hide that panel.

The keys **5 6 7 8 9 0** toggle up to six devices, GPUs first. On an NPU-only system, **5** toggles the first NPU. The configuration names stay `gpu0` and `npu0` regardless of the shortcuts.

To start with three separate graphs on a machine with both devices, set this in `~/.config/btop/btop.conf`:

```ini
shown_boxes = "cpu gpu0 npu0"
```

For a compact view, keep the default layout. With Xe and an NPU, `cpu_graph_lower = "Auto"` mirrors CPU usage. Set it to `"gpu-totals"` or `"npu0"` to put that history in the lower half of the CPU graph instead.

## Reading the meters

| Meter | What it measures |
| --- | --- |
| `GPU` on Xe | The busiest hardware engine across the device. btop queries the Xe driver for engines and reads active and total ticks through Linux perf. |
| `GPU*` | An estimate from the busiest engine class across DRM clients visible in `/proc`. btop uses this fallback when native counters are unavailable. Clients need two samples, so short-lived processes and work from other users may be missing. |
| `NPU` | The fraction of time the Intel NPU was busy, from the `intel_vpu` driver's `npu_busy_time_us` counter. |
| `W` | CPU package power from RAPL, or device power from `hwmon`. For a single integrated Xe GPU, btop can also use the RAPL graphics domain once the GPU wakes and the driver confirms its type. |

A suspended Xe GPU reads `0%`. `--` means a reading is unavailable. Xe perf counters hold the GPU awake, so btop opens them for 50 ms samples and closes them between readings. Brief bursts can fall between samples.

Kernel permissions can restrict both perf and energy counters. Run as your normal user first. Missing watts do not imply zero power draw. CPU package power can include integrated graphics, so adding the two readings can double-count power.

## Settings

- `show_gpu_info` and `show_npu_info` control the inline meters independently. `"Auto"` hides meters that already have a dedicated panel. `"On"` keeps them when space permits. `"Off"` hides them.
- `shown_gpus` and `shown_npus` select vendors. Both include `intel` by default. Set `shown_npus = ""` to disable NPU monitoring. Restart btop after changing vendor filters.
- `graph_symbol_npu` follows the global graph style by default. Set `npu_mirror_graph = False` for a single NPU graph.
- `show_cpu_watts = True` enables CPU package watts when readable.

## Build on Linux

Use CMake 3.25 or newer, a C compiler and a C++23 toolchain with a recent standard library (GCC 14 or newer is a good starting point). For native Xe counters, install Linux development headers providing `<drm/xe_drm.h>` and `<linux/perf_event.h>`. Older headers can still build the DRM client fallback.

```sh
git clone https://github.com/angristan/btop-xe.git
cd btop-xe
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DBTOP_GPU=ON -DBTOP_RSMI_STATIC=OFF -DBUILD_TESTING=OFF
cmake --build build --parallel
./build/btop
```

To run the collector and panel tests without a GPU, NPU or GoogleTest:

```sh
c++ -std=c++23 -pthread tests/intel_metrics.cpp -o build/intel_metrics_test
c++ -std=c++23 -DGPU_SUPPORT tests/panels.cpp -o build/panels_test
./build/intel_metrics_test
./build/panels_test
```

## Upstream and license

This independent fork modifies [btop by Aristocratos and contributors](https://github.com/aristocratos/btop/tree/d6bc536030fb0485a0cc944f47a18ee61c258aa3). See the [upstream documentation](https://github.com/aristocratos/btop#readme) for general usage. Please report issues specific to these changes [here](https://github.com/angristan/btop-xe/issues).

[Apache License 2.0](LICENSE).
