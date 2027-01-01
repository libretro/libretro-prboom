#!/bin/sh
# One of the Makefile's runs, in a directory of its own, for as many at once
# as there are processors: one.sh KIND SEED. What it has to say comes when it
# is over, and only a run that failed has more than a line.
kind=$1 seed=$2
here=$(cd "$(dirname "$0")" && pwd)
run=$here/run/$kind.$seed
play=$here/random_play_test
rm -rf "$run"
mkdir -p "$run" && cd "$run" || exit 255

damage() { python3 "$here/damage.py" "$@"; }
over()   { printf '%s\n%s\n' "$1" "$run/damaged.wad" > damaged.m3u; }
# 2 is a game that did not load, as a broken one may
may_refuse() { "$@" || [ $? = 2 ]; }

one()
{
   case $kind in
   episode) # all seeds of it, each with the state that the one before left
      for s in $SEEDS; do
         RANDOM_PLAY_STATE=$here/run/episode$seed.state \
         "$play" "$CORE" "$IWAD" $s $FRAMES $seed $((s % 5)) $HARDY || return 1
      done ;;
   menus)   # and options, quit and begun again
      RANDOM_PLAY_MEDDLE=1 \
      "$play" "$CORE" "$IWAD" $seed 12000 0 $((seed % 5)) $((seed % 2)) ;;
   games)   # from one to the next
      cp "$here/run/episode3.state" a.state &&
      RANDOM_PLAY_MEDDLE=1 RANDOM_PLAY_NEXT=$NEXT RANDOM_PLAY_STATE=a.state \
      "$play" "$CORE" "$IWAD" $seed 6450 0 $((seed % 5)) ;;
   map)
      damage "$IWAD" damaged.wad $seed E$((seed % 4 + 1))M1 && over "$IWAD" &&
      "$play" "$CORE" damaged.m3u $seed 500 $((seed % 4)) ;;
   state)   # for "changed" to load
      RANDOM_PLAY_STATE=$here/run/first.state "$play" "$CORE" "$IWAD" $seed 700 ;;
   changed) # a state into the map as it is now
      damage "$IWAD" damaged.wad $seed E1M1 && over "$IWAD" &&
      cp "$here/run/first.state" a.state &&
      RANDOM_PLAY_OTHER=1 RANDOM_PLAY_STATE=a.state \
      "$play" "$CORE" damaged.m3u $seed 800 ;;
   game)
      damage "$IWAD" damaged.wad $seed &&
      may_refuse "$play" "$CORE" damaged.wad $seed 500 ;;
   mod)
      damage --mod damaged.wad $seed && over "$IWAD" &&
      may_refuse "$play" "$CORE" damaged.m3u $seed 450 ;;
   demo|hexen-demo)
      [ $kind = demo ] || IWAD=$HEXEN
      damage --demo "$IWAD" damaged.wad $seed && over "$IWAD" &&
      RANDOM_PLAY_WATCH=1 "$play" "$CORE" damaged.m3u $seed 1200 ;;
   hub)     # and a state of it into one that was changed
      for c in "" changed; do
         damage --hub "$HEXEN" damaged.wad $seed $c && over "$HEXEN" &&
         RANDOM_PLAY_OTHER=1 RANDOM_PLAY_STATE=a.state \
         "$play" "$CORE" damaged.m3u $seed 4000 0 2 1 || return 1
      done ;;
   *) echo "no such run"; return 1 ;;
   esac
}

if one > out.txt 2>&1; then
   echo "$kind $seed"
   cd "$here" && rm -rf "$run"
else
   echo "FAIL: $kind $seed"
   cat out.txt
   exit 255   # xargs begins no other
fi
