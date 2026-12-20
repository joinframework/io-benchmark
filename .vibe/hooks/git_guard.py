#!/usr/bin/env python3
import json
import re
import shlex
import sys
from pathlib import Path

_ASSIGNMENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*=")
_SEPARATOR = re.compile(r"[;&|()\n]+")
_SIMPLE_PREFIXES = {"command", "builtin", "noglob", "nohup", "if", "while", "until", "then", "do", "else", "!"}
_WRAPPERS = {"timeout", "time", "nice", "stdbuf", "env", "sudo"}
_OPTIONS_WITH_VALUE = {"-n", "--adjustment", "-o", "--output", "-e", "--error", "-i", "--input", "-u", "--unset", "--user", "-s", "--signal"}
_GIT_OPTIONS_WITH_VALUE = {"-C", "-c", "--git-dir", "--work-tree", "--config-env", "--exec-path"}


def _segments(command):
    lex = shlex.shlex(command, posix=True, punctuation_chars="();<>|&\n")
    lex.whitespace_split = True
    lex.whitespace = " \t\r"
    segments, current = [], []
    for token in lex:
        if _SEPARATOR.fullmatch(token):
            if current:
                segments.append(current)
                current = []
        else:
            current.append(token)
    if current:
        segments.append(current)
    return segments


def _strip_prefix(tokens):
    tokens = list(tokens)
    while tokens:
        token = tokens[0]
        if _ASSIGNMENT.match(token) or token in _SIMPLE_PREFIXES:
            tokens.pop(0)
        elif token in _WRAPPERS:
            tokens.pop(0)
            while tokens:
                if tokens[0] in _OPTIONS_WITH_VALUE and len(tokens) > 1:
                    del tokens[:2]
                elif tokens[0].startswith("-") or _ASSIGNMENT.match(tokens[0]) or tokens[0].isdigit():
                    tokens.pop(0)
                else:
                    break
        else:
            break
    return tokens


def _main_ref(token):
    ref = token.lstrip("+")
    return ref == "main" or ref == "refs/heads/main" or ref.endswith(":main") or ref.endswith(":refs/heads/main")


def _git_violation(tokens):
    index = 1
    while index < len(tokens):
        if tokens[index] in _GIT_OPTIONS_WITH_VALUE:
            index += 2
        elif tokens[index].startswith("-"):
            index += 1
        else:
            break
    if index >= len(tokens):
        return None
    command, args = tokens[index], tokens[index + 1:]
    if command == "merge":
        return "project policy forbids git merge"
    if command != "push":
        return None
    if any(arg.startswith("--force") or arg.startswith("+") or
           (arg.startswith("-") and not arg.startswith("--") and "f" in arg[1:]) for arg in args):
        return "project policy forbids force-pushes"
    if any(_main_ref(arg) for arg in args):
        return "project policy forbids pushes to main"
    return None


def _segment_violation(tokens):
    tokens = _strip_prefix(tokens)
    if not tokens:
        return None
    program = Path(tokens[0]).name
    if program == "git":
        return _git_violation(tokens)
    if program == "gh" and tokens[1:3] == ["pr", "merge"]:
        return "project policy forbids gh pr merge"
    return None


def _violation(command, depth=0):
    if depth > 8:
        raise ValueError("shell nesting is too deep")
    for segment in _segments(command):
        reason = _segment_violation(segment)
        if reason:
            return reason
    for match in re.finditer(r"\$\(([^)]*)\)|`([^`]+)`", command):
        reason = _violation(match.group(1) or match.group(2), depth + 1)
        if reason:
            return reason
    return None


def main():
    payload = json.load(sys.stdin)
    command = (payload.get("tool_input") or {}).get("command")
    if not isinstance(command, str):
        return
    try:
        reason = _violation(command)
    except ValueError as error:
        reason = f"project policy could not parse this shell command: {error}"
    if reason:
        print(json.dumps({"decision": "deny", "reason": reason}))


if __name__ == "__main__":
    main()
