#!/bin/sh
# A menu that is up is in a save state by its place in menus[] in
# libretro.c.  One that is not there comes back from a load as the main
# menu: Hexen's was not, and no game of it could be started with run-ahead.
cd "$(dirname "$0")/../.." || exit 2
rc=0
table=$(sed -n '/^static menu_t \*menus\[\]/,/^};/p' libretro/libretro.c)
for m in $(sed -n 's/^menu_t *\([A-Za-z0-9]*\) *=.*/\1/p' src/m_menu.c); do
   echo "$table" | grep -q "&$m\b" || { echo "FAIL: $m is in no save state"; rc=1; }
done
[ $rc = 0 ] && echo "every menu is in a save state"
exit $rc
