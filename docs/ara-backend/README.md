# Ara2 backend branch

This branch is the Ara2 source that the Ara2 physical-implementation backend pins and synthesizes, and
the Ara2 baseline of the AdhAra (NMAra) comparison. It is `main` (at `11ce9fab`) plus:

- the high-bandwidth system (`64*NrLanes`-bit AXI) and `LatFCompEW32 = 5`;
- FP64/FP32/FP16 variants of the measured kernels, selected by a precision token in their arguments;
- kernels with the same instruction stream as NMAra's (hoisted constants, fused operations);
- power windows (VCD start/stop triggers) inside the kernels;
- the `scripts/perf_eval` throughput and verification sweeps.

Read this file before changing the branch, adding a kernel or rebasing onto `main`. Documents:

| File | Content |
|---|---|
| `README.md` | this file: every difference from `main`, the kernel conventions, how to add a kernel, how to rebase |
| `perf_eval.md` | how to run the `scripts/perf_eval` sweeps and read their results |

## 1. Hardware

| File | Difference from `main` | Note |
|---|---|---|
| `hardware/src/ara_soc.sv` | `AxiDataWidth = 64*NrLanes` (`main`: `32*NrLanes`) | the high-bandwidth system |
| `hardware/src/ara_soc.sv` `i_system_cut` | `.axi_req_t`/`.axi_resp_t` | needed by the `axi` version in `Bender.lock`; same change as PR #554 |
| `hardware/tb/ara_testharness.sv` | `AxiDataWidth = 64*NrLanes` | must match `ara_soc` |
| `hardware/tb/ara_tb.sv` | `AxiWideDataWidth = 64 * NrLanes`; clock period `TCK` if defined, else `1ns` | the backend always passes `-DTCK=$(tck)` |
| `hardware/include/ara_pkg.sv` | `LatFCompEW32 = 'd5` (`main`: `'d4`) | section 1.1 |
| `hardware/Makefile` | `questa_version ?= 2021.3` also for `vcd_dump=1` (`main`: 2019.3) | |

Gate-level simulation and the power-window VCDs are done by the backend, not by this repository.

### 1.1 `LatFCompEW32 = 5`

`LatFCompEW32` is the pipeline depth of the FP32 FMA slice of FPnew (Ara2's FMA is PARALLEL: one slice
per format). With `main`'s 4, FP32 results come back one cycle earlier than FP64 results
(`LatFCompEW64 = 5`) and their write-back hits the VRF bank that the next dependent instruction is
reading. The round-robin bank arbiter gives the bank to the read, the result queue fills and the FPU
stalls: FP32 kernels that chain FMAs run slower than FP64 at equal bytes. With 5, as FP64, this
does not happen (`LatFMax` is unchanged). Effect on 8 lanes, full size: `fconv2d` 21 % and `exp`,
`log`, `cos`, `softmax`, `layernorm`, `swiglu`, `geglu` 4-7 % fewer cycles, `rmsnorm` 2 % more,
others within 0.4 %; small sizes up to 10 % more (`gemv` at 128 columns).

## 2. Apps infrastructure

| File | Difference from `main` | Effect |
|---|---|---|
| `apps/Makefile` | `app_prec_defines_template`: every `FP64`/`FP32`/`FP16` token in `def_args_<app>` becomes `-D<TOK>=1` for that app only (target-specific `ENV_DEFINES`) | precision selection |
| `apps/common/runtime.mk` | `netlist=1` -> `-DNETLIST=1`; `check ?= 1` -> `-DCHECK=$(check)` | `check=0` compiles the result checks out; `NETLIST`/`VCD_DUMP` builds run only the full size |
| `apps/common/util.h` | `PEAK_FLOP_CYCLE(sew)` = `2 * (64/sew) * NR_LANES`; `PRINT_SWEEP(kernel, sew, size, cycles, perf)` prints one `[SWEEP] kernel=… sew=… lanes=… size=… cycles=… flop_cycle=… util=…` line | parsed by `scripts/perf_eval/parse_log.py` |
| `apps/common/script/align_sections.sh` | `ALIGNMENT = 8 * NR_LANES` (`main`: `4 *`) | the AXI beat is `64*NrLanes` bits |
| `apps/common/default_args.mk` | precision tokens and VCD minimum sizes (section 4); `gemv`, `faxpy` | |
| `.gitignore` | `!apps/log/`, `!apps/log/**` (the `*log` rule would hide the `log` app); `/results/`, `build_perf_*/` | `apps/*/data.S` stays ignored by `apps/.gitignore` |

Do not set `ENV_DEFINES` on the command line for a whole `make -C apps` build: it disables `fft`'s
`-DFFT_SAMPLES` special case, which relies on the global `ENV_DEFINES` being empty.

## 3. Measured kernels

### 3.1 Conventions

Every kernel measured by the backend or by `perf_eval` follows these rules.

1. **Precision token.** `def_args_<k>` holds the sizes followed by one or more of `FP64`, `FP32`,
   `FP16`. `apps/Makefile` turns them into `-DFP64=1` etc. Kernels that support one precision only still
   need its token (`"8 1024 FP32"`).
2. **`main.c`** compiles one block per precision, `#if FP64 … #endif`, `#if FP32 …`, `#if FP16 …`, and
   refuses to build without a token:
   ```c
   #if !(FP64 || FP32)
   #error "No precision selected: add FP64 and/or FP32 to def_args_cos in common/default_args.mk"
   #endif
   ```
   (FP32-only kernels: `#if !(FP32)`.)
3. **`gen_data.py`** takes `args = sys.argv[1:]`, separates the precision tokens from the numbers and
   emits only the arrays of the selected precisions. It exits with "Error. Give me …" when a token or a
   size is missing. Data are drawn with `np.random` **without a seed**: every build has new inputs.
4. **Result check.** `#ifndef CHECK` / `#define CHECK 1` / `#endif`, then `if (CHECK) { … }`;
   `check=0` (runtime.mk) disables it. Thresholds are absolute (`similarity_check`: `|a - b| <=
   threshold`): `1e-4` for all floating-point kernels here (`THRESHOLD`, or
   `THRESHOLD_64b`/`THRESHOLD_32b`). Count all mismatches, print the first `MAX_ERR_PRINT`, and
   `return` the error count.
5. **Size sweep.** Without `NETLIST`/`VCD_DUMP`, the kernel runs a power-of-two sweep from size 4 up to
   the full size (the first point warms the I-cache and is marked `warmup=1` by `perf_eval`); with
   `NETLIST` or `VCD_DUMP` only the full size runs:
   ```c
   #if defined(NETLIST) || defined(VCD_DUMP)
     for (uint64_t avl = N_f64; avl <= N_f64; avl *= 2) {
   #else
     for (uint64_t avl = 4; avl <= N_f64; avl *= 2) {
   #endif
   ```
   The last, full-size run leaves the result that is checked.
6. **Performance print.** `<K>_FLOPS` per element (or the kernel's FLOP formula), `performance` in
   FLOP/cycle, utilization against `PEAK_FLOP_CYCLE(sew)`, then `PRINT_SWEEP("<k>", sew, size, cycles,
   performance)`. FLOP rule: every FPnew operation is 1 FLOP, a fused multiply-add 2.
7. **Power window.** Under `VCD_DUMP`, the kernel opens and closes the VCD window by writing the
   `event_trigger` control register; `ara_tb.sv` watches it and calls `$dumpon`/`$dumpoff` on
   `dut.i_ara_soc.i_system`, and `$finish` when the window closes (the program never reaches `tohost`).
   The window is a fixed range of loop iterations inside the steady state:
   ```c
   #ifdef VCD_DUMP
     size_t strip = 0;
   #endif
     while (avl > 0) {
   #ifdef VCD_DUMP
       // VCD window: strips 25..32 (needs len > 32 * VLMAX)
       strip++;
       if (strip == 25)
         *(volatile int64_t *)&event_trigger = +1;
       if (strip == 33)
         *(volatile int64_t *)&event_trigger = -1;
   #endif
   ```
   The `volatile` store keeps the compiler from moving or merging the trigger writes. The window must
   close: below the stated minimum size the stop trigger never fires and the simulation runs to the end
   without a VCD.
8. **Alignment.** Data arrays are aligned to `8 * NR_LANES` bytes (one AXI beat).

### 3.2 Kernels

| Kernel | Precisions | Implementation called by `main.c` | VCD window | Minimum size for the window |
|---|---|---|---|---|
| `faxpy` (not on `main`) | FP64, FP32, FP16 | `faxpy_v64b_unrl`/`_v32b_unrl`/`_v16b_unrl` | iterations 5..12 | `avl > 12 * 2 * VLMAX` |
| `fdotproduct` | FP64, FP32, FP16 | `fdotp_v64b_m8_unrl`/`_v32b_m8_unrl`/`_v16b_m8_unrl`; always reduces, except in `VCD_DUMP` builds | FP64: iterations 8..23; FP32/FP16: 3..7 | FP64 `avl >= 12800` (VLEN 4096); others `avl > 8 * 3 * VLMAX` |
| `gemv` | FP64, FP32, FP16 | `gemv_v64b_m8`/`_v32b_m8`/`_v16b_m8` (column-major) | columns 16..47 | `N > 48`, `M_core >= VLMAX` |
| `fmatmul` | FP64, FP32, FP16 | 4x4 (LMUL=4) variant only | n = 4..12 (4 unrolled iterations) | `N > 12` |
| `fconv2d` | FP64, FP32, FP16; 3x3 and 7x7 | `fconv2d_{3x3,7x7}`, `fconv2d32_*`, `fconv2d16_*`; 3x3 tiles the columns when an input row does not fit one register group | 7x7 only: output-row iterations j = 3..4 (4 rows) | `M >= 20` |
| `exp` | FP64, FP32 | `exp_1xf64_bmark` / `exp_2xf32_bmark`: hoisted (`kernel/exp_hoist.h`) | FP64 strips 25..32, FP32 strips 13..16 | `len > 32 * VLMAX` / `> 16 * VLMAX` |
| `log` | FP64, FP32 | `log_1xf64_bmark` / `log_2xf32_bmark`: hoisted (`kernel/log_hoist.h`) | same as `exp` | same as `exp` |
| `cos` | FP64, FP32 | `cos_1xf64_bmark` / `cos_2xf32_bmark`: hoisted and fused (`kernel/cos_hoist.h`) | same as `exp` | same as `exp` |
| `softmax` | FP32 | `softmax_vec_asm`: assembly with the hoisted `exp` (`lib/exp_asm.h`); pass 3 scales by one reciprocal per strip | strip 5 | `innerSize > 5 * VLMAX` |
| `rmsnorm`, `layernorm` | FP32 | `main`'s intrinsic kernel | the fifth row, whole | `rows >= 6` |
| `swiglu`, `geglu` | FP32 | assembly with the hoisted `exp` (`exp/kernel/exp_hoist.h`) | strips 5..8 of `VLMAX(m1)` | `len >= 9 * VLMAX(m1)` |

- **Hoisted** kernels broadcast their constants into vector registers once, before the strip loop,
  instead of on every strip. The `*_hoist.h` files hold fixed-register asm macros:
  `V<K>_CONST_INIT_F64/F32()` broadcasts the constants into `v16..v29`, `V<K>_F64M1/F32M1(VD, VS)` is
  the hot path; the register contract is at the top of each file and in a comment above each kernel
  that uses them.
- **Fused** `cos`: the multiply/add pairs of the Cephes polynomial are `vfmacc`/`vfmadd`/`vfnmsac`.
- `cos.c`/`exp.c`/`log.c` also keep the intrinsic versions (`*_intr_bmark`); `main.c` does not call
  them.
- FP32/FP16 `faxpy`, `fmatmul`, `fconv2d` and the unrolled `fdotproduct` are element-width copies of
  the FP64 kernels.
- The swept size is also the row stride for `gemv`, `fconv2d`, `softmax` and `fmatmul`, so smaller sweep
  points work on a dense prefix of the data.

Other apps use these kernels too: `conjugate_gradient` calls `gemv_v64b_m8` (A is symmetric, so the
column-major kernel gives A*p; the size must be even), and `fmatmul-loop` uses `fmatmul`'s data names
(`a64`, `b64`, `c64`, `g64`). Apps not listed here (`imatmul`, `iconv2d`, `fconv3d`, `jacobi2d`,
`dropout`, `fft`, `dwt`, `dotproduct`, `pathfinder`, `roi_align`, `lavamd`, …) are `main`'s, without
precision tokens.

### 3.3 Files of a measured kernel

| File | Content on this branch |
|---|---|
| `apps/<k>/main.c` | rules 2, 4, 5, 6 |
| `apps/<k>/kernel/<k>.c` | the kernels of the table, with the VCD window (rule 7) |
| `apps/<k>/kernel/<k>_hoist.h` (`exp`, `log`, `cos`) | the hoisted macros |
| `apps/<k>/script/gen_data.py` | rule 3 |

## 4. `apps/common/default_args.mk`

| Line | Value |
|---|---|
| `def_args_fmatmul` | `"128 128 128 FP64"   # VCD: 128` |
| `def_args_fmatmul-loop` | `"128 128 128 FP64"` |
| `def_args_fconv2d` | `"112 112 7 FP64"` (M N F; F is 3 or 7; M, N multiples of 4) |
| `def_args_gemv` | `"256 256 FP64"   # VCD: 256` |
| `def_args_faxpy` | `"65536 FP64"   # VCD: 16384` |
| `def_args_fdotproduct` | `"16384 FP64 FP32 FP16"   # VCD: 16384` |
| `def_args_exp`, `_cos`, `_log` | `"128 FP64 FP32"`, `"512 FP64 FP32"`, `"512 FP64 FP32"` |
| `def_args_softmax` | `"3 256 FP32"` |
| `def_args_rmsnorm`, `_layernorm` | `"8 1024 FP32"   # rows, hidden size | supports FP32 only` |
| `def_args_swiglu`, `_geglu` | `"4096 FP32"   # supports FP32 only` |

These are CI/check sizes: CI builds every app with them, so each must contain its token and fit CI's
check. Sizes tagged `# VCD: <n>` are the minimum for a power window. The backend's `jobs.py` and
`perf_eval/jobs.py` set their own sizes.

## 5. `scripts/perf_eval/`

The throughput (performance) and verification sweeps: `run_all.sh`, `run_job.sh`, `jobs.py` (job
tables `_PERF` and `_CHECK`), `parse_log.py`. Results go to `results/perf_eval/` and
`results/verification/`, HW builds to `hardware/build_perf_<cfg>`. Jobs are built with
`make -C apps bin/<k> config=<cfg> check=<0|1> "def_args_<k>=<sizes> <PREC>"`. Usage: `perf_eval.md`.

## 6. The backend contract

The backend clones this branch at a pinned commit (`make ara ARA_COMMIT=…`) and relies on:

- `make -C apps bin/<k> config=<cfg> netlist=1 vcd_dump=1 check=0 "def_args_<k>=<sizes> <PREC>"` builds a
  power job: full size only, no check, the VCD window of rule 7 (**every measured kernel must accept its
  precision token**);
- the VCD scope `dut.i_ara_soc.i_system` (`ara_tb.sv`) and the `event_trigger` register;
- `ara_tb.sv` taking the clock from `TCK`;
- the FPU hierarchy of `vmfpu`/FPnew (the backend's `count_flops.py` counts FLOPs from its handshakes),
  so a change of FPU unit types or instance names needs a check of `count_flops.py`;
- the FLOP model of each job in the backend's `jobs.py`, which must match the kernel's instruction
  stream (a cross-check of the counted FLOPs).

A change to a kernel's instruction stream, window or sizes changes the backend's results: re-run the
affected power jobs. A change to the hardware needs a new netlist.

## 7. Adding a kernel (or a precision)

1. Write the kernel; for a fair comparison with NMAra use the same instruction stream as NMAra's kernel
   (hoisted constants, fused operations).
2. `main.c`: rules 2, 4, 5, 6 of section 3.1, copying the structure of `apps/cos/main.c` (two
   precisions) or `apps/swiglu/main.c` (FP32 only).
3. `gen_data.py`: rule 3, copying `apps/cos/script/gen_data.py` or `apps/swiglu/script/gen_data.py`.
4. The VCD window (rule 7) in the kernel's steady-state loop, with a comment stating the window and the
   minimum size; check that the default and the backend sizes are above it.
5. `default_args.mk`: sizes plus precision token(s), `# VCD: <n>` if the default is a VCD size.
6. `perf_eval/jobs.py`: one `_PERF` and one `_CHECK` row per precision.
7. `.github/workflows/ci.yml`: add the app to the `simulate` matrix.
8. Backend: add the job and its FLOP model to the backend's `jobs.py`.
9. Verify: `make -C apps bin/<k>` with the defaults; `make -C hardware simc app=<k>` passes on 2/4/8/16
   lanes; a `vcd_dump=1` build opens and closes the window; `scripts/run-clang-format.py` passes
   (CI checks every file under `apps/`).

## 8. Rebasing onto a newer `main`

Files that differ from `main` (a `main` change to them conflicts or needs a look):
`apps/Makefile`, `apps/common/{default_args.mk,runtime.mk,util.h,script/align_sections.sh}`,
`apps/{cos,exp,log,fconv2d,fdotproduct,fmatmul,gemv,softmax,swiglu,geglu}/` (main.c, kernel, gen_data.py),
`apps/{rmsnorm,layernorm}/{main.c,script/gen_data.py}`, `apps/conjugate_gradient/main.c`,
`apps/fmatmul-loop/main.c`, `hardware/Makefile`, `hardware/include/ara_pkg.sv`, `hardware/src/ara_soc.sv`,
`hardware/tb/{ara_tb.sv,ara_testharness.sv}`, `.gitignore`.
Files that exist only here: `apps/faxpy/`, `apps/{cos,exp,log}/kernel/*_hoist.h`,
`apps/fconv2d/fconv2d{16,32}_{3x3,7x7}.c`, `apps/fmatmul/kernel/fmatmul{16,32}.c`, `apps/gemv/script/`,
`apps/softmax/lib/exp_asm.h`, `scripts/perf_eval/`, this directory.

Resolution rules:

- **`main.c`, `gen_data.py` of a measured kernel**: keep this branch's structure (section 3.1) and port
  `main`'s change into it by hand (e.g. a new threshold or a fixed gold computation).
- **A `main` change to a kernel's math** (e.g. a fixed polynomial in `exp.h`/`cos.h`/`log.h`): port it
  to the matching `*_hoist.h` macro (and `softmax/lib/exp_asm.h` for `exp`) too, instruction by
  instruction, and keep the fused form of `cos`.
- **`default_args.mk`**: keep this branch's lines (tokens, `# VCD:` tags); add `main`'s new apps with a
  token if they are measured kernels.
- **`hardware/`**: take `main`, then re-apply the `64*NrLanes` widths, the `TCK` clock, `LatFCompEW32`
  and the `questa_version` line. Check that `i_system_cut` still matches the `axi` version in
  `Bender.lock`.
- **`vmfpu.sv` and the FPU**: take `main`; tell the backend (FLOP counting and power results may change).
- After the rebase: `git diff main` must show only the differences listed in sections 1-6; build every
  app with its defaults; run the `perf_eval` verification sweep (`--check`); clang-format.

## 9. Relation to the paper's results

- **Throughput.** The `perf_eval` performance sweep of this branch (8 lanes) gives the paper's Ara2
  cycle counts at full size (FP64 and FP16 identical, FP32 within 0.03 %). At mid sizes FP32 cycles
  differ by up to about 3 % (more at the smallest sizes), because `main`'s `vmfpu.sv` (latency-stall
  logic) is newer than the paper's.
- **Netlist.** The paper's Ara2 netlist was synthesized from the record branch `hp/ara-be-64` (commit
  `4ca9cd14`, kept unchanged): older `vmfpu.sv` and `LatFCompEW32 = 4`. Its throughput sweeps used
  `LatFCompEW32 = 5`. A netlist of this branch differs slightly from the paper's.

## 10. Known issues

- **`dwt`, `pathfinder`** `#define CHECK` without `#ifndef`: a "macro redefined" warning with
  `-DCHECK=$(check)`; harmless (warnings are not errors).
- **`conjugate_gradient`** hangs before "Start CGM" in bare-metal simulation, as on `main`.
- **`fmatmul-loop`** needs `argv` (run-time sizes); it does not run in the bare-metal simulation, as on
  `main`.
