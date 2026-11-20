#!/usr/bin/env perl
# The Win32 backend (include/webview-win32.c, the tray, the menu builder and
# the menu bar)
# compiled with a mingw-w64 cross compiler, on a machine that is not Windows:
# the types and the Windows API calls are checked, nothing runs.
#
#     prove xt/win32_compile.t
#
# The compiler is x86_64-w64-mingw32-gcc on PATH (dev-env/setup.sh puts one
# there), or $CHANDRA_MINGW_CC.
use strict;
use warnings;
use Test::More;
use File::Spec;
use File::Temp qw(tempdir);
use FindBin;

my $cc = $ENV{CHANDRA_MINGW_CC} || 'x86_64-w64-mingw32-gcc';
plan skip_all => "no mingw-w64 compiler ($cc)"
    if system("$cc --version >" . File::Spec->devnull . " 2>&1") != 0;

my $inc = "$FindBin::Bin/../include";
my $tmp = tempdir(CLEANUP => 1);
open my $fh, '>', "$tmp/tu.c" or die $!;
print $fh "#define WEBVIEW_WINAPI 1\n#define WEBVIEW_IMPLEMENTATION\n#include \"webview.h\"\nint main(void) { return 0; }\n";
close $fh;

my $out = `$cc -std=gnu11 -Wall -Werror -O2 -c -I$inc -o $tmp/tu.o $tmp/tu.c 2>&1`;
is($?, 0, 'the Win32 backend compiles with -Wall -Werror') or diag($out);

# the child windows (chandra_window.h's Win32 part) with their menu bars; it
# is a header of static functions Chandra.xs uses some of
open $fh, '>', "$tmp/win.c" or die $!;
print $fh "#define WEBVIEW_WINAPI 1\n#define WEBVIEW_IMPLEMENTATION\n#include \"webview.h\"\n"
        . "#define CHANDRA_WINDOW_IMPLEMENTATION\n#include \"chandra/chandra_window.h\"\n"
        . "int main(void) { return cwin_menubar_host(1) != 0; }\n";
close $fh;
$out = `$cc -std=gnu11 -Wall -Werror -Wno-unused-function -O2 -c -I$inc -o $tmp/win.o $tmp/win.c 2>&1`;
is($?, 0, 'the child windows compile too, with their menu bars') or diag($out);

my $pre = `$cc -std=gnu11 -E -I$inc $tmp/tu.c 2>&1`;
like($pre, qr/webview_menu_win32_build/, 'with the menu builder in it');
like($pre, qr/webview_menubar_set/, 'and the menu bar');
like($pre, qr/TranslateAcceleratorW/, 'whose accelerators the event loop translates');
like($pre, qr/add_AcceleratorKeyPressed\(controller/, 'and WebView2 reports');
like($pre, qr/Chandra_Dispatch/, 'the dispatched calls go to a message-only window of their own');
like($pre, qr/webview_forget_native/, 'and webview_forget lets the window go');

done_testing;
