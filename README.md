# STEP converter for LayerFirst Lite

[LayerFirst Lite](https://layerfirst.app/design/) is CAD for 3D printing that runs in a browser. To read and write STEP files it uses [Open CASCADE Technology](https://github.com/Open-Cascade-SAS/OCCT) (OCCT). This repository holds the source of the program that does that, and what is needed to build it again, with a changed OCCT if you like.

The converter is a program of its own. Lite loads it when STEP is first used, runs it in a separate worker and exchanges files with it. The rest of LayerFirst is not part of this repository and is not open source.

## Versions

| | |
| --- | --- |
| OCCT | 8.0.2, tag `V8_0_2`, commit `83f9abe9477af36e4ca218e1468068aed052779f`, unmodified |
| Emscripten | 7.0.5 |
| nlohmann/json | 3.11.3, in `third_party` |

Each release is named after the folder Lite loads the converter from, and carries the OCCT source archive it was built from. This is **step-e29d8c8b0ab6**:

| File on the site | SHA-256 |
| --- | --- |
| `step.mjs` | `ad97eb7ff0108b3e335ab174d0dbab6960944fa5d8e90414cdd99fe14a190ba4` |
| `step.wasm` | `3e46abe5b1cf294430b0d8347b51c113aaccad7f359f4503d09c9f02e00fe4cb` |
| `step_worker.mjs` | `c5677d71fc5d04c969dcd5121d1efcb8bbfc5bd5e47a7121e3e20cd96912e1b9` |

`occt-V8_0_2.tar.gz`, SHA-256 `c1b91e83527137a96c2ab272220ee8143ac797576c5fd29c9e7178e23caa98d1`

## Build it

You need [Node.js](https://nodejs.org) 22 or newer, [CMake](https://cmake.org) 3.20 or newer, [Ninja](https://ninja-build.org) and [Emscripten 7.0.5](https://emscripten.org/docs/getting_started/downloads.html), with `em++` and `ninja` on the PATH.

1. Download `occt-V8_0_2.tar.gz` from the release and unpack it. To change OCCT, change it now.
2. In the folder of this repository, run:

```
node web/build.mjs --occt <unpacked OCCT folder> --json third_party --out out
```

The first run takes about ten minutes. It leaves `step.mjs`, `step.wasm` and `step_worker.mjs` in `out`. `--jobs 8` runs more compilers at once.

## Use it in Lite

1. Open [LayerFirst Lite](https://layerfirst.app/design/).
2. Open **This device**, then **Advanced**.
3. Under **Use your own STEP converter**, choose `step.mjs` and `step.wasm` from `out`, both at once.

Lite keeps them in your browser and uses them until you press Reset there. It uses its own copy of `step_worker.mjs`, so changes to that file have no effect in Lite. A `step.mjs` has the same access as the editor, so only load one that you built or trust.

## Licenses

- `main.cpp` and the files in `web`: MIT, see [LICENSE](LICENSE).
- `third_party/nlohmann/json.hpp`: MIT, see [LICENSE.MIT](third_party/nlohmann/LICENSE.MIT).
- OCCT, which is linked into `step.wasm`: [LGPL 2.1](LICENSE.LGPL-2.1.txt) with the [OCCT exception](LICENSE.OCCT-exception.txt).
- `step.wasm` and `step.mjs` also contain parts of the Emscripten runtime (MIT), musl (MIT) and LLVM's C++ runtime (Apache 2.0 with the LLVM exception).

You may modify the converter for your own use, and reverse engineer it to debug your changes.
