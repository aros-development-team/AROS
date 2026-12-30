# Rust cross compiler for AROS

`tools-crosstools-rust` builds a host `rustc` (plus `cargo` and, on request,
`bindgen`) with a Rust standard library for the AROS target of the current
build, and installs it into `$(CROSSTOOLSDIR)/bin`. It is enabled with
`configure --enable-rust` (`--with-rust-version=` picks the release, see
`../rust.cfg`) and works with both the gnu and the llvm AROS toolchains: rustc
only ever reaches the target C driver through the
`$(CROSSTOOLSDIR)/bin/<cpu>-aros-cc` wrapper written here.

## How it is built

* The upstream source release `rustc-<ver>-src.tar.xz` is fetched from
  static.rust-lang.org with the AROS fetch macro and patched with
  `rustc-<ver>-src-aros.diff`.
* A binary release of the same version (`rustc`, `rust-std`, `cargo` for the
  build machine) is fetched the same way and used as the stage0 compiler:
  rust's bootstrap accepts the same or the previous minor release, so no
  network access beyond the fetches is needed (the source tarball vendors
  every crate).
* `x.py build --stage 1 compiler library` then `x.py install --stage 1`, with
  a generated `bootstrap.toml`. LLVM is built from the bundled sources with
  only the X86 and the target CPU backends.
* `tools-crosstools-rust-bindgen` and `tools-crosstools-rust-cbindgen` install
  bindgen-cli and cbindgen from crates.io with the freshly installed cargo
  (these need network access, and bindgen needs a libclang at run time: the
  llvm toolchain provides one, with the gnu toolchain the host's is used - see
  `RUST_LIBCLANG_PATH` in `../rust.cfg`, or point `LIBCLANG_PATH` at one).
* `workbench/libs/mesa/libnak` uses all of this to build mesa's NAK and NIL
  (the Rust parts of the NVK Vulkan driver) as AROS link libraries.
* `tools-crosstools-rust-check` links a std program for the target and fails
  if the AROS executable has undefined symbols.
* `tools-crosstools-rust-abicheck` (`abicheck.sh`) compares the size and
  alignment of each type in `abi-types.txt` (the C types the AROS `libc`
  patches restate in Rust) with the AROS C headers. It checks the `libc`
  inside the installed std and the crate store's copy, and
  `contrib-rust-crates-abicheck` checks the contrib store's copy. Nothing
  runs on the target: both sides are compiled to objects and their symbol
  sizes compared. `rust-crates-config` and `contrib-rust-crates-config`
  depend on these checks, so no Rust program builds against a `libc` that
  disagrees with the headers. When a C header changes, update every `libc`
  patch (`rustc-*-aros.diff`, `crates/libc-*-aros.diff` and the contrib
  store's) and add any new type to `abi-types.txt`.
* std is not rebuilt when only a vendored crate's patch changes: cargo never
  looks at vendored sources again, and `fetch.sh` applies a patch only once.
  After changing the `libc` part of `rustc-*-aros.diff`, make the same change
  in the unpacked `vendor/libc-*` (or unpack again, which rebuilds
  everything), then remove `stage1-std/<target triple>` under the build
  directory and the `.installflag-rust-*` file so `tools-crosstools-rust`
  builds std again. A crate store's copy is refreshed by removing it, its
  copied patch and its `.applied`/`.unpacked` markers.

`crosstools-rust-create-patch` regenerates the diff from a patched source
tree, as for the other crosstools.

## What the patch adds

* Built-in targets `x86_64-unknown-aros`, `i686-unknown-aros`,
  `arm-unknown-aros-eabihf`, `aarch64-unknown-aros`, `riscv64gc-unknown-aros`,
  `m68k-unknown-aros` and `powerpc-unknown-aros`
  (`compiler/rustc_target/src/spec/base/aros.rs`). AROS executables are
  relocatable ELF objects, so: static relocation model, no PIC/PIE, no ELF
  TLS (`thread_local!` uses pthread keys), `panic = abort` with no unwinder,
  `-Wl,--no-gc-sections` after rustc's own flags, and `crt-static` is not
  claimed (the AROS driver drops posixc.library's link library when it sees
  `-static`). x86_64 uses the large code model and riscv64 the medium one,
  like the C toolchain. Only x86_64 and riscv64 have been built here.
* A `libc` crate module for AROS (`vendor/libc-0.2.185/src/unix/aros`):
  types and structures from the SDK headers, constants generated from them
  with the target compiler, and, with their C symbol names, what the AROS C
  library does not have: sockets through bsdsocket.library (one library base
  per thread, opened on first use), `poll()` over `WaitSelect()`,
  `getaddrinfo()` through the stack's resolver, `mmap()` emulated with
  allocated memory, and ENOSYS stubs for the rest (fork, pwrite, ...) so
  that std's shared unix code links. This crate is the only one that
  defines these symbols; the libc crate in `crates/`, which programs build
  against, declares them.
* Processes (`std::process::Command`): the C library's `vfork()` runs the
  child's side on the calling task up to `execve()`, so that side is kept to
  the descriptor moves and `chdir()`; one task spawns at a time. A program
  named without a directory is looked for in `PATH`, then in the command
  path of the shell the program was started from, then in `C:`. `PATH` and
  other path lists are in the C library's form (`/Volume/directory`, colon
  separated): `std::env::split_paths()` and `join_paths()` convert to and
  from AROS paths. The output of a child is read with a thread per pipe.
  `std::env::current_exe()` asks dos.library, and a program started from a
  shell that aborts (a panic) ends with return code 20 instead of the C
  library's requester.
* What a compiler that runs on AROS needs (`contrib/development/compilers/rust`
  builds it from this tree): the Cranelift code generator can be linked into
  rustc (`cranelift` feature of rustc, `builtin` feature of
  `rustc_codegen_cranelift`), and emits non-PIC code with absolute data
  references for AROS; a proc macro crate is linked as a program, which the
  compiler runs and exchanges the proc macro bridge's messages with over
  pipes (`library/proc_macro/src/bridge/remote.rs`); rustc finds its sysroot
  from its own path, runs the compilation on the program's task on a stack
  of its own (`__stack`), and grows that stack through exec's
  `NewStackSwap()` (the `stacker` crate); the jobserver's tokens stay inside
  the process. On AROS itself the default linker is `<cpu>-aros-gcc`.
* Sections: one for all code and one per kind of data in each object
  (`function_sections` is off). The loader allocates every section
  separately and nothing is garbage collected at link time.
* std as a unix-family target: errno through `__stdc_geterrnoptr()`, the
  environment through `__stdcio_get_environptr()`, `arc4random_buf` for
  randomness, `pthread_setname_np` for thread names, `T:` as the temporary
  directory, argv[0] as the current executable, positional reads emulated
  with lseek, and the platform lists of `sys/fs` and `sys/fd` extended for
  what the AROS C library lacks (`readdir_r`, `futimens`, vectored I/O, ...).

## Known limitations

* `std::process::Command` starts programs with the C library's `vfork()`
  and `execve()`: `pre_exec` closures and `chroot` are refused, a child
  always counts as having exited (there are no signals to end it), and a
  program that exits while one of its threads is blocked reading a pipe
  waits for that thread.
* bsdsocket.library accepts calls on a base only from the task that opened
  it, and finds a socket only through the base that holds it: a socket works
  on the thread that created or accepted it, and another thread gets EBADF.
  The sockets of x86_64 and riscv64 are implemented; the other CPUs have the
  stubs. `poll()` reports descriptors that are not sockets of the calling
  thread as ready.
* `mmap()` cannot provide writable shared file mappings, `MAP_FIXED` or
  `PROT_NONE` (ENOTSUP), and `munmap()` releases whole mappings only.
* Binaries carry std and must not be fully stripped (the AROS loader needs
  the relocations' symbols); `$(TARGET_STRIP)` (`--strip-unneeded`) is safe.
* Build-machine paths are remapped (`RUST_REMAP_FLAGS` in `../rust.cfg`)
  for the crates built in the tree.
* Verified on hosted AROS x86_64: threads, channels, mutexes, time, HashMap,
  files and directories, TCP and UDP over loopback, name resolution, and
  `mmap()`.
