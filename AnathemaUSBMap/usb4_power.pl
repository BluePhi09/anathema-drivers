#!/usr/bin/perl
# SPDX-License-Identifier: MIT
# Read two registry planes in one boot. Only print controller diagnostics.
use strict;
use warnings;

sub snapshot {
    my ($fh, $power) = @_;
    my (%nodes, @stack, $node);
    while (<$fh>) {
        if (/^([ |]*)\+-o .*?<class ([^,]+), id (0x[0-9a-f]+)/i) {
            my ($level,$class,$id) = (length($1),$2,$3);
            pop @stack while @stack && $stack[-1]{level} >= $level;
            my $parent = @stack ? $stack[-1]{id} : '';
            $parent = $nodes{$parent}{parent}
                if $power && $parent && $nodes{$parent}{class} eq 'IOPowerConnection';
            $node = {level=>$level, class=>$class, id=>$id, parent=>$parent};
            push @stack,$node;
            $nodes{$id}=$node;
            next;
        }
        next if $power || !$node;
        if (/"(vendor-id|device-id|class-code|reg)" = <([a-f0-9]{8})[a-f0-9]*>/i) {
            $node->{$1}=unpack('V',pack('H*',$2));
        } elsif (/"IOPowerManagement" = \{/) {
            while (/"(CurrentPowerState|MaxPowerState|ChildProxyPowerState)"=(\d+)/g) {
                $node->{$1}=$2;
            }
        } elsif (/"controller-statistics" = \{/) {
            $node->{io}=$1 if /"kControllerStatIOCount"=(\d+)(?=[,}])/;
            while (/"kPowerState(On|Off|Suspended)"="(\d+)ms \(\d+%\)"/g) {
                $node->{lc $1}=$2;
            }
        } elsif (/"anathema-usb-map-ports" = (\d+)/) {
            $node->{map}=$1;
        }
    }
    return \%nodes;
}

sub state {
    my ($n)=@_;
    return ($n->{CurrentPowerState}//'?').'/'.($n->{MaxPowerState}//'?');
}

sub boot_maps {
    my ($fh)=@_;
    my %maps;
    while (<$fh>) {
        if (/usb handoff: usb ([0-9a-f]{2}:[0-9a-f]{2}\.[0-7]) 1b21:(242[56]): (.*)/i) {
            my ($key,$msg)=(lc("$1/$2"),$3);
            $maps{$key}='left-alone' if $msg =~ /^prog-if 0x40, left alone/;
            $maps{$key}='released' if $msg =~ /^firmware released ownership after /;
            $maps{$key}='forced-clear' if $msg =~ /^firmware kept ownership for \d+ ms, forced bios-owned clear/;
            if ($msg =~ /^after: legacy support 0x([0-9a-f]{8}) /i) {
                my $bits=hex $1;
                my ($result)=split / /,($maps{$key}//'unknown');
                $maps{$key}=$result.($bits==0xffffffff ? ' ownership=unreadable' :
                    sprintf(' bios-owned=%d os-owned=%d',($bits>>16)&1,($bits>>24)&1));
            }
            next;
        }
        next unless /usb map ([0-9a-f]{2}:[0-9a-f]{2}\.[0-7]): (.*)/i;
        my ($bdf,$msg)=(lc $1,$2);
        if ($msg =~ /^no usable bar0 /i) {
            $maps{$bdf}='bar0-unavailable';
        } elsif ($msg =~ /^MaxPorts (\d+), protocols \[([^\]]*)\]/) {
            my ($max,$ranges)=($1,$2);
            my $count=()=$ranges =~ /usb\d+ \d+\+\d+/g;
            $maps{$bdf}="max-ports=$max protocols=$count";
        } elsif (exists $maps{$bdf} && $msg =~ /^ports in use: (none|[0-9,-]+)\s*$/) {
            $maps{$bdf}.=" in-use=$1";
        }
    }
    return \%maps;
}

sub report {
    my ($service,$power,$boot)=@_;
    my @lines;
    for my $id (sort keys %$service) {
        my $pci=$service->{$id};
        next unless $pci->{class} eq 'IOPCIDevice' && ($pci->{'vendor-id'}//0)==0x1b21;
        my $dev=$pci->{'device-id'}//0;
        my $cc=$pci->{'class-code'}//0;
        my $xhci=$dev==0x2426 && $cc==0x0c0330;
        next unless $xhci || ($dev==0x2425 && $cc==0x0c0340);
        my $reg=$pci->{reg};
        my $bdf=defined $reg ? sprintf('%02x:%02x.%x',($reg>>16)&255,($reg>>11)&31,($reg>>8)&7) : '?';
        my @kids=grep { $_->{parent} eq $id } values %$service;
        my $line=sprintf('%s 1b21:%04x %s pci-power=%s proxy=%s in-power-plane=%s children=%d',
            $bdf,$dev,$xhci?'xHCI':'USB4',state($pci),$pci->{ChildProxyPowerState}//'?',
            exists $power->{$id}?'yes':'no',scalar @kids);
        if ($boot) {
            my $key=sprintf('%s/%04x',$bdf,$dev);
            $line.=' handoff='.($boot->{$key}//'unknown');
        }
        if ($xhci) {
            $line.=' loader='.($boot->{$bdf}//'unknown') if $boot;
            $line.=' mapped-ports='.($pci->{map}//'unreported');
            my @drivers=grep { $_->{class}=~/^Apple(?:ASMediaUSBXHCI|USBXHCIPCI)$/ } @kids;
            $line.=' apple-xhci=absent' unless @drivers;
            for my $driver (@drivers) {
                my $did=$driver->{id};
                my $edge=!exists $power->{$did} ? 'missing' :
                    $power->{$did}{parent} eq $id ? 'matched' : 'different';
                my @ports=grep { $_->{parent} eq $did && $_->{class}=~/^AppleUSB\d+XHCIPort$/ } values %$service;
                my @linked=grep { exists $power->{$_->{id}} && $power->{$_->{id}}{parent} eq $did } @ports;
                $line.=sprintf(' driver-power=%s power-parent=%s root-ports=%d linked-ports=%d',
                              state($driver),$edge,scalar @ports,scalar @linked);
                $line.=' io-count='.($driver->{io}//'?');
                for my $state (qw(on off suspended)) {
                    $line.=" $state-ms=".($driver->{$state}//'?');
                }
                if ($boot && ($boot->{$bdf}//'') =~ /^max-ports=(\d+) protocols=(\d+)/) {
                    my ($max,$protocols)=($1,$2);
                    $line.=' observation=loader-ports-only' if $max && $max<255 && $protocols && !@ports;
                }
            }
        }
        push @lines,$line;
    }
    return @lines;
}

unless (caller) {
    die "Usage: perl usb4_power.pl [boot.log]\n" if @ARGV>1;
    my $boot;
    if (@ARGV) {
        open my $file,'<',$ARGV[0] or die "Cannot open boot log: $!";
        $boot=boot_maps($file);
        close $file;
    }
    open my $s,'-|','/usr/sbin/ioreg','-p','IOService','-l','-w0' or die "IOService: $!";
    my $service=snapshot($s,0);
    close $s or die "Cannot read IOService\n";
    open my $p,'-|','/usr/sbin/ioreg','-p','IOPower','-w0' or die "IOPower: $!";
    my $power=snapshot($p,1);
    close $p or die "Cannot read IOPower\n";
    my @lines=report($service,$power,$boot);
    die "No matching ASMedia PCI functions found\n" unless @lines;
    print "$_\n" for @lines;
}
1;
