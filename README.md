# FastBoot

The CI build matrix covers GCC and Clang on Linux and Clang on macOS in [GitHub Actions](.github/workflows/ci.yml).

FastBoot is a C++20 toolkit for measuring and reducing Firecracker microVM startup latency. The first milestone provides a small host diagnostic command and a repeatable process startup profiler. It runs on macOS for development; VM and KVM checks require Linux.

## Build

Requirements: CMake 3.20+, a C++20 compiler, and a POSIX host.

```sh
make
./build/fastboot --help
```

## Check a Linux host

```sh
./build/fastboot doctor
```

The command reports Linux, `/dev/kvm`, and Firecracker availability. It exits with status 2 when a required launch prerequisite is unavailable.

`doctor` also prints the CPU model, kernel release, hugepage pool, nested virtualization state, and Firecracker version when available. These values are captured in profile JSON so benchmark results retain their host context.

## Profile repeated process startup

```sh
./build/fastboot prof --runs 10 --out out/hello -- /bin/echo ready
```

FastBoot discards one warmup run by default (`--warmups 0` disables it). Each measured run covers process creation through process exit with `CLOCK_MONOTONIC_RAW` when the host provides it, falling back to `steady_clock` otherwise. FastBoot writes one JSON result and one CSV file. The JSON includes every duration, exit code, and p50/p90/p99 summary. This is a command startup baseline, not yet a Firecracker guest-ready measurement. Commands inherit the terminal's standard input, output, and error streams.

## Profile Firecracker cold starts

On a Linux host with `/dev/kvm`, Firecracker on `PATH`, and a bootable kernel and rootfs:

```sh
./build/fastboot fc-prof --kernel images/vmlinux --rootfs images/rootfs.ext4 \
  --runs 30 --vcpus 1 --mem-mib 256 --out out/cold-start
```

FastBoot discards one sequential warmup run by default (`--warmups 0` disables it). Each measured run starts a fresh Firecracker process, configures the machine, kernel, and root drive through the API socket, issues `InstanceStart`, then tears the process down. `--concurrency N` runs up to N launches at once; use 1 for sequential runs and 100 for a 100-way burst (the run count must be at least the concurrency). `--cache-state warm` leaves image page cache alone; `--cache-state cold` asks Linux to discard cached pages for the kernel and rootfs before each run. This is targeted file advice, not a global page-cache drop. The JSON records warmups, concurrency, and cache policy. The JSON and CSV contain `vmm_spawn`, `vmm_configure`, `instance_start`, and `teardown` spans. By default, `total_ns` ends when Firecracker acknowledges `InstanceStart`; it does not represent guest or workload readiness. Add `--wait-ready` to measure through the guest workload marker instead.

For workload-ready timing, add the Linux `fastboot-guest-agent` binary to the guest rootfs and start it from the guest's init sequence. The workload should create the configured ready file only after it can serve work:

```sh
# In the guest init script, after mounting /run:
/usr/bin/fastboot-guest-agent --ready-file /run/fastboot-ready &
# The workload creates /run/fastboot-ready at its actual readiness point.
```

Then add `--wait-ready` to `fc-prof`. FastBoot configures Firecracker vsock and waits for the agent's `workload_ready` marker. The guest agent uses vsock port 52 by default. The host profile records the arrival time using its monotonic clock, so guest/host clock synchronization is not needed for the total time-to-ready measurement. Set `--ready-timeout-ms` to change the deadline.

## Prewarm TAP devices

On Linux, `--netpool-bridge br0` enables the `libfastboot-net` pool. The named bridge must already exist. FastBoot pre-creates persistent TAP devices, attaches them to that bridge with rtnetlink, claims one for each Firecracker run, then releases it after VMM teardown:

```sh
./build/fastboot fc-prof --kernel images/vmlinux --rootfs images/rootfs.ext4 \
  --runs 100 --concurrency 100 --netpool-bridge br0 --netpool-low 10 --netpool-high 100
```

This requires permission to create TAP devices and change link state (`CAP_NET_ADMIN`, usually root). The pool does not create a bridge, assign guest addresses, add routes, or configure NAT; configure those through the existing bridge and guest image. Result JSON records pool claims, misses, created/free slots, and network claim/release spans. Pool teardown removes only TAP devices it created.

## Compare results

```sh
./build/fastboot compare out/baseline.json out/optimized.json
```

The comparison reports p50, p90, and p99 plus the median confidence interval for total startup and, for Firecracker profiles, each recorded phase. The p50 change is relative to the baseline; a negative percentage means the candidate was faster. Both files must use the same supported result kind, schema version, and readiness endpoint.

To print the percentiles for a single result:

```sh
./build/fastboot report out/cold-start.json
```

The versioned JSON contract is documented in [docs/results.md](docs/results.md) and [schemas/results.schema.json](schemas/results.schema.json).

For a phase timeline image from a Firecracker result, install the plotting dependency and select a run:

```sh
python3 -m pip install -r requirements-analysis.txt
python3 bench/plot_timeline.py out/cold-start.json --run 1 --out out/timeline.png
```

## Current scope

The repository is being built in the order described by the design document. The CLI and generic command profiler are usable without KVM. Firecracker orchestration covers cold VMM start and optionally guest workload readiness through a vsock marker. Networking, snapshots, and userfaultfd restore are subsequent Linux/KVM milestones.

## License

FastBoot is licensed under Apache-2.0. See [LICENSE](LICENSE).
