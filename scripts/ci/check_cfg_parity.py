#!/usr/bin/env python3
"""Compare platform-conditioned MACRO_CONFIG declarations in the AMF source."""
import argparse
import ast
import json
import re
from pathlib import Path

PLATFORMS = ("windows", "linux", "android")
PLATFORM_MACROS = {
    "windows": {"CONF_PLATFORM_WINDOWS", "CONF_FAMILY_WINDOWS"},
    "linux": {"CONF_PLATFORM_LINUX", "CONF_FAMILY_UNIX"},
    "android": {"CONF_PLATFORM_ANDROID", "CONF_FAMILY_UNIX"},
}
PLATFORM_MACRO_RE = re.compile(r"\b(?:CONF_PLATFORM|CONF_FAMILY)_[A-Za-z0-9_]+\b")


def eval_condition(expr, platform):
    expr = re.sub(r"/\*.*?\*/|//.*", "", expr)

    def defined(match):
        name = match.group(1) or match.group(2)
        return str(name in PLATFORM_MACROS[platform] if PLATFORM_MACRO_RE.fullmatch(name) else True)

    expr = re.sub(r"defined\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)|defined\s+([A-Za-z_][A-Za-z0-9_]*)", defined, expr)
    expr = PLATFORM_MACRO_RE.sub(lambda match: str(match.group(0) in PLATFORM_MACROS[platform]), expr)
    expr = expr.replace("&&", " and ").replace("||", " or ")
    expr = re.sub(r"(?<![=!])!(?!=)", " not ", expr)
    expr = re.sub(r"\b[A-Za-z_][A-Za-z0-9_]*\b", lambda m: m.group(0) if m.group(0) in {"True", "False", "and", "or", "not"} else "True", expr)
    try:
        node = ast.parse(expr.strip(), mode="eval")
        allowed = (ast.Expression, ast.BoolOp, ast.UnaryOp, ast.Constant, ast.And, ast.Or, ast.Not, ast.Compare, ast.Eq, ast.NotEq)
        if any(not isinstance(item, allowed) for item in ast.walk(node)):
            return True
        return bool(eval(compile(node, "<platform-condition>", "eval"), {"__builtins__": {}}, {}))
    except Exception:
        return True


def macro_call(lines, start):
    text = ""
    depth = 0
    quote = None
    escaped = False
    began = False
    for index in range(start, len(lines)):
        part = lines[index]
        text += ("\n" if text else "") + part
        for char in part:
            if quote:
                if escaped:
                    escaped = False
                elif char == "\\":
                    escaped = True
                elif char == quote:
                    quote = None
                continue
            if char in ('"', "'"):
                quote = char
            elif char == "(":
                depth += 1
                began = True
            elif char == ")":
                depth -= 1
                if began and depth == 0:
                    return text, index
    return text, start


def collect(root):
    found = {platform: {} for platform in PLATFORMS}
    duplicates = []
    token = re.compile(r"^\s*(MACRO_CONFIG_[A-Z0-9_]+)\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)")
    for path in sorted((root / "src").rglob("*")):
        if path.suffix not in {".h", ".hpp", ".c", ".cpp", ".cc"} or not path.is_file():
            continue
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        states = {platform: True for platform in PLATFORMS}
        stacks = {platform: [] for platform in PLATFORMS}
        index = 0
        while index < len(lines):
            line = lines[index]
            directive = re.match(r"^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)", line)
            if directive:
                kind, expr = directive.group(1), directive.group(2).strip()
                for platform in PLATFORMS:
                    stack = stacks[platform]
                    if kind in {"if", "ifdef", "ifndef"}:
                        if kind == "ifdef":
                            condition = eval_condition(f"defined({expr})", platform)
                        elif kind == "ifndef":
                            condition = not eval_condition(f"defined({expr})", platform)
                        else:
                            condition = eval_condition(expr, platform)
                        parent = states[platform]
                        stack.append([parent, condition, condition])
                        states[platform] = parent and condition
                    elif kind == "elif" and stack:
                        parent, _, taken = stack[-1]
                        condition = eval_condition(expr, platform)
                        states[platform] = parent and not taken and condition
                        stack[-1][1] = condition
                        stack[-1][2] = taken or condition
                    elif kind == "else" and stack:
                        parent, _, taken = stack[-1]
                        states[platform] = parent and not taken
                        stack[-1][2] = True
                    elif kind == "endif" and stack:
                        parent, _, _ = stack.pop()
                        states[platform] = parent
                index += 1
                continue
            match = token.match(line)
            if match:
                call, end = macro_call(lines, index)
                name = match.group(2)
                signature = re.sub(r"\s+", " ", call).strip()
                for platform in PLATFORMS:
                    if not states[platform]:
                        continue
                    previous = found[platform].get(name)
                    if previous is not None and previous != signature:
                        duplicates.append({"platform": platform, "name": name, "first": previous, "second": signature, "file": path.relative_to(root).as_posix()})
                    found[platform][name] = signature
                index = end + 1
                continue
            index += 1
    return found, duplicates


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", default=".")
    parser.add_argument("--allowlist", required=True)
    parser.add_argument("--output")
    args = parser.parse_args()
    root = Path(args.repo).resolve()
    allowlist = {}
    for line in Path(args.allowlist).read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            name, reason = line.split("=", 1)
            allowlist[name.strip()] = reason.strip()
    found, duplicates = collect(root)
    names = sorted(set().union(*(set(found[platform]) for platform in PLATFORMS)))
    differences = []
    for name in names:
        signatures = {platform: found[platform].get(name) for platform in PLATFORMS}
        present = [platform for platform, signature in signatures.items() if signature is not None]
        distinct = {signature for signature in signatures.values() if signature is not None}
        if len(present) != len(PLATFORMS) or len(distinct) > 1:
            differences.append({"name": name, "signatures": signatures})
    report = {
        "platforms": found,
        "declarations": {platform: len(found[platform]) for platform in PLATFORMS},
        "differences": differences,
        "duplicates": duplicates,
        "allowlist": allowlist,
        "method": "source declarations filtered by CONF_PLATFORM_* and CONF_FAMILY_* preprocessor branches; complete macro signatures include default/range arguments",
    }
    print(json.dumps({"declarations": report["declarations"], "difference_count": len(differences), "duplicate_count": len(duplicates), "differences": differences, "duplicates": duplicates}, ensure_ascii=False, indent=2))
    if args.output:
        Path(args.output).write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    unexpected = [difference for difference in differences if difference["name"] not in allowlist]
    if duplicates or unexpected:
        raise SystemExit("Configuration parity check found unreviewed declaration differences.")


if __name__ == "__main__":
    main()
