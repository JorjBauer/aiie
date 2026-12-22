#!/usr/bin/perl

use strict;
use warnings;

my $romfile = shift || die "Must provide the path to an Apple //e ROM image";
my $diskrom = shift || die "Must also provide the path to an Apple //e Disk II ROM image";
my $parallelrom = shift || die "Must also provide the path to parallel.rom (assembled from apple/parallelrom.s)";
my $hdrom = shift || die "Must also provide the path to hd32.rom (assembled from apple/hd32rom.s)";
my $mouserom = shift || die "Also need the path to a mouse.rom image";
my $sscrom = shift || die "Also need the path to ssc.rom (a Super Serial Card ROM image)";
# sscrom.rom, the Super Serial Card ROM assembled from
# apple/sscrom.s, which goes in its own header so both ROMs can be built
my $sscromnew = shift;
    
validate($romfile, 32768, "an Apple //e ROM image");
validate($diskrom, 256, "a DiskII ROM image");
validate($parallelrom, 256, "parallel.rom, assembled from apple/parallelrom.s");
validate($hdrom, 256, "hd32.rom, assembled from apple/hd32rom.s");
validate($mouserom, 256, "mouse.rom, compiled as part of Aiie");
validate($sscrom, 2048, "a Super Serial Card ROM image");
validate($sscromnew, 2048, "sscrom.rom, assembled from apple/sscrom.s")
    if defined $sscromnew;

dumpRom($romfile, "apple/applemmu-rom.h", "romData", 32768);
dumpRom($diskrom, "apple/diskii-rom.h", "romData", 256);
dumpRom($parallelrom, "apple/parallel-rom.h", "romData", 256);
dumpRom($hdrom, "apple/hd32-rom.h", "romData", 256);
dumpRom($mouserom, "apple/mouse-rom.h", "romData", 256);
dumpRom($sscrom, "apple/ssc-rom.h", "romData", 2048);
dumpRom($sscromnew, "apple/sscrom-rom.h", "romData", 2048)
    if defined $sscromnew;
exit 0;

sub validate {
    my ($filename, $expectedSize, $description) = @_;

    my @info = lstat($filename);
    
    die "Unable to stat '$filename' file: $!"
	unless scalar @info;
    
    die "This doesn't look like $description"
	unless ($info[7] == $expectedSize);
}

sub dumpRom {
    my ($input, $output, $dataname, $datasize) = @_;

    open(IN, "<", $input) || die "Unable to open $input file: $!";
    open(OUT, ">", "$output") || die "Unable to create $output: $!";
    
    
    print OUT <<EOF
#ifndef TEENSYDUINO
#define PROGMEM
#endif

static
    uint8_t romData[$datasize] PROGMEM = { 
EOF
    ;

    my $data;
    my $count = 0;
    while (sysread(IN, $data, 1)) {
        print OUT sprintf("0x%.2X, ", ord($data));
	$count++;
	if ($count % 8 == 0) {
	    print OUT "\n";
	}
    }
    print OUT "};\n";

    close OUT;
    close IN;
}
