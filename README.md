# SaeOS c-sdk

C header generation and development tools for [SaeOS](https://github.com/sae-os/distribution).

## Source layout

| Directory | Contents |
| --- | --- |
| `mkheaders/` | Header generator, templates and Rust bindings |
| `abi/` | Versioned libc symbol lists, one per ABI revision |
| `crt/` | Startup assembly for static executables, PIEs and shared libraries |
| `libc/` | C support code for the runtime |
| `tools/` | Compiler driver and port build script |
| `manifests/` | SDK files installed into the guest |
| `tests/headers/` | Public header compilation check |
| `tests/runtime/` | C library, process, signal and thread tests |
| `tests/loader/` | Dynamic loader tests and shared library fixtures |
| `tests/ports/` | NASM and Make tests |
| `lua/` | Native Lua builds, loader examples and benchmarks |
| `bench/` | Process benchmark and its image overlay |

## Development

Follow the [distribution build guide](https://github.com/sae-os/distribution/blob/main/docs/build.md).
Edit this project at `sources/c-sdk` and run the following from the distribution root.

```sh
make defconfig
make headers_check
make dynamic-sdk     # Build the SDK in target/saeos-sdk/
make c-sdk-test      # Run C programs in QEMU
make ldso-test       # Check dynamic loading on BIOS and UEFI
```

Run `reuse lint` here. Send patches to saeos-devel@googlegroups.com as the
[development guide](https://github.com/sae-os/distribution/blob/main/docs/development.md)
describes, or open a pull request in this repository. For linked changes, test
the combined workspace and name the related series or pull requests.

The [MAINTAINERS](https://github.com/sae-os/distribution/blob/main/MAINTAINERS)
file of the distribution lists who looks after this repository.

## Licensing

See [AUTHORS](AUTHORS), [AGPL-3.0-only](LICENSE) and [file-level terms](REUSE.toml).
