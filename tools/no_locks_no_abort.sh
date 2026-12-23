#!/bin/sh
# The core takes no lock and never stops the process or writes to the
# terminal: threads hand work over with atomics and eventcounts, and
# trouble goes to the frontend's log.
# Run from the tree's root after a build, with the binary to check:
#
#   make && tools/no_locks_no_abort.sh prboom_libretro.so
#
# Two checks, each of which fails the run:
#   1. no object of the core's own (everything outside
#      libretro/libretro-common) refers to a mutex, a condition variable,
#      a semaphore wait, abort/exit, or stdio's terminal streams;
#   2. the linked core imports none of them (the unix link drops
#      libretro-common code nothing calls).

BIN=${1:?usage: tools/no_locks_no_abort.sh <built core>}
NM=${NM:-nm}
fail=0

BANNED='slock_[a-z_]*|scond_[a-z_]*|ssem_[a-z_]*|
pthread_mutex_[a-z_]*|pthread_cond_[a-z_]*|pthread_rwlock_[a-z_]*|
pthread_spin_[a-z_]*|sem_wait|sem_timedwait|sem_post|
EnterCriticalSection|LeaveCriticalSection|InitializeCriticalSection|
AcquireSRWLockExclusive|AcquireSRWLockShared|SleepConditionVariableCS|
SleepConditionVariableSRW|
abort|exit|_exit|_Exit|quick_exit|ExitProcess|TerminateProcess|
stderr|stdout|printf|fprintf|vprintf|vfprintf|puts|fputs|putchar|perror'
BANNED=$(printf %s "$BANNED" | tr -d '\n')

norm() {
   sed -e 's/@.*//' -e 's/^__imp_//' -e 's/^_*\(stderr\|stdout\)$/\1/'
}

for o in $(find . -name '*.o' -not -path './libretro/libretro-common/*' \
      -not -path './tests/*' | sort); do
   bad=$($NM -u "$o" 2>/dev/null | awk '{print $NF}' | norm \
      | grep -xE "$BANNED" | sort -u | tr '\n' ' ')
   if [ -n "$bad" ]; then
      echo "no_locks_no_abort: $o refers to: $bad"
      fail=1
   fi
done
if [ -z "$(find . -name '*.o' -not -path './tests/*' | head -n 1)" ]; then
   echo "no_locks_no_abort: no objects found; build the core first"
   fail=1
fi

case "$BIN" in
*.dll) ;;   # mingw's CRT brings its own; check 1 covers the core
*)
   # retro_eventcount.c frees the lock and condition variable of its
   # fallback path, which a Linux build (futex) never makes: the two
   # destroy calls stay linked and nothing else of either does
   bad=$($NM -D -u "$BIN" | awk '{print $NF}' | norm | grep -xE "$BANNED" \
      | grep -vxE 'pthread_mutex_destroy|pthread_cond_destroy' \
      | sort -u | tr '\n' ' ')
   if [ -n "$bad" ]; then
      echo "no_locks_no_abort: $BIN imports: $bad"
      fail=1
   fi ;;
esac

[ $fail -eq 0 ] && echo "no_locks_no_abort: $BIN takes no lock and stops for nothing"
exit $fail
