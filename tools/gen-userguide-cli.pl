#!/usr/bin/perl
#
# Generate the user guide's "A.1 Command-line options" page from the OPTIONS
# section of doc/man/jnext.1.md (GH #213).
#
# That file is the SINGLE SOURCE for the CLI reference. It already generates
# doc/man/jnext.1 (roff) and USAGE.md (gfm); this script makes the user guide
# the third rendering of the same text, so the guide can carry the full,
# explained option list without becoming a copy that drifts.
#
# The output is COMMITTED (src/doc/user-guide/appendix-a-reference/01-command-line-options.md)
# and staleness-gated by `make docs-man-check` — a hand edit to it is a FAIL on
# every `make unit-test` and `make regression`, exactly like a stale man page.
#
# Two transformations are applied on top of the pandoc conversion, and neither
# touches the man source:
#
#   * The `# OPTIONS` heading is dropped. The page's own H1 comes from the
#     hand-written preamble (src/doc/user-guide-cli-preamble.md), so the man
#     page's `##` group headings land at the right level under it.
#
#   * References to OTHER man-page sections ("see **NETWORKING** below") are
#     rewritten to links into the guide. A reference to a section with no
#     mapping is a hard ERROR rather than a dangling bold run: the guide is
#     built with `mkdocs --strict`, which catches a broken link but has nothing
#     to say about a cross-reference that silently stopped being one.
#
# Usage: tools/gen-userguide-cli.pl [OUTPUT]
#   OUTPUT defaults to the committed page; `make docs-man-check` passes a temp
#   path instead and diffs the result.

use strict;
use warnings;
use File::Basename qw(dirname);
use File::Spec;
use File::Temp ();

my $ROOT     = File::Spec->rel2abs( dirname($0) . '/..' );
my $MAN_SRC  = "$ROOT/doc/man/jnext.1.md";
my $PREAMBLE = "$ROOT/src/doc/user-guide-cli-preamble.md";
my $OUT      = $ARGV[0]
    // "$ROOT/src/doc/user-guide/appendix-a-reference/01-command-line-options.md";

# Man-page section title (parenthetical suffix stripped) -> guide link. The
# keys are validated against the real section titles below, so a renamed
# section is caught here rather than producing a link to nothing.
my %SECTION_LINK = (
    'SD CARD AND ROMS' =>
        '[Why JNEXT needs an SD-card image]'
        . '(../03-first-run/01-why-jnext-needs-an-sd-card-image.md)',
    'NETWORKING' =>
        '[5.6 Networking](../05-running-programs/06-networking.md)',
    'JNEXT SNAPSHOTS' =>
        '[5.9 Snapshots](../05-running-programs/09-snapshots.md)',
    'MAGIC BREAKPOINT AND MAGIC PORT' =>
        '[The magic breakpoint and the magic port]'
        . '(../06-debugger/functions/08-the-magic-breakpoint-and-the-magic-port.md)',
    'MAGIC SCRIPT PORT' =>
        '[The magic script port]'
        . '(../06-debugger/functions/22-the-magic-script-port.md)',
    'BUG REPORTS' =>
        '[5.12 Bug reports](../05-running-programs/12-bug-reports.md)',
    'LOADING PROGRAMS' =>
        '[Programs that need NextZXOS]'
        . '(../05-running-programs/index.md#programs-that-need-nextzxos)',
    # The guide has no logging chapter, so this one points at the man page's
    # own section, rendered in USAGE.md.
    'LOGGING' =>
        '[the LOGGING section of the man page]'
        . '(https://github.com/jorgegv/jnext/blob/main/USAGE.md#logging)',
    'SCRIPTING' =>
        '[Debugger scripting](../06-debugger/scripting/index.md)',
);

sub fail { die "gen-userguide-cli: $_[0]\n" }

# --------------------------------------------------------------------------
# Read the man source: its section titles, and the body of OPTIONS.
# --------------------------------------------------------------------------
open( my $in, '<', $MAN_SRC ) or fail("cannot read $MAN_SRC: $!");
my @lines = <$in>;
close $in;

my %is_section;     # normalised title -> 1
my @options;        # the OPTIONS body, heading excluded
my $in_options = 0;
for my $line (@lines) {
    if ( $line =~ /^# (.+?)\s*$/ ) {
        my $title = $1;
        # "NETWORKING (ESP-01 WiFi)" is referred to as "NETWORKING" in the
        # prose, so index sections by their title without the parenthetical.
        ( my $norm = $title ) =~ s/\s*\(.*\)\s*$//;
        $is_section{$norm} = 1;
        $in_options = ( $title eq 'OPTIONS' );
        next;       # the OPTIONS heading itself is not part of the body
    }
    push @options, $line if $in_options;
}

fail("no '# OPTIONS' section in $MAN_SRC") unless @options;

# Guard against a silently broken extraction: an empty or tiny page would
# otherwise sail through every check downstream. Same idea as CLI-DOC-00.
my $defs = grep { /^\*\*\\?-/ } @options;
fail("only $defs option definitions found in $MAN_SRC - extraction broke")
    if $defs < 40;

my $body = join '', @options;

# --------------------------------------------------------------------------
# Rewrite cross-references to other man-page sections.
#
# This happens BEFORE pandoc, on the source text, so pandoc parses the links
# and lays them out itself. It also has to be wrap-tolerant: the man source
# wraps its prose, so a reference can straddle a line break, and a pattern
# that only matched a reference on one line would silently leave the other
# ones as dangling bold runs -- and the check below would miss them too.
# --------------------------------------------------------------------------
sub bold_ref_re {           # "SD CARD AND ROMS" -> /\*\*SD\s+CARD\s+.../
    my $words = join '\s+', map { quotemeta } split /\s+/, $_[0];
    return qr/\*\*$words\*\*/;
}

# One reference into LOADING PROGRAMS has a better target than the section's own
# key: --load's pointer at the `.zip` entry lands on the guide's ZIP section
# (GH #392). It is rewritten first, wrap-tolerant, so the general key (which
# --esxdos-stub's "see LOADING PROGRAMS" still uses) never sees it.
$body =~ s/the\s+`\.zip`\s+entry\s+of\s+\*\*LOADING\s+PROGRAMS\*\*/the [`.zip` entry](..\/05-running-programs\/index.md#programs-in-zip-archives)/g;

for my $title ( sort { length($b) <=> length($a) } keys %SECTION_LINK ) {
    fail("'$title' is not a section of $MAN_SRC any more")
        unless $is_section{$title};
    my $re = bold_ref_re($title);
    # "below"/"above" are positions within the man page; they are meaningless
    # once the reference has become a link to another page of the guide.
    $body =~ s/$re(?:\s+(?:below|above))?/$SECTION_LINK{$title}/g;
}

my @dangling;
while ( $body =~ /\*\*([A-Z][A-Z0-9\s,-]*[A-Z0-9])\*\*/g ) {
    ( my $norm = $1 ) =~ s/\s+/ /g;
    push @dangling, $norm if $is_section{$norm};
}
if (@dangling) {
    my %seen;
    my @uniq = grep { !$seen{$_}++ } @dangling;
    fail( "unmapped man-page section reference(s): "
        . join( ', ', @uniq )
        . "\n  add each to \%SECTION_LINK in $0, pointing at the guide page"
        . " that covers it" );
}

# --------------------------------------------------------------------------
# Convert pandoc-markdown to the markdown mkdocs reads.
#
# pandoc is the tool that owns this file's dialect, so it does the conversion:
# the guide then says exactly what the man page says. `-t markdown-smart`
# keeps the definition lists (python-markdown's def_list extension reads the
# same syntax) while stopping pandoc escaping `--` as `\--`, which it does
# only because roff would turn it into an en dash.
# --------------------------------------------------------------------------
my $tmp = File::Temp->new( SUFFIX => '.md' );
print {$tmp} $body;
$tmp->flush;
open( my $pandoc, '-|', 'pandoc', '-f', 'markdown', '-t', 'markdown-smart',
      $tmp->filename )
    or fail("cannot run pandoc: $!");
$body = do { local $/; <$pandoc> };
close $pandoc
    or fail( $! ? "pandoc: $!" : "pandoc exited with status " . ( $? >> 8 ) );

# --------------------------------------------------------------------------
# Emit: generated-file banner, hand-written preamble, converted options.
# --------------------------------------------------------------------------
open( my $pre, '<', $PREAMBLE ) or fail("cannot read $PREAMBLE: $!");
my $preamble = do { local $/; <$pre> };
close $pre;

my $banner = <<'BANNER';
<!-- GENERATED FILE - DO NOT EDIT. -->
<!-- This page is generated by tools/gen-userguide-cli.pl from the OPTIONS -->
<!-- section of doc/man/jnext.1.md, the single source it shares with the -->
<!-- jnext(1) man page and USAGE.md. To change the text of an option, edit -->
<!-- that file; to change the words around it, edit -->
<!-- src/doc/user-guide-cli-preamble.md. Then run `make docs-man` followed -->
<!-- by `make docs-userguide`, and commit both results. -->
<!-- A hand edit here FAILS `make docs-check`, and so fails every unit-test -->
<!-- and regression run. -->
BANNER

$preamble =~ s/\s+\z//;
$body     =~ s/\A\s+//;
$body     =~ s/\s+\z//;

open( my $out, '>', $OUT ) or fail("cannot write $OUT: $!");
print {$out} $banner, "\n", $preamble, "\n\n", $body, "\n";
close $out or fail("cannot close $OUT: $!");
