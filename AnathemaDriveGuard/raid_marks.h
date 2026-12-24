// What the RAID of a PC's firmware (or its Windows driver) writes on each member drive. The installer refuses such a drive
// (tools/m27/gui/installer/src/group.rs, firmware_raid) and AnathemaDriveGuard keeps macOS from mounting its volumes: one list for
// both. A test in group.rs reads this file and holds the two together. The places are those of util-linux (libblkid, superblocks/).
//   MARK(sectors of 512 bytes before the end, 0: from the start; byte offset; bytes in hex, "??": any; whose)
// SPDX-License-Identifier: MIT
#define RAID_MARKS \
	MARK(2, 0, "496e74656c20526169642049534d20436667205369672e", "Intel RST") \
	MARK(16, 0, "496e74656c20526169642049534d20436667205369672e", "Intel RST") \
	MARK(0, 10485768, "52414944436f7265????????????????????????????????????????????????????????00000300", "AMD RAIDXpert2") \
	MARK(1, 0, "de11de11", "DDF") \
	MARK(257, 0, "de11de11", "Adaptec") \
	MARK(63, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(255, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(256, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(16, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(399, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(591, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(675, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(735, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(911, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(974, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(991, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(951, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(3087, 0, "50726f6d69736520546563686e6f6c6f67792c20496e632e", "Promise") \
	MARK(2, 0, "4e56494449412020", "NVIDIA") \
	MARK(1, 0, "245849444524", "Silicon Image or VIA") \
	MARK(1, 0, "4450544d", "Adaptec HostRAID") \
	MARK(1, 0, "4a4d??00", "JMicron") \
	MARK(11, 0, "f316785a", "HighPoint") \
	MARK(11, 0, "fd16785a", "HighPoint") \
	MARK(0, 4640, "f316785a", "HighPoint") \
	MARK(0, 4640, "fd16785a", "HighPoint") \
	MARK(0, 4640, "f016785a", "HighPoint")
