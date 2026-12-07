# `core/crates/telemetry/`

The contract every module reports into: memory owners and the ledger, named threads, frames, GPU time, the sampler and the bottleneck verdict.

The map of this crate: what each file owns and where its tests are. A PR that adds, moves or removes
a path in this crate updates this file. The Core's rules and how to build and test it are in the
root [AGENTS.md](../../../AGENTS.md).

## Owns

The telemetry contract: memory owners (`owner.rs`) and the ledger, with the bytes of pagefile-backed sections the process holds kept apart since private bytes leave them out (`ledger.rs`), the tagged global allocator, which also counts the Core's bytes in the process heap (`alloc.rs`), the Core's address ranges, each with the owner its memory is charged to where named, so the books can measure the host's memory outside them as `host.heaps` and `host.driver` (`ranges.rs`), the run's compile worker processes' private bytes as `gpu.compile_workers`, an owner outside the process that its commit and unnamed share leave out (`Owner::outside_process`, read through the probe `gpu.rs`'s `set_compile_workers` takes), named threads and roles, a handle to every thread of the process taken as it starts (the title's and the PC runtime's too, which a confined process can't open by id) and the names of the places threads start in (`thread.rs`), the frame ring (`frames.rs`), GPU probe, timestamp spans and GPU time per queue (`gpu.rs`), memory by call site (`telemetry.memory_sites`, off by default: each owner scope's and charge's place in the code, with the bytes and blocks it holds, written beside the memory books) (`sites.rs`), private memory in the Core's ranges by owner (`telemetry.memory_spans`, off by default: each range walked for its committed private bytes, summed per owner with the five ranges holding the most, written beside the memory books, to find the books' unnamed RAM) (`spans.rs`), the sampler thread and `Snapshot`, with its memory books as log lines and the cores each kind of thread kept busy over the run (mean, 95th percentile, most) for the stop notes under `telemetry.busy_cores` (`sampler.rs`), the bottleneck verdict (`verdict.rs`), platform samplers, with the Windows host pass (the address space by protection and the thread snapshot, every 10 s on its own `telemetry/host` thread) and the TLS callback that takes each thread's handle as it starts (`sys/windows.rs`, `sys/linux.rs`)

## Tests

beside each file
