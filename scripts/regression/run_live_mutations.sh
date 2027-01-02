#!/usr/bin/env bash
set -euo pipefail

workspace=${GITHUB_WORKSPACE:?GITHUB_WORKSPACE is required}
runner_temp=${RUNNER_TEMP:?RUNNER_TEMP is required}
build_key=${REGRESSION_BUILD_CACHE_KEY:?REGRESSION_BUILD_CACHE_KEY is required}
scenario_sha=${REGRESSION_SCENARIO_SHA256:?REGRESSION_SCENARIO_SHA256 is required}
# Increment when shared execution or failure-detection semantics change. Per-mutant
# expected contracts are fingerprinted independently in mutation_specs.json.
runner_contract_version=1
source_root="$workspace/candidate-source"
build_dir="$workspace/build/candidate"
output_root="$workspace/artifacts/stages/mutations/mutations"
mutator="$source_root/scripts/regression/apply_product_mutation.py"
spec_file="$source_root/scripts/regression/mutation_specs.json"
evidence_helper="$source_root/scripts/regression/mutation_evidence.py"
mutator_sha=$(sha256sum "$mutator" | cut -d ' ' -f 1)
runner_sha=$(sha256sum "$source_root/scripts/regression/run_live_mutations.sh" "$evidence_helper" | sha256sum | cut -d ' ' -f 1)
candidate_commit=$(git -C "$source_root" rev-parse HEAD)
resume_dir=${MUTATION_RESUME_DIR:-}
mkdir -p "$output_root"

active_backup=''
restore_active_source() {
	if [[ -n "$active_backup" && -f "$active_backup" ]]; then
		cp -- "$active_backup" "$source_root/$active_source_path"
	fi
}
restore_source_and_verify() {
	cp -- "$active_backup" "$source_root/$active_source_path"
	local restored_sha
	restored_sha=$(sha256sum "$source_root/$active_source_path" | cut -d ' ' -f 1)
	[[ "$restored_sha" == "$source_before_sha" ]]
}
trap restore_active_source EXIT

mutations=(
	drop-hook-press
	drop-hook-release
	route-dummy-input-to-main
	freeze-cursor-x
	zero-fast-prediction-offset
	round-fast-offset-down
	drop-saiko-plus-extra-tick
	drop-amf-identity
	reverse-amf-metadata-order
	offset-clientver-string
	drop-input-packets
)

for mutation in "${mutations[@]}"; do
	mapfile -t identity_fields < <(python3 "$evidence_helper" identity \
		--spec-file "$spec_file" --mutation "$mutation" --source-root "$source_root" \
		--build-cache-key "$build_key" --scenario-sha256 "$scenario_sha" \
		--mutator-sha256 "$mutator_sha" --runner-sha256 "$runner_sha" \
		--runner-contract-version "$runner_contract_version")
	if [[ ${#identity_fields[@]} -ne 6 ]]; then
		echo "could not read mutation contract: $mutation" >&2
		exit 1
	fi
	source_path=${identity_fields[0]#source_path=}
	source_before_sha=${identity_fields[1]#source_sha256=}
	spec_sha=${identity_fields[2]#spec_sha256=}
	input_key=${identity_fields[3]#input_key=}
	failure_kind=${identity_fields[4]#failure_kind=}
	expected_failure=${identity_fields[5]#expected_failure=}
	mutation_dir="$output_root/$mutation"
	mkdir -p "$mutation_dir"

	resume_result=''
	if [[ -n "$resume_dir" && -f "$resume_dir/$mutation/result.txt" ]]; then
		resume_result="$resume_dir/$mutation/result.txt"
		if python3 "$evidence_helper" can-reuse --result "$resume_result" --input-key "$input_key"; then
			cp -- "$resume_result" "$mutation_dir/result.txt"
			cp -- "$resume_dir/$mutation/"* "$mutation_dir/"
			echo "REUSED: $mutation (exact build, scenario, mutator, source and failure contract)" | tee -a "$output_root/results.txt"
			continue
		fi
	fi

	active_source_path=$source_path
	active_backup="$runner_temp/amf-regression-mutation/$mutation/$source_path"
	mkdir -p "$(dirname "$active_backup")"
	cp -- "$source_root/$source_path" "$active_backup"
	find "$build_dir" -type f -name '*.gcda' -delete
	if ! python3 "$mutator" --source "$source_root" --mutation "$mutation" > "$mutation_dir/$mutation.patch.log" 2>&1; then
		if ! restore_source_and_verify; then
			echo "failed to restore exact source after patch failure: $mutation" >&2
			exit 1
		fi
		active_backup=''
		{
			printf 'mutation=%s\nresult=patch-failed\ninput_key=%s\n' "$mutation" "$input_key"
		} > "$mutation_dir/result.txt"
		cat "$mutation_dir/$mutation.patch.log"
		exit 1
	fi
	if ! cmake --build "$build_dir" --target game-client game-server --parallel 2 > "$mutation_dir/$mutation.build.log" 2>&1; then
		if ! restore_source_and_verify; then
			echo "failed to restore exact source after build failure: $mutation" >&2
			exit 1
		fi
		active_backup=''
		cmake --build "$build_dir" --target game-client game-server --parallel 2 > "$mutation_dir/$mutation.restore-build.log" 2>&1
		{
			printf 'mutation=%s\nresult=build-failed\ninput_key=%s\n' "$mutation" "$input_key"
		} > "$mutation_dir/result.txt"
		cat "$mutation_dir/$mutation.build.log"
		exit 1
	fi
	if [[ "$mutation" == 'drop-saiko-plus-extra-tick' ]]; then
		export AMF_REGRESSION_INPUT_MODE=7
	else
		export AMF_REGRESSION_INPUT_MODE=1
	fi
	export AMF_REGRESSION_SUBTICK_AIMING=0
	export HOME="$runner_temp/amf-regression-mutation/$mutation/home"
	export XDG_CONFIG_HOME="$runner_temp/amf-regression-mutation/$mutation/config"
	export XDG_DATA_HOME="$runner_temp/amf-regression-mutation/$mutation/data"
	mkdir -p "$HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME"
	set +e
	xvfb-run -a -s '-screen 0 1280x800x24' \
		python3 "$source_root/scripts/integration_test.py" \
			--show-full-output --keep-tmpdirs \
			--require-regression-wire-trace \
			--regression-trace-output "$mutation_dir/$mutation.trace.json" \
			"$build_dir" amf_live_client_server_trace \
		> "$mutation_dir/$mutation.log" 2>&1
	test_status=$?
	set -e
	if ! restore_source_and_verify; then
		echo "failed to restore exact source after test: $mutation" >&2
		exit 1
	fi
	active_backup=''
	if ! cmake --build "$build_dir" --target game-client game-server --parallel 2 > "$mutation_dir/$mutation.restore-build.log" 2>&1; then
		cat "$mutation_dir/$mutation.restore-build.log"
		printf 'mutation=%s\nresult=restore-build-failed\ninput_key=%s\n' "$mutation" "$input_key" > "$mutation_dir/result.txt"
		exit 1
	fi

	if [[ $test_status -eq 0 ]]; then
		result='survived'
		pass=1
	elif [[ "$failure_kind" == 'fixed' ]] && grep -Fq -- "$expected_failure" "$mutation_dir/$mutation.log"; then
		result='killed'
		pass=0
	elif [[ "$failure_kind" == 'regex' ]] && grep -Eq -- "$expected_failure" "$mutation_dir/$mutation.log"; then
		result='killed'
		pass=0
	else
		result='unexpected-failure'
		pass=1
	fi
	log_sha=$(sha256sum "$mutation_dir/$mutation.log" | cut -d ' ' -f 1)
	patch_log_sha=$(sha256sum "$mutation_dir/$mutation.patch.log" | cut -d ' ' -f 1)
	build_log_sha=$(sha256sum "$mutation_dir/$mutation.build.log" | cut -d ' ' -f 1)
	restore_build_log_sha=$(sha256sum "$mutation_dir/$mutation.restore-build.log" | cut -d ' ' -f 1)
	trace_sha='missing'
	trace_file='missing'
	if [[ -f "$mutation_dir/$mutation.trace.json" ]]; then
		trace_sha=$(sha256sum "$mutation_dir/$mutation.trace.json" | cut -d ' ' -f 1)
		trace_file="$mutation.trace.json"
	fi
	{
		printf 'mutation=%s\nresult=%s\ninput_key=%s\n' "$mutation" "$result" "$input_key"
		printf 'build_cache_key_sha256=%s\nscenario_sha256=%s\n' "$(printf '%s' "$build_key" | sha256sum | cut -d ' ' -f 1)" "$scenario_sha"
		printf 'mutator_sha256=%s\nrunner_sha256=%s\nrunner_contract_version=%s\nspec_sha256=%s\n' "$mutator_sha" "$runner_sha" "$runner_contract_version" "$spec_sha"
		printf 'source_path=%s\nsource_sha256=%s\nexpected_failure=%s\n' "$source_path" "$source_before_sha" "$expected_failure"
		printf 'log_file=%s.log\nlog_sha256=%s\n' "$mutation" "$log_sha"
		printf 'patch_log_file=%s.patch.log\npatch_log_sha256=%s\n' "$mutation" "$patch_log_sha"
		printf 'build_log_file=%s.build.log\nbuild_log_sha256=%s\n' "$mutation" "$build_log_sha"
		printf 'restore_build_log_file=%s.restore-build.log\nrestore_build_log_sha256=%s\n' "$mutation" "$restore_build_log_sha"
		printf 'trace_file=%s\ntrace_sha256=%s\n' "$trace_file" "$trace_sha"
	} > "$mutation_dir/result.txt"
	if [[ $pass -ne 0 ]]; then
		if [[ "$result" == 'survived' ]]; then
			echo "Mutation survived the full-client E2E gate: $mutation" >&2
		else
			echo "Mutation did not fail for its specified contract: $mutation ($result)" >&2
		fi
		exit 1
	fi
	echo "KILLED: $mutation" | tee -a "$output_root/results.txt"
done

printf 'suite_result=passed\nmutations_total=%s\n' "${#mutations[@]}" > "$output_root/suite-result.txt"
