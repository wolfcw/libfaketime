# Compatibility test matrix

Run the common clock, configuration, process, and lifecycle tests on native
macOS locally. GitHub Actions runs the Linux jobs.

| Target | Required mode | Additional coverage |
| --- | --- | --- |
| macOS arm64/arm64e | native `make test` | dyld interpose, Mach clocks, universal library |
| Debian/Fedora/Rocky/Arch x86_64 | Docker baseline | glibc waits, timerfd, semaphores, filesystem hooks |
| Alpine | Docker baseline | musl feature guards and symbol availability |
| Debian ARM64 | Docker/QEMU baseline | ARM64 ABI and preload behavior |
| Debian 32-bit | Docker/QEMU baseline | time32/time64 contract and symbol versions |
| Fedora x86_64 | sanitizer image | ASan/UBSan, sanitizer-first preload ordering |
| Linux x86_64 | Valgrind runner | resource ownership and leak checks |

Filesystem ABI probes must be interpreted together with the reported
`time_t_bits`, `timespec_sec_bits`, `stat_size`, and libc values. A successful
compile alone does not establish that a particular `stat64` or `__fxstatat`
symbol is available at runtime.

CentOS 7/RHEL-compatible, language-runtime, GUI, and Proton/Wine checks are
optional integration investigations. They must be time-bounded and include a
minimal reproducer before becoming release gates.

## Debian ARM package investigation

Reports such as [#505](https://github.com/wolfcw/libfaketime/issues/505) must
first distinguish the distribution package from an in-tree build. On the
target ARM device, discover the packaged preload library through package
metadata rather than assuming a multiarch path:

```sh
package_lib=$(dpkg-query -L libfaketime | grep '/libfaketime\.so\.1$' | head -n 1)
test -n "$package_lib"
FAKETIME='@2020-06-15 12:00:00' LD_PRELOAD="$package_lib" date +%Y
FAKETIME='@2020-06-15 12:00:00' LD_PRELOAD="$PWD/src/libfaketime.so.1" date +%Y
```

Record the package version, architecture, selected path, dynamic loader
diagnostics, and both results. A host without binfmt/QEMU support cannot run an
`arm/v7` container; perform this probe on native ARM or an emulation-enabled
Docker host instead of interpreting an `exec format error` as a libfaketime
failure.

## Legacy loader investigation

Issues [#438](https://github.com/wolfcw/libfaketime/issues/438),
[#520](https://github.com/wolfcw/libfaketime/issues/520), and
[#521](https://github.com/wolfcw/libfaketime/issues/521) concern older glibc
loaders and pthread implementations. Reproduce them only in a disposable
CentOS 7/RHEL-compatible environment and record the loader, glibc, kernel,
architecture, preload order, and selected monotonic workaround. Use bounded
settings such as:

```sh
FAKETIME_LOADER_TEST_ITERATIONS=3 \
FAKETIME_LOADER_TEST_TIMEOUT=10 \
make TEST_DEMO=0 test
```

An observed timeout is a diagnostic result, not a reason to enable a legacy
workaround globally. Compare shared-memory and `FAKETIME_DISABLE_SHM=1` runs
before changing the production initialization path.

## Runtime integration policy

Every supported build must pass the native functional suite with the preload
library loaded into a short-lived dynamically linked process. The suite covers
constructor re-entry, fork/exec inheritance, repeated loader initialization,
and the command-line `faketime` launcher. These checks are intentionally kept
separate from compiler or libc feature probes: a successful link does not prove
that the dynamic loader can safely initialize the interposer.

When adding a runtime-specific regression, first add a minimal C or shell
reproducer under `test/` and run it locally on native macOS and on at least
one glibc and one musl Linux target where applicable. Keep launch timeouts
bounded and avoid asserting distribution-specific diagnostic text. Runtime
integrations that need an interpreter, GUI, or proprietary loader remain
informational until a portable CI fixture is available.

## Optional runtime integrations

The open reports for Tokio (#545), Proton/Wine (#544), .NET (#492), jemalloc
(#478), Python (#430), Boost.Asio (#431), and Go (#474, #481) must first be
reduced to a small dynamically linked process. Capture whether the runtime
uses vDSO, direct system calls, a dynamically loaded libc, or a different
clock domain. A runtime that bypasses interposition is a compatibility
limitation, not evidence that the core clock hooks are incorrect.

For local compatibility investigations, use the same fixed-time probe with
each runtime rather than comparing human-readable diagnostics:

```sh
FAKETIME='@2020-06-15 12:00:00' LD_PRELOAD=../src/libfaketime.so.1 \
  python3 -c 'import time; print(int(time.time()))'
```

Repeat the probe for Python, Ruby, Perl, Java, and Go where installed. Static
executables, setuid programs, GUI launchers, Wine/Proton, and seccomp-constrained
programs remain informational unless a supported loader path and deterministic
CI fixture are available.

## CI timing demonstrations

The Docker baseline invokes the functional suite with `TEST_DEMO=0`. This keeps
the release gate bounded while retaining the longer `test.sh` and `test_OSX.sh`
demonstrations for local runs via the default `TEST_DEMO=1` setting.

When diagnosing a timeout, record the final `Test Suites summary` first and
investigate the optional demonstrations separately.

For legacy loader investigations, increase or reduce the bounded repetition
without changing the production library:

```sh
FAKETIME_LOADER_TEST_ITERATIONS=25 FAKETIME_LOADER_TEST_TIMEOUT=10 make TEST_DEMO=0 test
```

The loader suite reports these values together with libc and kernel details so
old-glibc failures can be compared with current distributions.

The Rust/async compatibility probe is opt-in and bounded. Run it only when a
Rust toolchain is installed:

```sh
LIBFAKETIME_RUN_OPTIONAL_RUNTIME_TESTS=1 make TEST_DEMO=0 test
```

The probe distinguishes a runtime clock bypass from a failed or hanging
libfaketime process; the former is informational.

### Tokio issue #545 reproducer

`test/docker_tokio_issue_545.sh` is a separate, opt-in Docker environment for
the multi-thread Tokio report in [#545](https://github.com/wolfcw/libfaketime/issues/545).
It pins Rust 1.99 and Tokio 1.53.1, builds the reported `Runtime::new()`
fixture, and compares Tokio sleep with `std::thread::sleep` using fixed,
relative, normal-library, MT-library, and monotonic-bypass configurations.

```sh
TOKIO_545_TIMEOUT_SECONDS=8 test/docker_tokio_issue_545.sh
```

Each case is bounded and reported even if another case times out. The script
is diagnostic by default; set `TOKIO_545_REQUIRE_PASS=1` to return failure for
any incomplete case. It is intentionally not a regular CI job because it
downloads a Rust image and Cargo dependencies while building its disposable
image.

Proton/Wine checks are also opt-in and must be run with a disposable prefix,
an explicit timeout, and a minimal reproducer. They are not release gates
until a deterministic fixture is available.

## Time-model issue disposition

Timezone and semantic reports such as #385, #444, #461, #410, #393, #414,
and #470 should not be addressed by changing parsing or clock conversion
implicitly. Before implementation, specify the expected behavior for UTC
offsets, DST transitions, combined relative spans, TAI/leap seconds, QEMU
guests, and shell variables. Add a cross-platform contract test first; retain
the current behavior for cases without a stable Linux/macOS contract.

## Release checklist

Before treating a change as release-ready, verify:

1. macOS arm64/arm64e builds and passes the full functional suite.
2. Current glibc x86_64, Debian i386/time64, ARM64, and Alpine/musl pass the
   functional suite with bounded completion.
3. Fedora sanitizer and Valgrind checks complete without resource errors.
4. ABI probes identify the selected libc and time-width variant.
5. Optional runtime probes are reported separately from mandatory gates.
6. Parser boundary seeds under `test/fuzz/` have been exercised with bounded
   sanitizer or fuzzing runs, and no generated artifacts are left in the tree.
7. `test/release_check.sh` passes from a clean checkout.
