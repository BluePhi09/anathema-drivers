# Third party Ethernet drivers

This folder holds no driver source. `build.sh` fetches Laura Müller's (Mieze's) drivers and the other projects named at
its top, at pinned commits, and applies the patches here. Those drivers are under the GNU General Public License,
version 2 (`LICENSE` beside this file), and so are the patches to them. `kmod_glue.c` is Anathema's own.

The rule that no GPL code is taken is for what people send in under `drivers/`. This folder is not part of that, and
Anathema does not ship these drivers: they are built only when somebody asks for them (`M27_NET_3P=1`).
