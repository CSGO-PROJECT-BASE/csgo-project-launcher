"""Puts src/web_view_host.cpp back together as one text, for the checks that cut
blocks out of it (run_gc_seam_check.sh and run_poll_wake_tests.sh).

Since 19 Dec 2026 the window's code is one file per feature in
src/web_view_host. This reads web_view_host_impl.hpp and puts each function's
body back where its declaration stands, the way it looked as one file.
"""
import glob
import os
import re

SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'src')
PREFIX = 'WebViewHost::Impl::'


def read(path):
    return open(path, encoding='utf-8', errors='surrogateescape').read().split('\n')


def bodies():
    """name -> (comment lines above it, the lines from its { to its })"""
    found = {}
    for path in sorted(glob.glob(os.path.join(SRC, 'web_view_host', '*.cpp'))):
        lines = read(path)
        for i, line in enumerate(lines):
            match = re.match(r'[A-Za-z].*?' + PREFIX + r'(\w+)\(', line)
            if not match:
                continue
            first = i
            while lines[first - 1].startswith('//'):
                first -= 1
            opening = lines.index('{', i)
            closing = lines.index('}', opening)
            found[match.group(1)] = (lines[first:i], lines[opening:closing + 1])
    return found


def indent(lines):
    return ['    ' + line if line and not line.startswith('#') else line for line in lines]


# Checks that every function of the window class still has one body after it was
# split over files.
def joined():
    header = read(os.path.join(SRC, 'web_view_host', 'web_view_host_impl.hpp'))
    core = read(os.path.join(SRC, 'web_view_host.cpp'))
    parts = bodies()
    out = []
    inside = False
    i = 0
    while i < len(header):
        line = header[i]
        inside = inside or line.startswith('struct WebViewHost::Impl')
        match = re.match(r'    [A-Za-z][^=;({]*?\b(\w+)\(', line) if inside else None
        if match and match.group(1) in parts:
            last = i
            while not header[last].endswith(';'):
                last += 1
            comment, body = parts.pop(match.group(1))
            out += indent(comment) + header[i:last] + [header[last][:-1]] + indent(body)
            i = last + 1
            if i < len(header) and header[i]:
                out.append('')
            continue
        out.append(line)
        i += 1
    if parts:
        raise SystemExit('no declaration found for: ' + ', '.join(sorted(parts)))
    return '\n'.join(out + core)


if __name__ == '__main__':
    print(joined())
