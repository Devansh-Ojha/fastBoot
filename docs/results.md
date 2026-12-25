# Result files

`fastboot prof` and `fastboot fc-prof` write one JSON result and one CSV timeline. JSON files use `schema_version: 1` and are described by [`results.schema.json`](../schemas/results.schema.json). New fields are additive within a schema version.

The process profile stores each process lifetime and exit code. The Firecracker profile stores a `total_ns` for each launch and named phase spans. With `--wait-ready`, the total ends at the host's receipt of the guest `workload_ready` marker; without it, the total ends at the `InstanceStart` API response. `cache_state: cold_advice` means FastBoot requested Linux to discard clean cached pages for the selected kernel and rootfs before the launch. It does not prove every byte was evicted.

All reported durations use the host's monotonic clock. Guest marker durations are measured when the host receives the marker, so they do not require comparing guest and host clock epochs.
