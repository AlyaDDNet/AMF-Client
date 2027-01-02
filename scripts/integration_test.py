#!/usr/bin/env python3
from collections import namedtuple
from pathlib import Path
from queue import Queue
from threading import Thread
from time import sleep, time
from urllib import request
from urllib.request import Request, urlopen
from uuid import UUID, uuid4
import io
import json
import os
import queue
import random
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import traceback

from regression.client_log import wait_for_log_file_exact
from regression.teehistorian_trace import (
	AMF_WIRE_UUIDS,
	decode_clientver_wire_message,
	decode_player_input_wire_message,
	decode_string_wire_message,
	generated_revision,
	parse_teehistorian,
	parse_wire_observations,
)
from regression.x11_input import move_pointer_relative, move_pointer_to_window


def urlopen_anystatus(url):
	# Adapted from https://stackoverflow.com/a/74844056:
	class NonRaisingHttpErrorProcessor(request.HTTPErrorProcessor):
		def https_response(self, request, response):
			return response

		def http_response(self, request, response):
			return response

	return request.build_opener(NonRaisingHttpErrorProcessor).open(url)


# TODO: less strict default timeouts?

# TODO: what kind of ASAN support did integration_test.sh have?

# TODO: check for valgrind errors


class Log(namedtuple("Log", "timestamp level line")):
	@classmethod
	def parse(cls, line):
		if line.startswith("=="):
			pid, line = line[2:].split("== ", 1)
			return cls(None, "valgrind", f"{pid}: {line}")
		elif not line.startswith("["):
			# DDNet log
			date, time, level, line = line.split(" ", 3)
			return cls(f"{date} {time}", level, line)
		else:
			# Rust log
			datetime, level, line = line.split(" ", 2)
			return cls(datetime.removeprefix("["), level, line.removeprefix(" ").replace("]", ":", 1))

	def raise_on_error(self, timeout_id):
		pass


class Exit(namedtuple("Exit", "")):
	def raise_on_error(self, timeout_id):
		pass


class UncleanExit(namedtuple("UncleanExit", "reason")):
	def raise_on_error(self, timeout_id):
		raise RuntimeError(f"unclean exit: {self.reason}")


class TestTimeout(namedtuple("TestTimeout", "")):
	def raise_on_error(self, timeout_id):
		raise TimeoutError("test timeout")


class Timeout(namedtuple("Timeout", ["id", "description"])):
	def raise_on_error(self, timeout_id):
		if timeout_id == self.id:
			raise TimeoutError(f"timeout waiting for {self.description}")


# This class is used to track that each timeout value is multiplied by
# `timeout_multiplier` exactly once.
class TimeoutParam(namedtuple("Timeout", ["start", "unmultiplied_duration", "description"])):
	def __new__(cls, duration, description):
		return super().__new__(cls, time(), duration, description)

	def remaining_duration(self, test_env):
		duration = test_env.runner.timeout_multiplier * self.unmultiplied_duration
		return max((self.start + duration) - time(), 0)


def relpath(path, start=os.curdir):
	try:
		return os.path.relpath(path, start)
	except ValueError:
		return os.path.realpath(path)


def popen(args, *, cwd, **kwargs):
	# If cwd is set, we might need to fix up the program path: On Windows, the
	# executed program is relative to the current process's working directory.
	if cwd is not None and os.name == "nt":
		# If relative and contains a path separator.
		if not os.path.isabs(args[0]) and os.path.dirname(args[0]) != "":
			args = [relpath(os.path.join(cwd, args[0]))] + args[1:]
	return subprocess.Popen(args, cwd=cwd, **kwargs)


GREEN = "\x1b[32m"
RED = "\x1b[31m"
RESET = "\x1b[m"
YELLOW = "\x1b[33m"


class TestRunner:
	def __init__(self, ddnet, ddnet_server, ddnet_mastersrv, repo_dir, test_dir, show_full_output, test_websockets, valgrind_memcheck, keep_tmpdirs, timeout_multiplier, regression_trace_output, require_regression_wire_trace):
		self.ddnet = ddnet
		self.ddnet_server = ddnet_server
		self.ddnet_mastersrv = ddnet_mastersrv
		self.repo_dir = repo_dir
		self.data_dir = os.path.join(test_dir, "data")
		self.test_dir = test_dir
		self.extra_env_vars = {}
		self.show_full_output = show_full_output
		self.test_websockets = test_websockets
		self.keep_tmpdirs = keep_tmpdirs
		self.timeout_multiplier = timeout_multiplier
		self.valgrind_memcheck = valgrind_memcheck
		self.build_dir = os.path.abspath(test_dir)
		self.regression_trace_output = regression_trace_output
		self.require_regression_wire_trace = require_regression_wire_trace
		self.regression_traces = []
		if self.valgrind_memcheck:
			self.timeout_multiplier *= 25
		# `conn_timeout` is wall clock inside the engine, so it has to be scaled like
		# the test timeouts, otherwise a slowed down client or server drops its own
		# connection while the test is still waiting. 100 is the default of the config
		# variable, 1000 its maximum.
		self.conn_timeout = min(1000, round(100 * self.timeout_multiplier))

	def run_test(self, test):
		tmp_dir = tempfile.mkdtemp(prefix=f"integration_{test.name}_", dir=self.test_dir)
		tmp_dir_cleanup = not self.keep_tmpdirs
		try:
			env = TestEnvironment(self, test.name, tmp_dir, timeout=test.timeout)
			try:
				test(env)
			except Exception as e:  # noqa: BLE001 blind-except
				env.kill_all()
				error = "".join(traceback.format_exception(type(e), e, e.__traceback__))
				error = error + env.format_valgrind_memcheck_errors()
				error = error + env.format_stdout_stderr()
				tmp_dir_cleanup = False
			else:
				env.kill_all()
				error = None
				if self.valgrind_memcheck:
					error = env.format_valgrind_memcheck_errors()
					if error:
						error = error + env.format_stdout_stderr()
						tmp_dir_cleanup = False
					else:
						error = None
		finally:
			if tmp_dir_cleanup:
				shutil.rmtree(tmp_dir)
				tmp_dir = None
			elif error:
				with open(os.path.join(tmp_dir, "test_failure.log"), "w", encoding="utf-8") as test_failure_file:
					test_failure_file.write(error)
		return relpath(tmp_dir) if tmp_dir is not None else None, error

	def run_tests(self, tests):
		tests = list(tests)
		print("running {} test{}".format(len(tests), "s" if len(tests) != 1 else ""))
		start = time()
		failed = []
		num_passed = 0
		num_skipped = 0
		for test in tests:
			if test.requires_mastersrv and self.ddnet_mastersrv is None:
				print(f"{test.name} ... {YELLOW}skipped{RESET}")
				num_skipped += 1
				continue
			if test.requires_websockets and not self.test_websockets:
				print(f"{test.name} ... {YELLOW}skipped{RESET}")
				num_skipped += 1
				continue
			if test.requires_regression_wire_trace and not self.require_regression_wire_trace:
				print(f"{test.name} ... {YELLOW}skipped{RESET} (requires the dedicated GUI/wire-observer regression build)")
				num_skipped += 1
				continue
			print(f"{test.name} ... ", end="", flush=True)
			tmp_dir, error = self.run_test(test)
			tmp_dir_formatted = f" ({tmp_dir})" if tmp_dir is not None else ""
			if error:
				print(f"{RED}FAILED{RESET}{tmp_dir_formatted}")
				failed.append((test.name, error))
			else:
				print(f"{GREEN}ok{RESET}{tmp_dir_formatted}")
				num_passed += 1
		print()
		if len(tests) != len(failed) + num_passed + num_skipped:
			raise AssertionError("invalid counts")
		if failed:
			print("failures:")
			print()
			for test, details in failed:
				print(f"---- {test} ----")
				print(details)
		if failed:
			print("failures:")
			for test, _ in failed:
				print(f"    {test}")
			print()
		result = f"{RED}FAILED{RESET}" if failed else f"{GREEN}ok{RESET}"
		duration = time() - start
		print(f"test result: {result}. {num_passed} passed; {num_skipped} skipped, {len(failed)} failed; finished in {duration:.2f}s")
		print()
		if self.regression_trace_output:
			with open(self.regression_trace_output, "w", encoding="utf-8") as trace_file:
				json.dump({"traces": self.regression_traces}, trace_file, indent=2)
				trace_file.write("\n")
		return bool(failed)


class TestEnvironment:
	def __init__(self, runner, name, tmp_dir, timeout):
		self.runner = runner
		self.tmp_dir = tmp_dir
		with open(os.path.join(self.tmp_dir, "storage.cfg"), "w", encoding="utf-8") as f:
			f.write(f"""\
add_path .
add_path {relpath(self.runner.data_dir, tmp_dir)}
""")
		self.ddnet = os.path.relpath(runner.ddnet, self.tmp_dir)
		self.ddnet_server = os.path.relpath(runner.ddnet_server, self.tmp_dir)
		self.ddnet_mastersrv = os.path.relpath(runner.ddnet_mastersrv, self.tmp_dir) if runner.ddnet_mastersrv is not None else None
		self.run_prefix_args = []
		if self.runner.valgrind_memcheck:
			self.run_prefix_args = [
				"valgrind",
				"--tool=memcheck",
				"--gen-suppressions=all",
				"--suppressions={}".format(relpath(os.path.join(runner.repo_dir, "memcheck.supp"), self.tmp_dir)),
				# "--track-origins=yes", # too expensive, makes CI flaky
			]
		self.name = name
		self.num_clients = 0
		self.num_servers = 0
		self.num_mastersrvs = 0
		self.processes = []
		self.run_id = uuid4()
		self.full_stdouts_stderrs = []
		self.test_timeout_queue = Queue()
		run_test_timeout_thread(f"{self.name}_timeout", self, self.test_timeout_queue, TimeoutParam(timeout, f"{self.name} test"))

	def __del__(self):
		self.kill_all()

	def register_process(self, process, name, full_stdout, full_stderr):
		self.processes.append(process)
		self.full_stdouts_stderrs.append((name, full_stdout, full_stderr))

	def register_events_queue(self, queue):
		self.test_timeout_queue.put(queue)

	def server(self, *args, **kwargs):
		return Server(self, *args, **kwargs)

	def client(self, *args, **kwargs):
		return Client(self, *args, **kwargs)

	def mastersrv(self, *args, **kwargs):
		return Mastersrv(self, *args, **kwargs)

	def kill_all(self):
		for process in self.processes:
			if process.poll() is None:
				# print("warning: process hasn't terminated") # TODO
				process.kill()
		while self.processes:
			self.processes.pop().wait()

	def format_valgrind_memcheck_errors(self) -> str:
		for name, _, stderr in self.full_stdouts_stderrs:
			if any("== ERROR SUMMARY: " in line and "== ERROR SUMMARY: 0" not in line for line in stderr):
				joined_errors = "\n".join(line for line in stderr if line.startswith("=="))
				return f"--- valgrind memcheck: {name} ---\n{joined_errors}\n"
		return ""

	def format_stdout_stderr(self) -> str:
		max_lines = 5
		error = ""
		for name, stdout, stderr in self.full_stdouts_stderrs:
			if stdout:
				if self.runner.show_full_output or len(stdout) <= max_lines:
					joined_stdout = "\n".join(stdout)
				else:
					joined_stdout = f"({len(stdout) - max_lines} more lines)\n" + "\n".join(stdout[-max_lines:])
				error = error + f"--- stdout: {name} ---\n{joined_stdout}\n"
			if stderr:
				if self.runner.show_full_output or len(stderr) <= max_lines:
					joined_stderr = "\n".join(stderr)
				else:
					joined_stderr = f"({len(stderr) - max_lines} more lines)\n" + "\n".join(stderr[-max_lines:])
				error = error + f"--- stderr: {name} ---\n{joined_stderr}\n"
		return error


def run_lines_thread(name, file, output_filename, output_list, output_queue):
	def thread():
		output_file = None
		for line in file:
			if output_file is None:
				output_file = open(output_filename, "w", buffering=1, encoding="utf-8")  # line buffering
			output_file.write(line)
			line = line.rstrip("\r\n")
			output_list.append(line)
			if output_queue is not None:
				try:
					output_queue.put(Log.parse(line))
				except ValueError:
					# The client will sometimes print multiple log lines without timestamp and level, for example on assertion errors.
					# We store log lines verbatim if they could not be parsed, so we can output the log lines on test failures.
					output_queue.put(Log(timestamp=None, level=None, line=line))

	Thread(name=name, target=thread, daemon=True).start()


def run_exit_thread(name, process, queue, allow_unclean_exit):
	def thread():
		exit_code = process.wait()
		if allow_unclean_exit or exit_code == 0:
			queue.put(Exit())
		else:
			queue.put(UncleanExit(f"exit code {exit_code}"))

	Thread(name=name, target=thread, daemon=True).start()


def run_timeout_thread(name, test_env, input_queue, output_queue):
	def thread():
		param = None
		while True:
			timeout = param.remaining_duration(test_env) if param is not None else None
			try:
				id_, param = input_queue.get(timeout=timeout)
			except queue.Empty:
				output_queue.put(Timeout(id_, param.description))
				param = None
				del id_
			# TODO: quit this thread

	Thread(name=name, target=thread, daemon=True).start()


def run_test_timeout_thread(name, test_env, input_queue, param):
	def thread():
		outputs = []
		while True:
			timeout = param.remaining_duration(test_env)
			try:
				new_output = input_queue.get(timeout=timeout)
			except queue.Empty:
				for output in outputs:
					output.put(TestTimeout())
				break
			else:
				outputs.append(new_output)

	Thread(name=name, target=thread, daemon=True).start()


class Runnable:
	def __init__(self, test_env, name, args, *, extra_env_vars={}, log_is_stderr=False, allow_unclean_exit=False):  # noqa: B006 mutable-default-arguments
		self.name = name
		cur_env_vars = dict(os.environ)
		intersection = set(cur_env_vars) & (set(test_env.runner.extra_env_vars) | set(extra_env_vars))
		if intersection:
			raise ValueError("conflicting environment variable(s): {}".format(", ".join(sorted(intersection))))
		new_env_vars = {**cur_env_vars, **test_env.runner.extra_env_vars, **extra_env_vars}
		self.process = popen(
			test_env.run_prefix_args + args,
			cwd=test_env.tmp_dir,
			env=new_env_vars,
			stdin=subprocess.DEVNULL,
			stdout=subprocess.PIPE,
			stderr=subprocess.PIPE,
		)
		stdout_wrapper = io.TextIOWrapper(self.process.stdout, encoding="utf-8")
		stderr_wrapper = io.TextIOWrapper(self.process.stderr, encoding="utf-8")
		self.full_stdout = []
		self.full_stderr = []
		test_env.register_process(self.process, self.name, self.full_stdout, self.full_stderr)
		self.events = Queue()
		test_env.register_events_queue(self.events)
		self.next_timeout_id = 0
		self.timeout_queue = Queue()
		global_name = f"{test_env.name}_{self.name}"
		stdout_path = os.path.join(test_env.tmp_dir, f"{self.name}.stdout")
		stderr_path = os.path.join(test_env.tmp_dir, f"{self.name}.stderr")
		run_timeout_thread(f"{global_name}_timeout", test_env, self.timeout_queue, self.events)
		run_lines_thread(f"{global_name}_stdout", stdout_wrapper, stdout_path, self.full_stdout, self.events if not log_is_stderr else None)
		run_lines_thread(f"{global_name}_stderr", stderr_wrapper, stderr_path, self.full_stderr, self.events if log_is_stderr else None)
		run_exit_thread(f"{global_name}_exit", self.process, self.events, allow_unclean_exit)

	def register_timeout(self, timeout, description):
		timeout_id = self.next_timeout_id
		self.next_timeout_id += 1
		self.timeout_queue.put((timeout_id, TimeoutParam(timeout, description)))
		return timeout_id

	def next_event(self, timeout_id):
		event = self.events.get()
		event.raise_on_error(timeout_id)
		return event

	def clear_events(self):
		while True:
			try:
				event = self.events.get(block=False)
			except queue.Empty:
				break
			else:
				event.raise_on_error(None)

	def wait_for_log(self, fn, description, timeout=1):
		timeout_id = self.register_timeout(timeout, description)
		while True:
			event = self.next_event(timeout_id)
			if isinstance(event, Exit):
				raise EOFError(f"program exited unexpectedly waiting for {description}")  # noqa: TRY004 type-check-without-type-error
			elif isinstance(event, Log):
				if fn(event):
					return event

	def wait_for_log_prefix(self, prefix, timeout=1):
		return self.wait_for_log(lambda l: l.line.startswith(prefix), description=f"log line with prefix `{prefix}`", timeout=timeout)

	def wait_for_log_suffix(self, suffix, timeout=1):
		return self.wait_for_log(lambda l: l.line.endswith(suffix), description=f"log line with suffix `{suffix}`", timeout=timeout)

	def wait_for_log_exact(self, line, timeout=1):
		return self.wait_for_log(lambda l: l.line == line, description=f"log line exactly matching `{line}`", timeout=timeout)

	def wait_for_exit(self, timeout=10):
		timeout_id = self.register_timeout(timeout, "exit")
		while True:
			event = self.next_event(timeout_id)
			if isinstance(event, Exit):
				return


def fifo_name_path(test_env, name):
	if os.name != "nt":
		fifo_name = f"{name}.fifo"
		return (fifo_name, os.path.join(test_env.tmp_dir, fifo_name))
	else:
		pipe_name = f"{test_env.name}_{test_env.run_id}_{name}"
		return (pipe_name, rf"\\.\pipe\{pipe_name}")


def open_fifo(name):
	if os.name != "nt":
		name_arg = os.open(name, flags=os.O_WRONLY)
	else:
		name_arg = name
	return open(name_arg, "w", buffering=1, encoding="utf-8")  # line buffering


class Client(Runnable):
	def __init__(self, test_env, extra_args=[]):  # noqa: B006 mutable-default-arguments
		name = f"client{test_env.num_clients}"
		self.fifo_name, self.fifo_path = fifo_name_path(test_env, name)
		# Delay opening the FIFO until the client has started, because it will
		# block.
		self.fifo = None
		super().__init__(
			test_env,
			name,
			[
				test_env.ddnet,
				f"cl_input_fifo {self.fifo_name}",
				"gfx_fullscreen 0",
				"cl_save_settings 0",
				f"conn_timeout {test_env.runner.conn_timeout}",
			]
			+ extra_args,
		)
		test_env.num_clients += 1

	def command(self, command):
		if self.fifo is None:
			self.fifo = open_fifo(self.fifo_path)
		self.fifo.write(f"{command}\n")

	def exit(self):
		self.command("quit")

	def wait_for_startup(self, timeout=15):
		self.wait_for_log_prefix("client: version", timeout=timeout)


class Server(Runnable):
	def __init__(self, test_env, extra_args=[]):  # noqa: B006 mutable-default-arguments
		name = f"server{test_env.num_servers}"
		self.fifo_name, self.fifo_path = fifo_name_path(test_env, name)
		# Delay opening the FIFO until the server has started, because it will
		# block.
		self.fifo = None
		super().__init__(
			test_env,
			name,
			[
				test_env.ddnet_server,
				f"sv_input_fifo {self.fifo_name}",
				"sv_register 0",
				f"conn_timeout {test_env.runner.conn_timeout}",
			]
			+ extra_args,
		)
		test_env.num_servers += 1

	def command(self, command):
		if self.fifo is None:
			self.fifo = open_fifo(self.fifo_path)
		self.fifo.write(f"{command}\n")

	def next_event(self, timeout_id):
		event = super().next_event(timeout_id)
		if isinstance(event, Log):
			if event.line.startswith("server: using port "):
				self.port = int(event.line[len("server: using port ") :])
			elif event.line.startswith("server: | rcon password: '"):
				_, self.rcon_password, _ = event.line.split("'")
			elif event.line.startswith("teehistorian: recording to '"):
				_, self.teehistorian_filename, _ = event.line.split("'")
		return event

	def exit(self):
		self.command("shutdown")

	def wait_for_startup(self, timeout=5):
		self.wait_for_log_prefix("server: version", timeout=timeout)


class Mastersrv(Runnable):
	def __init__(self, test_env, extra_args=[], config=None, communities_json=None):  # noqa: B006 mutable-default-arguments
		name = f"mastersrv{test_env.num_mastersrvs}"
		if communities_json is not None:
			communities_json_filename = f"{name}-communities.json"
			with open(os.path.join(test_env.tmp_dir, communities_json_filename), "w", encoding="utf-8") as f:
				f.write(communities_json)
			config = (
				config
				+ f"""\
[communities]
json = {communities_json_filename!r}
"""
			)
		if config is not None:
			config_filename = f"{name}.toml"
			with open(os.path.join(test_env.tmp_dir, config_filename), "w", encoding="utf-8") as f:
				f.write(config)
			extra_args = extra_args + [
				"--config",
				config_filename,
			]

		super().__init__(
			test_env,
			name,
			[
				test_env.ddnet_mastersrv,
				"--listen",
				"[::]:0",
				"--test-servers-route",
			]
			+ extra_args,
			extra_env_vars={"RUST_LOG": "info,mastersrv=debug"},
			log_is_stderr=True,
			allow_unclean_exit=True,  # We don't have a way to exit the mastersrv cleanly.
		)
		test_env.num_mastersrvs += 1

	def next_event(self, timeout_id):
		event = super().next_event(timeout_id)
		if isinstance(event, Log):
			if event.line.startswith("warp::server: listening on http://[::]:"):
				self.port = int(event.line[len("warp::server: listening on http://[::]:") :])
		return event

	def exit(self):
		self.process.terminate()

	def wait_for_startup(self, timeout=5):
		self.wait_for_log_prefix("warp::server: listening on http://[::]:", timeout=timeout)

	def register_url(self):
		return f"http://[::1]:{self.port}/ddnet/15/register"

	def servers_json(self):
		return json.loads(urlopen(f"http://[::1]:{self.port}/ddnet/15/test-servers.json").read())


ALL_TESTS = []


def test(test=None, *, requires_mastersrv=False, requires_websockets=False, requires_regression_wire_trace=False, timeout=60):
	def apply(test):
		test.name = test.__name__
		test.requires_mastersrv = requires_mastersrv
		test.requires_websockets = requires_websockets
		test.requires_regression_wire_trace = requires_regression_wire_trace
		test.timeout = timeout
		ALL_TESTS.append(test)
		return test

	if test is None:
		return apply
	else:
		return apply(test)


def wait_for_startup(l):
	for el in l:
		el.wait_for_startup()


@test(timeout=10)
def meta_timeout(test_env):
	server = test_env.server()
	wait_for_startup([server])
	try:
		server.wait_for_exit(timeout=0.1)
	except TimeoutError as e:
		if str(e) != "timeout waiting for exit":
			raise
	else:
		raise AssertionError("timeout should have triggered")
	server.exit()
	server.wait_for_exit()


@test(timeout=0.1)
def meta_test_timeout(test_env):
	server = test_env.server()
	try:
		server.wait_for_exit(timeout=1)
	except TimeoutError as e:
		if str(e) != "test timeout":
			raise
	else:
		raise AssertionError("timeout should have triggered")
	# with the global timeout disabled, better exit the test quickly without waiting


@test
def start_server(test_env):
	server = test_env.server()
	wait_for_startup([server])
	server.exit()
	server.wait_for_exit()


@test
def start_client(test_env):
	client = test_env.client(["gfx_fullscreen 1"])
	wait_for_startup([client])
	client.exit()
	client.wait_for_exit()


# TODO: make this less verbose
@test
def client_can_connect(test_env):
	client = test_env.client()
	server = test_env.server()
	wait_for_startup([client, server])
	client.command(f"connect localhost:{server.port}")
	join = server.wait_for_log_prefix("server: player has entered the game", timeout=10).line
	if "sixup=0" not in join:
		raise AssertionError(f"sixup=0 not found in {join!r}")
	server.exit()
	client.wait_for_log_exact("client: offline error='Server shutdown'")
	client.exit()
	server.wait_for_exit()
	client.wait_for_exit()


@test
def client_can_connect_7(test_env):
	client = test_env.client()
	server = test_env.server()
	wait_for_startup([client, server])
	client.command(f"connect tw-0.7+udp://127.0.0.1:{server.port}")  # FIXME(#11693): Work around missing domain support.
	join = server.wait_for_log_prefix("server: player has entered the game", timeout=10).line
	if "sixup=1" not in join:
		raise AssertionError(f"sixup=0 not found in {join!r}")
	server.exit()
	client.wait_for_log_exact("client: offline error='Server shutdown'")
	client.exit()
	server.wait_for_exit()
	client.wait_for_exit()


@test(requires_websockets=True)
def client_can_connect_websockets(test_env):
	client = test_env.client(["dbg_websockets 1", "stdout_output_level 1"])
	server = test_env.server(["dbg_websockets 1", "stdout_output_level 1"])
	wait_for_startup([client, server])
	client.command(f"connect ws://127.0.0.1:{server.port}")  # FIXME(#11693): Work around missing domain support.
	server.wait_for_log_prefix("websockets: I: lws_handshake_server", timeout=15)  # Connection established
	client.wait_for_log_prefix("websockets: I: lws_http_client_socket_service", timeout=15)  # Connection established
	join = server.wait_for_log_prefix("server: player has entered the game", timeout=5).line
	if "sixup=0" not in join:
		raise AssertionError(f"sixup=0 not found in {join!r}")
	server.exit()
	client.wait_for_log_exact("client: offline error='Server shutdown'")
	client.exit()
	server.wait_for_exit()
	client.wait_for_exit()


@test
def open_editor(test_env):
	client = test_env.client(["maps/coverage.map"])
	client.wait_for_log_exact("editor/load: Loaded map 'maps/coverage.map'", timeout=10)
	client.command("cl_editor 0")
	client.exit()
	client.wait_for_exit()


@test
def smoke_test(test_env):
	client1 = test_env.client(["logfile client1.log", "player_name client1", "cl_save_settings 1"])
	server = test_env.server(["logfile server.log", "sv_demo_chat 1", "sv_map coverage", "sv_tee_historian 1"])
	wait_for_startup([client1, server])
	# Start client2 after client1 to avoid fetching resources twice.
	# Wait for both clients to start to avoid flaky behavior due time required for the client to launch.
	client2 = test_env.client(["logfile client2.log", "player_name client2"])
	wait_for_startup([client2])

	server.command("record server")
	client1.command("debug 1")
	client1.command("stdout_output_level 2; loglevel 2")
	client1.command(f"connect localhost:{server.port}")
	server.wait_for_log_prefix("server: player has entered the game", timeout=10)
	client1.wait_for_log_exact("client: state change. last=2 current=3", timeout=30)
	client1.command("stdout_output_level 0; loglevel 0")
	client1.command("debug 0")
	client1.command("record client1")

	client2.command(f"connect localhost:{server.port}")
	server.wait_for_log_prefix("server: player has entered the game", timeout=10)
	for _ in range(5):
		server.wait_for_log(
			lambda l: l.line.startswith("chat: *** client1 finished in:") or l.line.startswith("chat: *** client2 finished in:"),
			description="log lines with client1 and client2 finishes",
			timeout=40,
		)

	client1.command("say hello world")
	server.wait_for_log_exact("chat: 0:-2:client1: hello world", timeout=15)

	client1.command(f"rcon_auth {server.rcon_password}")
	server.wait_for_log_exact("server: ClientId=0 authed with key='default_admin' (admin)", timeout=15)

	client1.command(
		'say "/mc; {}"'.format(
			"; ".join(
				l.strip()
				for l in """
		top5
		rank
		team 512
		emote happy -999
		pause
		points
		mapinfo
		list
		whisper client2 hi
		kill
		settings cheats
		timeout 123
		timer broadcast
		cmdlist
		saytime
	""".strip().split("\n")
			)
		)
	)
	client1.command(
		"; ".join(
			l.strip()
			for l in """
		rcon say hello from admin
		rcon broadcast test
		rcon status
		rcon echo test
		rcon muteid 1 900 spam
		rcon unban_all
		rcon say the end
	""".strip().split("\n")
		)
	)
	client1.wait_for_log_exact("chat/server: *** the end", timeout=15)

	server.command("stoprecord")
	client1.command("stoprecord")

	game_uuid = str(UUID(server.teehistorian_filename.removeprefix("teehistorian/").removesuffix(".teehistorian")))

	client1.command("rcon sv_map Tutorial")

	for _ in range(2):
		server.wait_for_log_prefix("server: player has entered the game", timeout=10)

	client1.clear_events()
	client2.clear_events()

	client1.command("play demos/server.demo")
	client2.command("play demos/client1.demo")

	client1.wait_for_log_prefix("chat/server: *** client1 finished in:", timeout=20)
	client2.wait_for_log_prefix("chat/server: *** client1 finished in:", timeout=20)

	client1.exit()
	client2.exit()
	server.exit()
	client1.wait_for_exit()
	client2.wait_for_exit()
	server.wait_for_exit()

	if not all(any(word in line for line in client1.full_stdout) for word in "cmdlist pause rank points".split()):
		raise AssertionError("did not find output of /cmdlist command")
	if not any("hello from admin" in line for line in server.full_stdout):
		raise AssertionError("admin message not found in server output")

	conn = sqlite3.connect(os.path.join(test_env.tmp_dir, "ddnet-server.sqlite"))
	ranks = list(conn.execute("SELECT * FROM record_race"))
	conn.close()

	# strip timestamps
	ranks = sorted(rank[:2] + rank[3:] for rank in ranks)

	expected_ranks = [
		("coverage", "client1", 6248.56, "UNK", 0.42, 0.5, 0.0, 0.66, 0.92, 0.02, 300.18, 300.46, 300.76, 300.88, 300.98, 301.02, 301.04, 301.06, 301.08, 301.18, 301.38, 301.66, 307.34, 308.08, 308.1, 308.14, 308.44, 6248.5, 6248.54, game_uuid, 0),
		("coverage", "client1", 168300.5, "UNK", 0.02, 0.06, 0.12, 15300.14, 15300.18, 30600.2, 30600.22, 45900.24, 45900.26, 61200.28, 61200.3, 76500.32, 76500.34, 91800.36, 91800.36, 107100.38, 107100.4, 122400.42, 122400.42, 137700.44, 137700.45, 137700.45, 153000.48, 153000.48, 0.0, game_uuid, 0),
		("coverage", "client2", 302.02, "UNK", 0.42, 0.5, 0.0, 0.66, 0.92, 0.02, 300.18, 300.46, 300.76, 300.88, 300.98, 301.16, 301.24, 301.28, 301.3, 301.86, 301.96, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, game_uuid, 0),
		("coverage", "client2", 1020.38, "UNK", 1021.34, 0.02, 0.04, 0.04, 0.06, 600.08, 600.1, 600.12, 600.12, 1020.14, 1020.16, 1020.18, 1020.2, 1020.2, 1020.22, 1020.24, 1020.26, 1020.26, 1020.28, 1020.3, 1020.3, 1020.32, 1020.34, 1020.34, 1020.36, game_uuid, 0),
		("coverage", "client2", 1020.98, "UNK", 0.02, 0.1, 0.2, 0.26, 0.32, 600.36, 600.42, 600.46, 600.5, 1020.54, 1020.58, 1020.6, 1020.64, 1020.66, 1020.7, 1020.72, 1020.76, 1020.78, 1020.8, 1020.84, 1020.86, 1020.88, 1020.9, 1020.94, 1020.96, game_uuid, 0),
	]

	if not ranks:
		raise AssertionError("no ranks found")
	if ranks != expected_ranks:
		ranks_string = "\n".join([str(rank) for rank in ranks])
		expected_ranks_string = "\n".join([str(rank) for rank in expected_ranks])
		raise AssertionError(f"unexpected ranks.\n\nactual:\n{ranks_string}\n\nexpected:\n{expected_ranks_string}")


@test(requires_regression_wire_trace=True, timeout=90)
def amf_live_client_server_trace(test_env):
	try:
		input_mode = int(os.environ.get("AMF_REGRESSION_INPUT_MODE", "1"))
	except ValueError as error:
		raise AssertionError("AMF_REGRESSION_INPUT_MODE must be an integer from 0 through 9") from error
	if not 0 <= input_mode <= 9:
		raise AssertionError(f"AMF_REGRESSION_INPUT_MODE is outside the supported range 0 through 9: {input_mode}")
	try:
		subtick_aiming = int(os.environ.get("AMF_REGRESSION_SUBTICK_AIMING", "0"))
	except ValueError as error:
		raise AssertionError("AMF_REGRESSION_SUBTICK_AIMING must be 0 or 1") from error
	if subtick_aiming not in (0, 1):
		raise AssertionError(f"AMF_REGRESSION_SUBTICK_AIMING must be 0 or 1, got {subtick_aiming}")

	client = test_env.client(["logfile client.log", "player_name amf_regression"])
	server = test_env.server(["logfile server.log", "sv_map coverage", "sv_tee_historian 1"])
	wait_for_startup([client, server])
	client.command("debug 1")
	client.command("stdout_output_level 2; loglevel 2")
	mode_settings = {
		1: ("amf_fast_input_amount", 30),
		2: ("amf_best_input_amount", 100),
		3: ("amf_saiko_input_amount", 100),
		4: ("amf_delta_input_amount", 100),
		5: ("amf_f_input_amount", 1000),
		6: ("amf_cloud_input_amount", 100),
		7: ("amf_saiko_plus_input_amount", 100),
		8: ("amf_meow_input_amount", 100),
		9: ("amf_salatik_input_offset", 100),
	}
	input_setting = None
	if input_mode in mode_settings:
		setting_name, setting_value = mode_settings[input_mode]
		client.command(f"{setting_name} {setting_value}")
		client.command(setting_name)
		client.wait_for_log(lambda line: line.line.endswith(f"config: Value: {setting_value}"), f"{setting_name} configuration confirmation", timeout=5)
		input_setting = {"name": setting_name, "value": setting_value}
	client.command(f"amf_input_mode {input_mode}")
	client.command("amf_input_mode")
	client.wait_for_log(lambda line: line.line.endswith(f"config: Value: {input_mode}"), f"Input mode {input_mode} configuration confirmation", timeout=5)
	client.command(f"cl_sub_tick_aiming {subtick_aiming}")
	client.command("cl_sub_tick_aiming")
	client.wait_for_log(lambda line: line.line.endswith(f"config: Value: {subtick_aiming}"), "Sub-Tick Aiming configuration confirmation", timeout=5)
	# Keep the test-only prediction observer in client.log while limiting console noise.
	client.command("loglevel 2")
	client.command(f"connect localhost:{server.port}")
	server.wait_for_log_prefix("server: player has entered the game", timeout=10)
	client.wait_for_log_exact("client: state change. last=2 current=3", timeout=30)
	client.command("stdout_output_level 0; loglevel 0")
	client.command("debug 0")

	client.command("dummy_connect")
	server.wait_for_log_prefix("server: player has entered the game", timeout=10)
	sleep(0.4)

	for key, bind in (("a", "+left"), ("d", "+right"), ("j", "+jump"), ("h", "+hook"), ("f", "+fire"), ("w", "+weapon2")):
		client.command(f"bind {key} {bind}")
	sleep(0.25)
	window_result = subprocess.run(
		["xdotool", "search", "--onlyvisible", "--name", "DDNet|AMF Client|DDraceNetwork"],
		check=True,
		capture_output=True,
		text=True,
		timeout=10,
	)
	windows = [line.strip() for line in window_result.stdout.splitlines() if line.strip()]
	if not windows:
		raise AssertionError("the real client has no visible X11 window for routed keyboard input")
	window_id = windows[-1]
	subprocess.run(["xdotool", "windowfocus", "--sync", window_id], check=True, timeout=10)

	geometry = subprocess.run(
		["xdotool", "getwindowgeometry", "--shell", window_id],
		check=True,
		capture_output=True,
		text=True,
		timeout=10,
	)
	geometry_values = dict(line.split("=", 1) for line in geometry.stdout.splitlines() if "=" in line)
	width = int(geometry_values["WIDTH"])
	height = int(geometry_values["HEIGHT"])
	if width < 4 or height < 4:
		raise AssertionError(f"client window has unusable dimensions {width}x{height}")
	# Relative pointer deltas are part of the fixed action plan. Establish the
	# same absolute starting point for each baseline/candidate integration run.
	move_pointer_to_window(window_id, width // 2, height // 2)

	def hold_keysyms(*keysyms, duration=0.55, pointer_deltas=None):
		if pointer_deltas is None:
			pointer_deltas = ((-width // 4, 0), (width // 2, 0))
		delta_x, delta_y = pointer_deltas[0]
		move_pointer_relative(delta_x, delta_y)
		for keysym in keysyms:
			subprocess.run(["xdotool", "keydown", keysym], check=True, timeout=10)
		sleep(duration / 2)
		for delta_x, delta_y in pointer_deltas[1:]:
			move_pointer_relative(delta_x, delta_y)
		sleep(duration / 2)
		for keysym in reversed(keysyms):
			subprocess.run(["xdotool", "keyup", keysym], check=True, timeout=10)
		sleep(0.25)

	# X11 key events travel through SDL, binds, CControls, the normal Input
	# builder and network serialization. FIFO is used only to set binds/state.
	client.command("cl_dummy 0")
	# Keep directional movement separate from Hook/Fire so authoritative motion
	# can be attributed to the intended direction without hook physics masking it.
	hold_keysyms("d")
	hold_keysyms("d", "j", "h", "f", "w")
	client.command("cl_dummy 1")
	sleep(0.15)
	hold_keysyms("a")
	hold_keysyms("a", "j", "h", "f", "w")

	# Exercise a compact, reproducible set of mixed holds and target directions.
	# The same fixed seed and plan are used by baseline and candidate clients.
	scenario_seed = 2111
	random_generator = random.Random(scenario_seed)
	randomized_action_plan = []
	for tee, direction_keys in ((0, ("a", "d")), (1, ("a", "d"))):
		client.command(f"cl_dummy {tee}")
		sleep(0.15)
		for _ in range(2):
			keysyms = [random_generator.choice(direction_keys)]
			keysyms.extend(key for key in ("j", "h", "f", "w") if random_generator.getrandbits(1))
			minimum_delta_x, maximum_delta_x = -(width // 3), max(width // 3, 1)
			minimum_delta_y, maximum_delta_y = -(height // 3), max(height // 3, 1)
			pointer_deltas = tuple((random_generator.randrange(minimum_delta_x, maximum_delta_x), random_generator.randrange(minimum_delta_y, maximum_delta_y)) for _ in range(2))
			hold_keysyms(*keysyms, duration=0.3, pointer_deltas=pointer_deltas)
			randomized_action_plan.append({
				"tee": tee,
				"keysyms": keysyms,
				"pointer_deltas": [list(point) for point in pointer_deltas],
			})

	client.command("cl_dummy 0")
	client.command("loglevel 2; debug 1")
	client.command("disconnect")
	wait_for_log_file_exact(Path(test_env.tmp_dir) / "client.log", "client: state change. last=3 current=0", timeout=10)
	client.command("debug 0")
	sleep(0.25)
	client_log_path = Path(test_env.tmp_dir) / "client.log"
	reconnect_log_start = client_log_path.stat().st_size
	client.command("debug 1")
	client.command(f"connect localhost:{server.port}")
	server.wait_for_log_prefix("server: player has entered the game", timeout=10)
	wait_for_log_file_exact(client_log_path, "client: state change. last=2 current=3", timeout=30, after_offset=reconnect_log_start)
	client.command("debug 0")
	sleep(0.3)
	client.exit()
	server.exit()
	client.wait_for_exit()
	server.wait_for_exit()

	prediction_pattern = re.compile(
		r"regression-pred: mode=(-?\d+) subtick=([01]) tee=([01]) regular_tick=(-?\d+) fast_tick=(-?\d+) offset_ticks=(-?\d+) "
		r"regular_x=(-?\d+) regular_y=(-?\d+) fast_x=(-?\d+) fast_y=(-?\d+) direction=(-?\d+) "
		r"jump=(-?\d+) fire=(-?\d+) hook=(-?\d+) target_x=(-?\d+) target_y=(-?\d+)"
	)
	prediction = []
	cursor_pattern = re.compile(
		r"regression-cursor: tee=(-?\d+) dx=(-?\d+(?:\.\d+)?) dy=(-?\d+(?:\.\d+)?) "
		r"mouse_x=(-?\d+(?:\.\d+)?) mouse_y=(-?\d+(?:\.\d+)?) state=(-?\d+)"
	)
	cursor_events = []
	client_log_path = os.path.join(test_env.tmp_dir, "client.log")
	with open(client_log_path, encoding="utf-8") as client_log_file:
		for line in client_log_file:
			match = prediction_pattern.search(line)
			if match:
				keys = (
					"input_mode",
					"subtick_aiming",
					"local_tee",
					"regular_tick",
					"fast_tick",
					"offset_ticks",
					"regular_x",
					"regular_y",
					"fast_x",
					"fast_y",
					"direction",
					"jump",
					"fire",
					"hook",
					"target_x",
					"target_y",
				)
				prediction.append(dict(zip(keys, (int(value) for value in match.groups()))))
			cursor_match = cursor_pattern.search(line)
			if cursor_match:
				tee, delta_x, delta_y, mouse_x, mouse_y, state = cursor_match.groups()
				cursor_events.append({
					"tee": int(tee),
					"dx": float(delta_x),
					"dy": float(delta_y),
					"mouse_x": float(mouse_x),
					"mouse_y": float(mouse_y),
					"state": int(state),
				})
	if not prediction:
		raise AssertionError("the test-only prediction observer did not record a completed local prediction tick")
	if not cursor_events:
		raise AssertionError("X11 relative pointer events did not reach the real CControls::OnCursorMove path")
	if len({round(item["mouse_x"]) for item in cursor_events}) < 2:
		raise AssertionError(f"CControls::OnCursorMove received no observable horizontal pointer movement: {cursor_events[:20]}")
	if any(item["input_mode"] != input_mode or item["subtick_aiming"] != subtick_aiming for item in prediction):
		raise AssertionError(f"prediction observer recorded an unexpected mode/configuration: {prediction[:5]}")
	expected_prediction_ticks = {0: 0, 1: 2, 2: 1, 3: 1, 4: 1, 5: 1, 6: 1, 7: 2, 8: 1, 9: 1}[input_mode]
	observed_prediction_ticks = {item["offset_ticks"] for item in prediction}
	if observed_prediction_ticks != {expected_prediction_ticks}:
		raise AssertionError(f"Input mode {input_mode} with setting {input_setting} did not produce expected local prediction offset {expected_prediction_ticks} tick(s): {sorted(observed_prediction_ticks)}")
	if expected_prediction_ticks and not any((item["fast_x"], item["fast_y"]) != (item["regular_x"], item["regular_y"]) for item in prediction):
		raise AssertionError(f"active Input mode {input_mode} never produced an observable fast-vs-regular predicted position difference")

	historian_path = os.path.join(test_env.tmp_dir, server.teehistorian_filename)
	with open(historian_path, "rb") as historian_file:
		trace = parse_teehistorian(historian_file.read())

	generated_git_hash = generated_revision(Path(test_env.runner.build_dir) / "src/generated/git_revision.cpp")
	expected_version = f"AMF Client 2.1.1 ({generated_git_hash})"
	if len(trace["metadata"]) < 3:
		raise AssertionError(f"server recorded {len(trace['metadata'])} CLIENTVER events, expected Main, Dummy, and reconnect events")
	if not {0, 1}.issubset(set(trace["joins"])):
		raise AssertionError(f"historian did not record both Main and Dummy joins: {trace['joins']}")
	for metadata in trace["metadata"]:
		if metadata["version_string"] != expected_version:
			raise AssertionError(f"server observed unexpected client version string: {metadata['version_string']!r}, expected {expected_version!r}")
		if metadata["ddnet_version"] < 0:
			raise AssertionError(f"server observed invalid DDNet protocol version: {metadata}")

	wire_sessions = []
	if test_env.runner.require_regression_wire_trace:
		wire_observations = parse_wire_observations(server.full_stdout)
		if not wire_observations:
			raise AssertionError("the test server did not record any received application messages; enable AMF_REGRESSION_TRACE for the server build")
		pending_metadata = {}
		awaiting_info = {}
		info_count = 0
		wire_inputs = []
		for packet in wire_observations:
			client_id = packet["client_id"]
			if packet["system"] and packet["message_id"] == 16:  # NETMSG_INPUT
				wire_inputs.append((client_id, decode_player_input_wire_message(packet["data"])))
			if packet["system"] and packet["uuid"] in AMF_WIRE_UUIDS.values():
				if not packet["flags"] & 1:
					raise AssertionError(f"AMF metadata message was not received as vital: {packet}")
				label = next(name for name, uuid in AMF_WIRE_UUIDS.items() if uuid == packet["uuid"])
				if label == "clientver":
					payload = decode_clientver_wire_message(packet["data"], packet["payload_offset"])
					if payload["version_string"] != expected_version or payload["ddnet_version"] < 0:
						raise AssertionError(f"actual CLIENTVER packet had incorrect client metadata: {payload}")
				else:
					payload = decode_string_wire_message(packet["data"], packet["payload_offset"])
				pending_metadata.setdefault(client_id, []).append((label, payload, packet["flags"]))
				if label == "clientver":
					sequence = pending_metadata.get(client_id, [])
					labels = [item[0] for item in sequence]
					if labels != ["i-am-bestclient", "iamtater", "exe-size", "clientver"]:
						raise AssertionError(f"AMF metadata messages were not received in the expected order before CLIENTVER: client={client_id}, sequence={sequence}")
					build_payload = sequence[0][1]
					if sequence[1][1] != build_payload:
						raise AssertionError(f"the two version/build-date metadata messages differ: {sequence}")
					if not re.fullmatch(r"2\.1\.1 built on .{11}, [0-2][0-9]:[0-5][0-9]:[0-5][0-9]", build_payload):
						raise AssertionError(f"version/build-date metadata has an invalid format: {build_payload!r}")
					build_match = re.fullmatch(r"2\.1\.1 built on (.{11}), ([0-2][0-9]:[0-5][0-9]:[0-5][0-9])", build_payload)
					actual_exe_path = os.path.join(test_env.runner.build_dir, f"DDNet{EXE_SUFFIX}")
					with open(actual_exe_path, "rb") as exe_file:
						exe_bytes = exe_file.read()
					if build_match.group(1).encode("ascii") not in exe_bytes or build_match.group(2).encode("ascii") not in exe_bytes:
						raise AssertionError("server-observed Build Date/Time do not match the compile-time date/time literals embedded in the exact client executable")
					exe_size = int(sequence[2][1])
					actual_exe_size = os.path.getsize(actual_exe_path)
					if exe_size != actual_exe_size:
						raise AssertionError(f"server received EXE Size {exe_size}, actual client binary size is {actual_exe_size}")
					wire_sessions.append({
						"client_id": client_id,
						"message_order": labels,
						"version_string": payload["version_string"],
						"build_payload": build_payload,
						"exe_size": exe_size,
						"chunk_flags": [item[2] for item in sequence],
					})
					pending_metadata[client_id] = []
					awaiting_info[client_id] = True
			elif packet["system"] and packet["message_id"] == 1:  # NETMSG_INFO follows metadata in SendInfo.
				if not packet["flags"] & 1:
					raise AssertionError(f"NETMSG_INFO was not received as vital: {packet}")
				if not awaiting_info.get(client_id, False):
					raise AssertionError(f"NETMSG_INFO was received without its preceding AMF metadata sequence for client {client_id}")
				awaiting_info[client_id] = False
				info_count += 1
		if len(wire_sessions) < 3 or not {0, 1}.issubset({item["client_id"] for item in wire_sessions}):
			raise AssertionError(f"server did not observe Main, Dummy and reconnect metadata sequences: {wire_sessions}")
		if info_count < 3:
			raise AssertionError(f"server did not receive NETMSG_INFO after each observed metadata sequence: {info_count}")
		if any(pending_metadata.values()) or any(awaiting_info.values()):
			raise AssertionError(f"wire capture ended with an incomplete AMF metadata/NETMSG_INFO sequence: pending={pending_metadata}, awaiting_info={awaiting_info}")
		for client_id, direction in ((0, 1), (1, -1)):
			client_packets = [item for packet_client_id, item in wire_inputs if packet_client_id == client_id]
			if not any(item["direction"] == direction and item["jump"] and item["hook"] and item["fire"] for item in client_packets):
				raise AssertionError(f"server wire capture did not contain the expected combined Input event for client {client_id}: {client_packets}")

	def inputs_for(client_id):
		return [item for item in trace["inputs"] if item["client_id"] == client_id]

	for client_id, direction in ((0, 1), (1, -1)):
		states = inputs_for(client_id)
		if not states:
			raise AssertionError(f"server observed no player input for connection {client_id}")
		if not any(item["direction"] == direction for item in states):
			raise AssertionError(f"server did not observe direction {direction} for connection {client_id}: {states}")
		if not any(item["jump"] for item in states):
			raise AssertionError(f"server did not observe Jump for connection {client_id}: {states}")
		if not any(item["hook"] for item in states):
			raise AssertionError(f"server did not observe Hook for connection {client_id}: {states}")
		if not any(item["fire"] for item in states):
			raise AssertionError(f"server did not observe Fire for connection {client_id}: {states}")
		if not any(item["wanted_weapon"] == 2 for item in states):
			raise AssertionError(f"server did not observe the weapon-switch input for connection {client_id}: {states}")
		if states[-1]["direction"] != 0 or states[-1]["jump"] != 0 or states[-1]["hook"] != 0:
			raise AssertionError(f"server did not observe released controls for connection {client_id}: {states[-1]}")
		target_x_values = {item["target_x"] for item in states}
		if len(target_x_values) < 2:
			raise AssertionError(f"server did not observe a cursor X change while the client was playing on connection {client_id}: {states}")

	position_ids = {item["client_id"] for item in trace["positions"]}
	if not {0, 1}.issubset(position_ids):
		raise AssertionError(f"server did not record character positions for Main and Dummy: {sorted(position_ids)}")
	if len(trace["positions"]) < 4:
		raise AssertionError(f"server position trace is unexpectedly short: {trace['positions']}")

	motion = {}
	for client_id, direction in ((0, 1), (1, -1)):
		states = inputs_for(client_id)
		press = next((item for item in states if item["direction"] == direction and item["jump"] == 0 and item["hook"] == 0 and item["fire"] == 0), None)
		release = next((item for item in states if press is not None and item["event_index"] > press["event_index"] and item["direction"] == 0 and item["jump"] == 0 and item["hook"] == 0 and item["fire"] == 0), None)
		positions = [item for item in trace["positions"] if item["client_id"] == client_id]
		start = next((item for item in reversed(positions) if press is not None and item["event_index"] < press["event_index"]), None)
		end = next((item for item in reversed(positions) if release is not None and item["event_index"] < release["event_index"]), None)
		if start is None or end is None:
			raise AssertionError(f"position samples did not bracket the direction-only input phase for client {client_id}: press={press}, release={release}")
		delta_x = end["x"] - start["x"]
		if (direction < 0 and delta_x >= 0) or (direction > 0 and delta_x <= 0):
			raise AssertionError(f"server position did not move in the commanded direction for client {client_id}: dx={delta_x}, start={start}, end={end}")
		motion[client_id] = {"direction": direction, "delta_x": delta_x}

	record = {
		"generated_git_hash": generated_git_hash,
		"input_mode": input_mode,
		"subtick_aiming": subtick_aiming,
		"input_setting": input_setting,
		"scenario_seed": scenario_seed,
		"randomized_action_plan": randomized_action_plan,
		"prediction": prediction,
		"cursor_events": cursor_events,
		"metadata": trace["metadata"],
		"joins": trace["joins"],
		"inputs": [{key: value for key, value in item.items() if key != "event_index"} for item in trace["inputs"]],
		"positions": [{key: value for key, value in item.items() if key != "event_index"} for item in trace["positions"]],
		"motion": motion,
		"wire_sessions": wire_sessions,
	}
	test_env.runner.regression_traces.append(record)


@test(requires_mastersrv=True)
def start_mastersrv(test_env):
	mastersrv = test_env.mastersrv()
	wait_for_startup([mastersrv])
	mastersrv.exit()
	mastersrv.wait_for_exit()


@test(requires_mastersrv=True)
def server_can_register(test_env):
	mastersrv = test_env.mastersrv()
	wait_for_startup([mastersrv])
	server = test_env.server([
		"http_allow_insecure 1",
		"sv_register ipv6",
		f"sv_register_url http://[::1]:{mastersrv.port}/ddnet/15/register",
	])
	wait_for_startup([server])
	server.wait_for_log_suffix("successfully registered", timeout=5)
	server.wait_for_log_suffix("successfully registered", timeout=5)
	servers_json = mastersrv.servers_json()
	if len(servers_json["servers"]) != 1 or servers_json["servers"][0]["info"]["map"]["name"] != "Tutorial" or len(servers_json["servers"][0]["addresses"]) != 2:
		raise AssertionError(f"unexpected servers.json\n{servers_json}")
	server.exit()
	mastersrv.wait_for_log_prefix("mastersrv: successfully removed", timeout=5)
	mastersrv.wait_for_log_prefix("mastersrv: successfully removed", timeout=5)
	servers_json = mastersrv.servers_json()
	if len(servers_json["servers"]) != 0:
		raise AssertionError(f"unexpected servers.json\n{servers_json}")
	mastersrv.exit()
	mastersrv.wait_for_exit()


def server_can_register_protocol(test_env, protocol_config, protocol_log, protocol_scheme):
	mastersrv = test_env.mastersrv()
	wait_for_startup([mastersrv])
	server = test_env.server([
		"http_allow_insecure 1",
		f"sv_register {protocol_config}",
		f"sv_register_url http://[::1]:{mastersrv.port}/ddnet/15/register",
	])
	wait_for_startup([server])
	server.wait_for_log_exact(f"register/{protocol_log}: successfully registered", timeout=5)
	servers_json = mastersrv.servers_json()
	if len(servers_json["servers"]) != 1 or servers_json["servers"][0]["info"]["map"]["name"] != "Tutorial" or len(servers_json["servers"][0]["addresses"]) != 1 or not servers_json["servers"][0]["addresses"][0].startswith(f"{protocol_scheme}://[::1]:"):
		raise AssertionError(f"unexpected servers.json\n{servers_json}")
	server.exit()
	mastersrv.wait_for_log_prefix(f"mastersrv: successfully removed {protocol_scheme}://[::1]:", timeout=5)
	servers_json = mastersrv.servers_json()
	if len(servers_json["servers"]) != 0:
		raise AssertionError(f"unexpected servers.json\n{servers_json}")
	mastersrv.exit()
	mastersrv.wait_for_exit()


@test(requires_mastersrv=True)
def server_can_register_tw_0_6(test_env):
	server_can_register_protocol(test_env, "tw0.6/ipv6", "6/ipv6", "tw-0.6+udp")


@test(requires_mastersrv=True)
def server_can_register_tw_0_7(test_env):
	server_can_register_protocol(test_env, "tw0.7/ipv6", "7/ipv6", "tw-0.7+udp")


@test(requires_mastersrv=True)
def server_can_register_community(test_env):
	CONFIG = """\
[communities.tokens]
ddvc_6DnZq51fypqX9ldrEFCF9aJdpi6wjgh6YA = "ddnet"
"""
	COMMUNITIES_JSON = """\
[
    {
        "id": "ddnet",
        "name": "DDraceNetwork",
        "has_finishes": true,
        "icon": {
            "sha256": "267f137cd7fc4e3843e54b6e6bf664e50da77826abe1675d1d3e87a18a5952de",
            "url": "https://info.ddnet.org/icons/ddnet.png"
        },
        "contact_urls": [
            "https://discord.gg/ddracenetwork",
            "https://ddnet.org/discord"
        ]
    }
]
"""
	mastersrv = test_env.mastersrv(config=CONFIG, communities_json=COMMUNITIES_JSON)
	wait_for_startup([mastersrv])
	server = test_env.server([
		"http_allow_insecure 1",
		"sv_register tw0.6/ipv6",
		"sv_register_community_token ddtc_6DnZq5Ix0J2kvDHbkPNtb6bsZxOVQg4ly2jw",
		f"sv_register_url http://[::1]:{mastersrv.port}/ddnet/15/register",
	])
	wait_for_startup([server])
	server.wait_for_log_suffix("successfully registered", timeout=5)
	servers_json = mastersrv.servers_json()
	if len(servers_json["servers"]) != 1 or servers_json["servers"][0]["info"]["map"]["name"] != "Tutorial" or len(servers_json["servers"][0]["addresses"]) != 1:
		raise AssertionError(f"unexpected servers.json\n{servers_json}")
	if servers_json["servers"][0]["community"] != "ddnet":
		raise AssertionError(f'servers.json didn\'t have "community" key\n{servers_json}')
	server.exit()
	mastersrv.wait_for_log_prefix("mastersrv: successfully removed", timeout=5)
	servers_json = mastersrv.servers_json()
	if len(servers_json["servers"]) != 0:
		raise AssertionError(f"unexpected servers.json\n{servers_json}")
	mastersrv.exit()
	mastersrv.wait_for_exit()


@test(requires_mastersrv=True)
def mastersrv_smoke_test(test_env):
	mastersrv = test_env.mastersrv()
	wait_for_startup([mastersrv])

	register_url = mastersrv.register_url()
	register_headers = {
		"Address": "tw-0.6+udp://connecting-address.invalid:12345",
		"Secret": "4ab4bc03-5a3c-4a61-9ba0-24da6c4cfa89",
		"Info-Serial": "0",
		"Challenge-Secret": "623647f9-dd77-4b98-ac2b-2bff6b283be1",
		"Content-Type": "application/json",
	}

	def test_register(http_status, status, message, server_info):
		with urlopen_anystatus(
			Request(
				url=register_url,
				headers=register_headers,
				data=server_info,
				method="POST",
			)
		) as response:
			got_http_status, got_result = response.status, response.read().decode()

		if http_status != got_http_status:
			raise AssertionError(f"{message}: wanted HTTP status {http_status}, got {got_http_status} ({got_result})")

		if json.loads(got_result)["status"] != status:
			raise AssertionError(f"{message}: wanted status {status}, got {got_result}")

	test_register(200, "need_challenge", "register should succeed", b"{}")
	test_register(200, "need_challenge", "register should accept UTF-8", '{"test":"👩"}'.encode())
	test_register(200, "need_challenge", "register should accept matched surrogates", b'{"test":"\\uD83D\\uDC69"}')
	test_register(400, "error", "register should reject lone surrogates", b'{"test":"\\uD83D"}')
	test_register(400, "error", "register should reject invalid UTF-8", b'{"test":"\xff"}')


EXE_SUFFIX = ""
if os.name == "nt":
	EXE_SUFFIX = ".exe"


def main():
	repo_dir = relpath(os.path.join(os.path.dirname(__file__), ".."))

	import argparse

	parser = argparse.ArgumentParser()
	parser.add_argument("--keep-tmpdirs", action="store_true", help="keep temporary directories used for the tests")
	parser.add_argument("--show-full-output", action="store_true", help="print the full stdout and stderr on test failures")
	parser.add_argument("--test-mastersrv", action="store_true", help="enforce testing of mastersrv")
	parser.add_argument("--test-websockets", action="store_true", help="run tests that require compiling with websockets support")
	parser.add_argument("--timeout-multiplier", type=float, default=1, help="multiply all timeouts by this value")
	parser.add_argument("--valgrind-memcheck", action="store_true", help="use valgrind's memcheck on client and server")
	parser.add_argument("--regression-trace-output", help="write server-observed AMF trace JSON to this path")
	parser.add_argument("--require-regression-wire-trace", action="store_true", help="require the test-only server packet observer and verify the actual received AMF metadata messages")
	parser.add_argument("builddir", metavar="BUILDDIR", help="path to ddnet build directory")
	parser.add_argument("test", metavar="TEST", nargs="?", help="name of test to run")
	args = parser.parse_args()

	ddnet = os.path.join(args.builddir, f"DDNet{EXE_SUFFIX}")
	ddnet_server = os.path.join(args.builddir, f"DDNet-Server{EXE_SUFFIX}")
	ddnet_mastersrv = os.path.join(args.builddir, f"mastersrv{EXE_SUFFIX}")
	if not os.path.exists(ddnet):
		raise RuntimeError(f"client binary {ddnet!r} not found")
	if not os.path.exists(ddnet_server):
		raise RuntimeError(f"server binary {ddnet_server!r} not found")
	if not os.path.exists(ddnet_mastersrv):
		if args.test_mastersrv:
			raise RuntimeError(f"mastersrv binary {ddnet_mastersrv!r} not found, compile it from src/mastersrv")
		else:
			ddnet_mastersrv = None

	tests = ALL_TESTS
	if args.test is not None:
		tests = [test for test in tests if args.test in test.name]

	return TestRunner(
		ddnet=ddnet,
		ddnet_server=ddnet_server,
		ddnet_mastersrv=ddnet_mastersrv,
		repo_dir=repo_dir,
		test_dir=args.builddir,
		show_full_output=args.show_full_output,
		test_websockets=args.test_websockets,
		valgrind_memcheck=args.valgrind_memcheck,
		keep_tmpdirs=args.keep_tmpdirs,
		timeout_multiplier=args.timeout_multiplier,
		regression_trace_output=args.regression_trace_output,
		require_regression_wire_trace=args.require_regression_wire_trace,
	).run_tests(tests)


if __name__ == "__main__":
	sys.exit(main())
