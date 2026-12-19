#!/usr/bin/env bash
# Quest data slice Q8, offline rehearsal of the whole bulk conversion (docs/server/quest-data.md 11.7):
#
#   utils/quests/convert/tests/q8_offline.sh QUESTS TESTS OUT [FIRST]
#
# copies QUESTS (the quests repository, or any export of quest_scripts) to OUT/tree, makes the plan (OUT/plan.json,
# FIRST the zones of batch 1, default qeynos,qeynos2), then runs every batch in order with batches.py run, each on
# the tree the batches before it left (as the live conversion does), TESTS as the recorded traces. A batch's
# before/after copies are removed once it passed (KEEP=1 keeps them); its report, status, smoke quest and names stay
# in OUT/batch-N. Prints one line per batch and the totals; exits 1 at the first batch whose gates fail. QUESTS and
# TESTS are only read. QUEST_RUNNER_LUA as for lua2data.py.
set -u
[ $# -ge 3 ] || { sed -n '2,12p' "$0"; exit 2; }
quests=$(cd "$1" && pwd) tests=$(cd "$2" && pwd) out=$3 first=${4:-qeynos,qeynos2}
here=$(cd "$(dirname "$0")" && pwd)
batches="python3 $here/../batches.py"
[ -e "$out" ] && { echo "FAIL $out exists"; exit 2; }
mkdir -p "$out"
out=$(cd "$out" && pwd)
cp -r "$quests" "$out/tree"
rm -rf "$out/tree/.git" "$out/tree/.tests"
$batches plan "$out/tree" "--first=$first" "--out=$out/plan.json" > "$out/plan.txt" || { echo "FAIL plan"; exit 1; }
tail -1 "$out/plan.txt"
n=$(python3 -c 'import json,sys; print(len(json.load(open(sys.argv[1]))["batches"]))' "$out/plan.json")
start=$(date +%s)
for i in $(seq 1 "$n"); do
	w=$out/batch-$i
	$batches run "$out/tree" "$w" "--plan=$out/plan.json" "--batch=$i" "--tests=$tests" > "$out/batch-$i.log" 2>&1
	tail -1 "$out/batch-$i.log"
	python3 -c 'import json,sys; sys.exit(0 if json.load(open(sys.argv[1]))["ok"] else 1)' "$w/status.json" 2>/dev/null || {
		echo "FAIL batch $i (see $w/report.txt)"
		exit 1
	}
	# the next batch starts from this one's result
	rm -rf "$out/tree"
	cp -r "$w/after" "$out/tree"
	rm -rf "$out/tree/.tests"
	[ "${KEEP:-0}" = 1 ] || rm -rf "$w/before" "$w/after"
done
python3 - "$out" "$n" <<'EOF'
import json, sys
out, n = sys.argv[1], int(sys.argv[2])
t = {"kept": 0, "entirely_data": 0, "put_back": 0, "diff_cases": 0, "check_scripts": 0, "check_cases": 0,
     "failing_before": 0, "smoke_hails": 0}
for i in range(1, n + 1):
    s = json.load(open("%s/batch-%d/status.json" % (out, i)))
    t["kept"] += s["kept"]
    t["entirely_data"] += s["entirely_data"]
    t["put_back"] += len(s["put_back"])
    t["diff_cases"] += s["gates"]["diff"]["cases"]
    t["check_scripts"] += s["gates"]["check"]["scripts"]
    t["check_cases"] += s["gates"]["check"]["cases"]
    t["failing_before"] += s["gates"]["check"]["failing_before"]
    t["smoke_hails"] += s["smoke_hails"]
print("%d batches: %d scripts converted (%d entirely data), %d put back; diff %d cases, 0 differences; "
      "check %d scripts with recorded traces (%d cases, %d already failing before and unchanged); %d smoke hails"
      % (n, t["kept"], t["entirely_data"], t["put_back"], t["diff_cases"], t["check_scripts"], t["check_cases"],
         t["failing_before"], t["smoke_hails"]))
EOF
echo "ok: every batch passed in $(( $(date +%s) - start )) s; the converted tree is $out/tree"
