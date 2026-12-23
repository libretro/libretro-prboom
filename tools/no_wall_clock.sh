#!/bin/sh
# The core reads no clock: time comes from the frames the frontend runs.
# Run from the tree's root after a build, with the binary to check:
#
#   make && tools/no_wall_clock.sh prboom_libretro.so
#   make platform=win CC=x86_64-w64-mingw32-gcc && \
#      NM=x86_64-w64-mingw32-nm OBJDUMP=x86_64-w64-mingw32-objdump \
#      tools/no_wall_clock.sh prboom_libretro.dll
#
# Three checks, each of which fails the run:
#   1. no object of the core's own (everything outside
#      libretro/libretro-common) refers to a clock, a sleep or a timed
#      wait, or to a libretro-common wrapper of one;
#   2. the linked core imports none of them;
#   3. the sources use no cycle counter, and the frontend's perf
#      interface only inside PRBOOM_RENDER_PROFILE.

BIN=${1:?usage: tools/no_wall_clock.sh <built core>}
NM=${NM:-nm}
OBJDUMP=${OBJDUMP:-objdump}
fail=0

# libc and Win32 (a leading _ or __imp_ and a 32/64 suffix are stripped)
CLOCKS='time|clock|gettimeofday|clock_gettime|clock_getres|clock_nanosleep|
nanosleep|usleep|sleep|localtime|localtime_r|localtime_s|gmtime|gmtime_r|
gmtime_s|ctime|ctime_r|asctime|strftime|wcsftime|ftime|mktime|tzset|
timespec_get|times|getrusage|alarm|setitimer|getitimer|timer_create|
timer_settime|timerfd_create|pthread_cond_timedwait|sem_timedwait|
pthread_mutex_timedlock|mach_absolute_time|mach_wait_until|
GetTickCount|QueryPerformanceCounter|QueryPerformanceFrequency|
timeGetTime|timeBeginPeriod|Sleep|SleepEx|GetSystemTime|GetLocalTime|
GetSystemTimeAsFileTime|GetSystemTimePreciseAsFileTime|
GetTimeZoneInformation|QueryUnbiasedInterruptTime|NtDelayExecution|
NtQuerySystemTime|CreateWaitableTimerA|CreateWaitableTimerW|
CreateWaitableTimerExW|SetWaitableTimer'
# libretro-common's own
WRAPPERS='retro_sleep|retro_sleep_us|rtime_[a-z_]*|scond_wait_timeout|
retro_eventcount_commit_wait_timeout|fill_dated_filename|
fill_str_dated_filename|strftime_am_pm|cpu_features_get_time_usec|
cpu_features_get_perf_counter'
CLOCKS=$(printf %s "$CLOCKS" | tr -d '\n')
WRAPPERS=$(printf %s "$WRAPPERS" | tr -d '\n')

# What the 64-bit Windows core still imports, all from code it never
# runs: ld cannot drop a function there (its .pdata entry holds it), so
# these libretro-common functions are linked though nothing calls them.
#   strftime, time            file/file_path.c (fill_dated_filename)
#   localtime, tzset, GetTimeZoneInformation, GetSystemTimeAsFileTime
#                             time/rtime.c
#   Sleep                     time/rtime.c, rthreads/rthreads.c (scond),
#                             rthreads/retro_eventcount.c (a yield while
#                             another thread initialises it, and a
#                             wait handle gone bad), and mingw's CRT
# Check 1 still holds the core's own objects to none of them.
WIN_ALLOW='strftime|time|localtime|tzset|GetTimeZoneInformation|GetSystemTimeAsFileTime|Sleep'

norm() {
   sed -e 's/@.*//' -e 's/^__imp_//' -e 's/^_*//' -e 's/\(32\|64\)$//' \
       -e 's/^\(time\|localtime\|gmtime\|ctime\|ftime\|mktime\)_s$/\1/'
}

# 1. the core's objects
for o in $(find . -name '*.o' -not -path './libretro/libretro-common/*' \
      -not -path './tests/*' | sort); do
   bad=$($NM -u "$o" 2>/dev/null | awk '{print $NF}' | norm \
      | grep -xE "$CLOCKS|$WRAPPERS" | sort -u | tr '\n' ' ')
   if [ -n "$bad" ]; then
      echo "no_wall_clock: $o refers to: $bad"
      fail=1
   fi
done
if [ -z "$(find . -name '*.o' -not -path './tests/*' | head -n 1)" ]; then
   echo "no_wall_clock: no objects found; build the core first"
   fail=1
fi

# 2. the linked core
case "$BIN" in
*.dll)
   imports=$($OBJDUMP -p "$BIN" | awk '/^\t[0-9a-f]+\t? +[0-9]+ +[A-Za-z_]/{print $NF}' \
      | norm | sort -u)
   allow="$WIN_ALLOW" ;;
*)
   imports=$($NM -D -u "$BIN" | awk '{print $NF}' | norm | sort -u)
   allow='' ;;
esac
if [ -z "$imports" ]; then
   echo "no_wall_clock: could not read the imports of $BIN"
   fail=1
fi
bad=$(printf '%s\n' "$imports" | grep -xE "$CLOCKS|$WRAPPERS")
[ -n "$allow" ] && bad=$(printf '%s\n' "$bad" | grep -vxE "$allow")
if [ -n "$bad" ]; then
   echo "no_wall_clock: $BIN imports: $(echo $bad)"
   fail=1
fi

# 3. the sources
SRCS=$(find src libretro -name '*.[ch]' -not -path 'libretro/libretro-common/*' \
   -not -path 'src/hw/vulkan-headers/*')
bad=$(grep -nE 'rdtsc|rdtscp|cntvct_el0|mftb|__builtin_readcyclecounter' $SRCS)
if [ -n "$bad" ]; then
   echo "no_wall_clock: a cycle counter:"; echo "$bad"
   fail=1
fi
bad=$(awk '
   FNR == 1 { depth = 0; prof = 0 }
   /^[ \t]*#[ \t]*if/ { depth++
      if (!prof && $0 ~ /PRBOOM_RENDER_PROFILE/) prof = depth }
   /^[ \t]*#[ \t]*endif/ { if (prof == depth) prof = 0; depth-- }
   !prof && /GET_PERF_INTERFACE|get_time_usec|get_perf_counter|I_RenderProfileUsec\(/ \
      && !/^[ \t]*(\/\*|\*)/ { print FILENAME ":" FNR ": " $0 }
   ' $SRCS)
if [ -n "$bad" ]; then
   echo "no_wall_clock: a timer outside PRBOOM_RENDER_PROFILE:"; echo "$bad"
   fail=1
fi

[ $fail -eq 0 ] && echo "no_wall_clock: $BIN reads no clock"
exit $fail
