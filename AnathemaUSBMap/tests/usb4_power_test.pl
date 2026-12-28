#!/usr/bin/perl
# SPDX-License-Identifier: MIT
use strict;
use warnings;
use FindBin;
require "$FindBin::Bin/../usb4_power.pl";

sub check {
    my ($s,$p,$boot)=@_;
    open my $sf,'<',\$s or die $!;
    open my $pf,'<',\$p or die $!;
    return join("\n",report(snapshot($sf,0), snapshot($pf,1),$boot));
}
my $s=<<'SERVICE';
+-o pci@0 <class IOPCIDevice, id 0xa, active>
  | "vendor-id" = <211b0000>
  | "device-id" = <26240000>
  | "class-code" = <30030c00>
  | "reg" = <0000730000000000>
  | "IOPowerManagement" = {"ChildProxyPowerState"=2,"CurrentPowerState"=0,"MaxPowerState"=3}
  +-o host <class AppleASMediaUSBXHCI, id 0xb, active>
    | "IOPowerManagement" = {"CurrentPowerState"=0,"MaxPowerState"=3}
    | "controller-statistics" = {"kControllerStatIOCount"=0,"kControllerStatPowerStateTime"={"kPowerStateOff"="8000ms (80%)","kPowerStateOn"="2000ms (20%)","kPowerStateSuspended"="0ms (0%)"}}
+-o other <class AppleUSBXHCIPCI, id 0xc, active>
  | "controller-statistics" = {"kControllerStatIOCount"=123}
  +-o extra <class AppleUSB30XHCIPort, id 0xd, active>
    | "USB Serial Number" = "private"
+-o pci@0 <class IOPCIDevice, id 0xe, active>
  | "vendor-id" = <211b0000>
  | "device-id" = <25240000>
  | "class-code" = <40030c00>
  | "reg" = <00007400>
SERVICE
my $p=<<'POWER';
+-o pci@0 <class IOPCIDevice, id 0xa, active>
  +-o conn <class IOPowerConnection, id 0x10, active>
    +-o host <class AppleASMediaUSBXHCI, id 0xb, active>
      +-o conn <class IOPowerConnection, id 0x11, active>
        +-o port <class AppleUSB30XHCIPort, id 0xf, active>
POWER
my $r=check($s,$p);
die $r unless $r =~ /io-count=0 on-ms=2000 off-ms=8000 suspended-ms=0/;
my $missing=$s;
$missing =~ s/^.*"controller-statistics".*\n//mg;
die unless check($missing,$p) =~ /io-count=\? on-ms=\? off-ms=\? suspended-ms=\?/;
die $r unless $r =~ /73:00.0 1b21:2426 xHCI pci-power=0\/3 proxy=2 .*power-parent=matched root-ports=0 linked-ports=0/;
die $r unless $r =~ /74:00.0 1b21:2425 USB4 pci-power=\?\/\? proxy=\? in-power-plane=no children=0/;
die $r if $r =~ /private/;
my $log=<<'LOG';
usb map 0b:00.0: MaxPorts 16, protocols [usb2 1+12, usb3 13+4]
usb map 73:00.0: MaxPorts 4, protocols [usb2 1+2, usb3 3+2]
usb map 73:00.0: ports in use: 2-3
usb map 73:00.0: unrelated private string
usb map 74:00.0: no usable bar0 (bar 0x0, command 0x0000), skipped
usb handoff: usb 73:00.0 1b21:2426: firmware kept ownership for 1000 ms, forced bios-owned clear
usb handoff: usb 73:00.0 1b21:2426: after: legacy support 0x01000801 control 0x00000000
usb handoff: usb 74:00.0 1b21:2425: prog-if 0x40, left alone
usb handoff: usb 73:00.0 1022:43fc: firmware released ownership after 1 ms
LOG
open my $lf,'<',\$log or die $!;
my $boot=boot_maps($lf);
my $joined=check($s,$p,$boot);
die $joined unless $joined =~ /loader=max-ports=4 protocols=2 in-use=2-3 /;
die $joined if $joined =~ /private|max-ports=16|bar0-unavailable/;
die $joined unless $joined =~ /handoff=forced-clear bios-owned=0 os-owned=1 .*observation=loader-ports-only/;
die $joined unless $joined =~ /USB4 .*handoff=left-alone/;
die if check($s,$p,{'73:00.0'=>'max-ports=255 protocols=2'}) =~ /loader-ports-only/;
die unless $boot->{'74:00.0'} eq 'bar0-unavailable';
my $bad=$log."usb handoff: usb 73:00.0 1b21:2426: after: legacy support 0xffffffff control 0xffffffff\n";
open my $bf,'<',\$bad or die $!;
my $invalid=check($s,$p,boot_maps($bf));
die $invalid unless $invalid =~ /ownership=unreadable/ && $invalid !~ /bios-owned|os-owned/;
die unless check($s,$p,{}) =~ /loader=unknown/;
$s =~ s/^\+-o other/    +-o port <class AppleUSB30XHCIPort, id 0xf, active>\n+-o other/m;
die unless check($s,$p) =~ /root-ports=1 linked-ports=1/;
die if check($s,$p,$boot) =~ /loader-ports-only/;
die unless check($s,'') =~ /power-parent=missing root-ports=1 linked-ports=0/;
$p =~ s/id 0xa,/id 0xe,/;
die unless check($s,$p) =~ /power-parent=different/;
$s =~ s/30030c00/40030c00/;
die if check($s,$p) =~ /2426/;
print "USB4 power-plane checks passed\n";
