#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 4 ]]; then
	echo "usage: $0 <workspace> <baseline-source> <candidate-source> <output-dir>" >&2
	exit 2
fi

workspace=$(realpath "$1")
baseline_source=$(realpath "$2")
candidate_source=$(realpath "$3")
output_dir=$(realpath -m "$4")
mkdir -p "$output_dir"

cd "$workspace"
gcovr --version
gcovr \
	--root "$baseline_source" \
	--object-directory "$workspace/build/baseline" \
	--gcov-exclude-directories '.*CompilerId(C|CXX)$' \
	--filter "$baseline_source/src/" \
	--branches --print-summary \
	--xml-pretty --xml "$output_dir/baseline-coverage.xml" \
	--json-pretty --json "$output_dir/baseline-coverage.json" \
	2>&1 | tee "$output_dir/baseline-coverage.log"
gcovr \
	--root "$candidate_source" \
	--object-directory "$workspace/build/candidate" \
	--gcov-exclude-directories '.*CompilerId(C|CXX)$' \
	--filter "$candidate_source/src/" \
	--branches --print-summary \
	--xml-pretty --xml "$output_dir/candidate-coverage.xml" \
	--json-pretty --json "$output_dir/candidate-coverage.json" \
	2>&1 | tee "$output_dir/candidate-coverage.log"
{
	printf '%s\n' '# Coverage parser observations' '' \
		'Both test builds use GCC atomic profile-counter updates because the live matrix runs concurrent client threads. gcovr is left in strict mode and the workflow fails on malformed GCOV input. The full report logs are retained beside the XML and JSON reports.' '' \
		'Observed parser warnings:'
	grep -hE 'NegativeHits|negative hit|branch +[0-9]+ taken -[0-9]+' "$output_dir/baseline-coverage.log" "$output_dir/candidate-coverage.log" || printf '%s\n' 'None.'
} > "$output_dir/coverage-parser-observations.md"
