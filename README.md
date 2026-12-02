# CSE220 Lab 4 Part C

The final design combines SPATIAL (4,096 history entries, four ways), Footprint Vote with packed history, and AccessMap (256 regions). It uses 255,997 bytes of metadata and achieved 9.45% higher geometric-mean IPC than Golden Cove in the audited Hummingbird runs on the course SPEC2017 integer suite.

## Reproduce the experiment

Use the [course Scarab-infra checkout](https://github.com/litz-lab/scarab-infra/tree/bad9c662b4ab4c959c6475cfdfff3f426c252022) and its normal Linux container setup. If you are setting up the environment for the first time, run `./sci --init` and obtain the course `spec2017/rate_int_v2` traces there.

1. Clone this repository with `git clone --recurse-submodules https://github.com/darthnithin/cse220-lab4.git`.
2. Copy [`lab4exp.json`](lab4exp.json) into `scarab-infra/json/`. In that copy, set `root_dir` to your output directory, `application_dir` to an existing applications directory, `scarab_path` to this clone, and `traces_dir` to the course traces. Use absolute paths without spaces, including for the Scarab-infra checkout. The trace root should contain `spec2017/rate_int_v2/<workload>/traces/simp/<cluster_id>.zip`.
3. From the Scarab-infra directory, run `./sci --sim lab4exp`. The descriptor selects the pinned optimized Scarab builds for both configurations. Scarab-infra builds either revision from this clone if its binary is missing from the cache.

The descriptor runs the original 59 SimPoints across 20 inputs, with 50 million warmup instructions and a 10 million instruction measurement segment. For each input, divide the weighted measured instructions by the weighted measured cycles. Divide the candidate IPC by the baseline IPC for each input, then take the geometric mean of the 20 ratios. The `Avg` in the Scarab-infra IPC table uses arithmetic averages.

The original Hummingbird measurements used GCC 13.2 and a native optimized Scarab build with LTO disabled. The course container builds the same pinned source with its own toolchain and build settings.

# Scarab Quick Start Guide
Install:
1. Install exact PIN version ([PIN 3.15](https://www.intel.com/content/www/us/en/developer/articles/tool/pin-a-binary-instrumentation-tool-downloads.html))
2. Export the following paths
  - `export PIN_ROOT=/path/to/pin-3.15`
  - `export SCARAB_ENABLE_PT_MEMTRACE=1`
3. `cd src && make`

Run:
1. Copy: `src/PARAMS.sunny_cove` into your run directory and rename to `PARAMS.in`
2. Run: `src/scarab --frontend memtrace --cbp_trace_r0=<MEMTRACE_FILE>`

# Scarab

Scarab is a cycle accurate simulator for state-of-the-art, high performance,
multicore chips. Scarab's goal is to be highly accurate, while also being
fast and easy to work with.

##### Simulator Features:
* Accurate: Scarab is detailed cycle accurate uArchitecture model
* Fast: 600 KIPS trace-driven, 100 KIPS exec-driven
* SimPoint Support: Checkpoints, Fast-Forward, Marker Instructions
* Execute-at-Fetch: Easier support for oracle features, faster development of new features

##### v.2.0 Release Features:
* Support for Dynomrio Memtrace and Intel Processor Trace (PT) frontends
* Wrong-path execution for trace-based frontends (instruction replay)

##### What Code Can Scarab Run?
* Single-threaded x86\_64 programs that can be run on Intel's [PIN](https://software.intel.com/en-us/articles/pin-a-dynamic-binary-instrumentation-tool)

##### Scarab uArchitecture:
* All typical pipeline stages and out-of-order structures (Fetch, Decode, Rename, Retire, ROB, R/S, and more...)
* Multicore 
* Wrong path simulation
* Cache Hierarchy (Private L1, Private MLC, Private/Shared LLC)
* Ramulator Memory Simulator (DDR3/4, LPDDR3/4, GDDR5, HBM, WideIO/2, and more...)  
* Interface to McPat and CACTI for system level power/energy modeling
* Support for DVFS
* Latest Branch Predictors and Data Prefetchers (TAGE-SC-L, Stride, Stream, 2dc, GHB, Markov, and more...)

##### v.2.0 uArchitecture Extensions:
* Decoupled Frontend
* Micro-op Cache
* Register Renaming (limited GRF/rename stalls)
* Updated branch predictor and increased recovery accuracy
* FDIP/UDP prefetcher

##### Code Limitations
* 32-bit binaries not supported (work in progress)
* Performance of System Code not modeled
* No cooperative multithreaded code

##### uArch Limitations
* No SMT
* No real OS virtual to physical address translation
* Shared bus interconnect only (ring, mesh, and others are in progress.)

##### Credits 
Scarab was created in collaboration with HPS and SAFARI. This project was sponsored by Intel Labs.
Scarab v.2.0 was created and is currently maintained by UCSC.

The Scarab v.2.0 artifact is the result of our UDP ISCA 2024 paper. If you are using Scarab v.2.0 in your research please cite:

```
@inproceedings{oh2024udp,
  author = {Oh, Surim and Xu, Mingsheng and Khan, Tanvir Ahmed and Kasikci, Baris and Litz, Heiner},
  title = {UDP: Utility-Driven Fetch Directed Instruction Prefetching},
  booktitle = {Proceedings of the 51st International Symposium on Computer Architecture (ISCA)},
  series = {ISCA 2024},
  year = {2024},
  month = jun,
}
```

## License & Copyright
Please see the [LICENSE](LICENSE) for more information.

## Getting Started

1. [System requirements and software prerequisites.](docs/system_requirements.md)
2. [Compiling Scarab.](docs/compiling-scarab.md)
3. [Setting up and running auto-verification on Scarab.](docs/verification.md)
4. Running a single program on Scarab.
5. Running multiple jobs locally or on a batch system. (coming soon!)
6. Viewing batch job status and results. (coming soon!)
7. [Simulating dynamorio memtraces](docs/memtrace.md)
8. Solutions to common Scarab problems.

## Contributing to Scarab

Found a bug? [File a bug report.](https://github.com/hpsresearchgroup/scarab/issues/new/choose)

Request a new feature? [File a feature request.](https://github.com/hpsresearchgroup/scarab/issues/new/choose)

Have code you would like to commit? [Create a pull request.](https://github.com/hpsresearchgroup/scarab/pulls)

## Other Resources


1) Auto-generated software documentation can be found [here](docs/doxygen/index.html).

* Please run this command in this directory to auto-generate documentation files.
> make -C docs
