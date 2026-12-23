#!/usr/bin/perl

#* Turns the IIgs's ROM 3 image into iigs/gsrom-rom.h, the way genrom.pl
#* does the //e's ROMs. The IIgs build needs it, and the //e builds don't.

use strict;
use warnings;

my $romfile = shift || die "Must provide the path to a IIgs ROM 3 image";
my $output = shift || "iigs/gsrom-rom.h";
my $size = 262144;

my @info = lstat($romfile);
die "Unable to stat '$romfile' file: $!" unless scalar @info;
die "$romfile is $info[7] bytes; a IIgs ROM 3 image is $size" unless ($info[7] == $size);

open(IN, "<", $romfile) || die "Unable to open $romfile: $!";
binmode(IN);
my $data;
die "Unable to read $romfile" unless (sysread(IN, $data, $size) == $size);
close IN;

#* Written to a temporary file first, so a failed run doesn't leave a
#* half-written header for make to think is up to date
open(OUT, ">", "$output.tmp") || die "Unable to create $output.tmp: $!";
print OUT <<EOF2;
#ifndef TEENSYDUINO
#define PROGMEM
#endif

// Generated from $romfile by util/gengsrom.pl: banks \$FC to \$FF
static const
    uint8_t gsRomData[$size] PROGMEM = {
EOF2
my @bytes = unpack("C*", $data);
for (my $i = 0; $i < $size; $i += 16) {
    print OUT join("", map { sprintf("0x%.2X, ", $_) } @bytes[$i .. $i + 15]), "\n";
}
print OUT "};\n";
close OUT || die "Unable to write $output.tmp: $!";
rename("$output.tmp", $output) || die "Unable to rename $output.tmp: $!";
exit 0;
