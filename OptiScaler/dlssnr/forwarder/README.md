# nvngx.dll_dlssnr.dll

Neural Rendering's snippet resolves the module that owns its caller's return address and refuses
anything whose path does not contain `nvngx.dll` -- the driver core being `_nvngx.dll`. It returns
`FAIL_PlatformError` before it inspects a single argument. OptiScaler installs as `dxgi.dll` or
`winmm.dll`, so it fails that test like anything else would.

This library exists to be named correctly. It does nothing else: it forwards create, evaluate and
release, so the calls into the snippet originate from a module the snippet accepts.

The prebuilt DLL is committed because it is 12 KB, changes almost never, and has to be in the package
for a drop-in build to work at all. To rebuild it:

    cmake -S . -B build -A x64
    cmake --build build --config Release

One detail is load-bearing and not obvious. The forwarder must not `return snippetFn(...)` -- that is a
tail call, the compiler emits a `jmp`, this module's frame disappears, and the snippet then resolves its
caller to whoever called the forwarder. The result goes into a `volatile` local first.

## Model weights

It also serves the Neural Rendering "Model weights" sets. The model DLL reads its weights as resources
(`WEIGHTS_*`) when a feature is created; the forwarder patches only that DLL's import table and answers
from `<folder>\<RESOURCE>.<CRC32 of the stock resource>.bin`. A file is used only when its CRC and size match
the DLL it is read by, otherwise the DLL's own weights are used and a line is logged.

A set may hold `<RESOURCE>.<CRC32>.diff` instead of the full `.bin`: a file with only what the set changed compared with
the weights in the player's own model DLL (layout in `OptiScaler/dlssnr/DlssNr_WeightsDiff.h`: header with sizes and two
CRCs, then the byte-wise difference packed with the Windows Compression API, LZMS). The forwarder adds it to the DLL's
resource in memory and serves the result like a full file. A usable `.bin` wins; one that is missing, of another size or unreadable falls through to the `.diff`. The file is checked
against the real resource (sizes, the DLL's CRC, the CRC of the rebuilt weights); on any failure, including running out
of memory, the DLL's own weights are used and a line says why. Older forwarders ignore `.diff` files and run stock.

Exports:

- `dlssnr_weights_select2(dirA, dirB)`: `WEIGHTS_HT` or `WEIGHTS_PL` (some modified DLSS-NR DLLs) = Model A, Preset A, is served from `dirA`,
  `WEIGHTS_CC_SMALL_FP8*` (Model B, Preset B / Default) from `dirB`. Null or empty = the DLL's own.
  The resource name is matched exactly. Any other `WEIGHTS_*` resource now always runs the DLL's own weights,
  even with a set chosen (one log line); before, one folder was served for every `WEIGHTS_*` resource.
- `dlssnr_weights_select(dir)`: the first version, one folder for both models (kept for older OptiScaler builds).
- `dlssnr_weights_outcome(modelB)`: what the last read of that model's set got (0 = Model A, 1 = Model B), as a number
  (`DlssNr::WeightsOutcome::Kind` in `DlssNr_WeightsOutcome.h`): nothing read yet, in use, or why not (no file for this
  DLL, other weights, damaged, newer file format, cannot unpack, not enough memory, unreadable, no Preset B model in
  this DLL). The menu and the Status page say it in words. It takes no lock, so it never waits on a read.
- `dlssnr_weights_take_log(buffer, size)`: the log lines since the last call.

## Live kernel sets

The forwarder can run another build's GPU kernels and weights on top of the plain FP16 DLL it loads, chosen while
the process runs. The DLL on disk is never changed; nothing is applied unless the loaded module is exactly the known
base and every byte to be changed holds the expected value, otherwise the base runs and a line says why.

- `dlssnr_kernels_select(dir)`: the set folder the next creates use (made by the set packing tool),
  null or empty = the DLL as it is. Returns 1 if a set is chosen, 0 for none. Read and checked at the next create.
- `dlssnr_kernels_retry()`: read a refused set from disk again at the next create. A refused set is otherwise
  remembered until the folder changes (the host selects the same folder before every create).
- `dlssnr_kernels_state()`: what the last create did: 0 none chosen, 1 applied, -1 chosen but refused (base ran),
  -2 the DLL could not be put back (no create runs until it is restored; every create tries again first),
  -3 refused earlier and not read again.
- `dlssnr_kernels_reason(buf, size)`, `dlssnr_kernels_weights(model)`, `dlssnr_kernels_sm()`: why the last create ran
  base (a damaged file is named, without its folder), what weights each model got, the GPU architecture checked.
- Log lines come out through `dlssnr_weights_take_log`.

Around our own D3D12 create only, the two fp8 renaming calls are skipped, the 7 kernel containers handed to the
module registration and their sizes point at the set's copies (placed within 2 GB of the module), and the set's own
weights are served (the weights hook also answers SizeofResource). Everything is put back as soon as the create
returns, so features the game creates itself are not affected. A chosen "Model weights" set is looked up under the CRC of the kernel set's own weights (its files are
<resource>.<CRC32>.bin, one per layout) and served when the file is there with the right size; otherwise the kernel
set's own weights run and the log says so. dlssnr_kernels_weights(model) tells the host what was served. A set is used only if every module has code for the GPU's exact architecture (asked of
the CUDA driver by adapter LUID); otherwise the base runs. The forwarder's own Vulkan and D3D11 creates run the base and log it once per chosen set; the
OptiScaler host logs once and shows the same words on the Kernels page for native Vulkan and for DirectX 11 without
DirectX 12 (kernel sets work in DirectX 12 games only).

A set whose set.txt says `host_kernels=1` (the "Base" pack, for RTX 40 and RTX 50) has no module files and no weights:
its containers are the loaded model DLL's own, its weights stay the DLL's, and the fp8 renaming calls are not skipped.
The register controls of the Kernels page's Parts card are off until the player ticks "Edit registers (advanced)" (`[DlssNr] KernelRegEditing`); turning
it off hides only the editing, a saved "My ..." set still runs when chosen.
A recipe on top of it (`based_on=Base`, `reg.<part>=<registers>`) replaces only the modules it edits; the kernels it
edits are the `_fp8` ones. Its `ptx.<module>.89` / `.120` lines name sources written for that architecture, compiled as
they are (a 120 line is not retargeted from sm_86). A module with no line for the GPU's architecture cannot be edited.
A part with no line is kept as it is and said so; the other parts of the recipe still apply. `container.<module>=<CRC32>`
lines (all seven) are checked against the loaded model DLL before anything is spliced: a mismatch is "another model DLL
build" and Base runs. The forwarder exports `dlssnr_kernels_host_sets` so a page can tell an older forwarder.

Memory: a set's weights are kept once per file content (CRC32 + size), so sets of one weights family share one copy. An
allocation that fails (a set too large for the commit limit) is a refusal with "not enough memory", never an exception
through the model's own call. A test build with `KSET_FAULT_INJECTION` defined can make the put-back fail
(`KSET_FAIL=restore`) to exercise the stuck state.
