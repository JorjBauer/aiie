#!/usr/bin/perl
#* teensy-test.pl: runs tests on an attached Teensy, through the test
#* console (teensy/teensy-testconsole.h). The firmware has to be built
#* with it:
#*
#*   make teensy-upload TEENSY_EXTRA_FLAGS=-DAIIE_TEST_CONSOLE
#*
#* (-u does that first. Add -DAIIE_HANG_WATCH by hand for the hang watch,
#* teensy/teensy-hangwatch.h.) Then either run scenario files:
#*
#*   util/teensy-test.pl tests/teensy/iie-basic.txt
#*
#* or send one console command and print what comes back:
#*
#*   util/teensy-test.pl -c T
#*
#* A scenario is one step a line (# starts a comment):
#*
#*   ready [within N]       wait for the console to answer (the start does this)
#*   send <command>         a console command; fails on "tc ERR"
#*   expect <regex> [within N]   a line from the board matches
#*   screen <regex> [within N]   the text screen matches (read every second)
#*   status <regex>         the S line matches
#*   wait <seconds>
#*   reconnect [within N]   after X restarts the Teensy: wait for it to come back
#*   watch <seconds>        read S every 2 seconds, and fail if the emulated
#*                          time stops (a stall), unless the BIOS is up
#*
#* Times are in seconds; "within" defaults to 10. Exits 0 when every
#* scenario passes.

use strict;
use warnings;
use Fcntl;
use IO::Select;
use Time::HiRes qw(time sleep);
use Getopt::Std;

my %opt;
getopts('p:uvc:', \%opt) or usage();
usage() unless @ARGV || defined $opt{c};

sub usage
{
  print STDERR "usage: $0 [-p /dev/cu.usbmodemNNNN] [-u] [-v] [-c command | scenario...]\n";
  print STDERR "  -p  the board's serial port (default: the first /dev/cu.usbmodem*)\n";
  print STDERR "  -u  build and upload the test console firmware first\n";
  print STDERR "  -v  show everything the board prints\n";
  print STDERR "  -c  send one console command and print the reply\n";
  exit 2;
}

my $verbose = $opt{v};
my ($fh, $sel, $dev, $inbuf) = (undef, undef, undef, '');

sub findPort
{
  return $opt{p} if $opt{p};
  my @p = glob('/dev/cu.usbmodem*');
  return $p[0];
}

sub closePort
{
  close($fh) if $fh;
  ($fh, $sel, $inbuf) = (undef, undef, '');
}

#* Opens the port, waiting up to $within seconds for it to appear
sub openPort
{
  my ($within) = @_;
  my $end = time + $within;
  while (time < $end) {
    $dev = findPort();
    if ($dev && -e $dev && sysopen(my $h, $dev, O_RDWR | O_NOCTTY | O_NONBLOCK)) {
      system('stty', '-f', $dev, 'raw', '-echo', '115200');
      $fh = $h;
      $sel = IO::Select->new($fh);
      return 1;
    }
    sleep(0.25);
  }
  return 0;
}

#* The next line from the board, or undef at $deadline. A port that
#* went away (the Teensy restarted) also gives undef.
sub readLine
{
  my ($deadline) = @_;
  while (1) {
    if ($inbuf =~ s/^([^\n]*)\n//) {
      my $l = $1;
      $l =~ s/\r$//;
      print "  | $l\n" if $verbose;
      return $l;
    }
    my $left = $deadline - time;
    return undef if $left <= 0 || !$fh;
    my @ready = $sel->can_read($left > 0.2 ? 0.2 : $left);
    next unless @ready;
    my $got = sysread($fh, my $chunk, 4096);
    if (!defined $got || $got == 0) {
      next if !defined $got && $!{EAGAIN};
      closePort();
      return undef;
    }
    $inbuf .= $chunk;
  }
}

sub writeLine
{
  my ($s) = @_;
  return 0 unless $fh;
  my $out = "$s\n";
  while (length $out) {
    my $n = syswrite($fh, $out);
    if (!defined $n) {
      return 0 unless $!{EAGAIN};
      sleep(0.01);
      next;
    }
    substr($out, 0, $n) = '';
  }
  return 1;
}

#* Sends a console command and collects its "tc" lines up to OK or ERR.
#* Returns (ok, \@lines), where ok is 1, 0 for ERR, or undef for no answer.
sub command
{
  my ($cmd, $within) = @_;
  $within //= 10;
  return (undef, []) unless writeLine($cmd);
  my $end = time + $within;
  my @lines;
  while (defined(my $l = readLine($end))) {
    next unless $l =~ /^tc (.*)$/;
    my $r = $1;
    return (1, \@lines) if $r =~ /^OK\b/;
    return (0, [@lines, $r]) if $r =~ /^ERR\b/;
    push @lines, $r;
  }
  return (undef, \@lines);
}

#* Waits for the console to answer a ping
sub ready
{
  my ($within) = @_;
  my $end = time + $within;
  while (time < $end) {
    if (!$fh && !openPort($end - time)) {
      last;
    }
    my ($ok, $lines) = command('ping', 2);
    return $lines->[0] if $ok;
    closePort() unless defined $ok;
    sleep(0.5);
  }
  return undef;
}

sub screenText
{
  my ($ok, $lines) = command('T');
  return undef unless $ok;
  return join("\n", map { /^\|(.*)\|$/ ? $1 : () } @$lines);
}

sub status
{
  my ($ok, $lines) = command('S');
  return undef unless $ok;
  my ($s) = grep { /^S / } @$lines;
  return $s;
}

#* Splits "<text> within N" into the text and N
sub within
{
  my ($rest, $default) = @_;
  return ($1, $2) if $rest =~ /^(.*?)\s+within\s+(\d+(?:\.\d+)?)$/;
  return ($rest, $default);
}

sub runStep
{
  my ($step) = @_;
  my ($verb, $rest) = $step =~ /^(\S+)\s*(.*)$/;
  if ($verb eq 'ready') {
    my (undef, $w) = within("x $rest", 30);
    my $pong = ready($w);
    return (0, "no answer from the test console") unless $pong;
    return (1, $pong);
  }
  if ($verb eq 'send') {
    my ($ok, $lines) = command($rest);
    return (0, "no answer") unless defined $ok;
    return (0, $lines->[-1]) unless $ok;
    return (1, join('; ', @$lines));
  }
  if ($verb eq 'expect') {
    my ($re, $w) = within($rest, 10);
    my $end = time + $w;
    while (defined(my $l = readLine($end))) {
      return (1, $l) if $l =~ /$re/;
    }
    return (0, "nothing matched /$re/ in ${w}s");
  }
  if ($verb eq 'screen') {
    my ($re, $w) = within($rest, 10);
    my $end = time + $w;
    my $last = '';
    while (time < $end) {
      my $t = screenText();
      $last = $t if defined $t;
      return (1, "matched") if defined $t && $t =~ /$re/m;
      sleep(1);
    }
    return (0, "the screen never matched /$re/; it was:\n$last");
  }
  if ($verb eq 'status') {
    my $s = status();
    return (0, "no status") unless defined $s;
    return ($s =~ /$rest/ ? 1 : 0, $s);
  }
  if ($verb eq 'wait') {
    sleep($rest);
    return (1, '');
  }
  if ($verb eq 'reconnect') {
    my (undef, $w) = within("x $rest", 30);
    closePort();
    sleep(2);   # it takes a moment to go away
    my $pong = ready($w);
    return (0, "the board didn't come back") unless $pong;
    return (1, $pong);
  }
  if ($verb eq 'watch') {
    my $end = time + $rest;
    my ($lastSecs, $lastReal, $worst) = (undef, undef, undef);
    while (time < $end) {
      my $s = status();
      return (0, "no status (the board stopped answering)") unless defined $s;
      my ($secs) = $s =~ /seconds=([\d.]+)/;
      my ($bios) = $s =~ /bios=(\d)/;
      my $now = time;
      if (defined $lastSecs && !$bios) {
        my $rate = ($secs - $lastSecs) / ($now - $lastReal);
        $worst = $rate if !defined $worst || $rate < $worst;
        return (0, sprintf("emulated time stopped at %.2fs", $secs)) if $secs <= $lastSecs;
      }
      ($lastSecs, $lastReal) = ($secs, $now);
      sleep(2);
    }
    return (1, defined $worst ? sprintf("slowest 2s: %.2fx", $worst) : "BIOS was up");
  }
  return (0, "unknown step: $step");
}

sub runScenario
{
  my ($file) = @_;
  open(my $in, '<', $file) or die "$file: $!\n";
  print "== $file\n";
  my $n = 0;
  my $r = ready(30);
  if (!$r) {
    print "FAIL ready: no answer from the test console on ", ($dev // 'any port'), "\n";
    return 0;
  }
  print "ok   ready: $r\n";
  while (my $step = <$in>) {
    $n++;
    chomp $step;
    $step =~ s/^\s+|\s+$//g;
    next if $step eq '' || $step =~ /^#/;
    my ($ok, $what) = runStep($step);
    printf "%s %s%s\n", $ok ? 'ok  ' : 'FAIL', $step, ($what ne '' ? ": $what" : '');
    if (!$ok) {
      print "   (line $n of $file)\n";
      return 0;
    }
  }
  return 1;
}

if ($opt{u}) {
  my $root = $0;
  $root =~ s{/util/[^/]+$}{};
  $root = '.' if $root eq $0;
  system('make', '-C', $root, 'teensy-upload', 'TEENSY_EXTRA_FLAGS=-DAIIE_TEST_CONSOLE') == 0
    or die "the upload failed\n";
}

if (defined $opt{c}) {
  ready(30) or die "no answer from the test console\n";
  my ($ok, $lines) = command($opt{c}, 30);
  print "$_\n" for @$lines;
  print defined $ok ? ($ok ? "OK\n" : '') : "no answer\n";
  exit($ok ? 0 : 1);
}

my $failed = 0;
for my $f (@ARGV) {
  $failed++ unless runScenario($f);
}
closePort();
print $failed ? "$failed of " . scalar(@ARGV) . " failed\n" : "all passed\n";
exit($failed ? 1 : 0);
