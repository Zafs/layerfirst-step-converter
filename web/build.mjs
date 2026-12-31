// SPDX-License-Identifier: MIT. Copyright (c) 2026 LayerFirst CAD Contributors.
/**
 * Builds the STEP converter for browsers from an OpenCASCADE source folder.
 *
 *   node build.mjs --occt <OpenCASCADE source> --json <folder with nlohmann/json.hpp> --out <folder>
 *   node build.mjs --occt <OpenCASCADE source> --object step_converter.o --out <folder>
 *
 * The first compiles main.cpp and also leaves step_converter.o in the output folder. The second needs no main.cpp.
 * --work <folder>  where the libraries are built (default: work next to the output); a second run only rebuilds changes
 * --jobs <n>       compilers at the same time
 * Needs CMake, Ninja and the Emscripten version named below, with `em++` on the PATH.
 */
import { execFileSync } from 'node:child_process';
import { copyFileSync, existsSync, mkdirSync, readdirSync, realpathSync } from 'node:fs';
import path from 'node:path';

const EMSCRIPTEN = '7.0.5';
const here = import.meta.dirname, args = process.argv.slice(2);
const option = (name, fallback) => { const i = args.indexOf(`--${name}`); return i < 0 ? fallback : args[i + 1]; };
const folder = (name) => { const v = option(name); return v && path.resolve(v).replaceAll('\\', '/'); };
const occt = folder('occt'), out = folder('out'), object = folder('object'), json = folder('json');
if (!occt || !out || (!object && !json)) throw new Error('Use: --occt <source> --out <folder>, and --json <folder> or --object <file>.');
const work = folder('work') ?? `${out}/work`, prefix = `${work}/occt-install`, jobs = option('jobs', '4');
const shell = process.platform === 'win32';
const quote = (a) => (shell && /[ ()&]/.test(a) ? `"${a}"` : a);
const run = (cmd, list, capture) => execFileSync(cmd, shell ? list.map(quote) : list, { stdio: capture ? 'pipe' : 'inherit', shell, encoding: 'utf8' });

const version = /(\d+\.\d+\.\d+)/.exec(run('em++', ['--version'], true))?.[1];
if (version !== EMSCRIPTEN) console.warn(`This was made with Emscripten ${EMSCRIPTEN}; here is ${version}. An object file may not link.`);
const cache = run('em-config', ['EMSCRIPTEN_ROOT'], true).trim().replaceAll('\\', '/');
const toolchain = `-DCMAKE_TOOLCHAIN_FILE=${cache}/cmake/Modules/Platform/Emscripten.cmake`;
// OpenCASCADE writes the names of its source files into the program. They must not carry this computer's folders.
const named = (dir, name) => [...new Set([dir, existsSync(dir) ? realpathSync.native(dir).replaceAll('\\', '/') : dir])].map((d) => `-ffile-prefix-map=${d}=${name}`);
const map = [...named(occt, 'occt'), ...named(work, 'build'), ...named(path.resolve(here, '..').replaceAll('\\', '/'), 'converter')].join(' ');
const configure = (source, build, list) => run('cmake', ['-S', source, '-B', build, '-G', 'Ninja', toolchain, '-DCMAKE_BUILD_TYPE=Release', ...list]);

const modules = ['ApplicationFramework', 'DataExchange', 'Draw', 'FoundationClasses', 'ModelingAlgorithms', 'ModelingData', 'Visualization', 'DETools'];
const unused = ['FREETYPE', 'TK', 'OPENGL', 'GLES2', 'XLIB', 'VTK', 'TBB', 'RAPIDJSON', 'DRACO', 'FREEIMAGE', 'FFMPEG', 'OPENVR', 'EIGEN'];
configure(occt, `${work}/occt`, [
  '-DBUILD_LIBRARY_TYPE=Static', '-DBUILD_ADDITIONAL_TOOLKITS=TKDESTEP TKXCAF TKDESTL TKBO TKPrim TKMesh', '-DBUILD_DOC_Overview=OFF', `-DINSTALL_DIR=${prefix}`, `-DCMAKE_INSTALL_PREFIX=${prefix}`,
  '-DINSTALL_DIR_LAYOUT=Unix', '-DINSTALL_DIR_LIB=lib', '-DINSTALL_DIR_INCLUDE=include/opencascade',
  ...modules.map((m) => `-DBUILD_MODULE_${m}=OFF`), ...unused.map((m) => `-DUSE_${m}=OFF`),
  // One OpenCASCADE file needs <mutex> without asking for it. There are no signals in a browser, and preparing for them would slow down every step.
  `-DCMAKE_CXX_FLAGS=-fwasm-exceptions -UOCC_CONVERT_SIGNALS -include mutex ${map}`, `-DCMAKE_C_FLAGS=-fwasm-exceptions ${map}`, '-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG', '-DCMAKE_C_FLAGS_RELEASE=-O2 -DNDEBUG',
]);
run('cmake', ['--build', `${work}/occt`, '--target', 'install', '-j', jobs, '--', '-k', '0']);

const build = `${work}/${object ? 'link' : 'converter'}`;
configure(here.replaceAll('\\', '/'), build, [`-DOCCT_PREFIX=${prefix}`, `-DJSON_INCLUDE=${json ?? ''}`, `-DSTEP_OBJECT=${object ?? ''}`, `-DCMAKE_CXX_FLAGS=${map}`]);
run('cmake', ['--build', build, '-j', jobs]);

mkdirSync(out, { recursive: true });
for (const name of ['step.mjs', 'step.wasm']) copyFileSync(`${build}/${name}`, `${out}/${name}`);
copyFileSync(path.join(here, 'step_worker.mjs'), `${out}/step_worker.mjs`);
if (!object) {
  // The relinkable object must include the entire converter, including TrueForm.
  const dir = `${build}/CMakeFiles/step.dir`;
  const objects = readdirSync(dir, { recursive: true }).filter(f => /\.cpp\.(o|obj)$/.test(f)).map(f => path.join(dir, f));
  run('em++', ['-r', ...objects, '-o', `${out}/step_converter.o`]);
}
console.log(`Built in ${out}`);
