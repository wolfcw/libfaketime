# libfaketime

Release version 0.9.14 (November 2026)

## Contents

- [Introduction](#introduction)
- [Installation](#installation)
- [Quick start with the wrapper](#quick-start-with-the-wrapper)
- [Using the preload library](#using-the-preload-library)
- [Advanced time settings](#advanced-time-settings)
- [Compatibility and troubleshooting](#compatibility-and-troubleshooting)
- [Testing on macOS and Linux](#testing-on-macos-and-linux)
- [License](#license) and [Contact](#contact)

## Introduction

libfaketime changes the date and time an application sees without changing the
system clock. It can freeze time at a specific date, start the clock from a
chosen date, or apply an offset such as ten days in the past.

Use it for deterministic builds, debugging time-related issues such as
expired TLS certificates, and testing software for year-2038 compliance.
Start with the `faketime` command, or load the library directly for settings
the wrapper does not expose.

## Installation

Build and test from the checkout:

```sh
make
make test
```

With the default prefix, `make install` places the libraries in
`/usr/local/lib/faketime` and the wrapper in `/usr/local/bin`. Those directories
may require elevated privileges. You can also use the built libraries directly
or set `PREFIX` to a directory you can write to.

By default, the Makefile compiles/links libfaketime for your default system
architecture. If you need to build, e.g., 32-bit files on a 64-bit platform,
please see the notes about CFLAGS and LDFLAGS in src/Makefile.

Since version 0.6, system calls to file timestamps are also intercepted,
thanks to a contribution by Philipp Hachtmann. This is especially useful in
combination with [relative offsets](#relative-offsets), if a
program writes and reads files whose timestamps also shall be faked. If you do
not need this feature or if it confuses the application you want to use FTPL
with, define the environment variable `NO_FAKE_STAT`, and the intercepted stat
calls will be passed through unaltered.

On macOS, the top-level Makefile selects `Makefile.OSX` to build
`libfaketime.1.dylib`. See [README.OSX](README.OSX) for macOS-specific details.

## Quick start with the wrapper

The `faketime` wrapper sets the preload and fake-time variables for the
command it runs. It uses GNU `date` (`gdate` on macOS) to
interpret expressions such as `last Friday 5 pm`.

```sh
faketime 'last Friday 5 pm' /your/command/here
```

The clock starts at the specified time and keeps running. Add `--freeze` to
stop it at that time:

```sh
faketime --freeze 'last Friday 5 pm' /your/command/here
```

The wrapper accepts a calendar date too:

```sh
faketime '2018-12-24 08:15:42' /bin/date
```

Thanks to Daniel Kahn Gillmor for providing these suggestions!

Balint Reczey has rewritten the wrapper in 0.9.5 from a simple shell script
to an efficient wrapper application.

## Using the preload library

### Preload and configure

Set the preload variable and the fake time before launching your application.
On Linux, set `LD_PRELOAD` to the path to the library.

On macOS, use `DYLD_INSERT_LIBRARIES` with the path to the dylib and set
`DYLD_FORCE_FLAT_NAMESPACE` (for example, to `1`).

Here is an example Linux session, including the setting for Java:

```console
$ date
Tue Nov 23 12:01:05 CEST 2016

$ LD_PRELOAD=/usr/local/lib/faketime/libfaketime.so.1 FAKETIME="-15d" date
Mon Nov  8 12:01:12 CEST 2016

$ LD_PRELOAD=/usr/local/lib/faketime/libfaketime.so.1 FAKETIME="-15d" \
    FAKETIME_DONT_FAKE_MONOTONIC=1 java -version
java version "1.8.0_111"
Java(TM) SE Runtime Environment (build 1.8.0_111-b14)
Java HotSpot(TM) 64-Bit Server VM (build 25.111-b14, mixed mode)
```

The basic way of running any command/program with libfaketime enabled is to
make sure the environment variable `LD_PRELOAD` contains the path and
filename of the libfaketime library. This can either be done by setting it once
beforehand:

```sh
export LD_PRELOAD=/path/to/libfaketime.so.1
# Run your command in this shell.
```

Or it can be done by specifying it on the command line itself:

```sh
LD_PRELOAD=/path/to/libfaketime.so.1 your_command_here
```

(These examples are for the bash shell; how environment variables are set may
vary on your system.)

On Linux, library search paths can be set as part of the linker configuration.
`LD_PRELOAD` then also works with relative paths. For example, when `libfaketime.so.1`
is installed as /path/to/libfaketime.so.1, you can add /path/to to an appropriate
linker configuration file, e.g., /etc/ld.so.conf.d/local.conf, and then run
the "ldconfig" command. Afterwards, using `LD_PRELOAD`=`libfaketime.so.1` suffices.

However, also the faked time should be specified; otherwise, libfaketime will
be loaded, but just report the real system time. There are multiple ways to
specify the faked time:

- Set `FAKETIME` directly.
- Point `FAKETIME_TIMESTAMP_FILE` to a configuration file.
- Use `$HOME/.faketimerc` for a per-user default.
- Use `/etc/faketimerc` for a system-wide default.
- See [Intercepting time-setting calls](#intercepting-time-setting-calls) for
  `FAKETIME_UPDATE_TIMESTAMP_FILE` and commands such as `date -s`.

Each configuration file contains a single setting in the same format as
`FAKETIME`. The `FAKETIME` environment variable always takes priority. The
system-wide file is used only if neither the specified timestamp file nor
`$HOME/.faketimerc` exists.

### TCP time control

Set `FAKETIME_SERVER_PORT` to a decimal port from 1 through 65535 before
starting the preloaded process to enable its IPv4 TCP listener. It binds to
`127.0.0.1` by default; only `FAKETIME_REMOTE_ENABLED=1` changes the bind
address to `0.0.0.0`. Missing or invalid ports disable the listener. If the
listener cannot start, including when the port is already in use, an error is
reported and the process continues with its existing time configuration.

Start the application without `FAKETIME` set if it should accept network
updates. For example, on Linux:

```sh
env -u FAKETIME LD_PRELOAD=/path/to/libfaketime.so.1 \
  FAKETIME_SERVER_PORT=12345 /path/to/your-long-running-program
```

From another terminal, send a NUL-terminated time specification (not a
newline-terminated line):

```sh
python3 -c 'import socket; s = socket.create_connection(("127.0.0.1", 12345)); s.sendall(b"2020-01-01 00:00:00\0"); s.close()'
```

Each frame contains at most 255 bytes before the NUL. Time specifications use
the libfaketime format, for example an absolute date, an `@` start-at date, or
a relative offset. Invalid, empty, and oversized frames are ignored. Repeating
the current specification has no effect, so it does not restart a running
clock. An active `%` specification continues following the file on cache
refresh. A valid specification after `STOP_FAKING` resumes faking, including
when it repeats the previous specification.

`STOP_FAKING` is a special frame that makes intercepted clock calls return
their real sampled clock values until another valid time specification arrives.
Existing rate (`x`) and per-call increment (`i`) settings are retained for
resumption; omitting a modifier from a later specification does not clear it.
This does not guarantee independent behavior for waits or other APIs.

The source precedence is: `FAKETIME` present at initialization, then an
accepted network command, then the existing timestamp files. Before the first
valid network command, file configuration remains in effect; after one is
accepted, subsequent file changes do not override it. Network commands,
including `STOP_FAKING`, do not override an initialized `FAKETIME`.

The listener retains up to 64 complete frames and handles up to 16 clients;
connections accepted when all client slots are occupied are closed. When the
queue is full, socket reads pause and TCP backpressure applies. Frames are
consumed in completion order on intercepted clock calls, not immediately on
receipt; across clients this need not match send order. There is no
acknowledgement. A disconnect discards an unfinished frame, but the last
applied setting remains in effect.

After a fork without exec, the child has a copy of the current time state but
no listener, and its inherited pending frames are discarded. An exec that
inherits the port setting can start another listener and conflict with the
original process; a binding failure does not abort it.

The listener has **no authentication or TLS** and supports IPv4 only. Even on
loopback, any local client able to connect can control the process's time;
exposing it on all interfaces allows reachable remote clients to do so. Use
only in trusted environments. The TCP implementation is also included in the
macOS build, but this feature has not been tested on macOS.

### Absolute dates

Use `YYYY-MM-DD hh:mm:ss` for a fixed time, for example
`FAKETIME="2020-12-24 20:30:00"`.

### Start-at dates

(Thanks to a major contribution by David North, TDI in version 0.7)

Use `@YYYY-MM-DD hh:mm:ss` for a running clock with a specific start time, for
example `FAKETIME="@2020-12-24 20:30:00"`.

[Absolute dates](#absolute-dates) freeze the clock at the specified time.
A start-at date gives you a running clock that starts at a chosen date.

If the started process itself starts other (child) processes, they by default
will start with the specified start-at-date again. If this is not what you need,
set the environment variable `FAKETIME_DONT_RESET=1`. Try these examples to see
the difference:

```sh
LD_PRELOAD=src/libfaketime.so.1 FAKETIME="@2000-01-01 11:12:13" \
  FAKETIME_DONT_RESET=1 \
  bash -c 'while [ $SECONDS -lt 5 ]; do date; sleep 1; done'

LD_PRELOAD=src/libfaketime.so.1 FAKETIME="@2000-01-01 11:12:13" \
  bash -c 'while [ $SECONDS -lt 5 ]; do date; sleep 1; done'
```

In the second example, the "date" command will always print the same time,
while in the first example, with `FAKETIME_DONT_RESET` set, time will increment
even though all the "date" commands are new processes.

### Relative offsets

Start a relative offset with `+` or `-`, followed by a number. The default
unit is seconds. Add `m`, `h`, `d`, or `y` for minutes, hours, days, or
365-day years.

- `FAKETIME="-120"` puts the clock two minutes behind real time.
- `FAKETIME="-10m"` puts it ten minutes behind.
- `FAKETIME="+14d"` puts it two weeks ahead.

Use the wrapper or GNU `date` for calendar-aware offsets such as months or
years that account for leap days. This command sets the clock 15 days back:

```sh
LD_PRELOAD=/usr/local/lib/faketime/libfaketime.so.1 FAKETIME="-15d" date
```

Set `FAKETIME_FMT` to a custom `strptime()` format. This option was
contributed by Moreno Baricevic.

```sh
LD_PRELOAD=./libfaketime.so.1 FAKETIME_FMT=%s FAKETIME="`date +%s -d'1 year ago'`" date
LD_PRELOAD=./libfaketime.so.1 FAKETIME_FMT=%s FAKETIME="`stat -c %Y somefile`" date
LD_PRELOAD=./libfaketime.so.1 FAKETIME_FMT=%c FAKETIME="`date`" date
```

## Advanced time settings

### Fractional offsets, clock rates, and increments

Since version 0.8, thanks to a contribution by Karl Chen, fractions can be used
in the specification of time offsets. For example,

`FAKETIME="+1,5h"`

is equivalent to `FAKETIME`="+90m". Please be aware that the fraction delimiter
depends on your locale settings, so actually you might need to use

`FAKETIME="+1.5h"`

You should figure out the proper delimiter, e.g., by using libfaketime on
a command like /bin/date where you immediately can verify whether it worked as
expected.

Also contributed by Karl Chen in v0.8 is the option to speed up or slow
down the wall clock time for the program which is executed using libfaketime.
For example,

`FAKETIME="+1y x2"`

will set the faked time one year into the future and will make the clock run
twice as fast. Similarly,

`FAKETIME="+1y x0,5"`

will make the clock run only half as fast. As stated above, the fraction
delimiter depends on your locale. Furthermore,

`FAKETIME="+1y i2,0"`

will make the clock step two seconds per each time(), etc. call, being
completely independently of the system clock. It helps running programs
with some determinism. In this single case all spawned processes will use
the same global clock without restarting it at the start of each process.

Please note that using "x" or "i" in `FAKETIME` still requires giving an offset
(see [Relative offsets](#relative-offsets)). For example, `+1y x2` is valid.
To specify the rate alone, include a zero offset as in `+0 x2`.

For testing, you should run a command like

```sh
LD_PRELOAD=./libfaketime.so.1 FAKETIME="+1,5y x10,0" \
bash -c 'while true; do echo $SECONDS ; sleep 1 ; done'
```

For each second that the endless loop sleeps, the executed bash shell will
think that 10 seconds have passed ($SECONDS is a bash-internal variable
measuring the time since the shell was started).

(Please note that replacing "echo $SECONDS" e.g. with a call to "/bin/date"
will not give the expected result, since /bin/date will always be started as a
new process for which also libfaketime will be re-initialized. It will show the
correct offset (1.5 years in the future), but no speed-ups or slow-downs.)

For applications that should use a different date & time each time they are
run, consider using the included timeprivacy wrapper shellscript (contributed
by adrelanos at riseup dot net).

### Frozen time and configuration caching

Whenever possible, you should use relative offsets or 'start at' dates,
and not use absolute dates.

Why? Because the absolute date/time you set is fixed, i.e., if a program
retrieves the current time, and retrieves the current time again 5 minutes
later, it will still get the same result twice. This is likely to break
programs which measure the time passing by (e.g., a mail program which checks
for new mail every X minutes).

Using relative offsets or 'start at' dates solves this problem.
libfaketime then will always report the faked time based on the real
current time and the offset you've specified.

Please also note that your default specification of the fake time is cached for
10 seconds in order to enhance the library's performance. Thus, if you change the
content of $HOME/.faketimerc or /etc/faketimerc while a program is running, it
may take up to 10 seconds before the new fake time is applied. If this is a
problem in your scenario, you can change number of seconds before the file is read
again with environment variable `FAKETIME_CACHE_DURATION`, or disable caching at all
with `FAKETIME_NO_CACHE`=1. Remember that disabling the cache may negatively
influence the performance (especially when not using `FAKETIME` environment
but configuration files, such as `FAKETIME_TIMESTAMP_FILE`).

### Following a file timestamp

Based on a proposal by Hitoshi Harada (umitanuki), the "start at" time can now be
set through any file in the file system by setting the `FAKETIME` environment variable
to "%" (a percent sign) and `FAKETIME_FOLLOW_FILE` to the name of the file whose
modification timestamp shall be used as source for the "start at" time.

Usage example:

```sh
# Create a file with a timestamp of December 24, 2009 at 12:34:56.
touch -t 0912241234.56 /tmp/my-demo-file.tmp

# run a bash shell with an endless loop printing the current time
LD_PRELOAD=/path/to/libfaketime.so.1 \
  FAKETIME='%' FAKETIME_FOLLOW_FILE=/tmp/my-demo-file.tmp \
  FAKETIME_DONT_RESET=1 \
  bash -c 'while true ; do date ; sleep 1 ; done'

# now, while the above is running, change the file's timestamp
# (in a different terminal window or whatever)
touch -t 2002290123.45 /tmp/my-demo-file.tmp
```

Setting the environment variable `FAKETIME_FOLLOW_ABSOLUTE`=1 enables a submode
of `FAKETIME_FOLLOW_FILE` behavior where fake time ONLY advances when the follow
file's timestamp advances. In this mode an application that is not subject to
libfaketime `LD_PRELOAD` intercept can absolutely control time for applications
that are hooked by libfaketime. For example, a host application can control the
timestamp of a follow file mapped into a container to implement (relatively)
clean pause/resume behavior for fake time applications running within the
container.

### File timestamp hooks

`FAKE_FILE_TIMESTAMPS` (also enabled by `FAKE_UTIME`) is an opt-in feature.
Its tested contract currently covers timestamp-setting calls such as
`utimensat()` and the timestamp results returned by `stat()`, `lstat()`, and
`nftw()` callbacks. `nftw()` receives a private faked copy of its metadata so
that libc-private stat entry points cannot bypass the virtual timestamp.
`fstatat()` remains callable and is tested for successful operation, but its
result is not promised to carry the same virtual timestamp on every libc:
Linux libc versions use different `__fxstatat()` and time-width symbol paths,
while macOS uses a different dyld interposition model. Applications requiring
this behavior should use `stat()`/`lstat()` until an ABI-specific contract is
provided.

### Changing the clock rate at runtime

Using `FAKETIME_TIMESTAMP_FILE` allows for easily changing the `FAKETIME` setting
while a program is running:

```sh
echo "+0 x1" > /tmp/my-faketime.rc
LD_PRELOAD=libfaketime.so.1 FAKETIME_TIMESTAMP_FILE="/tmp/my-faketime.rc" \
  FAKETIME_NO_CACHE=1 ./some-program &
sleep 10 ; echo "+0 x10" > /tmp/my-faketime.rc
```

Changing the speed of the wall clock time, i.e., using a different 'x' modifier
during run-time, by default can lead to greater jumps that may confuse the
program. For example, if the program has been running for 10 seconds on 'x1',
and then the setting is changed to 'x10', the faked time will look to the
program as if it has been running for more than 100 instead of just more than
10 seconds.

When multiple threads use a timestamp file, replace a complete temporary file
with `rename(2)` rather than overwriting the live file. This gives readers
either complete configuration and avoids exposing a partly-written setting.

Once a configuration file has given a setting, a later re-read that cannot open
the file (it was removed, or no file descriptor is free) or finds it empty keeps
that setting. Earlier versions fell back to `+0`, the real time. Unsetting
`FAKETIME_TIMESTAMP_FILE`, or setting it to an empty string, drops the setting
its file gave at the next re-read.

By setting the environment variable `FAKETIME_XRESET` to any value before the
program starts, transitions between different 'x' modifier values will be
significantly smoothed:

```sh
LD_PRELOAD=libfaketime.so.1 FAKETIME_TIMESTAMP_FILE="/tmp/my-faketime.rc" \
  FAKETIME_NO_CACHE=1 FAKETIME_XRESET=1 ./some-program &
```

Setting `FAKETIME_XRESET` ensures that wall clock time begins to run faster
only after the 'x' modifier has been changed (when increasing it) and also
ensures that the reported faked time does not jump back to past values
(when decreasing it).

Please note that `FAKETIME_XRESET` internally works by resetting libfaketime's
internal time-keeping data structures, which may have side effects on reported
file timestamps. Using `FAKETIME_XRESET` should be considered experimental at
the moment.

### Shared-memory cleanup

libfaketime uses semaphores and shared memory on platforms that support it in
order to sync faketime settings across parent-child processes.

Please note that this does not share the time set by settimeofday (for that
see `FAKETIME_UPDATE_TIMESTAMP_FILE` below).

libfaketime will clean up when it exits properly.
However, when processes are terminated (e.g., by Ctrl-C on command line),
shared memory cannot be cleaned up properly. In such
cases, you should occasionally delete

```text
/dev/shm/faketime_shm_*
/dev/shm/sem.faketime_sem_*
```

manually (or properly automated). Leftover files there from processes that
already have been terminated are not a problem in general, but result in a
libfaketime error the next time a process is started with a process id for
which such a stale semaphore/shared memory exists. Thus, if you run across
the following error message

```text
libfaketime: In ft_shm_create(), shm_open failed: File exists
```

please cleanup /dev/shm as described above. This is especially relevant
for long-running systems (servers with high uptime) and systems on which
a lot of processes are started (e.g., servers handling many containers
or similar virtualization mechanisms).

Use of shared memory can be disabled by setting the `FAKETIME_DISABLE_SHM`
environment variable, or equivalently, passing `--disable-shm` to faketime.

### Intercepting time-setting calls

libfaketime can be compiled with the CFLAG "`-DFAKE_SETTIME`" in order
to also intercept time-setting functions, i.e., clock_settime(),
settimeofday(), and adjtime(). The `FAKETIME` environment
variable will be adjusted on each call.

When the environment variable `FAKETIME_TIMESTAMP_FILE` is set, points to a
writeable (creatable) custom config file and the environment variable
`FAKETIME_UPDATE_TIMESTAMP_FILE` is "1", then the file also is updated on each
call. By this, a common "virtual time" can be shared by several
processes, where each can adjust the time for all.

### Sharing virtual time between independent processes

When libfaketime was compiled with `FAKETIME_COMPILE_CFLAGS`="`-DFAKE_SETTIME`",
it can be configured to support a common time offset for multiple processes.
This for example allows to use "ntpdate" as normal user without affecting
system clock, interactively testing software with different dates or testing
complex software with multiple independent processes that themself use
settime internally.

Example session:

```console
$ export LD_PRELOAD=libfaketime.so.1
$ export FAKETIME_TIMESTAMP_FILE="/tmp/my-faketime.rc"
$ export FAKETIME_UPDATE_TIMESTAMP_FILE=1
$ export FAKETIME_CACHE_DURATION=1 # in seconds
# or: export FAKETIME_NO_CACHE=1

$ date -s "1999-12-24 16:00:00"
Fri Dec 24 16:00:00 CET 1999
$ LD_PRELOAD="" date
Thu Apr  9 15:19:38 CEST 2020
$ date
Fri Dec 24 16:00:02 CET 1999
$ /usr/sbin/ntpdate -u clock.isc.org
 9 Apr 15:18:37 ntpdate[718]: step time server xx offset 640390517.057257 sec
$ date
Thu Apr  9 15:18:40 CEST 2020
```

In another terminal, script or environment the same variables could be set
and the same time would be printed.
This also avoid the need to directly update the rc config file to use
different times, but of course only supports time offsets.

Please note that this feature is not compatible with several other features,
such as `FAKETIME_FOLLOW_FILE`, `FAKETIME_XRESET` and maybe others. After first
settime, offsets will be used in `FAKETIME_TIMESTAMP_FILE`, even if it
initially used advanced time specification options.

### System-wide fake time

David Burley of SourceForge, Inc. reported an interesting use case of applying
libfaketime system-wide: Currently, all virtual machines running inside
an OpenVZ host have the same system date and time. In order to use multiple
sandboxes with different system dates, the libfaketime library can be put into
/etc/ld.so.preload; it will then be applied to all commands and programs
automatically. This is of course best used with a system-wide /etc/faketimerc
file. Kudos to SourceForge, Inc. for providing the patch!

Caveat: If you run a virtual machine, its real-time clock might be reset to the
real world date & time when you reboot. Depending on your `FAKETIME` setting,
this may lead to side effects, such as forced file system checks on each reboot.
System-wide faked time may also lead to unexpected side effects with software
auto-update tools, if the offset between real world time and faked system time
is too large. If in doubt, set your system's date to the faked time and try out
whether everything still works as expected before applying libfaketime
system-wide.

### Limiting by elapsed time or call count

Starting with version 0.9, libfaketime can be configured to not be continuously
active, but only during a certain time interval.

For example, you might want to start a program with the real current time, but
after 5 minutes of usage, you might want it to see a faked time, e.g., a year
in the future.

Dynamic changes to the faked time are alternatively possible by

- changing the `FAKETIME` environment variable at run-time; this is the preferred
  way if you use libfaketime for debugging and testing as a programmer, as it
  gives you the most direct control of libfaketime without any performance
  penalties.

- not using the `FAKETIME` environment variable, but specifying the fake time in
  a file (such as ~/.faketimerc). You can change the content of this file at
  run-time. This works best with caching disabled, but comes at a performance
  cost because this file has to be read and evaluated each time.

The feature described here works based on two pairs of environment variables,

- Elapsed time: `FAKETIME_START_AFTER_SECONDS` and `FAKETIME_STOP_AFTER_SECONDS`.
- Call count: `FAKETIME_START_AFTER_NUMCALLS` and `FAKETIME_STOP_AFTER_NUMCALLS`.

The default value for each of these environment variables is -1, which means
"ignore this value".

To enable fake time from elapsed second 60 until second 300, set:

```sh
FAKETIME_START_AFTER_SECONDS=60
FAKETIME_STOP_AFTER_SECONDS=300
```

The application sees real time before second 60, fake time from second 60
through second 299, and real time again from second 300.

This approach is not as flexible as changing the `FAKETIME` environment variable
during runtime, but may be easier to use, works on a per-program (and not a
per-user or system-wide) scope, and has only a minor performance overhead.

Using the other pair of environment variables, you can limit the activity time
of libfaketime not based on wall-clock seconds, but on the number of
time-related function calls the started program performs. This alternative is
probably only suitable for programmers who either know the code of the program
in order to determine useful start/stop values or want to perform fuzzing
tests.

Both pairs of environment variables can be combined to further restrict
libfaketime activity, although this is only useful in very few scenarios.

Limiting libfaketime activity in this way is not recommended in general. Many
programs will break when they are subject to sudden changes in time, especially
if they are started using the current (real) time and are then sent back into
the past after, e.g., 5 minutes. For example, they may appear to be frozen or
stuck because they are waiting until a certain point in time that, however, is
never reached due to the delayed libfaketime activity. Avoid using this
functionality unless you are sure you really need it and know what you are
doing.

### Limiting by command name

faketime can be instructed to fake time related calls only for selected
commands or to fake time for each command except for a certain subset of
commands.

The environment variables are `FAKETIME_ONLY_CMDS` and `FAKETIME_SKIP_CMDS`
respectively.

Example:

```sh
FAKETIME_ONLY_CMDS=javadoc faketime '2008-12-24 08:15:42' make
```

This runs the "make" command but the time faking will only be applied
to javadoc processes.

Multiple commands are separated by commas.

Example:

```sh
FAKETIME_SKIP_CMDS="javadoc,ctags" faketime '2008-12-24 08:15:42' make
```

This runs `make` and applies fake time to every command it launches except
`javadoc` and `ctags`.

`FAKETIME_ONLY_CMDS` and `FAKETIME_SKIP_CMDS` are mutually exclusive, i.e.,
you cannot set them both at the same time. faketime will terminate with
an error message if both environment variables are set.

### Real time for selected libraries

Some libraries need the real time even while the rest of the program runs
with a fake time. The most common case is TLS: OpenSSL and GnuTLS check a
server certificate's validity dates against the current time, so a fake date
before a certificate's start date fails the handshake with "certificate is
not yet valid", and a fake date after its end date fails with "certificate
has expired".

`FAKETIME_EXCLUDE_LIBS` takes a comma-separated list of shared library names.
When a call that reads the current time comes directly from one of these
libraries, it returns the real time. Calls from everywhere else keep the
fake time.

Example:

```sh
FAKETIME_EXCLUDE_LIBS=libssl.so,libcrypto.so faketime '2008-12-24 08:15:42' curl https://example.com/
```

A name matches a library's file name exactly, or as a prefix followed by a
dot, so `libcrypto.so` matches `libcrypto.so.3`, and `libcrypto` also matches
`libcrypto.3.dylib` on macOS. Directory names are ignored.

This applies to `time()`, `gettimeofday()`, `clock_gettime()`, `ftime()`, and
`timespec_get()`. Sleeps, timers, timed waits, and file timestamps are not
affected. Calls from an excluded library bypass every other setting, so they
are not counted by `FAKETIME_START_AFTER_NUMCALLS` and similar limits.

libfaketime identifies the library from the address the call returns to, so
the library must call the C library itself:

- A statically linked library cannot be excluded. Check with
  `ldd your-program` that, for example, `libcrypto.so.3` is listed. Rust
  programs built with the `vendored` feature of the `openssl` crate link
  OpenSSL statically.
- Libraries that read the time through another library are seen as that
  other library. NSS reads the time through NSPR (`libnspr4.so`), and rustls
  through the Rust standard library compiled into the program, so neither
  can be excluded on its own.
- On macOS, this works for OpenSSL installed as a `.dylib`. It does not
  work for Apple's own TLS frameworks.

Set `FAKETIME_DEBUG=1` to print each call site that receives the real time.

### Spawning an external process

From version 0.9 on, libfaketime can execute a shell command once after a) an
arbitrary number of seconds has passed or b) a number of time-related system
calls has been made by the program since it started. This has two limitations
one needs to be aware of:

- Spawning the external process happens during a time-related system call
  of the original program. If you want the external process to be started
  5 seconds after program start, but this program does not make any time-
  related system calls before run-time second 8, the start of your external
  process will be delayed until run-time second 8.

- The original program is blocked until the external process is finished,
  because the intercepting time-related system call will not return earlier. If
  you need to start a long-running external process, make sure it forks into the
  background.

Spawning the external process is controlled using three environment variables:
`FAKETIME_SPAWN_TARGET`, `FAKETIME_SPAWN_SECONDS`, `FAKETIME_SPAWN_NUMCALLS`.

Security warning: `FAKETIME_SPAWN_TARGET` is passed to a shell. This is an
intentional command-execution feature, not a safe argument-passing interface.
Do not enable it when environment variables can be influenced by an untrusted
user, and do not use it for setuid/setgid programs, privileged daemons, or
other security-sensitive processes. A shell-free argv-based interface would
be required for those use cases. It is provided through
`FAKETIME_SPAWN_EXEC` and `FAKETIME_SPAWN_ARG_1` through
`FAKETIME_SPAWN_ARG_8`. `FAKETIME_SPAWN_EXEC` executes the named file directly
without a shell; numbered arguments must be consecutive, and the shell-based
`FAKETIME_SPAWN_TARGET` and `FAKETIME_SPAWN_EXEC` settings cannot be combined.

Example (using bash on Linux):

```sh
# Set LD_PRELOAD and FAKETIME first.
export FAKETIME_SPAWN_TARGET="/bin/echo 'Hello world'"
export FAKETIME_SPAWN_SECONDS=5
/opt/local/bin/myprogram
```

This will run the "echo" command with the given parameter during the first
time-related system function call that "myprogram" performs after running for 5
seconds.

### Saving and replaying timestamps

For a file that stores a shared time offset, see
[Sharing virtual time between independent processes](#sharing-virtual-time-between-independent-processes).

faketime can save faked timestamps to a file specified by `FAKETIME_SAVE_FILE`
environment variable. It can also use the file specified by `FAKETIME_LOAD_FILE`
to replay timestamps from it. After consuming the whole file, libfaketime
returns to using the rule set in `FAKETIME` variable, but the timestamp processes
will start counting from will be the last timestamp in the file.

The file stores each timestamp in a stream of saved_timestamp structs
without any metadata or padding:

```c
/* Storage format for timestamps written to file. Big endian. */
struct saved_timestamp {
  int64_t sec;
  uint64_t nsec;
};
```

faketime needs to be run using the faketime wrapper to use these files. This
functionality has been added by Balint Reczey in v0.9.5.

### Deterministic random numbers

libfaketime can be compiled with the CFLAG `FAKE_RANDOM` set (see src/Makefile).

This optional feature is currently supported on Linux only.  Do not enable
`FAKE_RANDOM` in the macOS build: the Darwin getentropy() interposition path
cannot safely call the original system implementation and may recurse or
abort during process startup.  Darwin support remains future work.

When compiled this way, libfaketime additionally intercepts calls to the
function getrandom(), which is Linux-specific.

This functionality is intended to feed a sequence of deterministic, repeatable
numbers to applications, which use getrandom(), instead of the random numbers
provided by /dev/[u]random.

For creating the deterministic number sequence, libfaketime internally
uses Bernard Widynski's Middle Square Weyl Sequence Random Number Generator,
see https://mswsrng.wixsite.com/rand.

Pass a 64-bit seed in `FAKERANDOM_SEED`:

```sh
LD_PRELOAD=src/libfaketime.so.1 \
  FAKERANDOM_SEED="0x12345678DEADBEEF" \
  test/getrandom_test
```

Whenever the same seed value is used, the same sequence of "random-looking"
numbers is generated.

**Warning:** Deterministic output breaks the security guarantees of
`getrandom()`, including for cryptographic operations. Use it only for
testing. Never use it in production.

For background and possible future changes to deterministic randomness, see
[issue #275](https://github.com/wolfcw/libfaketime/issues/275).

### Fake process IDs

The optional `FAKE_PID` feature is supported on Linux only. Supplying
`FAKETIME_FAKEPID` in a macOS build can destabilize process startup and cause
an abort because Darwin runtime code relies on the real process identity.
Do not enable it on macOS; Darwin support remains future work.

## Compatibility and troubleshooting

- libfaketime is supposed to work on Linux and macOS.
  Your mileage may vary; some other *NIXes have been reported to work as well.

- libfaketime uses the library preload mechanism of your operating system's
  linker (which is involved in starting programs) and thus cannot work with
  statically linked binaries or binaries that have the setuid-flag set (e.g.,
  suidroot programs like "ping" or "passwd"). Please see your system linker's
  manpage for further details.

- libfaketime supports the pthreads environment. A separate library is built
  (`libfaketimeMT.so.1`), which contains the pthread synchronization calls. This
  library also single-threads calls through the time() intercept because
  several variables are statically cached by the library and could cause issues
  when accessed without synchronization.

  However, the performance penalty for this might be an issue for some
  applications. If this is the case, you can try using an unsynchronized time()
  intercept by removing the `-DPTHREAD_SINGLETHREADED_TIME` from the Makefile and
  rebuilding `libfaketimeMT.so.1`

- Java and other JVM applications can hang unless you set
  `FAKETIME_DONT_FAKE_MONOTONIC=1`. See the example in
  [Preload and configure](#preload-and-configure).

- Rust applications using Tokio's multi-thread runtime also require
  `FAKETIME_DONT_FAKE_MONOTONIC`=1 when they use Tokio timers. Tokio can issue
  direct absolute-monotonic futex system calls, which an `LD_PRELOAD` library
  cannot translate. Without this setting, a faked monotonic epoch can make a
  timer spin or hang. See the bounded diagnostic reproducer for
  [issue #545](test/README-platforms.md#tokio-issue-545-reproducer).

- libfaketime will eventually be bypassed by applications that dynamically load
  system libraries, such as librt, explicitly themselves instead of relying on
  the linker to do so at application start time. libfaketime will not work with
  those applications unless you can modify them.

  This apparently happens a lot in complex run-time environments, e.g., for
  programs written in golang, for some Java Virtual Machine implementations,
  etc. Since libfaketime is effectively bypassed in such situations, there's
  nothing we can do about it. Please consider asking the appropriate developers
  and vendors to implement their runtime environment in a way that supports
  intercepting selected system calls through `LD_PRELOAD`.

- Applications can explicitly be designed to prevent libfaketime from working,
  e.g., by checking whether certain environment variables are set or whether
  libfaketime-specific files are present.

- Runtime compatibility: when a language runtime or framework reports real time,
  first check which clock it uses and whether it dynamically loads its own system
  libraries. A minimal C reproducer using the same clock API is required before
  treating an application-specific report as a libfaketime bug. In particular,
  Go, Python, .NET, Boost.Asio, jemalloc users, Tokio, Proton/Wine, and JVMs may cache
  clocks, use vDSO/direct system calls, load libraries after startup, or combine
  real and faked clock domains. These cases can hang or ignore the preload even
  when the basic libfaketime test suite passes. Keep preload ordering explicit and
  use `FAKETIME_DONT_FAKE_MONOTONIC` when the runtime requires a real monotonic
  clock. Such limitations are compatibility constraints, not a security boundary.

- Allocator startup on glibc (issues #130 and #577): A failed symbol lookup
  during initialization can allocate memory. If an allocator such as jemalloc
  or tcmalloc reads the clock during that allocation, affected builds can
  hang or fail before the application starts.

  Set `FAKETIME_DEBUG_DLSYM`=1 on a short-lived diagnostic command to print
  failed lookups. Use the same libfaketime build and preload order as the
  affected application. If that application aborts before printing the full
  list, start with a simple dynamically linked command:

  ```sh
  LD_PRELOAD=/path/to/libfaketime.so.1 FAKETIME='+0' \
    FAKETIME_DEBUG_DLSYM=1 /usr/bin/true
  ```

  To skip a confirmed missing lookup, set `FAKETIME_IGNORE_SYMBOLS` to the
  comma-separated names printed after "Cannot find symbol: ". Keep version
  suffixes such as @GLIBC_2.2 and omit spaces between names. Recheck the list
  for each libc and build. Skipping a symbol that would resolve can disable
  that API or change which implementation libfaketime uses.

- `CLOCK_MONOTONIC` test: Running "make test" performs a series of tests after
  successful compilation of the libfaketime library. On some platforms, the
  "`CLOCK_MONOTONIC` test" will apparently hang forever. If and only if this
  happens on your platform, add the CFLAG `-DFORCE_MONOTONIC_FIX` to
  src/Makefile and recompile libfaketime. Do not set `FORCE_MONOTONIC_FIX` on
  platforms where the test does not hang.

  If you observe hangs on the `CLOCK_REALTIME` test, add the CFLAG
  `-DFORCE_PTHREAD_NONVER`. Also set this `FORCE_PTHREAD_NONVER` flag in case
  `FORCE_MONOTONIC_FIX` alone does not solve the hang on the MONOTONIC_CLOCK
  test.

  If `FORCE_MONOTONIC_FIX` was not set as a compile-time flag, you can also
  set an environment variable `FAKETIME_FORCE_MONOTONIC_FIX`=1 if you want
  to enable the fix at run-time, or to 0 if you explicitly want to disable
  it. The fix is automatically enabled if libfaketime was compiled on a
  system with glibc as the underlying libc implementation, and a glibc
  version is detected at run-time that is assumed to need this workaround.
  Please use Github issues at https://github.com/wolfcw/libfaketime/issues
  to report any observed hangs during `CLOCK_MONOTONIC` tests and report
  your CPU architecture, libc implementation (e.g., glibc 2.30) and any
  other details that might help (e.g., Linux distribution, use within, e.g.,
  Docker containers etc.).

  Please try to avoid compiling with `FORCE_MONOTONIC_FIX` on platforms that
  do not need it. While it won't make a difference in most cases, depending
  on the specific `FAKETIME` settings in use, it would cause certain
  intercepted functions such as pthread_cond_timedwait() return with a
  time-out too early or too late, which could break some applications.
  Try compiling without `FORCE_MONOTONIC_FIX` first and check whether the
  tests appear to hang. If they do, you can either set the
  `FAKETIME_FORCE_MONOTONIC_FIX` environment variable to 1, or re-compile
  with `FORCE_MONOTONIC_FIX` set.

## Testing on macOS and Linux

The standard test command builds the platform-specific library and runs the
complete functional test suite:

```sh
make test
```

On macOS, the top-level Makefile selects the Darwin makefiles automatically.
Linux builds can be tested in disposable Docker containers without writing
build artifacts into the checkout. The baseline runner accepts a list of
locally available images:

```sh
test/docker_baseline.sh gcc:13-bookworm debian:13 alpine:3.20
```

The CI baseline also exercises `quay.io/centos/centos:stream9` and
`opensuse/tumbleweed:latest` on x86_64 runners. These images may require
`DOCKER_PLATFORM=linux/amd64` when tested from an ARM64 macOS host.

On an ARM64 macOS host, request the target platform explicitly. The dedicated
wrapper also checks each image architecture before starting a container:

```sh
DOCKER_PLATFORM=linux/arm64 test/docker_arm64.sh \
  gcc:13-bookworm debian:13 alpine:3.20
```

An image tagged for another architecture must be replaced with an ARM64 image;
Docker emulation cannot make an image manifest that does not contain ARM64
usable by this runner. Arch Linux can be added once a matching ARM64 image is
available:

```sh
DOCKER_PLATFORM=linux/arm64 test/docker_arm64.sh archlinux:base-devel
```

For memory-safety checks on Linux, the sanitizer runner builds with
AddressSanitizer and UndefinedBehaviorSanitizer and places the sanitizer
runtime before libfaketime in `LD_PRELOAD`:

```sh
DOCKER_PLATFORM=linux/arm64 test/docker_sanitizers.sh gcc:13-bookworm
```

The sanitizer run skips only helper-process checks whose preload arrangements
are incompatible with sanitizer instrumentation. Linux-only features are
reported as skips on macOS; this keeps the common clock, configuration,
process, and lifecycle coverage comparable on both platforms.

### Continuous integration coverage

The GitHub Actions gates cover Linux glibc, musl,
32-bit/time64, ARM64, Fedora, Debian, Rocky Linux, CentOS Stream, openSUSE,
and Arch Linux. The documented C snippets are compiled and run in CI,
including the optional deterministic-random interfaces. The
sanitizer and container jobs are time-bounded and upload their complete test
logs when a run fails.  Runtime-specific checks are deliberately optional:
some language runtimes use vDSO or direct system calls and can bypass
`LD_PRELOAD`/dyld interposition.  Such a bypass is reported as a compatibility
limitation rather than treated as proof of a core libfaketime failure.

Run macOS arm64/arm64e tests locally with `make TEST_DEMO=0 test`.

For a local bounded Linux run, use `test/docker_baseline.sh` with a compatible
image, for example `gcc:13-bookworm`.  Set `DOCKER_PLATFORM=linux/amd64` when
the image architecture must be selected explicitly.  Set
`LIBFAKETIME_RUN_OPTIONAL_RUNTIME_TESTS=1` only when the optional Rust runtime
probe and its toolchain are available.

## License

libfaketime has been released under the GNU General Public License, GPL.
See [COPYING](COPYING) for the license text.

## Contact

Bug reports, feature suggestions, success reports, and patches/pull
requests are highly appreciated:

[libfaketime on GitHub](https://github.com/wolfcw/libfaketime) ·
[Issue tracker](https://github.com/wolfcw/libfaketime/issues)
