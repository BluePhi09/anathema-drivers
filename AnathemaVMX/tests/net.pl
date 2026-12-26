# net.pl STEP ...    the guest's end of a network test (macOS, root), against peer.py
#   speed ADDRESS SECONDS    MB a second down and up with 1 and 4 connections, round trips a second
#   both ADDRESS SECONDS     4 connections each way at the same time
use strict; use warnings; use Socket qw(:all); use Time::HiRes qw(time); use POSIX (); $| = 1; $SIG{PIPE} = "IGNORE";
my ($step, $ip, $s) = @ARGV;
sub tcp { my $p = shift; my $six = $ip =~ /:/; socket(my $c, $six ? PF_INET6 : PF_INET, SOCK_STREAM, 0) or die; my $t = time;
	connect($c, $six ? pack_sockaddr_in6($p, inet_pton(AF_INET6, $ip)) : pack_sockaddr_in($p, inet_aton($ip))) or die "FAIL connect $ip $p: $!\n"; $c }
sub start { my ($down, $n, $t) = @_; my @r;
	for (1 .. $n) { pipe(my $r, my $w); if (!fork) { my $c = tcp($down ? 7001 : 7002); my ($b, $x) = ("u" x 262144, 0); select(undef, undef, undef, $t - time) if $t > time; my $e = $t + $s;
			while (time < $e) { my $y = $down ? sysread($c, $b, 262144) : syswrite($c, $b); die "FAIL transfer: $!\n" unless $y; $x += $y } syswrite($w, sprintf("%d %.4f\n", $x, time - $t)); POSIX::_exit(0) } close $w; push @r, $r } @r }
sub sum { my $z = 0; for (@_) { my $l = <$_> // do { print "FAIL a connection gave no answer\n"; next }; my ($b, $t) = split " ", $l; $z += $b / $t / 1e6 } $z }
if ($step eq "speed") {
	for my $x ([1, 1], [1, 4], [0, 1], [0, 4]) { my @r = start(@$x, time + 0.3); printf "SPEED %s %-4s %d connections %6.0f MB/s\n", $ip, $x->[0] ? "down" : "up", $x->[1], sum(@r); 1 while wait > 0 }
	my $c = tcp(7003); setsockopt($c, IPPROTO_TCP, TCP_NODELAY, 1); my ($n, $t, $b) = (0, time); while (time < $t + $s) { syswrite($c, "x"); sysread($c, $b, 1) or die "FAIL echo\n"; $n++ } printf "SPEED %s round trips %6.0f a second\n", $ip, $n / (time - $t);
} else { my $t = time + 0.3; my @d = start(1, 4, $t); my @u = start(0, 4, $t); printf "BOTH %s down %.0f and up %.0f MB/s at once\n", $ip, sum(@d), sum(@u); 1 while wait > 0 }
