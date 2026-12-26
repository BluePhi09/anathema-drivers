# disk.pl STEP ...    raw access to a disk behind AnathemaPVSCSI from inside macOS, as root; it WRITES to the disk. Used by run.sh.
#   find CLASS SIZE          the raw device of the whole disk of that many bytes under the driver class (nothing else is ever written to)
#   mix DEV PROCESSES SECONDS   each process: random writes and reads of 512 bytes to 4 MB from odd addresses in its own 48 MB, compared with its own copy
#   flush DEV                write one block, then have the disk flushed
#   unmap DEV OFFSET LENGTH  a piece given back
#   read DEV OFFSET LENGTH   says what came: bytes or the error
#   speed DEV SECONDS        sequential 1 MB and random 4 KB, reading and writing, 1 and 16 at once
use strict; use warnings; use Time::HiRes qw(time); use Fcntl qw(O_RDWR O_RDONLY SEEK_SET); use POSIX (); $| = 1;
my ($step, @a) = @ARGV; my ($FLUSH, $UNMAP, $COUNT) = (0x20006416, 0x8010641f, 0x40086419);
sub op { sysopen(my $f, $_[0], $_[1] // O_RDWR) or die "FAIL open $_[0]: $!\n"; $f }
sub size { my $f = op($_[0], O_RDONLY); my $b = "\0" x 8; ioctl($f, $COUNT, $b) or die "FAIL size: $!\n"; unpack("Q", $b) * 512 }
if ($step eq "find") {
	my %n; for (`ioreg -r -c $a[0] -l -w0`) { $n{$1} = 1 if /"BSD Name" = "(disk\d+)"/ }
	for (sort keys %n) { if (size("/dev/r$_") == $a[1]) { print "/dev/r$_\n"; exit 0 } } print STDERR "no disk of $a[1] bytes under $a[0]\n"; exit 1;
} elsif ($step eq "mix") {
	my ($d, $n, $s) = @a; my $area = 48 << 20; my @p; die "FAIL disk too small\n" if size($d) < $n * $area;
	for my $k (0 .. $n - 1) { my $p = fork; if ($p) { push @p, $p; next }
		srand(1000 + $k); my $f = op($d); my $base = $k * $area; open(my $r, "<", "/dev/urandom") or die; my $pool = ""; sysread($r, $pool, 1 << 20, length $pool) while length $pool < 9 << 20;
		my $own = "\0" x $area; sysseek($f, $base, SEEK_SET); for (my $i = 0; $i < $area; $i += 1 << 20) { syswrite($f, $own, 1 << 20, $i) == 1 << 20 or die "FAIL first write: $!\n" }
		my ($end, $w, $c, $bytes) = (time + $s, 0, 0, 0);
		while (time < $end) {
			my $l = 512 * (1 + int(rand(2) < 1 ? rand 16 : rand 8192)); my $o = 512 * int(rand(($area - $l) / 512 + 1)); sysseek($f, $base + $o, SEEK_SET); $bytes += $l;
			if (rand 2 < 1) { my $x = int rand 4096; my $y = syswrite($f, $pool, $l, $x); defined $y && $y == $l or die "FAIL write $l at $o: " . ($y // $!) . "\n"; substr($own, $o, $l) = substr($pool, $x, $l); $w++ }
			else { my $x = int rand 4096; my $b = "\1" x $x; my $y = sysread($f, $b, $l, $x); defined $y && $y == $l or die "FAIL read $l at $o: " . ($y // $!) . "\n"; substr($b, $x) eq substr($own, $o, $l) or die "FAIL process $k: $l bytes at $o are wrong\n"; $c++ }
		}
		for (my $i = 0; $i < $area; $i += 1 << 20) { sysseek($f, $base + $i, SEEK_SET); my $b; sysread($f, $b, 1 << 20) == 1 << 20 && $b eq substr($own, $i, 1 << 20) or die "FAIL process $k: at the end the piece at $i is wrong\n" }
		printf "process %d: %d writes, %d reads compared, %d MB\n", $k, $w, $c, $bytes >> 20; POSIX::_exit(0);
	}
	my $bad = 0; for (@p) { waitpid $_, 0; $bad++ if $? } print $bad ? "FAIL mix: $bad processes\n" : "PASS mix: $n at once\n"; exit !!$bad;
} elsif ($step eq "flush") {
	my $f = op($a[0]); my $b = "f" x 4096; syswrite($f, $b) == 4096 or die "FAIL write: $!\n"; my $t = time; my $z = 0; ioctl($f, $FLUSH, $z) or die "FAIL flush: $!\n"; printf "PASS flush, %.1f ms\n", (time - $t) * 1e3;
} elsif ($step eq "unmap") {
	my $f = op($a[0]); my $e = pack("QQ", $a[1], $a[2]); my $u = pack("QLL", unpack("Q", pack("P", $e)), 1, 0); ioctl($f, $UNMAP, $u) or die "FAIL unmap: $!\n"; print "PASS unmap taken\n";
} elsif ($step eq "read") {
	my $f = op($a[0], O_RDONLY); sysseek($f, $a[1], SEEK_SET); my $t = time; my $b; my $n = sysread($f, $b, $a[2]); my $e = "$!"; printf "read %s at %s: %s after %.1f s\n", $a[2], $a[1], defined $n ? "$n bytes" . ($b =~ /^\0*$/ ? ", all zero" : "") : "error '$e'", time - $t; exit !defined $n;
} elsif ($step eq "speed") {
	my ($d, $s) = @a; my $all = size($d);
	for my $x (["read 1 MB in a row", 0, 1 << 20, 1, 1], ["write 1 MB in a row", 1, 1 << 20, 1, 1], ["read 1 MB in a row, 4 at once", 0, 1 << 20, 4, 1], ["read 4 KB at random, 1", 0, 4096, 1, 0], ["read 4 KB at random, 16", 0, 4096, 16, 0], ["write 4 KB at random, 1", 1, 4096, 1, 0], ["write 4 KB at random, 16", 1, 4096, 16, 0]) {
		my ($name, $wr, $l, $n, $row) = @$x; my @r; my $t = time + 0.2;
		for my $k (0 .. $n - 1) { pipe(my $r, my $w); my $p = fork; if (!$p) { srand($k + 7); my $f = op($d); my $b = "w" x $l; my ($c, $o) = (0, int($all / $n / $l) * $l * $k); select(undef, undef, undef, $t - time) if $t > time; my $e = $t + $s;
				while (time < $e) { if ($row) { $o = 0 if $o + $l > $all } else { $o = $l * int rand($all / $l) } sysseek($f, $o, SEEK_SET); my $y = $wr ? syswrite($f, $b) : sysread($f, $b, $l); defined $y && $y == $l or die "FAIL $name: $!\n"; $o += $l; $c++ }
				syswrite($w, sprintf("%d %.6f\n", $c, time - $t)); POSIX::_exit(0) } push @r, $r }
		my $rate = 0; for (@r) { my ($c, $z) = split " ", <$_> // "0 1"; $rate += $c / $z } 1 while wait > 0; printf "SPEED %-32s %8.0f a second %8.0f MB/s\n", $name, $rate, $rate * $l / 1e6;
	}
} else { die "no step $step\n" }
