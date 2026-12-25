# Result files

`fastboot prof` and `fastboot fc-prof` write one JSON result and one CSV timeline. JSON files use `schema_version: 1` and are described by [`results.schema.json`](../schemas/results.schema.json). New fields are additive within a schema version.

The process profile stores each process lifetime and exit code. The Firecracker profile stores a `total_ns` for each launch and named phase spans. With `--wait-ready`, the total ends at the host's receipt of the guest `workload_ready` marker; without it, the total ends at the `InstanceStart` API response. `cache_state: cold_advice` means FastBoot requested Linux to discard clean cached pages for the selected kernel and rootfs before the launch. It does not prove every byte was evicted.

All reported durations use the host's monotonic clock. Guest marker durations are measured when the host receives the marker, so they do not require comparing guest and host clock epochs.

Summaries include a 95% median confidence interval. For 30 or more samples, FastBoot uses the normal approximation to the binomial order-statistic interval; for smaller samples it reports the observed minimum and maximum as conservative bounds. Treat small-sample intervals as a warning that more runs are needed, not as a precise estimate.

`bench/plot_timeline.py` renders one Firecracker launch's host phase spans from JSON. Its x-axis uses host-relative monotonic time; overlapping guest marker spans are shown as overlapping bars.
