# FastBoot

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

The command reports Linux, `/dev/kvm`, and Firecracker availability. It exits with status 2 when KVM launch prerequisites are unavailable.

## Profile repeated process startup

```sh
./build/fastboot prof --runs 10 --out out/hello -- /bin/echo ready
```

Each run measures process creation through process exit with a monotonic clock. FastBoot writes one JSON result and one CSV file. The JSON includes every duration, exit code, and p50/p90/p99 summary. This is a command startup baseline, not yet a Firecracker guest-ready measurement. Commands inherit the terminal's standard input, output, and error streams.

## Current scope

The repository is being built in the order described by the design document. The initial CLI is intentionally usable without KVM so report formats and host tooling can be developed on a Mac. Firecracker API orchestration, guest readiness markers, networking, snapshots, and userfaultfd restore are subsequent Linux/KVM milestones.

## License

FastBoot is licensed under Apache-2.0. See [LICENSE](LICENSE).
