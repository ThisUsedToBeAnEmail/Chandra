#!/usr/bin/env perl
# The Cocoa menus (include/webview-cocoa-menu.c: the default menu, the menu
# bar, the tray's menu) built and exercised on a machine without AppKit,
# against the stand-in runtime in xt/cocoa_menu/.
#
#     prove xt/cocoa_menu.t
#
# On a Mac t/101_cocoa_menu_live.t checks the real thing instead. The stand-in's
# objc_msgSend reads its arguments with va_arg, which matches how integer and
# pointer arguments are passed on x86-64 and aarch64 Linux and the BSDs, but not
# Apple's arm64, where variadic arguments go on the stack.
use strict;
use warnings;
use Test::More;
use Config;
use File::Spec;
use File::Temp qw(tempdir);
use FindBin;

plan skip_all => 'the stand-in runtime is for machines without AppKit; t/101_cocoa_menu_live.t runs on macOS'
    if $^O eq 'darwin';
plan skip_all => 'the harness is built with a Unix C compiler'
    if $^O eq 'MSWin32';

my $cc = $Config{cc};
plan skip_all => "no C compiler ($cc)"
    if system("$cc --version >" . File::Spec->devnull . " 2>&1") != 0;

my $dir = "$FindBin::Bin/cocoa_menu";
my $tmp = tempdir(CLEANUP => 1);
my $bin = "$tmp/harness";

my $build = `$cc -std=gnu11 -g -Wall -Wextra -Wno-cast-function-type -Werror -o $bin $dir/harness.c $dir/fake_objc.c 2>&1`;
is($?, 0, 'the Cocoa menu code compiles against the stand-in runtime, warnings as errors')
    or diag($build);
plan skip_all => 'nothing to run' unless -x $bin;

my @out = `$bin 2>&1`;
my $status = $?;
my ($plan) = map { /^1\.\.(\d+)/ ? $1 : () } @out;
my $seen = 0;
for my $line (@out) {
    if ($line =~ /^(not )?ok \d+ - (.*)$/) {
        $seen++;
        ok(!$1, $2);
    } elsif ($line =~ /^#/) {
        chomp $line;
        diag($line);
    }
}
ok(defined $plan && $plan == $seen, "the harness ran all its tests ($seen)");
is($status, 0, 'the harness exits cleanly');

done_testing;
