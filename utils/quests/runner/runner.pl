#!/usr/bin/perl
# Quest test runner, Perl side (docs/server/quest-tests.md): runs one event of a Perl quest against a mock server and
# prints what the quest did, one JSON array per line, in the Lua API's names so a converted quest can be compared.
#
#   perl runner.pl CASE.json
#
# CASE.json: {"script": "qeynos2/Guard_Bob.pl", "root": "<quests folder>", "event": "say", "state": {...},
#             "vars": {"text": "hail"}, "items": [[13005, 1]], "money": {"copper": 0, ...}}
# The mock state and the trace rules are shared with runner.lua through mock_state.json.

use strict;
use warnings;
no warnings 'redefine';
use JSON::PP;

our @TRACE;
our %STATE;
our $HANDIN;      # {items => [[id, count], ...], money => {...}, started => 0/1}
our $RAND_CALLS = 0;

BEGIN {
	# deterministic: rand() is always the lowest value, as math.random is in runner.lua
	*CORE::GLOBAL::rand  = sub { return 0; };
	*CORE::GLOBAL::srand = sub { return 0; };
	*CORE::GLOBAL::time  = sub { return 1700000000; };
	*CORE::GLOBAL::sleep = sub { return 0; };
}

sub record { push @TRACE, [@_]; }

# ---------------------------------------------------------------------------------------------------------------
# rules shared with runner.lua (mock_state.json): which calls are queries, and what queries answer
my $RULES;

sub is_query {
	my ($name, $prefixes, $names) = @_;
	for my $p (@$prefixes) { return 1 if index($name, $p) == 0; }
	for my $n (@$names) { return 1 if $name eq $n; }
	return 0;
}
# queries that answer with an object: "self" (CastToNPC) or the kind of mock object
sub object_query {
	my ($name) = @_;
	my $q = $RULES->{object_queries};
	return $q->{$name} if exists $q->{$name};
	return undef if grep { $_ eq $name } @{$RULES->{query_methods}};  # GetClientVersion is a number
	for my $p (keys %{$RULES->{object_query_prefixes}}) {
		return $RULES->{object_query_prefixes}{$p} if index($name, $p) == 0;
	}
	return undef;
}

sub is_query_method { return is_query($_[0], $RULES->{query_method_prefixes}, $RULES->{query_methods}); }
sub is_query_function { return is_query($_[0], $RULES->{query_function_prefixes}, $RULES->{query_functions}); }

sub number_or_text {
	my ($v) = @_;
	return $v unless defined $v;
	return $v + 0 if !ref($v) && $v =~ /^-?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?$/ && $v !~ /^0\d/;
	return $v;
}

sub plain_args {
	my @out;
	for my $a (@_) {
		if (ref($a) && ref($a) =~ /^Mock::/) { push @out, '<' . $a->{kind} . '>'; }
		elsif (ref($a) eq 'HASH') { push @out, { map { $_ => number_or_text($a->{$_}) } keys %$a }; }
		elsif (ref($a) eq 'ARRAY') { push @out, [map { number_or_text($_) } @$a]; }
		else { push @out, number_or_text($a); }
	}
	return @out;
}

# ---------------------------------------------------------------------------------------------------------------
# hand-ins, as NPC::CheckHandin: money must match exactly; items are taken from one bucket for the whole event
sub check_handin {
	my ($required_items, $required_money) = @_;
	my $h = $HANDIN;
	for my $c (qw(platinum gold silver copper)) {
		return 0 if ($h->{money}{$c} // 0) != ($required_money->{$c} // 0);
	}
	my @before = map { [@$_] } @{$h->{items}};
	# no items handed in and none required: money only; one side empty: not met
	if (!@{$h->{items}} || !@$required_items) {
		return 0 if @{$h->{items}} || @$required_items;
		$h->{money} = {};
		return 1;
	}
	for my $r (@$required_items) {
		my ($rid, $rcount) = @$r;
		for my $i (@{$h->{items}}) {
			last if $rcount <= 0;
			next unless $i->[0] == $rid && $i->[1] > 0;
			my $use = $rcount < $i->[1] ? $rcount : $i->[1];
			$i->[1] -= $use;
			$rcount -= $use;
		}
		if ($rcount > 0) {
			$h->{items} = \@before;
			return 0;
		}
	}
	$h->{items} = [grep { $_->[1] > 0 } @{$h->{items}}];
	$h->{money} = {};
	return 1;
}

sub finish_handin {
	return unless $HANDIN && $HANDIN->{trade};
	for my $i (@{$HANDIN->{items}}) {
		record('return', $i->[0], $i->[1]) if $i->[1] > 0;
	}
	my $m = $HANDIN->{money} || {};
	if (grep { ($m->{$_} // 0) > 0 } qw(platinum gold silver copper)) {
		record('return_money', map { $m->{$_} // 0 } qw(copper silver gold platinum));
	}
}

# ---------------------------------------------------------------------------------------------------------------
# mock objects: queries answer from the state, everything else is recorded as "kind:Method"
package Mock::Object;
our $AUTOLOAD;

sub new { my ($class, $kind, $data) = @_; return bless {kind => $kind, data => $data || {}}, $class; }

sub CheckHandin {
	my ($self, $client, $handin, $required, @insts) = @_;
	my (@items, %money);
	for my $k (keys %$required) {
		next if $k eq '0' || $k eq '';
		if ($k =~ /^\d+$/) { push @items, [$k + 0, $required->{$k} + 0]; }
		else { $money{$k} = $required->{$k} + 0; }
	}
	@items = sort { $a->[0] <=> $b->[0] } @items;
	return main::check_handin(\@items, \%money);
}

sub AUTOLOAD {
	my $self = shift;
	my $name = $AUTOLOAD;
	$name =~ s/.*:://;
	return if $name eq 'DESTROY';
	my $kind = $self->{kind};
	# methods that return a list: the mock world has nothing in it
	return () if $main::LIST_METHOD{$name};
	if (my $object_kind = main::object_query($name)) {
		return $object_kind eq 'self' ? $self : Mock::Object->new($object_kind);
	}
	if (main::is_query_method($name)) {
		return main::query_method($kind, $self->{data}, $name, @_);
	}
	main::record("$kind:$name", main::plain_args(@_));
	return 1;
}

package main;

sub query_method {
	my ($kind, $data, $name, @args) = @_;
	my $answers = $RULES->{answers}{$kind} || {};
	if (exists $data->{$name}) { return $data->{$name}; }
	if (exists $answers->{$name}) {
		my $v = $answers->{$name};
		if (!ref($v) && $v =~ /^\$(.*)$/) {
			return $STATE{$kind}{$1};
		}
		return $v;
	}
	return 0;
}

# ---------------------------------------------------------------------------------------------------------------
# quest::, recorded unless a query
package quest;
our $AUTOLOAD;

sub AUTOLOAD {
	my $name = $AUTOLOAD;
	$name =~ s/.*:://;
	return if $name eq 'DESTROY';
	return () if $main::LIST_FUNCTION{$name};
	if (main::is_query_function($name)) {
		return main::query_function($name, @_);
	}
	main::record("quest.$name", main::plain_args(@_));
	return 1;
}

sub ChooseRandom { return $_[0]; }
sub saylink { my ($text, $silent, $link) = @_; return '[' . (defined $link && $link ne '' ? $link : $text) . ']'; }
sub silent_saylink { my ($text, $link) = @_; return '[' . (defined $link && $link ne '' ? $link : $text) . ']'; }
sub varlink { return '[item ' . $_[0] . ']'; }
sub handin {
	my ($h) = @_;
	my @items = sort { $a->[0] <=> $b->[0] } map { [$_ + 0, $h->{$_} + 0] } grep { /^\d+$/ && $_ ne '0' } keys %$h;
	my %money = map { $_ => $h->{$_} + 0 } grep { !/^\d+$/ } keys %$h;
	return main::check_handin(\@items, \%money);
}

package main;

sub query_function {
	my ($name, @args) = @_;
	my $a = $RULES->{function_answers}{$name};
	if (defined $a) {
		return $STATE{$1}{$2} if !ref($a) && $a =~ /^\$(\w+)\.(.*)$/;
		return $a;
	}
	return 0;
}

# ---------------------------------------------------------------------------------------------------------------
sub slurp { my ($p) = @_; open(my $f, '<', $p) or die "cannot read $p: $!"; local $/; my $s = <$f>; close $f; return $s; }

my $case = decode_json(slurp($ARGV[0]));
$RULES = decode_json(slurp($case->{rules}));
%STATE = %{$RULES->{state}};
our %LIST_METHOD = map { $_ => 1 } @{$RULES->{list_methods} || []};
our %LIST_FUNCTION = map { $_ => 1 } @{$RULES->{list_functions} || []};
for my $k (keys %{$case->{state} || {}}) {
	$STATE{$k} = {%{$STATE{$k} || {}}, %{$case->{state}{$k}}};
}

my $root = $case->{root};
chdir $root or die "cannot enter $root";

# the plugins, as the zone loads them: every plugins/*.pl into package plugin
{
	package plugin;
	no strict;
	for my $file (sort glob('plugins/*.pl')) {
		next if $file =~ /MySQL\.pl$/; # needs DBI and a database
		my $code = main::slurp($file);
		eval "package plugin; no strict; no warnings; $code\n; 1;";
	}
}

my $package = 'qst_test';
my $client = Mock::Object->new('client');
my $npc    = Mock::Object->new('npc');
my $entity = Mock::Object->new('entity_list');
my $zoneobj = Mock::Object->new('zone');

# the event's variables, named and valued as zone/embparser.cpp exports them
my %vars = (
	name => $STATE{client}{name}, race => $STATE{client}{race_name}, class => $STATE{client}{class_name},
	ulevel => $STATE{client}{level}, userid => $STATE{client}{id}, uguild_id => $STATE{client}{guild_id},
	uguildrank => $STATE{client}{guild_rank}, status => $STATE{client}{status}, charid => $STATE{client}{character_id},
	mname => $STATE{npc}{name}, mobid => $STATE{npc}{id}, mlevel => $STATE{npc}{level}, hpratio => $STATE{npc}{hp_ratio},
	x => $STATE{npc}{x}, y => $STATE{npc}{y}, z => $STATE{npc}{z}, h => $STATE{npc}{heading},
	npc_id => $STATE{npc}{npc_type_id}, faction => $STATE{client}{faction_level},
	instanceid => $STATE{zone}{instance_id}, instanceversion => $STATE{zone}{instance_version},
	zonehour => $STATE{zone}{hour}, zoneid => $STATE{zone}{id}, zoneln => $STATE{zone}{long_name},
	zonemin => $STATE{zone}{minute}, zonesn => $STATE{zone}{short_name}, zonetime => $STATE{zone}{hour} * 100 + $STATE{zone}{minute},
	zoneuptime => 3600, zoneweather => 0,
	%{$case->{vars} || {}},
);

{
	no strict 'refs';
	for my $k (keys %vars) { ${"${package}::$k"} = $vars{$k}; }
	${"${package}::client"} = $client;
	${"${package}::npc"} = $npc;
	${"${package}::entity_list"} = $entity;
	${"${package}::zone"} = $zoneobj;
	%{"${package}::qglobals"} = %{$STATE{client}{globals} || {}};

	if (($case->{event} // '') eq 'item') {
		my @items = map { [$_->[0] + 0, ($_->[1] // 1) + 0] } @{$case->{items} || []};
		my %count;
		for my $n (1 .. 8) {
			my $it = $items[$n - 1];
			${"${package}::item$n"} = $it ? $it->[0] : 0;
			${"${package}::item${n}_charges"} = $it ? $it->[1] : 0;
			${"${package}::item${n}_attuned"} = 0;
			${"${package}::item${n}_inst"} = $it ? Mock::Object->new('item', {GetID => $it->[0], GetCharges => $it->[1], RemoveTaskDeliveredItems => $it->[1]}) : undef;
			$count{$it->[0]}++ if $it;
		}
		$count{0} = 8 - scalar(@items);
		%{"${package}::itemcount"} = %count;
		my %money = map { $_ => ($case->{money}{$_} // 0) + 0 } qw(copper silver gold platinum);
		${"${package}::$_"} = $money{$_} for keys %money;
		$HANDIN = {trade => 1, items => [map { [@$_] } @items], money => {%money}};
	}
}

my $code = slurp($case->{script});
my $ok = eval "package $package; no strict; no warnings; $code\n; 1;"; # the newline: a file may end in a comment
if (!$ok) {
	print JSON::PP->new->ascii(1)->encode(['error', 'load', "$@"]), "\n";
	exit 0;
}

# the zone spawns an NPC before anything else happens to it: run its spawn handler first, unrecorded
{
	no strict 'refs';
	if ($case->{event} ne 'spawn' && defined &{"${package}::EVENT_SPAWN"}) {
		eval { &{"${package}::EVENT_SPAWN"}(); 1; };
		@TRACE = ();
	}
}

my $sub = 'EVENT_' . uc($case->{event} eq 'item' ? 'ITEM' : $case->{event});
{
	no strict 'refs';
	if (defined &{"${package}::$sub"}) {
		my $done = eval { &{"${package}::$sub"}(); 1; };
		if (!$done) {
			my $err = "$@";
			$err =~ s/ at \(eval \d+\) line \d+\.?\n?//g;
			record('error', 'run', $err);
		}
	}
	else {
		record('no_handler', $sub);
	}
}
finish_handin();

my $json = JSON::PP->new->canonical(1)->ascii(1); # bytes above 0x7f as \u00XX, as runner.lua writes them
print $json->encode($_), "\n" for @TRACE;
